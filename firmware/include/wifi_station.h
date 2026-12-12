#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <vector>
#include <atomic>

class WifiStation {
public:
    static constexpr unsigned PasswordLimit = 64;
    void begin();
    void tick();
    bool connected() const { return WiFi.status() == WL_CONNECTED; }
    bool connecting() const { return connecting_ || tryingKnown_; }
    bool scanning() const { return scanState_ == ScanState::Waiting || scanState_ == ScanState::Running; }
    bool hasScanResults() const { return scanState_ == ScanState::Ready; }
    bool recentScan() const { return hasScanResults() && millis() - scanFinishedAt_ < 30000; }
    bool scanFailed() const { return scanState_ == ScanState::Failed; }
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
    bool networkOpen(int index) const;
    bool connectSaved(const String& ssid);
    bool connectNew(const String& ssid, const String& password);
    void savedNetworks(std::vector<String>& ssids) const;
    const String& preferredNetwork() const { return preferredSsid_; }
    bool setPreferredNetwork(const String& ssid);
    bool provision(const String& ssid, const String& password);
    bool forget(const String& ssid);

private:
    static constexpr unsigned SlotCount = 3;
    struct SavedNetwork { String ssid; String password; };
    Preferences preferences_;
    SavedNetwork saved_[SlotCount];
    String preferredSsid_;
    String scanSsids_[20];
    int scanRssis_[20]{};
    bool scanOpen_[20]{};
    int scanCount_ = 0;
    enum class ScanState { Idle, Waiting, Running, Ready, Failed };
    ScanState scanState_ = ScanState::Idle;
    uint32_t scanQueuedAt_ = 0;
    unsigned scanAttempt_ = 0;
    uint32_t scanStartedAt_ = 0;
    uint32_t scanStoppedAt_ = 0;
    bool drainingScan_ = false;
    // Only the Arduino event task writes a completion; the main loop owns the list.
    std::atomic<int> scanStatus_{WIFI_SCAN_RUNNING};
    uint8_t scanApCount_ = 0;
    uint32_t scanFinishedAt_ = 0;
    bool tryingKnown_ = false;
    unsigned triedKnown_ = 0;
    bool connecting_ = false;
    String connectingSsid_;
    SavedNetwork pendingSave_;
    uint32_t connectStarted_ = 0;
    void scan();
    void queueScan();
    void tickScan();
    void collectScanResults(int count);
    void stopScanDriver();
    void cancelScan();
    void finishKnown();
    bool tryKnown(int slot);
    bool tryNextKnown();
    void load();
    int savedSlot(const String& ssid) const;
    void saveNetwork(const String& ssid, const String& password);
    bool connect(const String& ssid, const String& password);
};
