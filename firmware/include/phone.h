#pragma once

#include <Arduino.h>
#include <FS.h>
#include <BLEDevice.h>
#include "hid_remote.h"
#include "settings.h"
#include "transfer.h"
#include "wifi_station.h"

class Phone {
public:
    Phone(Settings& settings, fs::FS& storage, WifiStation& wifi, const Transfer& transfer)
        : settings_(settings), storage_(storage), station_(wifi), transfer_(transfer) {}
    void start(uint32_t duration);
    void stop();
    void tick();
    void onWifiScan(bool (*callback)()) { startWifiScan_ = callback; }
    void notifyHotspot(bool open);
    bool fetch(bool todo, bool messages, unsigned timeoutMs, bool (*interrupt)() = nullptr);
    bool on() const { return active_; }
    bool connected() const { return connected_ && greeted_; }
    bool linked() const { return connected_; }
    bool bound() const;
    bool transferring() const;
    void onFontSelection(bool (*callback)(const String&)) { selectFont_ = callback; }
    void onFontDeletion(bool (*callback)(const String&)) { deleteFont_ = callback; }
    void onWeReadDownloads(String (*list)(), bool (*remove)(const String&)) {
        weReadDownloads_ = list;
        deleteWeReadDownload_ = remove;
    }
    bool takeRecordingsChanged();
    void onFanqieDownloads(String (*list)(), bool (*remove)(const String&)) {
        fanqieDownloads_ = list;
        deleteFanqieDownload_ = remove;
    }
    bool takeGalleryChanged();
    int takePageTurns();
    void connectRemote(bool pairing);
    int remoteResult() const { return remote_.result(); }
    String todo, messages;
    bool gotTodo = false, gotMessages = false;

private:
    class ServerEvents;
    class CharacterEvents;
    struct Packet { bool lock; uint16_t size; char bytes[250]; };
    void start(uint32_t duration, bool lockOnly);
    void process(const Packet& packet);
    void processCommand(const String& value);
    void readResource(uint8_t id, const String& resource);
    void writeReadChunk(uint8_t id);
    void closeRead();
    void editRecording(const String& value);
    void notify(BLECharacteristic* characteristic, const String& value);
    void sendWifiScanResults();
    void notifyBytes(BLECharacteristic* characteristic, const uint8_t* data, size_t size);
    size_t packetCapacity() const;
    void cancelUpload();
    void replyUpload(const char* kind, bool saved);
    void beginUpload(const String& path, size_t length, const char* kind, bool compressed = false);
    Settings& settings_;
    fs::FS& storage_;
    WifiStation& station_;
    const Transfer& transfer_;
    bool uploading_ = false;
    bool uploadCompressed_ = false;
    QueueHandle_t queue_ = nullptr;
    BLEServer* server_ = nullptr;
    BLECharacteristic* event_ = nullptr;
    BLECharacteristic* lockEvent_ = nullptr;
    bool active_ = false;
    bool lockOnly_ = false;
    volatile bool connected_ = false;
    bool greeted_ = false;
    int pageTurns_ = 0;
    HidRemote remote_;
    bool remoteAttempted_ = false;
    uint32_t start_ = 0, duration_ = 0;
    String payload_, payloadType_, uploadPath_;
    bool messagesReplyReceived_ = false;
    String commandParts_, readText_;
    File readFile_;
    size_t readLength_ = 0, readOffset_ = 0;
    uint8_t readId_ = 0;
    uint32_t readAt_ = 0;
    bool reading_ = false;
    bool recordingsChanged_ = false;
    bool galleryChanged_ = false;
    bool (*selectFont_)(const String&) = nullptr;
    bool (*deleteFont_)(const String&) = nullptr;
    String (*weReadDownloads_)() = nullptr;
    bool (*deleteWeReadDownload_)(const String&) = nullptr;
    String (*fanqieDownloads_)() = nullptr;
    bool (*deleteFanqieDownload_)(const String&) = nullptr;
    const char* uploadKind_ = nullptr;
    uint32_t wallpaperReplyAt_ = 0;
    size_t expectedBytes_ = 0, receivedBytes_ = 0;
    File receiving_;
    String wifiStatus_;
    bool (*startWifiScan_)() = nullptr;
    bool wifiScanRequested_ = false;
    bool firstWifiList_ = true;
};
