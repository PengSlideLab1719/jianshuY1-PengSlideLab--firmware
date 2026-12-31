#include "fanqie.h"
#include "fanqie_catalog_stream.h"
#include <functional>
#include "fanqie_text.h"
#include "fanqie_app_api.h"
#include "fanqie_serial.h"
#include "fanqie_cover_page.h"
#include "online_tls.h"
#include "ImageDimsProbe.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/time.h>

namespace {
constexpr char Host[] = "https://fanqienovel.com";
constexpr char LoginPage[] = "https://fanqienovel.com/main/writer/login";
constexpr char LoginQuery[] = "aid=2503&language=zh&passport_jssdk_version=3.0.16"
    "&passport_jssdk_type=normal&account_sdk_source=web";
constexpr char UserAgent[] = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36";
constexpr char AppQuery[] = "?aid=1967&iid=0&version_code=57700&update_version_code=57700";
constexpr char MobileLookup[] = "/reading/bookapi/read_progress/get/v/";
constexpr char MobileUpload[] = "/reading/bookapi/read_progress/upload/v/";
constexpr char MobileHistory[] = "/reading/bookapi/read_history/update/v/";
constexpr char CacheRoot[] = "/Fanqie";
constexpr char ShelfFile[] = "/Fanqie/.shelf.json";
constexpr char PreviewPrefix[] = "【试读】";

class JsonMemory final : public ArduinoJson::Allocator {
public:
    void* allocate(size_t bytes) override { return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
    void deallocate(void* ptr) override { heap_caps_free(ptr); }
    void* reallocate(void* ptr, size_t bytes) override {
        return heap_caps_realloc(ptr, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
};
JsonMemory jsonMemory;

const String* cookieValue(const CookieJar& cookies, const char* name) {
    for (const auto& cookie : cookies) if (cookie.name == name && cookie.value.length()) return &cookie.value;
    return nullptr;
}

String request(const String& url, int& status, const String& session = {}, CookieJar* jar = nullptr,
               String* location = nullptr, const String* post = nullptr, bool readBody = true, std::function<void(HTTPClient&)> streamBody = {}) {
    OnlineTlsClient client;
    client.setHandshakeTimeout(8);
    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(8000);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    status = -1;
    if (streamBody) http.useHTTP10(true);
    if (!http.begin(client, url)) return {};
    http.setUserAgent(UserAgent);
    http.addHeader("Accept", "application/json, text/html, */*");
    http.addHeader("Accept-Encoding", "identity");
    http.addHeader("Origin", Host);
    http.addHeader("Referer", jar ? LoginPage : "https://fanqienovel.com/");
    if (jar) {
        http.setCookieJar(jar);
        if (const auto* csrf = cookieValue(*jar, "passport_csrf_token"))
            http.addHeader("x-tt-passport-csrf-token", *csrf);
    } else if (session.length()) http.addHeader("Cookie", session);
    const char* transferKey = "Transfer-Encoding";
    if (streamBody) http.collectHeaders(&transferKey, 1);
    if (post) {
        http.addHeader("Content-Type", "application/json;charset=UTF-8");
        status = http.POST(*post);
    } else status = http.GET();
    if (location) *location = http.getLocation();
    String body;
    if (status == 200 && streamBody) streamBody(http);
    else if (readBody && status == 200) body = http.getString();
    http.end();
    return body;
}

String urlEncode(const String& text) {
    constexpr char hex[] = "0123456789ABCDEF";
    String result;
    for (const uint8_t c : text) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') result += char(c);
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}

bool validBookId(const String& id) {
    if (id.isEmpty() || id.length() > 20) return false;
    for (const char c : id) if (c < '0' || c > '9') return false;
    return true;
}

String bookId(JsonVariantConst value) {
    String id = value.is<const char*>() ? value.as<const char*>() :
        value.is<uint64_t>() ? value.as<String>() : String();
    return validBookId(id) ? id : String();
}

String bookDir(const FanqieBook& book) { return String(CacheRoot) + '/' + book.id; }
String catalogPath(const FanqieBook& book) { return bookDir(book) + "/.catalog.json"; }

bool cachedText(File& file) {
    return !file.isDirectory() && file.size() && String(file.name()).endsWith(".txt");
}

std::string readCachedChapter(fs::FS& storage, const String& path) {
    auto file = storage.open(path);
    if (!file || !file.size() || file.isDirectory()) return {};
    std::string text(file.size(), '\0');
    if (file.read(reinterpret_cast<uint8_t*>(text.data()), text.size()) != text.size()) return {};
    return text;
}

template<class Fill, class Add>
bool walkChapters(Fill fill, bool online, int& code, Add add) {
    fqcatalog::Reader<Fill> stream(fill);
    JsonDocument item(&jsonMemory), filter(&jsonMemory);
    for (auto key : {"itemId", "title", "isChapterLock", "realChapterOrder", "newArrival"}) filter[key] = true;
    return stream.walk(online, [&](const std::string& raw) {
        if (deserializeJson(item, raw.c_str(), raw.size(), DeserializationOption::Filter(filter))) return false;
        String id = bookId(item["itemId"]);
        const char* title = item["title"] | "";
        return !id.length() || !*title || add(FanqieChapter{id.c_str(), title, item["isChapterLock"] | false,
            item["newArrival"] | false, item["realChapterOrder"].as<unsigned>()});
    }, code);
}

template<class Add, class Reset>
bool readCache(fs::FS& fs, const String& path, Add add, Reset reset) {
    for (const auto& name : {path, String(path + ".bak")}) {
        auto file = fs.open(name); if (!file) continue;
        int code=0;
        if (walkChapters([&](char* p, size_t n){return file.read(reinterpret_cast<uint8_t*>(p), n);}, false, code, add)) return true;
        reset(); // discard incomplete rows before trying the backup
    }
    return false;
}

bool loadJson(fs::FS& storage, const String& path, JsonDocument& json) {
    for (const String& name : {path, String(path + ".bak")}) {
        auto input = storage.open(name);
        if (!input || !input.size()) continue;
        const size_t size = input.size();
        auto data = static_cast<char*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!data) return false;
        const size_t n = input.read(reinterpret_cast<uint8_t*>(data), size);
        const auto err = deserializeJson(json, data, n <= size ? n : 0);
        heap_caps_free(data);
        if (n == size && !err) return true;
        Serial.printf("Y1 FQ cache %s bytes=%u read=%u json=%s\n", name.c_str(), unsigned(size), unsigned(n), err.c_str());
    }
    return false;
}

String serviceError(const char* label, int http, JsonVariantConst code = {}) {
    String text(label);
    if (http != 200) return text + " (HTTP " + http + ')';
    if (code.is<int>()) return text + " (" + code.as<int>() + ')';
    return text;
}
}

void FanqieClient::begin(Preferences& preferences, fs::FS& storage) {
    preferences_ = &preferences;
    storage_ = &storage;
    session_ = preferences.getString("fqSession", "");
    storage.mkdir(CacheRoot);
    JsonDocument json(&jsonMemory);
    if (!loadJson(storage, ShelfFile, json)) return;
    for (JsonObjectConst row : json.as<JsonArrayConst>()) {
        const String id = bookId(row["book_id"]);
        const char* title = row["title"] | "";
        if (id.length() && *title) shelf_.push_back({id, title, row["cover"] | ""});
    }
}

bool FanqieClient::startLogin() {
    error_.clear();
    qrUrl_.clear();
    token_.clear();
    loginCookies_.clear();
    int http;
    request(LoginPage, http, {}, &loginCookies_, nullptr, nullptr, false);
    const String payload = request(String(Host) + "/passport/web/get_qrcode/?" + LoginQuery +
        "&need_logo=true&next=https%3A%2F%2Ffanqienovel.com%2Fmain%2Fwriter%2Flogin", http, {}, &loginCookies_);
    JsonDocument json(&jsonMemory);
    if (http == 200 && !deserializeJson(json, payload) && json["message"] == "success") {
        token_ = json["data"]["token"] | "";
        qrUrl_ = json["data"]["qrcode_index_url"] | "";
        if (token_.length() && qrUrl_.startsWith("https://")) return true;
    }
    error_ = serviceError("无法获取番茄扫码登录", http, json["data"]["error_code"]);
    return false;
}

bool FanqieClient::finishLogin() {
    if (!cookieValue(loginCookies_, "sessionid")) return false;
    String cookie;
    for (const auto& item : loginCookies_) {
        if (item.domain != "fanqienovel.com" || item.value.isEmpty()) continue;
        if (cookie.length()) cookie += "; ";
        cookie += item.name + '=' + item.value;
    }
    if (cookie.isEmpty()) return false;
    if (!preferences_->putString("fqSession", cookie)) return false;
    session_ = cookie;
    loginRequired_ = false;
    loginCookies_.clear();
    token_.clear();
    return true;
}

FanqieClient::Poll FanqieClient::pollLogin() {
    int http;
    String redirect;
    const String payload = request(String(Host) + "/passport/web/check_qrconnect/?" + LoginQuery +
        "&next=%2F&token=" + urlEncode(token_), http, {}, &loginCookies_, &redirect);
    if (finishLogin()) return Poll::Ready;
    JsonDocument json(&jsonMemory);
    if (http == 200) deserializeJson(json, payload);
    const String state = json["data"]["status"] | "";
    if (state == "expired" || state == "expire") return Poll::Expired;
    if (state == "scanned") return Poll::Scanned;
    if (redirect.isEmpty()) redirect = json["data"]["redirect_url"] | "";
    for (int i = 0; i < 3 && redirect.length(); ++i) {
        if (redirect.startsWith("/") && !redirect.startsWith("//")) redirect = String(Host) + redirect;
        if (!redirect.startsWith("https://fanqienovel.com/")) break;
        const String url = redirect;
        request(url, http, {}, &loginCookies_, &redirect, nullptr, false);
        if (finishLogin()) return Poll::Ready;
    }
    if (state == "confirmed" || state == "success" || http == 403) {
        error_ = "番茄未返回登录会话，请重试";
        return Poll::Failed;
    }
    return Poll::Waiting;
}

bool FanqieClient::syncShelf() {
    int http;
    const String payload = request(String(Host) + "/reading/bookapi/bookshelf/info/v:version/"
        "?aid=1967&iid=0&version_code=57700&update_version_code=57700", http, session_);
    JsonDocument json(&jsonMemory);
    if (http != 200 || deserializeJson(json, payload) || json["code"] != 0) {
        error_ = serviceError("无法同步账号书架，请重新扫码", http, json["code"]);
        return false;
    }
    auto rows = json["data"]["book_shelf_info"].as<JsonArrayConst>();
    if (rows.isNull()) rows = json["data"]["bookShelfInfo"].as<JsonArrayConst>();
    if (rows.isNull()) rows = json["data"].as<JsonArrayConst>();
    if (rows.isNull()) { error_ = "番茄书架格式有变化"; return false; }

    std::vector<FanqieBook> books;
    for (const JsonObjectConst item : rows) {
        const String id = bookId(item["book_id"]);
        if (id.isEmpty()) continue;
        const char* title = item["book_name"] | "";
        books.push_back({id, title, item["thumb_url"] | ""});
    }
    if (rows.size() && books.empty()) { error_ = "番茄未返回书籍编号"; return false; }
    json.clear();

    for (size_t first = 0; first < books.size(); first += 12) {
        JsonDocument query(&jsonMemory), response(&jsonMemory), filter;
        const size_t last = min(books.size(), first + 12);
        for (size_t i = first; i < last; ++i) fqprogress::addLookupBook(query, books[i].id.c_str());
        String args;
        serializeJson(query, args);
        const String detail = request(String(Host) + MobileLookup + AppQuery, http, session_, nullptr, nullptr, &args);
        filter["code"] = true;
        auto fields = filter["data"][0].to<JsonObject>();
        for (const char* key : {"book_id", "book_name", "book_flight_alias_name", "book_flight_alias_thumb", "thumb_url"}) fields[key] = true;
        // A failed metadata lookup must not keep books removed from the phone shelf.
        if (http != 200 || deserializeJson(response, detail, DeserializationOption::Filter(filter)) ||
            response["code"] != 0 || !response["data"].is<JsonArray>()) continue;
        for (JsonObjectConst item : response["data"].as<JsonArrayConst>()) {
            const String id = bookId(item["book_id"]);
            for (size_t i = first; i < last; ++i) {
                if (books[i].id != id) continue;
                const char* alias = item["book_flight_alias_name"] | "";
                if (*alias) books[i].title = alias;
                else if (books[i].title.isEmpty()) books[i].title = item["book_name"] | "";
                const char* cover = item["book_flight_alias_thumb"] | "";
                if (books[i].cover.isEmpty()) books[i].cover = (*alias && !strncmp(cover, "novel-pic/", 10)) ? cover : (item["thumb_url"] | "");
                break;
            }
        }
    }

    // Mobile history supplies the displayed edition and its signed cover URL as a pair.
    if (!books.empty()) {
        const String data = request(String(Host) + "/reading/bookapi/read_history/list/v/" + AppQuery +
            "&book_type=0&limit=20&offset=0&full_field=true&is_first_load=true", http, session_);
        JsonDocument history(&jsonMemory), filter;
        auto fields = filter["data"]["data_list"][0].to<JsonObject>();
        fields["book_id"] = fields["book_name"] = fields["thumb_url"] = true;
        if (http == 200 && !deserializeJson(history, data, DeserializationOption::Filter(filter))) {
            const auto recentRows = history["data"]["data_list"].as<JsonArrayConst>();
            for (JsonObjectConst row : recentRows) {
                const String id = bookId(row["book_id"]);
                for (auto& book : books) {
                    if (book.id != id) continue;
                    const char* name = row["book_name"] | "";
                    const char* cover = row["thumb_url"] | "";
                    if (*name) book.title = name;
                    if (*cover) book.cover = cover;
                    break;
                }
            }
        }
    }

    auto output = json.to<JsonArray>();
    for (auto& book : books) {
        if (book.title.isEmpty() || book.cover.isEmpty()) {
            const auto known = bookById(book.id);
            if (book.title.isEmpty()) book.title = known.title;
            if (book.cover.isEmpty()) book.cover = known.cover;
        }
        auto item = output.add<JsonObject>();
        item["book_id"] = book.id;
        item["title"] = book.title;
        item["cover"] = book.cover;
    }
    String cache;
    serializeJson(output, cache);
    if (output.size() != books.size() || !saveFile(ShelfFile, cache.c_str(), cache.length())) return false;
    shelf_ = std::move(books);
    ++bookRevision_;
    return true;
}

FanqieBook FanqieClient::bookById(const String& id) const {
    if (id.isEmpty()) return {};
    FanqieBook book{id, id};
    for (const auto& row : shelf_) if (row.id == id) { book = row; break; }
    if (book.title != id && book.cover.length()) return book;
    JsonDocument json, filter;
    filter["title"] = true;
    filter["cover"] = true;
    const String path = catalogPath(book);
    auto input = storage_->open(path);
    if (!input) input = storage_->open(path + ".bak");
    if (input && !deserializeJson(json, input, DeserializationOption::Filter(filter))) {
        if (book.title == id) book.title = json["title"] | id.c_str();
        if (book.cover.isEmpty()) book.cover = json["cover"] | "";
    }
    return book;
}

std::vector<FanqieBook> FanqieClient::cachedBooks(bool checkPreviews) const {
    std::vector<FanqieBook> books;
    auto root = storage_->open(CacheRoot);
    if (!root || !root.isDirectory()) return books;
    for (auto dir = root.openNextFile(); dir; dir = root.openNextFile()) {
        if (!dir.isDirectory() || !validBookId(dir.name())) continue;
        bool hasChapter = false, preview = false;
        for (auto file = dir.openNextFile(); file; file = dir.openNextFile()) {
            if (!cachedText(file)) continue;
            hasChapter = true;
            if (!checkPreviews) break;
            uint8_t prefix[sizeof(PreviewPrefix) - 1];
            if (file.read(prefix, sizeof(prefix)) == sizeof(prefix) && !std::memcmp(prefix, PreviewPrefix, sizeof(prefix))) {
                preview = true;
                break;
            }
        }
        if (hasChapter) { books.push_back(bookById(dir.name())); books.back().containsPreview = preview; }
    }
    std::sort(books.begin(), books.end(), [](const auto& a, const auto& b) { return a.title.compareTo(b.title) < 0; });
    return books;
}

bool FanqieClient::deleteDownload(const FanqieBook& book) {
    if (!validBookId(book.id)) return false;
    const String path = bookDir(book);
    auto directory = storage_->open(path);
    if (!directory || !directory.isDirectory()) return false;
    bool removed = true;
    for (String file = directory.getNextFileName(); file.length(); file = directory.getNextFileName()) {
        removed = storage_->remove(file) && removed;
        delay(1);
    }
    directory.close();
    if (chaptersBookId_ == book.id) chaptersBookId_.clear();
    ++bookRevision_;
    return removed && storage_->rmdir(path);
}

bool FanqieClient::storedCatalog(const FanqieBook& book, FanqieCatalog& rows) const {
    rows.clear();
    return readCache(*storage_, catalogPath(book), [&](FanqieChapter ch){rows.push_back(std::move(ch)); return true;},
        [&]{rows.clear();}) && !rows.empty();
}

bool FanqieClient::readCatalog(const FanqieBook& book, bool offline) {
    chaptersBookId_ = book.id;
    chaptersOffline_ = offline;
    catalogRevision_ = bookRevision();
    return offline ? downloadedCatalog(book, chapters_, &offlineTotal_) : storedCatalog(book, chapters_);
}

bool FanqieClient::ensureCatalog(const FanqieBook& book, bool offline) {
    if (chaptersBookId_ == book.id && chaptersOffline_ == offline && !chapters_.empty() &&
        (!offline || catalogRevision_ == bookRevision())) return true;
    return readCatalog(book, offline);
}

unsigned FanqieClient::releaseCatalog() {
    if (!chapters_.capacity()) return 0;
    const unsigned count = chapters_.size();
    chaptersBookId_.clear();
    FanqieCatalog{}.swap(chapters_);
    return count;
}

namespace {
constexpr char ChapterIndexName[] = "/.chapters-v1";
constexpr char ChapterIndexHeader[] = "Y1-FANQIE-CHAPTERS-1\n";
}

bool FanqieClient::loadChapterIndex(const FanqieBook& book, OnlineCatalogRows<OnlineCatalogText>& ids) {
    ids.clear();
    const String path = bookDir(book) + ChapterIndexName;
    if (!storage_->exists(path)) return false;
    auto file = storage_->open(path);
    if (!file) return false;
    String header = file.readStringUntil('\n');
    if (header != "Y1-FANQIE-CHAPTERS-1") return false;
    while (file.available()) {
        String id = file.readStringUntil('\n');
        id.trim();
        if (!id.length()) continue;
        if (!validBookId(id)) { ids.clear(); return false; }
        ids.emplace_back(id.c_str());
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return true;
}

bool FanqieClient::saveChapterIndex(const FanqieBook& book, const OnlineCatalogRows<OnlineCatalogText>& ids) {
    const String path = bookDir(book) + ChapterIndexName;
    const String part = path + ".part";
    File out = storage_->open(part, FILE_WRITE);
    bool written = out && out.write(reinterpret_cast<const uint8_t*>(ChapterIndexHeader), sizeof(ChapterIndexHeader) - 1) == sizeof(ChapterIndexHeader) - 1;
    for (const auto& id : ids) {
        if (!written) break;
        written = out.write(reinterpret_cast<const uint8_t*>(id.data()), id.size()) == id.size() && out.write('\n') == 1;
    }
    out.close();
    return commitPart(path, written);
}

void FanqieClient::appendChapterIndex(const FanqieBook& book, const String& id) {
    std::lock_guard<std::mutex> lock(chapterIndexMutex_);
    const String path = bookDir(book) + ChapterIndexName;
    if (storage_->exists(path)) {
        auto index = storage_->open(path);
        if (index && index.readStringUntil('\n') == "Y1-FANQIE-CHAPTERS-1") {
            index.close();
            auto out = storage_->open(path, FILE_APPEND);
            if (out && out.print(id) == id.length() && out.write('\n') == 1) { out.close(); return; }
            if (out) out.close();
        } else if (index) {
            index.close();
        }
        // If opening/appending failed, keep the old index until a complete
        // replacement is ready. A transient SD read/write failure must not
        // discard the only fast index (or leave the book without one).
    }

    // New books and legacy books first touched by a download get a complete
    // index, not a one-row index that would hide chapters already on the card.
    OnlineCatalogRows<OnlineCatalogText> ids;
    auto dir = storage_->open(bookDir(book));
    for (auto file = dir.openNextFile(); file; file = dir.openNextFile()) {
        if (!cachedText(file)) continue;
        const String name = file.name();
        String chapterId = name.substring(0, name.length() - 4);
        if (validBookId(chapterId)) ids.emplace_back(chapterId.c_str());
    }
    dir.close();
    if (ids.empty()) ids.emplace_back(id.c_str());
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    saveChapterIndex(book, ids);
}

bool FanqieClient::downloadedCatalog(const FanqieBook& book, FanqieCatalog& rows, unsigned* total) {
    const uint32_t started = millis();
    std::lock_guard<std::mutex> lock(chapterIndexMutex_);
    if (total) *total = 0;
    unsigned ordinal = 0;
    rows.clear();
    OnlineCatalogRows<OnlineCatalogText> ids;
    const bool indexed = loadChapterIndex(book, ids);
    if (indexed) {
        OnlineCatalogRows<bool> listed(ids.size());
        const bool catalogRead = readCache(*storage_, catalogPath(book), [&](FanqieChapter chapter) {
            chapter.ordinal = ++ordinal;
            const auto it = std::lower_bound(ids.begin(), ids.end(), chapter.id);
            if (it != ids.end() && *it == chapter.id) {
                listed[it - ids.begin()] = true;
                rows.push_back(std::move(chapter));
            }
            return true;
        }, [&] { ordinal = 0; rows.clear(); std::fill(listed.begin(), listed.end(), false); });
        if (!catalogRead) ordinal = 0;
        if (total) *total = ordinal;
        // Preserve readable cached chapters absent from an older or partial catalog.
        for (size_t i = 0; i < ids.size(); ++i) {
            if (listed[i]) continue;
            FanqieChapter chapter{ids[i], ids[i]};
            auto file = storage_->open(chapterPath(book, chapter));
            if (!file) continue;
            const String title = file.readStringUntil('\n');
            if (title.length()) chapter.title = title.c_str();
            rows.push_back(std::move(chapter));
        }
        Serial.printf("Y1 FQ local index=hit chapters=%u ms=%u\n", unsigned(rows.size()), unsigned(millis() - started));
        return !rows.empty();
    }

    // One-time migration for a legacy book. Enumerating actual cached files is
    // proportional to downloaded chapters (the remote catalog may be thousands
    // of rows even when only one chapter is cached).
    auto dir = storage_->open(bookDir(book));
    for (auto file = dir.openNextFile(); file; file = dir.openNextFile()) {
        if (!cachedText(file)) continue;
        const String name = file.name();
        String id = name.substring(0, name.length() - 4);
        if (validBookId(id)) ids.emplace_back(id.c_str());
    }
    dir.close();
    if (ids.empty()) return false;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    OnlineCatalogRows<bool> listed(ids.size());
    // Keep cached chapter order from the saved directory; append orphaned
    // chapter files in numeric ID order as the legacy path did.
    readCache(*storage_, catalogPath(book), [&](FanqieChapter chapter) {
        chapter.ordinal = ++ordinal;
        const auto it = std::lower_bound(ids.begin(), ids.end(), chapter.id);
        if (it != ids.end() && *it == chapter.id) {
            listed[it - ids.begin()] = true;
            rows.push_back(std::move(chapter));
        }
        return true;
    }, [&] { ordinal = 0; rows.clear(); std::fill(listed.begin(), listed.end(), false); });
    if (total) *total = ordinal;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (listed[i]) continue;
        FanqieChapter chapter{ids[i], ids[i]};
        auto file = storage_->open(chapterPath(book, chapter));
        if (!file) continue;
        const String title = file.readStringUntil('\n');
        if (title.length()) chapter.title = title.c_str();
        rows.push_back(std::move(chapter));
    }
    if (!rows.empty() && saveChapterIndex(book, ids)) {
        Serial.printf("Y1 FQ local index=migrate chapters=%u ms=%u\n", unsigned(rows.size()), unsigned(millis() - started));
    } else {
        Serial.printf("Y1 FQ local index=scan chapters=%u ms=%u\n", unsigned(rows.size()), unsigned(millis() - started));
    }
    return !rows.empty();
}

bool FanqieClient::adjacent(const FanqieBook& book, const String& current, int direction, bool offline, FanqieChapter& target) {
    ensureCatalog(book, offline);
    const auto findCurrent = [&] {
        return std::find_if(chapters_.begin(), chapters_.end(), [&](const auto& chapter) { return chapter.id == current.c_str(); });
    };
    auto it = findCurrent();
    if (it == chapters_.end() && !offline) {
        readCatalog(book, true);
        it = findCurrent();
    }
    if (it != chapters_.end()) {
        if (direction < 0 && it != chapters_.begin()) { target = *std::prev(it); return true; }
        if (direction > 0 && std::next(it) != chapters_.end()) { target = *std::next(it); return true; }
    }
    if (chaptersOffline_) error_ = direction < 0 ? "已到已下载章节开头" : "已到已下载章节末尾";
    else error_ = direction < 0 ? "已到全书开头" : "已到目录末尾";
    return false;
}

String FanqieClient::coverPath(const FanqieBook& book) { return bookDir(book) + "/.cover.jpg"; }

namespace {
bool usableCover(fs::FS& storage, const String& path) {
    auto file = storage.open(path);
    if (!file) return false;
    ImageDimsProbe probe;
    uint8_t buffer[256];
    while (const auto n = file.read(buffer, sizeof(buffer))) {
        if (probe.write(buffer, n) != n) break;
    }
    ImageDimensions dimensions{};
    if (!probe.getDimensions(dimensions)) return false;
    if (probe.detectedFormat() != ImageDimsProbe::Format::Jpeg) return true;
    return file.size() >= 2 && file.seek(file.size() - 2) && file.read() == 0xff && file.read() == 0xd9;
}

String alternateCover(const String& url) {
    int start = url.indexOf("novel-pic/");
    if (start < 0) start = url.indexOf("novel-static/");
    if (start < 0) return {};
    int end = start;
    while (end < int(url.length()) && !strchr("~?#", url[end])) ++end;
    return "https://p6-novel.byteimg.com/" + url.substring(start, end) + "~tplv-shrink:320:0.jpeg";
}

bool downloadCover(fs::FS& storage, String url, const String& path) {
    if (url.startsWith("//")) url = "https:" + url;
    if (url.startsWith("http://")) url = "https:" + url.substring(5);
    if (!url.startsWith("https://")) return false;
    OnlineTlsClient client;
    HTTPClient http;
    client.setHandshakeTimeout(8);
    http.setConnectTimeout(8000); http.setTimeout(8000);
    if (!http.begin(client, url)) return false;
    http.setUserAgent(UserAgent);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.addHeader("Referer", String(Host) + '/');
    http.addHeader("Accept", "image/jpeg,image/png");
    if (http.GET() != HTTP_CODE_OK) { http.end(); return false; }
    const String part = path + ".part";
    File out = storage.open(part, FILE_WRITE);
    const int size = http.getSize();
    const int written = out ? http.writeToStream(&out) : -1;
    out.close(); http.end();
    if (written > 0 && (size < 0 || size == written) && usableCover(storage, part)) {
        if (storage.exists(path)) storage.remove(path);
        if (storage.rename(part, path)) return true;
    }
    storage.remove(part);
    return false;
}

String publicCover(const String& id) {
    OnlineTlsClient client;
    HTTPClient http;
    client.setHandshakeTimeout(8);
    http.setConnectTimeout(8000); http.setTimeout(8000);
    http.useHTTP10(true); // Parse the identity body directly from the stream.
    if (!http.begin(client, String(Host) + "/page/" + id)) return {};
    http.setUserAgent(UserAgent);
    http.addHeader("Accept-Encoding", "identity");
    if (http.GET() != HTTP_CODE_OK) return {};
    auto& body = http.getStream();
    const auto url = fqcover::fromPage(id.c_str(), [&](uint8_t* block, size_t capacity) -> size_t {
        const auto start = millis();
        do {
            const int n = body.read(block, capacity);
            if (n > 0) return size_t(n);
            if (!body.connected()) break;
            delay(1);
        } while (millis() - start < 8000);
        return 0;
    });
    return String(url.c_str());
}
}

bool FanqieClient::hasCover(const FanqieBook& book) const {
    return usableCover(*storage_, coverPath(book));
}

bool FanqieClient::fetchCover(const FanqieBook& book) {
    std::lock_guard<std::mutex> lock(coverMutex_);
    if (hasCover(book)) return true;
    const String path = coverPath(book);
    storage_->mkdir(bookDir(book));
    if (downloadCover(*storage_, book.cover, path)) return true;
    const String fresh = publicCover(book.id);
    if (fresh.length() && downloadCover(*storage_, fresh, path)) return true;
    const String fallback = alternateCover(fresh);
    if (fallback.length() && downloadCover(*storage_, fallback, path)) return true;
    const String alternate = alternateCover(book.cover);
    return alternate.length() && alternate != fallback && downloadCover(*storage_, alternate, path);
}

std::optional<fqprogress::Cursor> FanqieClient::localCursor(const String& path, uint32_t offset) const {
    return fqprogress::cursorAt(readCachedChapter(*storage_, path), offset);
}

std::optional<uint32_t> FanqieClient::localOffset(const String& path, fqprogress::Cursor cursor) const {
    const auto offset = fqprogress::offsetAt(readCachedChapter(*storage_, path), cursor);
    return offset ? std::optional<uint32_t>(*offset) : std::nullopt;
}

bool FanqieClient::locateProgress(const FanqieBook& book, const fqprogress::Position& device, const fqprogress::Position& cloud,
                                  FanqieChapter& local, FanqieChapter& remote) {
    // A saved chapter already carries its own title. The directory enriches a comparison;
    // it is not the source of either account position or the paragraph offsets.
    auto fromFile = [&](const std::string& id) -> FanqieChapter {
        if (id.empty()) return {};
        FanqieChapter ch{id.c_str(), ""};
        auto f = storage_->open(chapterPath(book, ch));
        if (!f || !f.size()) return {};
        String title = f.readStringUntil('\n'); title.trim(); ch.title = title.c_str();
        return ch;
    };
    local = fromFile(device.chapter);
    remote = cloud.chapter == device.chapter ? local : fromFile(cloud.chapter);
    const auto savedLocal = local, savedRemote = remote;
    auto match = [&](const FanqieChapter& ch) {
        if (ch.id == device.chapter.c_str()) local = ch;
        if (ch.id == cloud.chapter.c_str()) remote = ch;
        return true;
    };
    bool sawRow = false;
    const bool hasDirectory = readCache(*storage_, catalogPath(book), [&](const FanqieChapter& ch) {
        sawRow = true;
        return match(ch);
    }, [&] { local = savedLocal; remote = savedRemote; sawRow = false; }) && sawRow;
    if (!hasDirectory || (!cloud.chapter.empty() && remote.id.empty())) {
        FanqieCatalog rows;
        if (fetchCatalog(book, &rows)) for (const auto& ch : rows) match(ch);
    }
    Serial.printf("Y1 FQ compare catalog=%d local=%d remote=%d cloudRecord=%d\n", hasDirectory,
                  !local.id.empty(), !remote.id.empty(), !cloud.chapter.empty());
    if (local.id.empty()) { error_ = "本机章节未下载"; return false; }
    return true;
}

bool FanqieClient::progressRequest(const String& book, fqprogress::Position& result, const char* endpoint, const String& args) {
    loginRequired_ = !hasSession();
    if (loginRequired_) { error_ = "请先扫码登录番茄小说"; return false; }
    const bool reading = endpoint == MobileLookup;
    int http;
    const String body = request(String(Host) + endpoint + AppQuery, http, session_, nullptr, nullptr, &args);
    JsonDocument json(&jsonMemory), filter;
    filter["code"] = true; filter["message"] = true;
    if (reading) {
        auto fields = filter["data"][0].to<JsonObject>();
        fields["book_id"] = true; fields["item_id"] = true; fields["read_timestamp_ms"] = true;
        fields["paragraph_id"] = true; fields["paragraph_offset"] = true;
    }
    const char* label = reading ? "获取手机进度失败" : endpoint == MobileHistory ? "更新最近阅读失败" : "上传章节进度失败";
    if (http != 200 || deserializeJson(json, body, DeserializationOption::Filter(filter))) {
        loginRequired_ = http == 401;
        error_ = serviceError(label, http);
        return false;
    }
    const auto reply = reading ? fqprogress::read(json, book.c_str(), result) : fqprogress::check(json);
    loginRequired_ = reply == fqprogress::Reply::Login;
    if (reply == fqprogress::Reply::Ok) return true;
    error_ = loginRequired_ ? String("请重新扫码登录番茄小说") : serviceError(label, http, json["code"]);
    return false;
}

bool FanqieClient::readProgress(const String& book, fqprogress::Position& result) {
    JsonDocument json;
    fqprogress::addLookupBook(json, book.c_str());
    String args;
    serializeJson(json, args);
    return progressRequest(book, result, MobileLookup, args);
}

bool FanqieClient::uploadProgress(const String& book, const fqprogress::Position& local, const fqprogress::Position& expected) {
    fqprogress::Position confirmed;
    const auto read = [&](fqprogress::Position& current) {
        if (!readProgress(book, current)) return false;
        confirmed = current;
        return true;
    };
    const auto write = [&] {
        if (time(nullptr) < 1600000000) {
            configTime(0, 0, "ntp.aliyun.com", "pool.ntp.org");
            for (int i = 0; i < 40 && time(nullptr) < 1600000000; ++i) delay(150);
        }
        timeval now{};
        gettimeofday(&now, nullptr);
        if (now.tv_sec < 1600000000) { error_ = "时间未校准，请重试"; return false; }
        JsonDocument json;
        fqprogress::makeUpdate(json, book.c_str(), local, uint64_t(now.tv_sec) * 1000 + now.tv_usec / 1000);
        String args;
        serializeJson(json, args);
        return progressRequest(book, confirmed, MobileUpload, args);
    };
    const auto result = fqprogress::uploadPosition(expected, local, read, write, [] { delay(650); });
    if (result == fqprogress::Upload::Conflict) error_ = "手机进度已变化，请重新比较";
    if (result == fqprogress::Upload::Unconfirmed) error_ = "番茄未确认新进度，请重新比较";
    if (result != fqprogress::Upload::Confirmed) return false;
    JsonDocument history;
    fqprogress::makeHistory(history, book.c_str(), confirmed.timestamp);
    String args;
    serializeJson(history, args);
    if (!progressRequest(book, confirmed, MobileHistory, args)) return false;
    fqprogress::Position current;
    if (!readProgress(book, current)) return false;
    if (current.samePlace(local) && current.timestamp >= confirmed.timestamp) return true;
    error_ = "云端进度已变化，请重新比较";
    return false;
}

bool FanqieClient::fetchCatalog(const FanqieBook& book, FanqieCatalog* lookup) {
    const auto trace = [](const char* stage, size_t count) {
        Serial.printf("Y1 FQ catalog %s rows=%u internal=%u largest=%u psram=%u\n", stage,
            unsigned(count), unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
            unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)), unsigned(ESP.getFreePsram()));
    };
    trace("start", 0);
    const String path = catalogPath(book);
    fqserial::CatalogSnapshot previous;
    readCache(*storage_, path, [&](const FanqieChapter& ch){previous.note(strtoull(ch.id.c_str(), nullptr, 10), ch.newArrival); return true;},
        [&]{previous = {};});
    previous.finish();
    FanqieCatalog list;
    int http=-1, code=-1; bool parsed=false;
    auto parse = [&](auto fill){
        return walkChapters(fill, true, code, [&](FanqieChapter ch){
            list.push_back(std::move(ch));
            if (list.size() % 1000 == 0) { trace("reading", list.size()); delay(1); }
            return true;
        });
    };
    storage_->mkdir(bookDir(book));
    request(String(Host) + "/api/reader/directory/detail?bookId=" + book.id, http, session_, nullptr, nullptr, nullptr, true,
        [&](HTTPClient& response){
            if (response.header("Transfer-Encoding").equalsIgnoreCase("chunked")) {
                // Decode chunk framing with HTTPClient rather than passing it to the JSON reader.
                const String tmp = path + ".http";
                auto out = storage_->open(tmp, FILE_WRITE);
                const bool ok = out && response.writeToStream(&out) > 0;
                out.close();
                if (ok) { auto in = storage_->open(tmp); if (in) parsed = parse([&](char* p,size_t n){return in.read(reinterpret_cast<uint8_t*>(p),n);}); }
                storage_->remove(tmp);
            } else if (auto* in = response.getStreamPtr()) {
                parsed = parse([&](char* p,size_t n)->size_t {
                    const int avail = in->available();
                    return in->readBytes(p, avail > 0 ? std::min(n, size_t(avail)) : 1);
                });
            }
        });
    if (!parsed || list.empty()) { error_ = "无法读取章节目录 (HTTP " + String(http) + ", code " + String(code) + ')'; return false; }

