#include "wifi_station.h"
#include <algorithm>
#include <esp_wifi.h>
#include <esp_heap_caps.h>

namespace {
constexpr uint32_t ConnectTimeoutMs = 15000;
constexpr uint32_t ScanSettleMs = 200;
constexpr uint32_t ScanRetryMs = 400;
constexpr uint32_t ScanTimeoutMs = 12000;
constexpr uint32_t ScanDrainMs = 1000;
}

void WifiStation::begin() {
    WiFi.onEvent([this](arduino_event_id_t event, arduino_event_info_t info) {
        if (event == ARDUINO_EVENT_WIFI_SCAN_DONE) {
            // Arduino 2.x has already fetched the AP records before calling us.
            const auto& done = info.wifi_scan_done;
            scanApCount_ = done.number;
            scanStatus_.store(int(done.status));
        }
#ifdef Y1_WIFI_DIAG
        if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
            Serial.printf("Y1WD disconnect reason=%u\n", unsigned(info.wifi_sta_disconnected.reason));
#endif
    });
    preferences_.begin("wifi", false);
    load();
    preferredSsid_ = preferences_.getString("preferred", "");
    if (savedSlot(preferredSsid_) < 0) preferredSsid_.clear();
    WiFi.persistent(false);
    WiFi.setAutoReconnect(true);
}

bool WifiStation::connectKnown() {
    if (connected() || connecting()) return true;
    if (!scanning()) scanState_ = ScanState::Idle;
    if (std::none_of(std::begin(saved_), std::end(saved_), [](const auto& network) {
        return network.ssid.length();
    })) return false;

    triedKnown_ = 0;
    tryingKnown_ = true;
    WiFi.setAutoReconnect(false);
    int first = savedSlot(preferredSsid_);
    if (first < 0) first = savedSlot(preferences_.getString("last", ""));
    if (first >= 0) {
        cancelScan();
        if (tryKnown(first)) return true;
    }
    scan();
    return true;
}

bool WifiStation::tryKnown(int slot) {
    triedKnown_ |= 1u << slot;
    return connect(saved_[slot].ssid, saved_[slot].password);
}

bool WifiStation::tryNextKnown() {
    for (int i = 0; i < scanCount_; ++i) {
        const int slot = savedSlot(scanSsids_[i]);
        if (slot >= 0 && !(triedKnown_ & (1u << slot)) && tryKnown(slot)) return true;
    }
    return false;
}

void WifiStation::finishKnown() {
    if (!tryingKnown_) return;
    tryingKnown_ = false;
    WiFi.setAutoReconnect(true);
}

void WifiStation::stopScanDriver() {
    // scan_stop can still post SCAN_DONE. Never free the list while the event task fills it.
    drainingScan_ = true;
    scanStoppedAt_ = millis();
    if (scanStatus_.load() == WIFI_SCAN_RUNNING) esp_wifi_scan_stop();
}

void WifiStation::cancelScan() {
    if (!scanning()) return;
    Serial.println("Y1WD cancelled");
    if (scanState_ == ScanState::Running) stopScanDriver();
    scanState_ = ScanState::Idle;
    if (!tryingKnown_) WiFi.setAutoReconnect(true);
}

void WifiStation::stop() {
    cancelScan();
    finishKnown();
    connecting_ = false;
    connectingSsid_.clear();
    pendingSave_ = {};
    if (WiFi.getMode() & WIFI_STA) WiFi.enableSTA(false);
}

void WifiStation::load() {
    for (unsigned i = 0; i < SlotCount; ++i) {
        saved_[i].ssid = preferences_.getString((String("s") + i).c_str(), "");
        saved_[i].password = preferences_.getString((String("p") + i).c_str(), "");
    }
}

int WifiStation::savedSlot(const String& ssid) const {
    if (ssid.isEmpty()) return -1;
    for (unsigned i = 0; i < SlotCount; ++i) if (saved_[i].ssid == ssid) return int(i);
    return -1;
}

bool WifiStation::connect(const String& ssid, const String& password) {
    if (!ssid.length()) return false;
    pendingSave_ = {};
    if (!WiFi.enableSTA(true)) return false;
    WiFi.disconnect(false, false);
    WiFi.begin(ssid.c_str(), password.c_str());
    connecting_ = true;
    connectingSsid_ = ssid;
    connectStarted_ = millis();
    return true;
}

