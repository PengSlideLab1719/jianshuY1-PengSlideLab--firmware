#pragma once

#include <Arduino.h>
#include <BLEDevice.h>
#include <atomic>
#include <esp_gattc_api.h>

class HidRemote {
public:
    void search(const String& address);
    void stop();
    void tick();
    int takeTurns() { return turns_.exchange(0); }
    String takePairedAddress();
    int result() const;

private:
    enum class State { Idle, Registering, Scanning, Found, Connecting, Ready, Failed };
    static void scanComplete(BLEScanResults results);
    static void gattEvent(esp_gattc_cb_event_t event, esp_gatt_if_t interface, esp_ble_gattc_cb_param_t* info);
    void subscribe();
    void input(uint16_t handle, const uint8_t* data, size_t size);
    static HidRemote* instance_;
    std::atomic<State> state_{State::Idle};
    std::atomic<int> turns_{0};
    std::atomic<bool> justPaired_{false};
    std::atomic<esp_gatt_if_t> interface_{ESP_GATT_IF_NONE};
    uint16_t connection_ = 0;
    uint16_t firstHandle_ = 0, lastHandle_ = 0;
    uint16_t bootKeyboard_ = 0;
    uint16_t reports_[8]{};
    int held_[8]{};
    unsigned reportCount_ = 0;
    char wanted_[18]{};
    esp_bd_addr_t peer_{};
    esp_ble_addr_type_t addressType_ = BLE_ADDR_TYPE_PUBLIC;
};