    // Serialize one chapter at a time; batch the small writes to the SD card.
    File out = storage_->open(path + ".part", FILE_WRITE);
    auto write = [&](const char* p, size_t n){return out.write(reinterpret_cast<const uint8_t*>(p), n) == n;};
    fqcatalog::CacheWriter<decltype(write)> writer(write);
    JsonDocument doc(&jsonMemory);
    doc["title"] = book.title; doc["cover"] = book.cover;
    bool written = out && writer.begin(doc);
    for (auto& chapter : list) {
        if (!written) break;
        chapter.newArrival = previous.pending(strtoull(chapter.id.c_str(), nullptr, 10)) && cached(book, chapter) == Cache::Missing;
        doc.clear(); doc["itemId"] = chapter.id.c_str(); doc["title"] = chapter.title.c_str(); doc["isChapterLock"] = chapter.locked;
        if (chapter.order) doc["realChapterOrder"] = chapter.order;
        if (chapter.newArrival) doc["newArrival"] = true;
        written = writer.append(doc);
    }
    written = written && writer.finish(); out.close();
    if (!commitPart(path, written)) return false;
    trace("saved", list.size());
    ++bookRevision_;
    if (!lookup) {
        chapters_ = std::move(list);
        chaptersBookId_ = book.id;
        chaptersOffline_ = false;
    } else {
        *lookup = std::move(list);
        if (chaptersBookId_ == book.id) chaptersBookId_.clear();
    }
    return true;
}