void WifiStation::tick() {
    if (drainingScan_) {
        if (scanStatus_.load() != WIFI_SCAN_RUNNING) {
            WiFi.scanDelete();
            drainingScan_ = false;
        } else if (millis() - scanStoppedAt_ >= ScanDrainMs) {
            // A stopped STA may not deliver SCAN_DONE. Reset only an idle station.
            if (!connected() && !connecting_ && (WiFi.getMode() & WIFI_STA)) WiFi.enableSTA(false);
            drainingScan_ = false;
        }
    }
    if (scanning()) {
        tickScan();
        return;
    }
    if (!connecting_) return;
    if (connected() && WiFi.SSID() == connectingSsid_) {
        connecting_ = false;
        if (!pendingSave_.ssid.isEmpty()) {
            saveNetwork(pendingSave_.ssid, pendingSave_.password);
            pendingSave_ = {};
        }
        if (preferences_.getString("last", "") != connectingSsid_)
            preferences_.putString("last", connectingSsid_);
        finishKnown();
        return;
    }
    if (millis() - connectStarted_ >= ConnectTimeoutMs) {
        connecting_ = false;
        pendingSave_ = {};
        if (tryingKnown_ && !hasScanResults()) {
            scan();
        } else {
            WiFi.disconnect(false, false);
            if (tryingKnown_ && !tryNextKnown()) finishKnown();
        }
    }
}

String WifiStation::statusText() const {
    if (scanning()) return "扫描中";
    if (connected()) return String("已连接 ") + WiFi.SSID() + "  " + WiFi.localIP().toString();
    if (connecting_) return String("正在连接 ") + connectingSsid_;
    return "未连接 Wi-Fi";
}

bool WifiStation::startScan() {
    if (scanning()) return true;
    if (connecting()) return false;
    scan();
    return true;
}

void WifiStation::scan() {
    if (scanning()) return;
    connectingSsid_.clear();
    scanCount_ = 0;
    scanAttempt_ = 0;
    Serial.printf("Y1WD begin known=%u mode=%d status=%d\n", unsigned(tryingKnown_), int(WiFi.getMode()), int(WiFi.status()));
    WiFi.setAutoReconnect(false);
    queueScan();
}

void WifiStation::queueScan() {
    // A connection in progress takes priority over a scan in ESP-IDF.
    // Stop only an unfinished connection, not a working link or the transfer AP.
    if ((WiFi.getMode() & WIFI_STA) && !connected()) WiFi.disconnect(false, false);
    scanState_ = ScanState::Waiting;
    scanQueuedAt_ = millis();
}

