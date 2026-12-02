#include "wifi_station.h"
#include <algorithm>

namespace { constexpr uint32_t ConnectTimeoutMs = 15000; }

void WifiStation::begin() {
    preferences_.begin("wifi", false);
    load();
    WiFi.persistent(false);
    WiFi.setAutoReconnect(true);
}

bool WifiStation::connectKnown() {
    if (connected() || connecting_) return true;
    const int recent = savedSlot(preferences_.getString("last", ""));
    if (recent >= 0 && saved_[recent].ssid.length()) return connect(saved_[recent].ssid, saved_[recent].password);
    for (const auto& network : saved_) {
        if (network.ssid.length()) return connect(network.ssid, network.password);
    }
    return false;
}

void WifiStation::stop() {
    connecting_ = false;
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
    if (!connecting_) return;
    if (connected() && WiFi.SSID() == connectingSsid_) {
        connecting_ = false;
        if (!pendingSave_.ssid.isEmpty()) {
            saveNetwork(pendingSave_.ssid, pendingSave_.password);
            pendingSave_ = {};
        }
        if (preferences_.getString("last", "") != connectingSsid_)
            preferences_.putString("last", connectingSsid_);
        return;
    }
    if (millis() - connectStarted_ >= ConnectTimeoutMs) {
        connecting_ = false;
        pendingSave_ = {};
        WiFi.disconnect(false, false);
    }
}

String WifiStation::statusText() const {
    if (scanning_) return "扫描中";
    if (connected()) return String("已连接 ") + WiFi.SSID() + "  " + WiFi.localIP().toString();
    if (connecting_) return String("正在连接 ") + connectingSsid_;
    return "未连接 Wi-Fi";
}

bool WifiStation::startScan() {
    if (scanning_) return false;
    WiFi.mode(WIFI_STA);
    scanning_ = true;
    scanCount_ = 0;
    const int count = WiFi.scanNetworks(false, true);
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
    scanning_ = false;
    return count >= 0;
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
    if (ssid.isEmpty() || ssid.length() > 32 || password.length() > PasswordLimit ||
        !connect(ssid, password)) return false;
    pendingSave_ = {ssid, password};
    return true;
}

bool WifiStation::connectSaved(const String& ssid) {
    const int slot = ssid.isEmpty() ? -1 : savedSlot(ssid);
    return slot >= 0 && connect(saved_[slot].ssid, saved_[slot].password);
}

void WifiStation::savedNetworks(std::vector<String>& ssids) const {
    for (const auto& network : saved_) if (network.ssid.length()) ssids.push_back(network.ssid);
}

void WifiStation::saveNetwork(const String& ssid, const String& password) {
    int slot = savedSlot(ssid);
    if (slot < 0) {
        for (unsigned i = 0; i < SlotCount; ++i) if (!saved_[i].ssid.length()) { slot = int(i); break; }
        if (slot < 0) slot = 0;
    }
    saved_[slot].ssid = ssid;
    saved_[slot].password = password;
    preferences_.putString((String("s") + slot).c_str(), ssid);
    preferences_.putString((String("p") + slot).c_str(), password);
}

bool WifiStation::provision(const String& ssid, const String& password) {
    if (!ssid.length() || ssid.length() > 32 || password.length() > 63) return false;
    saveNetwork(ssid, password);
    return connect(ssid, password);
}

bool WifiStation::forget(const String& ssid) {
    const int slot = ssid.isEmpty() ? -1 : savedSlot(ssid);
    if (slot < 0 || !preferences_.remove((String("s") + slot).c_str())) return false;
    preferences_.remove((String("p") + slot).c_str());
    saved_[slot] = {};
    if (preferences_.getString("last", "") == ssid) preferences_.remove("last");
    if ((connected() && WiFi.SSID() == ssid) || (connecting_ && connectingSsid_ == ssid)) {
        connecting_ = false;
        connectingSsid_.clear();
        WiFi.disconnect(false, false);
    }
    return true;
}