String FanqieClient::chapterPath(const FanqieBook& book, const FanqieChapter& chapter) {
    return bookDir(book) + '/' + chapter.id.c_str() + ".txt";
}

FanqieClient::Cache FanqieClient::cached(const FanqieBook& book, const FanqieChapter& chapter) const {
    File file = storage_->open(chapterPath(book, chapter));
    if (!file || !file.size()) return Cache::Missing;
    uint8_t prefix[sizeof(PreviewPrefix) - 1];
    return file.read(prefix, sizeof(prefix)) == sizeof(prefix) && !std::memcmp(prefix, PreviewPrefix, sizeof(prefix)) ?
        Cache::Preview : Cache::Body;
}

FanqieClient::Download FanqieClient::download(const FanqieBook& book, const FanqieChapter& chapter) {
    error_.clear();
    if (cancelled()) return Download::Cancelled;
    const auto cache = cached(book, chapter);
    if (cache == Cache::Body) return Download::Body;
    const String path = chapterPath(book, chapter);
    std::string html;
    if (!fqapp::fetchChapter(*preferences_, book.id, chapter.id.c_str(), html, error_)) return Download::Failed;
    if (cancelled()) return Download::Cancelled;
    std::string text;
    if (parseFanqieAppContent(html.c_str(), text) != FanqieTextResult::Ok) {
        Serial.printf("Y1 FQ unrecognized chapter format: %u bytes, paragraph=%d, embeddedNul=%d\n",
                      unsigned(html.size()), html.find("<p") != html.npos, html.find('\0') != html.npos);
        error_ = "番茄返回的章节格式暂不支持";
        return Download::Failed;
    }
    const String title = chapter.title.c_str();
    text.insert(0, (title + "\n\n").c_str());
    storage_->mkdir(bookDir(book));
    if (!saveFile(path, text.data(), text.size())) return Download::Failed;
    appendChapterIndex(book, chapter.id.c_str());
    if (chaptersOffline_ && chaptersBookId_ == book.id) chaptersBookId_.clear();
    ++bookRevision_;
    return Download::Body;
}

