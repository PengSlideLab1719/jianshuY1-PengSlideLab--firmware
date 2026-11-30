#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <vector>

class WifiStation {
public:
    void begin();
    void tick();
    bool connected() const { return WiFi.status() == WL_CONNECTED; }
    bool connecting() const { return connecting_; }
    bool connectKnown();
    void stop();
    String ssid() const { return connected() ? WiFi.SSID() : connectingSsid_; }
    String ip() const { return connected() ? WiFi.localIP().toString() : String(); }
    String statusText() const;
    bool startScan();
    int networkCount() const { return scanCount_; }
    String networkSsid(int index) const;
    int networkRssi(int index) const;
    bool networkSaved(int index) const;
    bool connectSaved(const String& ssid);
    void savedNetworks(std::vector<String>& ssids) const;
    bool provision(const String& ssid, const String& password);
    bool forget(const String& ssid);

private:
    static constexpr unsigned SlotCount = 3;
    struct SavedNetwork { String ssid; String password; };
    Preferences preferences_;
    SavedNetwork saved_[SlotCount];
    String scanSsids_[20];
    int scanRssis_[20]{};
    int scanCount_ = 0;
    bool scanning_ = false;
    bool connecting_ = false;
    String connectingSsid_;
    uint32_t connectStarted_ = 0;
    void load();
    int savedSlot(const String& ssid) const;
    bool connect(const String& ssid, const String& password);
};
