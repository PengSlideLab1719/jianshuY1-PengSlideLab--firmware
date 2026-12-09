#include <BookImport.h>
#include "transfer.h"
#include "archive.h"
#include "book_cache.h"
#include "txt_toc.h"
#include "wallpaper.h"

#include <esp_system.h>

#include "web_data.h"

namespace {
constexpr uint32_t WaitMs = 180000;
constexpr auto UploadStage = "/.y1-upload";
constexpr auto UploadPrevious = "/.y1-upload-previous";

bool dataPath(const String& path, bool allowRoot = false) {
    if (path == "/") return allowRoot;
    if (path.length() < 2 || path.length() >= 512 || path[0] != '/' || path.endsWith("/")) return false;
    for (size_t index = 0; index < path.length(); ++index) {
        char ch = path[index];
        if (ch == '/' && (path[index + 1] == '/' || path[index + 1] == '.')) return false;
        if (ch == '\\' || ch == ':' || static_cast<uint8_t>(ch) < 32) return false;
    }
    return true;
}

String credential() {
    char value[33];
    snprintf(value, sizeof(value), "%08lx%08lx%08lx%08lx",
             (unsigned long)esp_random(), (unsigned long)esp_random(),
             (unsigned long)esp_random(), (unsigned long)esp_random());
    return value;
}
}

Transfer::Transfer(Settings& settings, fs::FS& storage)
    : settings_(settings), storage_(storage) { routes(); }

bool Transfer::start() {
    if (active_) return true;
    const auto previousMode = WiFi.getMode();
    if (!WiFi.softAP(Ssid, nullptr, 1, false, 4)) {
        WiFi.mode(previousMode);
        return false;
    }
    char digits[5];
    snprintf(digits, sizeof(digits), "%04lu", (unsigned long)(esp_random() % 10000));
    code_ = digits;
    token_ = credential();
    failures_ = 0;
    joined_ = false;
    started_ = millis();
    server_.begin();
    active_ = true;
    return true;
}

void Transfer::stop() {
    if (!active_) return;
    server_.client().stop();
    server_.stop();
    resetUpload();
    WiFi.softAPdisconnect(true);
    active_ = false;
    code_ = token_ = "";
}

unsigned Transfer::remaining() const {
    const uint32_t elapsed = millis() - started_;
    return elapsed < WaitMs ? (WaitMs - elapsed + 999) / 1000 : 0;
}

bool Transfer::tick() {
    if (!active_) return false;
    server_.handleClient();
    joined_ = joined_ || WiFi.softAPgetStationNum() != 0;
    return joined_ || remaining() != 0;
}

void Transfer::json(int status, const String& body) {
    server_.sendHeader("Cache-Control", "no-store");
    server_.send(status, "application/json; charset=utf-8", body);
}

void Transfer::error(int status, const char* message) { json(status, "{\"error\":" + jsonString(message) + "}"); }

bool Transfer::authorized() {
    if (server_.header("Authorization") == "Bearer " + token_) {
        if (server_.method() == HTTP_GET) {
            server_.sendHeader("Set-Cookie", "y1session=" + token_ + "; Path=/; HttpOnly; SameSite=Strict");
        }
        return true;
    }
    if (server_.method() == HTTP_GET && server_.uri() == "/api/download") {
        for (String cookie = server_.header("Cookie"); cookie.length();) {
            int split = cookie.indexOf(';');
            String field = (split < 0 ? cookie : cookie.substring(0, split));
            field.trim();
            if (field == "y1session=" + token_) return true;
            if (split < 0) break;
            cookie = cookie.substring(split + 1);
        }
    }
    error(401, "请输入阅读器显示的验证码");
    return false;
}

