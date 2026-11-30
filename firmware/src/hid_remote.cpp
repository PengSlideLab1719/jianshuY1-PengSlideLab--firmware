#include "hid_remote.h"
#include <algorithm>
#include <BLEScan.h>

namespace {
constexpr uint16_t AppId = 0x593;
constexpr uint16_t HidService = 0x1812;

esp_bt_uuid_t uuid(uint16_t value) {
    esp_bt_uuid_t result{};
    result.len = ESP_UUID_LEN_16;
    result.uuid.uuid16 = value;
    return result;
}
}

HidRemote* HidRemote::instance_ = nullptr;

void HidRemote::search(const String& address) {
    if (state_ != State::Idle && state_ != State::Failed) return;
    address.toCharArray(wanted_, sizeof(wanted_));
    instance_ = this;
    turns_ = 0;
    reportCount_ = firstHandle_ = lastHandle_ = bootKeyboard_ = 0;
    std::fill(std::begin(held_), std::end(held_), 0);
    if (interface_ == ESP_GATT_IF_NONE) {
        state_ = State::Registering;
        BLEDevice::setCustomGattcHandler(gattEvent);
        if (esp_ble_gattc_app_register(AppId) != ESP_OK) state_ = State::Failed;
    } else state_ = State::Registering;
}

void HidRemote::stop() {
    if (state_ == State::Scanning) BLEDevice::getScan()->stop();
    state_ = State::Idle;
    BLEDevice::setCustomGattcHandler(nullptr);
    if (interface_ != ESP_GATT_IF_NONE) esp_ble_gattc_app_unregister(interface_);
    interface_ = ESP_GATT_IF_NONE;
    justPaired_ = false;
    turns_ = 0;
}

void HidRemote::tick() {
    if (state_ == State::Registering && interface_ != ESP_GATT_IF_NONE) {
        auto* scan = BLEDevice::getScan();
        scan->setActiveScan(true);
        scan->setInterval(120);
        scan->setWindow(35);
        state_ = State::Scanning;
        if (!scan->start(4, scanComplete)) state_ = State::Failed;
    } else if (state_ == State::Found) {
        state_ = State::Connecting;
        if (esp_ble_gattc_open(interface_, peer_, addressType_, true) != ESP_OK) state_ = State::Failed;
    }
}

String HidRemote::takePairedAddress() {
    if (!justPaired_.exchange(false)) return "";
    return BLEAddress(peer_).toString().c_str();
}

int HidRemote::result() const {
    const State state = state_;
    if (state == State::Ready) return 1;
    if (state == State::Failed) return -1;
    return 0;
}

void HidRemote::scanComplete(BLEScanResults results) {
    auto* remote = instance_;
    if (!remote || remote->state_ != State::Scanning) return;
    int best = -1000;
    for (int i = 0; i < results.getCount(); ++i) {
        auto device = results.getDevice(i);
        auto address = device.getAddress();
        if (remote->wanted_[0]) {
            if (address.toString() != remote->wanted_) continue;
        } else if (!device.isAdvertisingService(BLEUUID(HidService)) &&
                   (!device.haveAppearance() || device.getAppearance() / 64 != 15)) continue;
        if (device.getRSSI() <= best) continue;
        best = device.getRSSI();
        memcpy(remote->peer_, *address.getNative(), sizeof(remote->peer_));
        remote->addressType_ = device.getAddressType();
    }
    remote->state_ = best == -1000 ? State::Failed : State::Found;
}

