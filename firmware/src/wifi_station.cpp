#include "wifi_station.h"
#include <algorithm>
#include <esp_wifi.h>

namespace { constexpr uint32_t ConnectTimeoutMs = 15000; }

void WifiStation::begin() {
    preferences_.begin("wifi", false);
    load();
    preferredSsid_ = preferences_.getString("preferred", "");
    if (savedSlot(preferredSsid_) < 0) preferredSsid_.clear();
    WiFi.persistent(false);
    WiFi.setAutoReconnect(true);
}

bool WifiStation::connectKnown() {
    if (connected() || connecting()) return true;
    if (std::none_of(std::begin(saved_), std::end(saved_), [](const auto& network) {
        return network.ssid.length();
    })) return false;

    triedKnown_ = 0;
    hasScanResults_ = false;
    tryingKnown_ = true;
    WiFi.setAutoReconnect(false);
    int first = savedSlot(preferredSsid_);
    if (first < 0) first = savedSlot(preferences_.getString("last", ""));
    if (first >= 0) {
        cancelScan();
        if (tryKnown(first)) return true;
    }
    if (scan()) return true;
    finishKnown();
    return false;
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

void WifiStation::cancelScan() {
    if (!scanning_) return;
    esp_wifi_scan_stop();
    WiFi.scanDelete();
    scanning_ = false;
}

void WifiStation::stop() {
    cancelScan();
    finishKnown();
    connecting_ = false;
    connectingSsid_.clear();
    pendingSave_ = {};
    if (WiFi.getMode() == WIFI_STA) WiFi.mode(WIFI_OFF);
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
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    WiFi.begin(ssid.c_str(), password.c_str());
    connecting_ = true;
    connectingSsid_ = ssid;
    connectStarted_ = millis();
    return true;
}

void WifiStation::tick() {
    if (scanning_) {
        const int count = WiFi.scanComplete();
        if (count == WIFI_SCAN_RUNNING) return;
        scanning_ = false;
        collectScanResults(count);
        if (tryingKnown_ && !tryNextKnown()) finishKnown();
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
        WiFi.disconnect(false, false);
        if (tryingKnown_ && !(hasScanResults_ ? tryNextKnown() : scan())) finishKnown();
    }
}

String WifiStation::statusText() const {
    if (scanning_) return "扫描中";
    if (connected()) return String("已连接 ") + WiFi.SSID() + "  " + WiFi.localIP().toString();
    if (connecting_) return String("正在连接 ") + connectingSsid_;
    return "未连接 Wi-Fi";
}

bool WifiStation::startScan() {
    return !connecting() && scan();
}

bool WifiStation::scan() {
    if (scanning_) return true;
    WiFi.mode(WIFI_STA);
    connectingSsid_.clear();
    hasScanResults_ = false;
    scanCount_ = 0;
    scanning_ = WiFi.scanNetworks(true, true) == WIFI_SCAN_RUNNING;
    return scanning_;
}

void WifiStation::collectScanResults(int count) {
    hasScanResults_ = count >= 0;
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
    WiFi.scanDelete();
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
