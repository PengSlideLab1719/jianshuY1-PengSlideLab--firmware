#pragma once

#include <Arduino.h>

class PowerStatus {
public:
    enum class Supply : uint8_t { Unknown, Battery, Charging, FullEstimate };

    void update();
    void sample(uint32_t now);
    void showBattery();
    void stopLight();
    int percent() const { return percent_; }
    int batteryBars() const { return batteryBars_; }
    unsigned batteryMillivolts() const { return batteryMv_; }
    unsigned usbSenseMillivolts() const { return usbSenseMv_; }
    Supply supply() const { return supply_; }
    bool depleted() const { return depleted_; }

private:
    void setBrightness(unsigned duty);
    uint32_t sampledAt_ = 0;
    uint32_t fullSince_ = 0;
    uint32_t lowSince_ = 0;
    uint32_t pulseStartedAt_ = 0;
    unsigned batteryMv_ = 0;
    unsigned usbSenseMv_ = 0;
    int percent_ = -1;
    int batteryBars_ = -1;
    unsigned pulses_ = 0;
    unsigned brightness_ = 0;
    bool sampled_ = false;
    bool fullCandidate_ = false;
    bool lowCandidate_ = false;
    bool depleted_ = false;
    bool pwmAttached_ = false;
    Supply supply_ = Supply::Unknown;
};