void WifiStation::tickScan() {
    int count = WIFI_SCAN_FAILED;
    if (scanState_ == ScanState::Waiting) {
        if (drainingScan_ || millis() - scanQueuedAt_ < (scanAttempt_ ? ScanRetryMs : ScanSettleMs)) return;
        ++scanAttempt_;
        const bool staReady = WiFi.enableSTA(true);
        Serial.printf("Y1WD attempt=%u sta=%u waited=%lu\n", scanAttempt_, unsigned(staReady),
                      static_cast<unsigned long>(millis() - scanQueuedAt_));
        if (staReady) {
            // Arduino scanNetworks couples its deadline to per-channel dwell and leaves
            // home_chan_dwell_time uninitialized in the bundled 2.0.17 core.
            wifi_scan_config_t config{};
            config.show_hidden = true;
            config.scan_type = WIFI_SCAN_TYPE_ACTIVE;
            config.scan_time.active.min = 100;
            config.scan_time.active.max = scanAttempt_ == 1 ? 180 : 300;
            config.home_chan_dwell_time = 30;
            scanStatus_.store(WIFI_SCAN_RUNNING);
            scanStartedAt_ = millis();
            const esp_err_t err = esp_wifi_scan_start(&config, false);
            Serial.printf("Y1WD start err=0x%x name=%s free=%u largest=%u\n", unsigned(err), esp_err_to_name(err),
                unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
            if (err == ESP_OK) {
                scanState_ = ScanState::Running;
                return;
            }
        }
    } else {
        const int status = scanStatus_.load();
        if (status == WIFI_SCAN_RUNNING) {
            if (millis() - scanStartedAt_ < ScanTimeoutMs) return;
            stopScanDriver();
            Serial.println("Y1WD timeout");
        } else {
            // No polling deadline here: scanComplete only reads the populated Arduino list.
            count = WiFi.scanComplete();
            Serial.printf("Y1WD done status=%u aps=%u\n", unsigned(status), unsigned(scanApCount_));
            if (status != 0 || count < 0 || (scanApCount_ && count == 0)) count = WIFI_SCAN_FAILED;
            if (count >= 0) collectScanResults(count);
            WiFi.scanDelete();
        }
    }
    if (count < 0) {
        Serial.printf("Wi-Fi scan %u: %s failed (%d), mode=%d status=%d internal=%u largest=%u\n", scanAttempt_,
                      scanState_ == ScanState::Waiting ? "start" : "completion", count,
                      int(WiFi.getMode()), int(WiFi.status()),
                      unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                      unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    }
    // Give sparse environments a second, longer pass. A valid empty list is not a driver error.
    if (scanAttempt_ == 1 && !scanCount_) {
        queueScan();
        return;
    }
    scanFinishedAt_ = millis();
    scanState_ = count < 0 ? ScanState::Failed : ScanState::Ready;
    Serial.printf("Y1WD result count=%d visible=%d\n", count, scanCount_);
    if (tryingKnown_) {
        if (!tryNextKnown()) finishKnown();
    } else WiFi.setAutoReconnect(true);
}

void WifiStation::collectScanResults(int count) {
    const int capacity = sizeof(scanSsids_) / sizeof(*scanSsids_);
    for (bool saved : {true, false}) {
        for (int i = 0; i < count && scanCount_ < capacity; ++i) {
            const String ssid = WiFi.SSID(i);
            if (ssid.isEmpty() || (savedSlot(ssid) >= 0) != saved) continue;
            const auto end = scanSsids_ + scanCount_;
            const auto previous = std::find(scanSsids_, end, ssid);
            if (previous != end) {
                const auto index = previous - scanSsids_;
                if (WiFi.RSSI(i) > scanRssis_[index]) {
                    scanRssis_[index] = WiFi.RSSI(i);
                    scanOpen_[index] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
                }
                continue;
            }
            scanSsids_[scanCount_] = ssid;
            scanOpen_[scanCount_] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
            scanRssis_[scanCount_++] = WiFi.RSSI(i);
        }
    }
}

String WifiStation::networkSsid(int index) const {
    return index >= 0 && index < scanCount_ ? scanSsids_[index] : String();
}

int WifiStation::networkRssi(int index) const {
    return index >= 0 && index < scanCount_ ? scanRssis_[index] : 0;
}

bool WifiStation::networkSaved(int index) const {
    return index >= 0 && index < scanCount_ && savedSlot(scanSsids_[index]) >= 0;
}

bool WifiStation::networkOpen(int index) const {
    return index >= 0 && index < scanCount_ && scanOpen_[index];
}

bool WifiStation::connectNew(const String& ssid, const String& password) {
    if (ssid.isEmpty() || ssid.length() > 32 || password.length() > PasswordLimit) return false;
    cancelScan();
    finishKnown();
    if (!connect(ssid, password)) return false;
    pendingSave_ = {ssid, password};
    return true;
}

bool WifiStation::connectSaved(const String& ssid) {
    const int slot = ssid.isEmpty() ? -1 : savedSlot(ssid);
    if (slot < 0) return false;
    cancelScan();
    finishKnown();
    return connect(saved_[slot].ssid, saved_[slot].password);
}

void WifiStation::savedNetworks(std::vector<String>& ssids) const {
    for (const auto& network : saved_) if (network.ssid.length()) ssids.push_back(network.ssid);
}

bool WifiStation::setPreferredNetwork(const String& ssid) {
    if (ssid == preferredSsid_) return true;
    if (ssid.isEmpty()) {
        if (!preferences_.remove("preferred")) return false;
    } else if (savedSlot(ssid) < 0 || preferences_.putString("preferred", ssid) != ssid.length()) {
        return false;
    }
    preferredSsid_ = ssid;
    return true;
}

void WifiStation::saveNetwork(const String& ssid, const String& password) {
    int slot = savedSlot(ssid);
    if (slot < 0) {
        for (unsigned i = 0; i < SlotCount; ++i) if (!saved_[i].ssid.length()) { slot = int(i); break; }
        // Saving a new network must not evict the explicitly preferred one.
        if (slot < 0) slot = saved_[0].ssid == preferredSsid_ ? 1 : 0;
    }
    saved_[slot].ssid = ssid;
    saved_[slot].password = password;
    preferences_.putString((String("s") + slot).c_str(), ssid);
    preferences_.putString((String("p") + slot).c_str(), password);
}

bool WifiStation::provision(const String& ssid, const String& password) {
    if (!ssid.length() || ssid.length() > 32 || password.length() > 63) return false;
    saveNetwork(ssid, password);
    return connectSaved(ssid);
}

bool WifiStation::forget(const String& ssid) {
    const int slot = ssid.isEmpty() ? -1 : savedSlot(ssid);
    if (slot < 0 || !preferences_.remove((String("s") + slot).c_str())) return false;
    preferences_.remove((String("p") + slot).c_str());
    saved_[slot] = {};
    if (preferredSsid_ == ssid) {
        preferences_.remove("preferred");
        preferredSsid_.clear();
    }
    if (preferences_.getString("last", "") == ssid) preferences_.remove("last");
    if ((connected() && WiFi.SSID() == ssid) || (connecting_ && connectingSsid_ == ssid)) {
        finishKnown();
        connecting_ = false;
        connectingSsid_.clear();
        pendingSave_ = {};
        WiFi.disconnect(false, false);
    }
    return true;
}
