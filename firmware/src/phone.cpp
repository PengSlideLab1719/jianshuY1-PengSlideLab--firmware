#include "phone.h"
#include "version.h"
#include "wallpaper.h"
#include "zlib_file.h"

#include <BLE2902.h>
#include <BLESecurity.h>
#include <esp_gap_ble_api.h>

namespace {
constexpr auto Control = "ae360010-0e35-4e96-9cbe-6dc05a4aa601";
constexpr auto Command = "ae360011-0e35-4e96-9cbe-6dc05a4aa601";
constexpr auto Event = "ae360012-0e35-4e96-9cbe-6dc05a4aa601";
constexpr auto Lock = "ae360020-0e35-4e96-9cbe-6dc05a4aa601";
constexpr auto LockInput = "ae360021-0e35-4e96-9cbe-6dc05a4aa601";
constexpr auto LockEvent = "ae360022-0e35-4e96-9cbe-6dc05a4aa601";
constexpr auto Stage = "/y1-ble.tmp";
constexpr size_t MaxFontSize = 16 * 1024 * 1024;
constexpr uint32_t ReadIdleMs = 10000;
constexpr uint8_t ReadStart = 1, ReadData = 2, ReadEnd = 3, ReadError = 4;
constexpr uint8_t TextPart = 5, TextEnd = 6;
constexpr uint8_t UploadCheckpoint = 7;

enum class FileKind { Recording, Font, Picture };

bool expandStagedWallpaper(fs::FS& storage, size_t compressedSize) {
    std::unique_ptr<uint8_t, decltype(&free)> pixels(
        static_cast<uint8_t*>(ps_malloc(y1hw::SystemImageBytes)), free);
    if (!pixels) return false;
    File compressed = storage.open(Stage);
    if (!compressed || !inflateZlibFile(compressed, compressedSize, pixels.get(), y1hw::SystemImageBytes)) return false;
    compressed.close();
    File staged = storage.open(Stage, FILE_WRITE);
    return staged && staged.write(pixels.get(), y1hw::SystemImageBytes) == y1hw::SystemImageBytes;
}

bool fileName(const String& name, FileKind kind) {
    if (!name.length() || name.length() > 255 || name.startsWith(".")) return false;
    for (const char ch : name) {
        if (static_cast<uint8_t>(ch) < 32 || strchr("/\\:*?\"<>|", ch)) return false;
    }
    String lower = name;
    lower.toLowerCase();
    if (kind == FileKind::Recording) return lower.endsWith(".wav");
    if (kind == FileKind::Picture) return lower.endsWith(".gray");
    return lower.endsWith(".ttf") || lower.endsWith(".otf") || lower.endsWith(".y1font");
}

String fileList(fs::FS& storage, const char* root, FileKind kind) {
    File directory = storage.open(root);
    String list = "[";
    if (directory && directory.isDirectory()) {
        for (File file = directory.openNextFile(); file; file = directory.openNextFile()) {
            const String name = file.name();
            if (file.isDirectory() || !fileName(name, kind)) continue;
            if (kind == FileKind::Picture && !isPreparedImage(file)) continue;
            if (list.length() > 1) list += ',';
            list += "{\"name\":" + jsonString(name) + ",\"size\":" + String(file.size()) + "}";
        }
    }
    return list + ']';
}
}

class Phone::ServerEvents : public BLEServerCallbacks {
public:
    explicit ServerEvents(Phone& phone) : phone_(phone) {}
    void onConnect(BLEServer*) override { phone_.connected_ = true; }
    void onDisconnect(BLEServer* server) override {
        phone_.connected_ = false;
        if (phone_.active_) server->startAdvertising();
    }
private:
    Phone& phone_;
};

class Phone::CharacterEvents : public BLECharacteristicCallbacks {
public:
    CharacterEvents(Phone& phone, bool lock) : phone_(phone), lock_(lock) {}
    void onRead(BLECharacteristic* characteristic) override {
        uint8_t mode = phone_.lockOnly_ ? 1 : 0;
        characteristic->setValue(&mode, 1);
    }
    void onWrite(BLECharacteristic* characteristic) override {
        const auto value = characteristic->getValue();
        if (value.empty() || value.size() > 250) return;
        Packet packet{};
        packet.lock = lock_;
        packet.size = value.size();
        memcpy(packet.bytes, value.data(), value.size());
        xQueueSend(phone_.queue_, &packet, pdMS_TO_TICKS(30));
    }
private:
    Phone& phone_;
    bool lock_;
};