void Transfer::routes() {
    const char* headers[] = {"Authorization", "Cookie"};
    server_.collectHeaders(headers, 2);
    server_.on("/", HTTP_GET, [this] {
        server_.send_P(200, "text/html; charset=utf-8", reinterpret_cast<const char*>(WebPage), sizeof(WebPage));
    });
    server_.on("/epub-images.js", HTTP_GET, [this] {
        server_.send_P(200, "text/javascript", reinterpret_cast<const char*>(EpubImages), sizeof(EpubImages));
    });
    server_.on("/font/font-bake.mjs", HTTP_GET, [this] {
        server_.send_P(200, "text/javascript", reinterpret_cast<const char*>(FontBake), sizeof(FontBake));
    });
    server_.on("/txt-toc.mjs", HTTP_GET, [this] {
        server_.send_P(200, "text/javascript; charset=utf-8", reinterpret_cast<const char*>(TxtToc), sizeof(TxtToc));
    });
    server_.on("/api/auth", HTTP_POST, [this] {
        if (failures_ >= 5 && millis() - failedAt_ < 15000) { error(429, "请等 15 秒后重试"); return; }
        if (failures_ >= 5) failures_ = 0;
        if (server_.arg("code") != code_) {
            ++failures_;
            failedAt_ = millis();
            error(401, "验证码不正确");
            return;
        }
        failures_ = 0;
        json(200, "{\"token\":" + jsonString(token_) + "}");
    });
    server_.on("/api/files", HTTP_GET, [this] { if (authorized()) list(); });
    server_.on("/api/download", HTTP_GET, [this] { if (authorized()) download(); });
    server_.on("/api/upload", HTTP_POST, [this] {
        if (authorized()) uploadDone();
        else resetUpload();
    },
               [this] { uploadChunk(); });
    server_.on("/api/mkdir", HTTP_POST, [this] { if (authorized()) modify(); });
    server_.on("/api/rename", HTTP_POST, [this] { if (authorized()) modify(); });
    server_.on("/api/file", HTTP_DELETE, [this] { if (authorized()) modify(); });
    server_.on("/api/settings", HTTP_GET, [this] { if (authorized()) json(200, settings_.json()); });
    server_.on("/api/settings", HTTP_POST, [this] { if (authorized()) config(); });
    server_.on("/api/wallpaper", HTTP_POST, [this] { if (authorized()) wallpaper(); });
    server_.on("/api/wallpaper", HTTP_DELETE, [this] {
        if (!authorized()) return;
        const auto* path = wallpaperPath(server_.arg("role"));
        if (!path) { error(400, "图片类型无效"); return; }
        if (restoreDefaultWallpaper(storage_, path)) json(200, "{}");
        else error(409, "无法删除已设置的图片");
    });
    server_.onNotFound([this] { error(404, "页面不存在"); });
}

void Transfer::wallpaper() {
    const String path = server_.arg("path");
    const auto* destination = wallpaperPath(server_.arg("role"));
    if (!destination || !dataPath(path)) { error(400, "图片路径无效"); return; }
    File source = storage_.open(path);
    if (saveWallpaper(storage_, source, destination)) json(200, "{}");
    else error(409, "无法应用图片，请重新上传");
}

void Transfer::list() {
    const String path = server_.arg("path");
    if (!dataPath(path, true)) { error(400, "目录无效"); return; }
    File directory = storage_.open(path);
    if (!directory || !directory.isDirectory()) { error(404, "找不到目录"); return; }
    server_.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server_.send(200, "application/json; charset=utf-8", "");
    server_.sendContent("[");
    const String activeFont = path == "/Fonts" ? settings_.storage().getString("fontPath", "") : String();
    bool first = true;
    for (File file = directory.openNextFile(); file; file = directory.openNextFile()) {
        String name = file.name();
        if (name.isEmpty() || name[0] == '.') continue;
        String line = first ? "" : ",";
        first = false;
        line += "{\"name\":" + jsonString(name) + ",\"dir\":";
        line += file.isDirectory() ? "true" : "false";
        line += ",\"size\":" + String(file.size());
        if (!activeFont.isEmpty() && activeFont.equalsIgnoreCase(path + "/" + name)) line += ",\"active\":true";
        line += '}';
        server_.sendContent(line);
    }
    server_.sendContent("]");
    server_.sendContent("");
}

void Transfer::download() {
    const String path = server_.arg("path");
    if (!dataPath(path)) { error(400, "文件路径无效"); return; }
    File file = storage_.open(path);
    if (!file || file.isDirectory()) { error(404, "找不到文件"); return; }
    server_.sendHeader("Content-Disposition", "attachment");
    server_.streamFile(file, "application/octet-stream");
}

void Transfer::resetUpload() {
    uploading_.close();
    storage_.remove(UploadStage);
    uploadOk_ = false;
    uploadPath_.clear();
}

void Transfer::uploadChunk() {
    auto& upload = server_.upload();
    switch (upload.status) {
        case UPLOAD_FILE_START: {
            resetUpload();
            const String path = server_.arg("path");
            if (server_.header("Authorization") != "Bearer " + token_ || !dataPath(path)) return;
            if (File current = storage_.open(path)) {
                if (current.isDirectory()) return;
            }
            uploadPath_ = path;
            uploading_ = storage_.open(UploadStage, FILE_WRITE);
            uploadOk_ = bool(uploading_);
            break;
        }
        case UPLOAD_FILE_WRITE:
            if (uploadOk_ && uploading_.write(upload.buf, upload.currentSize) != upload.currentSize) uploadOk_ = false;
            break;
        case UPLOAD_FILE_END:
            if (uploading_) {
                // FAT reports the persisted size only after buffered writes are closed.
                uploading_.close();
                File staged = storage_.open(UploadStage, FILE_READ);
                uploadOk_ = uploadOk_ && staged && staged.size() == upload.totalSize;
            }
            break;
        case UPLOAD_FILE_ABORTED:
            resetUpload();
            break;
        default: break;
    }
}