void HidRemote::gattEvent(esp_gattc_cb_event_t event, esp_gatt_if_t interface, esp_ble_gattc_cb_param_t* info) {
    auto* remote = instance_;
    if (!remote || remote->state_ == State::Idle) return;
    if (event == ESP_GATTC_REG_EVT && info->reg.app_id == AppId) {
        if (info->reg.status == ESP_GATT_OK) remote->interface_ = interface;
        else remote->state_ = State::Failed;
        return;
    }
    if (interface != remote->interface_) return;
    switch (event) {
        case ESP_GATTC_OPEN_EVT:
            if (info->open.status != ESP_GATT_OK) remote->state_ = State::Failed;
            else {
                remote->connection_ = info->open.conn_id;
                esp_ble_set_encryption(remote->peer_, ESP_BLE_SEC_ENCRYPT);
            }
            break;
        case ESP_GATTC_DIS_SRVC_CMPL_EVT: {
            auto service = uuid(HidService);
            if (info->dis_srvc_cmpl.status != ESP_GATT_OK ||
                esp_ble_gattc_search_service(interface, info->dis_srvc_cmpl.conn_id, &service) != ESP_OK)
                remote->state_ = State::Failed;
            break;
        }
        case ESP_GATTC_SEARCH_RES_EVT:
            remote->firstHandle_ = info->search_res.start_handle;
            remote->lastHandle_ = info->search_res.end_handle;
            break;
        case ESP_GATTC_SEARCH_CMPL_EVT:
            if (remote->firstHandle_) remote->subscribe();
            else remote->state_ = State::Failed;
            break;
        case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
            if (info->reg_for_notify.status != ESP_GATT_OK) break;
            esp_gattc_descr_elem_t descriptor{};
            uint16_t count = 1, enabled = 1;
            if (esp_ble_gattc_get_descr_by_char_handle(interface, remote->connection_,
                info->reg_for_notify.handle, uuid(0x2902), &descriptor, &count) == ESP_GATT_OK && count) {
                esp_ble_gattc_write_char_descr(interface, remote->connection_, descriptor.handle,
                    sizeof(enabled), reinterpret_cast<uint8_t*>(&enabled), ESP_GATT_WRITE_TYPE_RSP,
                    ESP_GATT_AUTH_REQ_NO_MITM);
            }
            break;
        }
        case ESP_GATTC_WRITE_DESCR_EVT:
            if (info->write.status == ESP_GATT_OK && remote->state_ == State::Connecting) {
                remote->state_ = State::Ready;
                remote->justPaired_ = !remote->wanted_[0];
            }
            break;
        case ESP_GATTC_NOTIFY_EVT:
            if (remote->state_ == State::Ready)
                remote->input(info->notify.handle, info->notify.value, info->notify.value_len);
            break;
        case ESP_GATTC_DISCONNECT_EVT:
            remote->state_ = State::Failed;
            break;
        default: break;
    }
}

void HidRemote::subscribe() {
    for (const uint16_t characteristic : {0x2a4d, 0x2a22}) {
        esp_gattc_char_elem_t matches[8];
        uint16_t count = sizeof(matches) / sizeof(*matches);
        if (esp_ble_gattc_get_char_by_uuid(interface_, connection_, firstHandle_, lastHandle_,
                                        uuid(characteristic), matches, &count) != ESP_GATT_OK) continue;
        for (unsigned i = 0; i < count && reportCount_ < sizeof(reports_) / sizeof(*reports_); ++i) {
            if (characteristic == 0x2a22 && reportCount_) break;
            if (!(matches[i].properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY)) continue;
            reports_[reportCount_++] = matches[i].char_handle;
            if (characteristic == 0x2a22) bootKeyboard_ = matches[i].char_handle;
            esp_ble_gattc_register_for_notify(interface_, peer_, matches[i].char_handle);
        }
    }
    if (!reportCount_) state_ = State::Failed;
}

void HidRemote::input(uint16_t handle, const uint8_t* data, size_t size) {
    const auto report = std::find(reports_, reports_ + reportCount_, handle);
    if (report == reports_ + reportCount_) return;
    int direction = 0;
    if (size == 8 || (handle == bootKeyboard_ && size > 2)) {
        for (size_t i = 2; i < size && direction == 0; ++i) {
            switch (data[i]) {
                case 0x4b: case 0x50: case 0x52: direction = -1; break;
                case 0x2c: case 0x4e: case 0x4f: case 0x51: direction = 1; break;
                default: break;
            }
        }
    } else if (size == 2) {
        const unsigned code = data[0] | unsigned(data[1]) << 8;
        if (code == 0xb6 || code == 0xea) direction = -1;
        if (code == 0xb5 || code == 0xe9) direction = 1;
    }
    int& held = held_[report - reports_];
    if (direction && direction != held) turns_.fetch_add(direction);
    held = direction;
}