bool Phone::bound() const { return settings_.storage().getBool("phoneBound", false); }

void Phone::start(uint32_t duration) { start(duration, false); }

void Phone::start(uint32_t duration, bool lockOnly) {
    if (active_ && lockOnly_ != lockOnly) stop();
    start_ = millis();
    duration_ = duration;
    if (active_) return;
    lockOnly_ = lockOnly;
    if (!queue_) queue_ = xQueueCreate(14, sizeof(Packet));
    if (!queue_) return;
    xQueueReset(queue_);
    remoteAttempted_ = false;
    BLEDevice::init("Jianshu Y1");
    BLEDevice::setMTU(247);
    BLEDevice::setEncryptionLevel(ESP_BLE_SEC_ENCRYPT);
    BLESecurity security;
    security.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);
    security.setCapability(ESP_IO_CAP_NONE);
    security.setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    security.setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
    static ServerEvents serverEvents(*this);
    static CharacterEvents commandEvents(*this, false);
    static CharacterEvents lockEvents(*this, true);
    const char* serviceId = lockOnly ? Lock : Control;
    // Keep attribute handles stable for Android's GATT cache across sessions.
    auto createChannel = [this](const char* id, const char* input, const char* output, CharacterEvents& events, bool readable) {
        auto* service = server_->createService(id);
        auto properties = BLECharacteristic::PROPERTY_WRITE;
        auto permissions = ESP_GATT_PERM_WRITE_ENCRYPTED;
        if (readable) {
            properties |= BLECharacteristic::PROPERTY_READ;
            permissions |= ESP_GATT_PERM_READ;
        }
        auto* command = service->createCharacteristic(input, properties);
        command->setAccessPermissions(permissions);
        command->setCallbacks(&events);
        auto* notification = service->createCharacteristic(output, BLECharacteristic::PROPERTY_NOTIFY);
        auto* descriptor = new BLE2902;
        descriptor->setAccessPermissions(ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE_ENCRYPTED);
        notification->addDescriptor(descriptor);
        service->start();
        return notification;
    };
    if (!server_) {
        server_ = BLEDevice::createServer();
        server_->setCallbacks(&serverEvents);
        event_ = createChannel(Control, Command, Event, commandEvents, false);
        lockEvent_ = createChannel(Lock, LockInput, LockEvent, lockEvents, true);
    } else {
        BLEDevice::restoreServer(server_->getServiceByUUID(Control), server_->getServiceByUUID(Lock));
    }

    auto* advertising = server_->getAdvertising();
    BLEAdvertisementData advertisement, scanResponse;
    advertisement.setFlags(0x06);
    advertisement.setCompleteServices(BLEUUID(serviceId));
    scanResponse.setName("Jianshu Y1");
    advertising->setAdvertisementData(advertisement);
    advertising->setScanResponseData(scanResponse);
    advertising->setScanResponse(true);
    advertising->setMinInterval(64);
    advertising->setMaxInterval(lockOnly ? 64 : 160);
    active_ = true;
    advertising->start();
}

void Phone::stop() {
    if (!active_) return;
    active_ = false;
    remote_.stop();
    BLEDevice::deinit(false);
    connected_ = greeted_ = false;
    pageTurns_ = 0;
    cancelUpload();
    wallpaperReplyAt_ = 0;
    closeRead();
    commandParts_.clear();
    payloadType_.clear();
    wifiStatus_.clear();
    wifiScanRequested_ = false;
    firstWifiList_ = true;
}

void Phone::sendWifiScanResults() {
    for (int i = 0; i < station_.networkCount(); ++i) {
        notify(event_, "wifi network " + String(i) + ' ' +
            String(station_.networkSaved(i) ? 1 : 0) + ' ' +
            String(station_.networkRssi(i)) + ' ' + station_.networkSsid(i));
    }
    notify(event_, "wifi scan end");
}