FanqieClient::Batch FanqieClient::downloadRange(const FanqieBook& book, unsigned first, unsigned last) {
    Batch batch;
    for (unsigned i = first; i <= last && !cancelled(); ++i) {
        if (!WiFi.isConnected()) { batch.disconnected = true; break; }
        switch (download(book, chapters_[i])) {
            case Download::Cancelled: return batch;
            case Download::Body: ++batch.bodies; break;
            case Download::Preview: ++batch.previews; break;
            case Download::PreviewUnavailable: ++batch.previewUnavailable; break;
            case Download::Failed: ++batch.failed; break;
        }
        completed_.store(batch.completed());
        delay(1);
    }
    return batch;
}

bool FanqieClient::downloadUpdates(const FanqieBook& book, Batch& batch) {
    batch = {};
    pendingUpdates_.store(0);
    if (!fetchCatalog(book)) return false;
    unsigned total = 0;
    for (const auto& chapter : chapters_) if (chapter.newArrival) ++total;
    pendingUpdates_.store(total);
    for (auto& chapter : chapters_) {
        if (cancelled()) break;
        if (!chapter.newArrival) continue;
        if (!WiFi.isConnected()) { batch.disconnected = true; break; }
        switch (download(book, chapter)) {
            case Download::Body: ++batch.bodies; chapter.newArrival = false; break;
            case Download::Preview: ++batch.previews; chapter.newArrival = false; break;
            case Download::PreviewUnavailable: ++batch.previewUnavailable; break;
            case Download::Failed: ++batch.failed; break;
            case Download::Cancelled: return true;
        }
        completed_.store(batch.completed());
        delay(1);
    }
    return true;
}

bool FanqieClient::saveFile(const String& path, const char* data, size_t length) {
    const String part = path + ".part";
    File out = storage_->open(part, FILE_WRITE);
    const bool written = out && out.write(reinterpret_cast<const uint8_t*>(data), length) == length;
    out.close();
    return commitPart(path, written);
}

bool FanqieClient::commitPart(const String& path, bool written) {
    const String part = path + ".part";
    // FatFS rename does not replace an existing directory entry.
    if (written) {
        if (!storage_->exists(path)) {
            if (storage_->rename(part, path)) return true;
        } else {
            const String backup = path + ".bak";
            storage_->remove(backup);
            if (storage_->rename(path, backup)) {
                if (storage_->rename(part, path)) { storage_->remove(backup); return true; }
                storage_->rename(backup, path);
            }
        }
    }
    storage_->remove(part);
    error_ = "无法写入 TF 卡";
    return false;
}