void Transfer::uploadDone() {
    if (!uploadOk_) { resetUpload(); error(400, "保存上传文件失败"); return; }
    uploadOk_ = false;
    const String path = std::move(uploadPath_);
    if (server_.arg("txtToc") == "1") {
        File book = txttoc::isLocalTxt(path) ? storage_.open(path) : File();
        File index = storage_.open(UploadStage);
        const bool found = book && !book.isDirectory();
        const bool valid = found && txttoc::read(index, book.size());
        book.close();
        index.close();
        if (!valid) {
            storage_.remove(UploadStage);
            error(409, found ? "TXT 章节目录与已保存的书不匹配或索引无效" : "阅读器找不到对应的 TXT");
            return;
        }
        const auto target = bookcache::base(path) + txttoc::Suffix;
        bookcache::remove(storage_, target);
        if (storage_.rename(UploadStage, target)) json(200, "{}");
        else {
            storage_.remove(UploadStage);
            error(500, "阅读器未能将 TXT 章节目录写入 SD 卡");
        }
        return;
    }
    const String role = server_.arg("role");
    if (role.length()) {
        const auto* destination = wallpaperPath(role);
        File source = storage_.open(UploadStage);
        const bool saved = saveWallpaper(storage_, source, destination);
        source.close();
        storage_.remove(UploadStage);
        if (saved) json(200, "{}");
        else error(409, "无法应用图片，请重新上传");
        return;
    }
    String lower = path;
    lower.toLowerCase();
    if (lower.endsWith(".gray")) {
        File staged = storage_.open(UploadStage);
        if (!isPreparedImage(staged)) {
            staged.close();
            storage_.remove(UploadStage);
            error(409, "图片需要同时包含灰度和黑白抖动版本");
            return;
        }
    }
    const bool previous = storage_.exists(path);
    if (previous && !storage_.rename(path, UploadPrevious)) {
        storage_.remove(UploadStage);
        error(500, "无法替换原文件");
        return;
    }
    if (!storage_.rename(UploadStage, path)) {
        if (previous) storage_.rename(UploadPrevious, path);
        storage_.remove(UploadStage);
        error(500, "无法保存文件");
        return;
    }
    BookImport::invalidate(storage_, path);
    const bool localBook = lower.startsWith("/books/");
    if (previous) {
        storage_.remove(UploadPrevious);
        if (localBook) removeLocalImageCaches(storage_, path);
    } else if (localBook) bookcache::invalidate(storage_, path);
    if (localBook && lower.endsWith(".epub") && server_.arg("prepared") == "1") {
        BookArchive archive(storage_);
        archive.importUploadedEpubCache(path);
    }
    json(200, "{}");
}

void Transfer::modify() {
    const String path = server_.arg("path");
    if (!dataPath(path)) { error(400, "文件路径无效"); return; }
    bool ok;
    if (server_.uri() == "/api/mkdir") {
        ok = storage_.mkdir(path);
    } else if (server_.uri() == "/api/rename") {
        const String to = server_.arg("to");
        if (!dataPath(to)) { error(400, "目标路径无效"); return; }
        ok = !storage_.exists(to) && storage_.rename(path, to);
        if (ok) {
            BookImport::invalidate(storage_, path); BookImport::invalidate(storage_, to);
            if (to.substring(0, 7).equalsIgnoreCase("/Books/")) removeLocalImageCaches(storage_, to);
            if (txttoc::isLocalTxt(path) && txttoc::isLocalTxt(to)) {
                const auto toc = bookcache::base(path) + txttoc::Suffix;
                if (storage_.exists(toc)) storage_.rename(toc, bookcache::base(to) + txttoc::Suffix);
            }
            if (path.substring(0, 7).equalsIgnoreCase("/Books/")) removeLocalImageCaches(storage_, path);
        }
    } else {
        File file = storage_.open(path);
        const bool directory = file && file.isDirectory();
        file.close();
        if (directory) ok = storage_.rmdir(path);
        else if (path.substring(0, 7).equalsIgnoreCase("/Fonts/") && deleteFont_) ok = deleteFont_(path);
        else {
            ok = storage_.remove(path);
            if (ok && path.substring(0, 7).equalsIgnoreCase("/Books/")) {
                BookImport::invalidate(storage_, path);
                removeLocalImageCaches(storage_, path);
                auto& preferences = settings_.storage();
                if (preferences.getString("recent", "").equalsIgnoreCase(path)) preferences.remove("recent");
            }
        }
    }
    if (ok) json(200, "{}");
    else error(409, "操作失败，请检查路径或目录是否为空");
}

void Transfer::config() {
    for (const auto& spec : settingsSpec) {
        if (!server_.hasArg(spec.id)) continue;
        const String value = server_.arg(spec.id);
        if (value.length() != 1 || value[0] < '0' || value[0] >= '0' + spec.count) {
            error(400, "设置值无效");
            return;
        }
    }
    for (const auto& spec : settingsSpec) {
        if (server_.hasArg(spec.id) && !settings_.set(spec, server_.arg(spec.id).toInt())) {
            error(500, "保存设置失败");
            return;
        }
    }
    json(200, "{}");
}