void Phone::notify(BLECharacteristic* characteristic, const String& value) {
    const size_t capacity = packetCapacity();
    const auto* bytes = reinterpret_cast<const uint8_t*>(value.c_str());
    if (value.length() <= capacity) {
        notifyBytes(characteristic, bytes, value.length());
        return;
    }
    uint8_t packet[244];
    for (size_t offset = 0; offset < value.length();) {
        const size_t count = min(capacity - 1, size_t(value.length()) - offset);
        packet[0] = offset + count == value.length() ? TextEnd : TextPart;
        memcpy(packet + 1, bytes + offset, count);
        notifyBytes(characteristic, packet, count + 1);
        offset += count;
    }
}

size_t Phone::packetCapacity() const {
    const unsigned mtu = server_ && connected_ ? server_->getPeerMTU(server_->getConnId()) : 23;
    return min(244U, max(23U, mtu) - 3);
}

void Phone::notifyBytes(BLECharacteristic* characteristic, const uint8_t* data, size_t size) {
    if (!connected() || !characteristic) return;
    characteristic->setValue(const_cast<uint8_t*>(data), size);
    characteristic->notify();
}

void Phone::notifyHotspot(bool open) {
    if (!connected() || lockOnly_) return;
    notify(event_, open ? String("wifi ") + Transfer::Ssid + ' ' + transfer_.token() : "hotspot closed");
}

void Phone::tick() {
    if (!active_) return;
    if (!connected_) {
        greeted_ = false;
        wifiScanRequested_ = false;
        firstWifiList_ = true;
        if (uploading_) cancelUpload();
        if (reading_) closeRead();
        commandParts_.clear();
        payloadType_.clear();
    }
    Packet packet;
    if (connected() && wifiScanRequested_ && !station_.scanning()) {
        wifiScanRequested_ = false;
        if (station_.hasScanResults()) sendWifiScanResults();
        else notify(event_, "wifi scan error");
    }
    while (xQueueReceive(queue_, &packet, 0) == pdTRUE) process(packet);
    if (connected()) {
        const String status = station_.statusText();
        if (status != wifiStatus_) {
            wifiStatus_ = status;
            notify(event_, "wifi status " + status);
        }
    }
    if (lockOnly_) {
        if (duration_ && millis() - start_ >= duration_) stop();
        return;
    }
    remote_.tick();
    const String paired = remote_.takePairedAddress();
    if (paired.length()) {
        settings_.storage().putString("remoteAddress", paired);
        settings_.set(settingsSpec[static_cast<unsigned>(Setting::Remote)], 1);
        Serial.printf("Y1 HID remote paired: %s\n", paired.c_str());
    }
    if (reading_ && millis() - readAt_ >= ReadIdleMs) closeRead();
    if (duration_ && millis() - start_ >= duration_ && !transferring()) stop();
}

void Phone::connectRemote(bool pairing) {
    if (!active_ || lockOnly_ || (!pairing && (remoteAttempted_ || !settings_.get(Setting::Remote)))) return;
    remoteAttempted_ = true;
    const String address = pairing ? String() : settings_.storage().getString("remoteAddress", "");
    if (pairing || address.length()) remote_.search(address);
}

bool Phone::transferring() const {
    // Let the last wallpaper result reach the phone before an expired idle timer powers BLE down.
    return reading_ || uploading_ || (connected() && wallpaperReplyAt_ && millis() - wallpaperReplyAt_ < 1500);
}

void Phone::replyUpload(const char* kind, bool saved) {
    if (strcmp(kind, "wallpaper") == 0) wallpaperReplyAt_ = millis();
    notify(event_, String(saved ? "ok " : "error ") + kind);
}

void Phone::cancelUpload() {
    receiving_.close();
    if (uploading_) storage_.remove(Stage);
    uploading_ = false;
}

