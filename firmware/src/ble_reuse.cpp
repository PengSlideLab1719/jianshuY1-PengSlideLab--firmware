#include <BLEDevice.h>

// Bluedroid clears its GATT database on shutdown. Re-register its attributes
// with the retained Arduino objects and in the same order as the first start.
void BLEDevice::restoreServer(BLEService* control, BLEService* lock) {
    constexpr uint16_t NoHandle = 0xffff;
    auto* server = m_pServer;
    server->m_connectedServersMap.clear();
    server->m_connectedCount = 0;
    server->m_connId = ESP_GATT_IF_NONE;
    server->m_gatts_if = ESP_GATT_IF_NONE;
    server->m_serviceMap.m_handleMap.clear();
    server->createApp(server->m_appId);

    for (auto* service : {control, lock}) {
        service->m_handle = NoHandle;
        auto& characteristics = service->m_characteristicMap;
        characteristics.m_handleMap.clear();
        for (auto* characteristic = characteristics.getFirst(); characteristic; characteristic = characteristics.getNext()) {
            characteristic->m_handle = NoHandle;
            auto& descriptors = characteristic->m_descriptorMap;
            descriptors.m_handleMap.clear();
            for (auto* descriptor = descriptors.getFirst(); descriptor; descriptor = descriptors.getNext()) {
                descriptor->m_handle = NoHandle;
                uint8_t disabled[] = {0, 0};
                descriptor->setValue(disabled, sizeof(disabled));
            }
        }
        service->executeCreate(server);
        service->start();
    }
}
