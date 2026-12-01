#include "power_status.h"
#include "y1_board.h"

namespace {
constexpr int IndicatorPin = y1hw::StatusLedRed;
constexpr unsigned IndicatorChannel = 0;
constexpr unsigned DutyMax = 1023;
constexpr unsigned PulsePeriodMs = 360;
constexpr unsigned PulseOnMs = 140;
constexpr unsigned HalfBreathMs = 1000;
constexpr unsigned FullConfirmMs = 30000;
constexpr int BatteryBarHysteresis = 2;
// The stock gauge reports 0% at 3.60 V. Confirm against battery-only load on Y1.
constexpr unsigned LowBatteryMv = 3600;
constexpr unsigned LowConfirmMs = 12000;

int barsForPercent(int percent) {
    return 1 + constrain(percent / 25, 0, 3);
}

int batteryPercent(unsigned mv) {
    // Voltage/percentage points from the stock battery profile.
    struct Point { unsigned millivolts; int percent; };
    constexpr Point points[] = {{3600, 0}, {3700, 10}, {3850, 50}, {4000, 90}, {4100, 100}};
    if (mv <= points[0].millivolts) return points[0].percent;
    for (size_t index = 1; index < sizeof(points) / sizeof(points[0]); ++index) {
        const auto& low = points[index - 1];
        const auto& high = points[index];
        if (mv <= high.millivolts) {
            return low.percent + (high.percent - low.percent) * (mv - low.millivolts) /
                (high.millivolts - low.millivolts);
        }
    }
    return 100;
}
}

void PowerStatus::sample(uint32_t now) {
    if (sampled_ && now - sampledAt_ < 1000) return;
    sampled_ = true;
    sampledAt_ = now;
    const auto adc = analogReadMilliVolts(y1hw::BatteryAdc);
    const bool batteryValid = adc >= 1334 && adc <= 3000;
    if (batteryValid) {
        const unsigned mv = (3 * adc + 1) / 2;
        batteryMv_ = batteryMv_ ? (3 * batteryMv_ + mv + 2) / 4 : mv;
        percent_ = batteryPercent(batteryMv_);
        if (batteryBars_ < 0) {
            batteryBars_ = barsForPercent(percent_);
        } else {
            // Keep the displayed bar count while the ADC drifts near a boundary.
            const int lower = barsForPercent(percent_ - BatteryBarHysteresis);
            const int upper = barsForPercent(percent_ + BatteryBarHysteresis);
            batteryBars_ = constrain(batteryBars_, lower, upper);
        }
    }
    if (!y1hw::readUsbSenseMillivolts(usbSenseMv_)) {
        // Do not infer unplugging or power off on a contested ADC2 read.
        lowCandidate_ = false;
        depleted_ = false;
        return;
    }
    if (usbSenseMv_ <= 400) {
        supply_ = Supply::Battery;
        fullCandidate_ = false;
        if (!batteryValid || batteryMv_ > LowBatteryMv) {
            lowCandidate_ = false;
            depleted_ = false;
        } else if (!lowCandidate_) {
            lowCandidate_ = true;
            lowSince_ = now;
        } else {
            depleted_ = now - lowSince_ >= LowConfirmMs;
        }
        return;
    }
    lowCandidate_ = false;
    depleted_ = false;
    if (usbSenseMv_ < 1800 || usbSenseMv_ > 3100) return;
    pulses_ = 0;
    if (supply_ == Supply::FullEstimate && batteryValid && batteryMv_ >= 4050) return;
    supply_ = Supply::Charging;
    if (!batteryValid || batteryMv_ < 4100) {
        fullCandidate_ = false;
    } else if (!fullCandidate_) {
        fullCandidate_ = true;
        fullSince_ = now;
    } else if (now - fullSince_ >= FullConfirmMs) {
        supply_ = Supply::FullEstimate;
    }
}

void PowerStatus::setBrightness(unsigned duty) {
    if (duty == brightness_) return;
    if (!pwmAttached_) {
        if (!ledcSetup(IndicatorChannel, 5000, 10)) return;
        ledcWrite(IndicatorChannel, DutyMax);
        ledcAttachPin(IndicatorPin, IndicatorChannel);
        pwmAttached_ = true;
    }
    ledcWrite(IndicatorChannel, DutyMax - duty);
    brightness_ = duty;
}

void PowerStatus::showBattery() {
    const int bars = batteryBars();
    if (supply_ != Supply::Battery || bars < 0) return;
    pulses_ = bars;
    pulseStartedAt_ = millis();
}

void PowerStatus::update() {
    const uint32_t now = millis();
    sample(now);
    unsigned brightness = 0;
    if (supply_ == Supply::Charging) {
        const unsigned phase = now % (2 * HalfBreathMs);
        const unsigned rise = min(phase, 2 * HalfBreathMs - phase);
        brightness = 8 + 106 * rise * rise / (HalfBreathMs * HalfBreathMs);
    } else if (supply_ == Supply::FullEstimate) {
        brightness = 62;
    } else if (pulses_) {
        const uint32_t elapsed = now - pulseStartedAt_;
        if (elapsed >= pulses_ * PulsePeriodMs) pulses_ = 0;
        else if (elapsed % PulsePeriodMs < PulseOnMs) brightness = 92;
    }
    setBrightness(brightness);
}

void PowerStatus::stopLight() {
    pulses_ = 0;
    if (pwmAttached_) {
        ledcWrite(IndicatorChannel, DutyMax);
        ledcDetachPin(IndicatorPin);
    }
    for (int pin : y1hw::StatusLeds) {
        digitalWrite(pin, HIGH);
        pinMode(pin, OUTPUT);
    }
    pwmAttached_ = false;
    brightness_ = 0;
}