void Phone::beginUpload(const String& path, size_t length, const char* kind, bool compressed) {
    cancelUpload();
    receiving_ = storage_.open(Stage, FILE_WRITE);
    if (!receiving_) {
        Serial.printf("Y1 BLE %s: cannot open SD staging file\n", kind);
        replyUpload(kind, false);
        return;
    }
    uploading_ = true;
    uploadCompressed_ = compressed;
    uploadPath_ = path;
    expectedBytes_ = length;
    receivedBytes_ = 0;
    uploadKind_ = kind;
    notify(event_, String("upload ") + kind);
}

int Phone::takePageTurns() {
    const int remoteTurns = remote_.takeTurns();
    const int turns = pageTurns_ + (settings_.get(Setting::Remote) ? remoteTurns : 0);
    pageTurns_ = 0;
    return turns;
}

bool Phone::fetch(bool wantTodo, bool wantMessages, unsigned timeoutMs, bool (*interrupt)()) {
    gotTodo = gotMessages = false;
    messagesReplyReceived_ = false;
    if (!bound()) return false;
    start(timeoutMs + 1000, true);
    const auto started = millis();
    const char* request = wantTodo ? (wantMessages ? "poll both" : "poll todo") : "poll messages";
    unsigned attempts = 0;
    uint32_t requestedAt = 0;
    while (millis() - started < timeoutMs) {
        if (interrupt && interrupt()) break;
        tick();
        if ((!wantTodo || gotTodo) && (!wantMessages || messagesReplyReceived_)) break;
        if (!connected()) attempts = 0;
        else if (!attempts || (attempts == 1 && millis() - requestedAt >= 1200 &&
                 payloadType_.isEmpty() && !gotTodo && !messagesReplyReceived_)) {
            requestedAt = millis();
            ++attempts;
            notify(lockEvent_, request);
        }
        delay(12);
    }
    return gotTodo || gotMessages;
}

bool Phone::takeRecordingsChanged() {
    const bool changed = recordingsChanged_;
    recordingsChanged_ = false;
    return changed;
}

bool Phone::takeGalleryChanged() {
    const bool changed = galleryChanged_;
    galleryChanged_ = false;
    return changed;
}

void Phone::closeRead() {
    readFile_.close();
    readText_.clear();
    reading_ = false;
}

void Phone::readResource(uint8_t id, const String& resource) {
    closeRead();
    if (resource == "settings") readText_ = settings_.json();
    else if (resource == "recordings") readText_ = fileList(storage_, "/Recordings", FileKind::Recording);
    else if (resource == "hotspot") readText_ = transfer_.active() ? transfer_.token() : "closed";
    else if (resource == "weread downloads" && weReadDownloads_) readText_ = weReadDownloads_();
    else if (resource == "fanqie downloads" && fanqieDownloads_) readText_ = fanqieDownloads_();
    else if (resource == "gallery") readText_ = fileList(storage_, "/Pictures", FileKind::Picture);
    else if (resource == "fonts") {
        const String activeFont = settings_.storage().getString("fontPath", "");
        readText_ = "{\"active\":" + jsonString(activeFont) +
            ",\"files\":" + fileList(storage_, "/Fonts", FileKind::Font) + "}";
    } else if (resource.startsWith("wav ") && fileName(resource.substring(4), FileKind::Recording)) {
        readFile_ = storage_.open("/Recordings/" + resource.substring(4));
    }
    reading_ = readText_.length() || (readFile_ && !readFile_.isDirectory());
    if (!reading_) {
        closeRead();
        const uint8_t error[] = {ReadError, id};
        notifyBytes(event_, error, sizeof(error));
        return;
    }
    readOffset_ = 0;
    readId_ = id;
    readLength_ = readFile_ ? readFile_.size() : readText_.length();
    const uint32_t size = readLength_;
    const uint8_t start[] = {ReadStart, id, uint8_t(size), uint8_t(size >> 8), uint8_t(size >> 16), uint8_t(size >> 24)};
    readAt_ = millis();
    notifyBytes(event_, start, sizeof(start));
}

