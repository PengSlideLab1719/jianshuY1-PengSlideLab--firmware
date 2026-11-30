#pragma once

#include <FS.h>
#include <WebServer.h>
#include <WiFi.h>

#include "settings.h"

class Transfer {
public:
    Transfer(Settings& settings, fs::FS& storage);
    void onFontDeletion(bool (*callback)(const String&)) { deleteFont_ = callback; }
    bool start();
    void stop();
    bool tick();
    bool active() const { return active_; }
    const String& code() const { return code_; }
    const String& token() const { return token_; }
    unsigned remaining() const;
    bool hasStation() const { return joined_; }
    static constexpr const char* Ssid = "Jianshu-Y1";

private:
    bool authorized();
    void json(int status, const String& body);
    void error(int status, const char* message);
    void routes();
    void list();
    void download();
    void resetUpload();
    void uploadChunk();
    void uploadDone();
    void modify();
    void config();
    void wallpaper();

    Settings& settings_;
    fs::FS& storage_;
    WebServer server_{IPAddress(192, 168, 4, 1), 80};
    File uploading_;
    String uploadPath_;
    String code_;
    String token_;
    uint32_t started_ = 0;
    uint32_t failedAt_ = 0;
    unsigned failures_ = 0;
    bool active_ = false;
    bool joined_ = false;
    bool uploadOk_ = false;
    bool (*deleteFont_)(const String&) = nullptr;
};