void Phone::writeReadChunk(uint8_t id) {
    if (!reading_ || id != readId_) {
        const uint8_t error[] = {ReadError, id};
        notifyBytes(event_, error, sizeof(error));
        return;
    }
    if (readOffset_ == readLength_) {
        const uint8_t end[] = {ReadEnd, id};
        notifyBytes(event_, end, sizeof(end));
        closeRead();
        return;
    }
    uint8_t packet[244];
    packet[0] = ReadData;
    packet[1] = id;
    const size_t count = min(packetCapacity() - 2, readLength_ - readOffset_);
    if (readFile_) {
        if (readFile_.read(packet + 2, count) != count) {
            const uint8_t error[] = {ReadError, id};
            notifyBytes(event_, error, sizeof(error));
            closeRead();
            return;
        }
    } else memcpy(packet + 2, readText_.c_str() + readOffset_, count);
    readOffset_ += count;
    readAt_ = millis();
    notifyBytes(event_, packet, count + 2);
}

void Phone::editRecording(const String& value) {
    const bool remove = value.startsWith("delete ");
    const int separator = value.indexOf('\n');
    const String name = remove ? value.substring(7) : value.substring(7, separator);
    const String target = value.substring(separator + 1);
    bool ok = false;
    if (fileName(name, FileKind::Recording)) {
        const String path = "/Recordings/" + name;
        if (remove) ok = storage_.remove(path);
        else if (separator >= 0 && fileName(target, FileKind::Recording)) {
            const String destination = "/Recordings/" + target;
            ok = path == destination ? storage_.exists(path) :
                !storage_.exists(destination) && storage_.rename(path, destination);
        }
    }
    recordingsChanged_ = recordingsChanged_ || ok;
    notify(event_, ok ? "ok recording" : "error recording");
}

void Phone::process(const Packet& packet) {
    const uint8_t kind = packet.bytes[0];
    if (packet.lock != lockOnly_) return;
    if (kind == TextPart || kind == TextEnd) {
        if (!connected()) return;
        commandParts_.concat(packet.bytes + 1, packet.size - 1);
        if (commandParts_.length() > 540) {
            commandParts_.clear();
            notify(event_, "error command");
        } else if (kind == TextEnd) {
            const String value = commandParts_;
            commandParts_.clear();
            processCommand(value);
        }
        return;
    }
    if (kind <= 4 || kind == UploadCheckpoint) {
        if (!connected()) return;
        if (lockOnly_ && kind == 1 && payloadType_.length()) {
            if (payload_.length() + packet.size <= 4600) {
                payload_.concat(packet.bytes + 1, packet.size - 1);
            }
        } else if (!lockOnly_ && (kind == 2 || kind == UploadCheckpoint) && receiving_) {
            const size_t bytes = packet.size - 1;
            if (receivedBytes_ + bytes > expectedBytes_ ||
                receiving_.write(reinterpret_cast<const uint8_t*>(packet.bytes + 1), bytes) != bytes) {
                Serial.printf("Y1 BLE %s: SD staging write failed at %u/%u bytes\n",
                              uploadKind_, unsigned(receivedBytes_), unsigned(expectedBytes_));
                cancelUpload();
                replyUpload(uploadKind_, false);
            } else {
                receivedBytes_ += bytes;
                if (kind == UploadCheckpoint) notify(event_, String("received ") + receivedBytes_);
            }
        } else if (!lockOnly_ && kind == 3 && receiving_) {
            receiving_.close();
            const char* failure = nullptr;
            if (receivedBytes_ != expectedBytes_) failure = "transfer incomplete";
            else if (uploadCompressed_ && !expandStagedWallpaper(storage_, expectedBytes_))
                failure = "wallpaper expansion failed";
            if (!failure && strcmp(uploadKind_, "wallpaper") == 0) {
                File staged = storage_.open(Stage);
                if (!isPreparedImage(staged)) failure = "SD staged image incomplete";
            }
            if (!failure && !replaceStagedFile(storage_, Stage, uploadPath_)) failure = "SD file replacement failed";
            const bool ok = failure == nullptr;
            if (failure) {
                Serial.printf("Y1 BLE %s: %s (%u/%u bytes)\n", uploadKind_, failure,
                              unsigned(receivedBytes_), unsigned(expectedBytes_));
            }
            if (ok && uploadPath_.startsWith("/Pictures/")) galleryChanged_ = true;
            cancelUpload();
            replyUpload(uploadKind_, ok);
        } else if (lockOnly_ && kind == 4) {
            if (payloadType_ == "todo") { todo = payload_; gotTodo = true; }
            if (payloadType_ == "messages") {
                messagesReplyReceived_ = true;
                if (payload_ != "unavailable") {
                    messages = payload_;
                    gotMessages = true;
                }
            }
            payloadType_ = "";
        }
        return;
    }
    commandParts_.clear();
    processCommand(String(packet.bytes, packet.size));
}

void Phone::processCommand(const String& value) {
    if (value == "hello") {
        if (!esp_ble_get_bond_device_num()) return;
        if (!bound()) settings_.storage().putBool("phoneBound", true);
        greeted_ = true;
        if (!lockOnly_) {
            notify(event_, "wall zip");
            notify(event_, "wall flow");
            notify(event_, "firmware " Y1_FIRMWARE_VERSION);
        }
        notify(lockOnly_ ? lockEvent_ : event_, "ready");
        if (!lockOnly_) {
            notifyHotspot(transfer_.active());
            wifiStatus_ = station_.statusText();
            notify(event_, "wifi status " + wifiStatus_);
        }
        return;
    }
    if (!connected()) return;
    if (!lockOnly_ && value == "keep alive") {
        start_ = millis();
        return;
    }
    if (!lockOnly_ && value == "wifi scan") {
        notify(event_, "wifi scan begin");
        // Use the list just shown on the reader once. Explicit refresh requests
        // share the station scan, without tearing down an active BLE connection.
        const bool reuse = firstWifiList_ && station_.recentScan();
        firstWifiList_ = false;
        if (reuse) sendWifiScanResults();
        else if (station_.scanning()) wifiScanRequested_ = true;
        else if (startWifiScan_ && startWifiScan_()) wifiScanRequested_ = true;
        else notify(event_, "wifi scan error");
        return;
    }
    if (!lockOnly_ && value == "wifi status") {
        notify(event_, "wifi status " + station_.statusText());
        return;
    }
    if (!lockOnly_ && value == "wifi saved") {
        std::vector<String> ssids;
        station_.savedNetworks(ssids);
        String response = "wifi saved list [";
        for (const auto& ssid : ssids) {
            if (!response.endsWith("[")) response += ',';
            response += jsonString(ssid);
        }
        notify(event_, response + ']');
        return;
    }
    if (!lockOnly_ && (value.startsWith("wifi connect ") || value.startsWith("wifi connect\n"))) {
        const String target = value.substring(13);
        const bool ok = station_.connectSaved(value[12] == '\n' ? target : station_.networkSsid(target.toInt()));
        notify(event_, ok ? "wifi connect ok" : "wifi connect error");
        if (ok) notify(event_, "wifi status " + station_.statusText());
        return;
    }
    if (!lockOnly_ && value.startsWith("wifi forget\n")) {
        const bool ok = station_.forget(value.substring(12));
        notify(event_, ok ? "wifi forget ok" : "wifi forget error");
        return;
    }
    if (!lockOnly_ && value.startsWith("wifi provision\n")) {
        const String credentials = value.substring(15);
        const int split = credentials.indexOf('\n');
        if (split <= 0) {
            notify(event_, "wifi provision error");
            return;
        }
        const bool ok = station_.provision(credentials.substring(0, split), credentials.substring(split + 1));
        notify(event_, ok ? "wifi provision ok" : "wifi provision error");
        if (ok) notify(event_, "wifi status " + station_.statusText());
        return;
    }
    if (lockOnly_) {
        if (value.startsWith("data ")) {
            payloadType_ = value.substring(5);
            payload_.clear();
        }
        return;
    }
    if (value.startsWith("read ")) {
        const int split = value.indexOf(' ', 5);
        if (split > 5) readResource(value.substring(5, split).toInt(), value.substring(split + 1));
    } else if (value.startsWith("more ")) writeReadChunk(value.substring(5).toInt());
    else if (value.startsWith("cancel read ")) {
        if (value.substring(12).toInt() == readId_) closeRead();
    }
    else if (value.startsWith("delete weread ")) {
        const bool deleted = deleteWeReadDownload_ && deleteWeReadDownload_(value.substring(14));
        notify(event_, deleted ? "ok delete weread" : "error delete weread");
    } else if (value.startsWith("delete fanqie ")) {
        const bool deleted = deleteFanqieDownload_ && deleteFanqieDownload_(value.substring(14));
        notify(event_, deleted ? "ok delete fanqie" : "error delete fanqie");
    } else if (value.startsWith("delete picture ")) {
        const String name = value.substring(15);
        const bool deleted = fileName(name, FileKind::Picture) && storage_.remove("/Pictures/" + name);
        galleryChanged_ = galleryChanged_ || deleted;
        notify(event_, deleted ? "ok delete picture" : "error delete picture");
    } else if (value.startsWith("delete font ")) {
        const String name = value.substring(12);
        const bool deleted = fileName(name, FileKind::Font) && deleteFont_ && deleteFont_("/Fonts/" + name);
        notify(event_, deleted ? "ok delete font" : "error delete font");
    } else if (value.startsWith("clear wallpaper ")) {
        const auto* path = wallpaperPath(value.substring(16));
        File root = storage_.open("/");
        const bool mounted = root && root.isDirectory();
        root.close();
        const bool cleared = path && mounted && restoreDefaultWallpaper(storage_, path);
        notify(event_, cleared ? "ok clear wallpaper" : "error clear wallpaper");
    } else if (value.startsWith("delete ") || value.startsWith("rename ")) editRecording(value);
    else if (value == "default font" || value.startsWith("use font ")) {
        const String name = value.substring(9);
        const bool reset = value == "default font";
        const bool ok = selectFont_ && (reset || fileName(name, FileKind::Font)) &&
            selectFont_(reset ? String() : "/Fonts/" + name);
        notify(event_, ok ? "ok applied font" : "error applied font");
    } else if (value == "turn next" || value == "turn previous") {
        if (settings_.get(Setting::Remote)) pageTurns_ += value == "turn next" ? 1 : -1;
        else notify(event_, "error remote disabled");
    } else if (value.startsWith("set ")) {
        const int split = value.lastIndexOf(' ');
        const String name = value.substring(4, split);
        const String raw = value.substring(split + 1);
        for (const auto& spec : settingsSpec) {
            if (name == spec.id && raw.length() == 1 && raw[0] >= '0' && raw[0] <= '9') {
                const bool ok = settings_.set(spec, raw.toInt());
                notify(event_, ok ? "ok settings" : "error settings");
                return;
            }
        }
        notify(event_, "error settings");
    } else if (value.startsWith("wall ") || value.startsWith("wallz ")) {
        const bool compressed = value.startsWith("wallz ");
        const int roleAt = compressed ? 6 : 5;
        const int split = value.lastIndexOf(' ');
        const long length = value.substring(split + 1).toInt();
        if (split < roleAt || (compressed ? length <= 0 || length >= y1hw::SystemImageBytes :
                                               length != y1hw::SystemImageBytes)) {
            replyUpload("wallpaper", false);
            return;
        }
        const auto role = value.substring(roleAt, split);
        if (role == "gallery") {
            unsigned number = 1;
            String path;
            do {
                path = "/Pictures/图片-" + String(number++) + ".gray";
            } while (storage_.exists(path));
            beginUpload(path, length, "wallpaper", compressed);
        } else {
            const auto* path = wallpaperPath(role);
            if (path) beginUpload(path, length, "wallpaper", compressed);
            else replyUpload("wallpaper", false);
        }
    } else if (value.startsWith("font ")) {
        const int split = value.indexOf(' ', 5);
        const long length = value.substring(5, split).toInt();
        const String name = value.substring(split + 1);
        const String path = "/Fonts/" + name;
        File current = storage_.open(path);
        if (split < 0 || length < 12 || length > MaxFontSize || !fileName(name, FileKind::Font) || current.isDirectory()) {
            notify(event_, "error font");
        } else beginUpload(path, size_t(length), "font");
    }
}
