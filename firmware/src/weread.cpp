#include <CrossMuxImage.h>
#include "weread.h"
#include "fanqie_catalog_stream.h"
#include <CrossMuxProgress.h>
#include <memory>
#include <new>
#include <esp_heap_caps.h>
#include <cJSON.h>
#include "archive.h"
#include "screen.h"
#include "y1_board.h"
#include <fcntl.h>
#include <unistd.h>

#include <HTTPClient.h>
#include <MD5Builder.h>
#include "online_tls.h"
#include <expat.h>
#include <mbedtls/sha256.h>
#include <algorithm>
#include <errno.h>
#include <time.h>

namespace {
using WeReadTlsClient = OnlineTlsClient;

constexpr char Host[] = "https://weread.qq.com";
constexpr char UserAgent[] = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) "
    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/135.0.0.0 Safari/537.36 Edg/135.0.0.0";
constexpr char ShelfPath[] = "/WeRead/.shelf.json";
constexpr char ShelfPartPath[] = "/WeRead/.shelf.part";
constexpr uint32_t LoginWindowMs = 240000;
constexpr uint16_t LoginPollTimeoutMs = 20000;
constexpr size_t MaxImageBytes = 4 * 1024 * 1024;
constexpr size_t MaxExcerptBytes = 4096;

bool endsWithExcerptEllipsis(const String& text) {
    return text.endsWith("...") || text.endsWith("……") || text.endsWith("…");
}

String bookPath(const WeReadBook& book) { return String("/WeRead/") + book.bookId + ".txt"; }
String epubPath(const WeReadBook& book) { return String("/WeRead/") + book.bookId + ".epub"; }

String bundlePath(const String& path) {
    const int slash = path.lastIndexOf('/');
    const int dot = path.lastIndexOf('.');
    return path.substring(0, slash + 1) + "." + path.substring(slash + 1, dot) +
        (path.endsWith(".epub") ? ".epub-data" : ".data");
}

String serialRoot(const WeReadBook& book) { return "/WeRead/." + book.bookId + ".serial"; }

bool removeBundle(fs::FS& storage, const String& path) {
    if (!storage.exists(path)) return true;
    File directory = storage.open(path);
    if (!directory) return false;
    bool removed = true;
    bool dir = false;
    for (String name = directory.getNextFileName(&dir); name.length(); name = directory.getNextFileName(&dir)) {
        removed = (dir ? removeBundle(storage, name) : storage.remove(name)) && removed;
        // Give the idle task time while removing large sets of chapter files.
        delay(1);
    }
    directory.close();
    return removed && storage.rmdir(path);
}

class DownloadSink : public Stream {
public:
    DownloadSink(File& file, const WeReadClient& client, size_t limit = SIZE_MAX)
        : file_(file), client_(client), remaining_(limit) {}
    using Print::write;
    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t* bytes, size_t size) override {
        if (client_.cancelled() || size > remaining_) return 0;
        const size_t written = file_.write(bytes, size);
        remaining_ -= written;
        return written;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override { file_.flush(); }
private:
    File& file_;
    const WeReadClient& client_;
    size_t remaining_;
};

// Keep TLS and SD writes in separate phases. Small PSRAM blocks keep long
// catalogs out of internal RAM and avoid reallocating the entire response.
class CatalogSink : public Stream {
public:
    explicit CatalogSink(const WeReadClient& client) : client_(client) {}
    ~CatalogSink() override { clear(); }
    size_t written() const { return written_; }
    WeReadCatalogIssue issue() const { return issue_; }
    bool acceptsLength(int length) {
        if (length <= int(MaxBytes)) return true;
        issue_ = WeReadCatalogIssue::TooLarge;
        return false;
    }
    void onlyErrorPrefix() { prefixOnly_ = true; }
    String prefix() const {
        if (prefixOnly_) return String(errorPrefix_, prefixUsed_);
        return head_ ? String(reinterpret_cast<const char*>(head_->bytes), std::min(head_->used, sizeof(errorPrefix_))) : String();
    }
    void clear() {
        while (head_) {
            Block* next = head_->next;
            heap_caps_free(head_);
            head_ = next;
        }
        tail_ = nullptr;
        written_ = 0;
    }
    using Print::write;
    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t* bytes, size_t size) override {
        if (client_.cancelled() || issue_ != WeReadCatalogIssue::None) return 0;
        if (prefixOnly_) {
            const size_t accepted = std::min(size, sizeof(errorPrefix_) - prefixUsed_);
            memcpy(errorPrefix_ + prefixUsed_, bytes, accepted);
            prefixUsed_ += accepted;
            return accepted;
        }
        if (size > MaxBytes - written_) {
            issue_ = WeReadCatalogIssue::TooLarge;
            return 0;
        }
        size_t accepted = 0;
        while (accepted < size) {
            if (!tail_ || tail_->used == BlockBytes) {
                auto* next = static_cast<Block*>(heap_caps_malloc(sizeof(Block), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (!next) {
                    issue_ = WeReadCatalogIssue::NoMemory;
                    break;
                }
                next->next = nullptr;
                next->used = 0;
                if (tail_) tail_->next = next;
                else head_ = next;
                tail_ = next;
            }
            const size_t n = std::min(size - accepted, BlockBytes - tail_->used);
            memcpy(tail_->bytes + tail_->used, bytes + accepted, n);
            tail_->used += n;
            accepted += n;
            written_ += n;
        }
        return accepted;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    bool persist(const String& path) const {
        const String mounted = String(y1hw::SdMountPath) + path;
        const int fd = ::open(mounted.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) {
            Serial.printf("Y1 WR catalog storage open errno=%d\n", errno);
            return false;
        }
        int writeError = 0;
        for (auto* block = head_; block && !client_.cancelled(); block = block->next) {
            const ssize_t count = ::write(fd, block->bytes, block->used);
            if (count != ssize_t(block->used)) { writeError = count < 0 ? errno : EIO; break; }
        }
        const int syncError = !writeError && !client_.cancelled() && ::fsync(fd) != 0 ? errno : 0;
        const int closeError = ::close(fd) != 0 ? errno : 0;
        Serial.printf("Y1 WR catalog file write_errno=%d sync_errno=%d close_errno=%d\n", writeError, syncError, closeError);
        return !writeError && !syncError && !closeError && !client_.cancelled();
    }
private:
    static constexpr size_t BlockBytes = 8192;
    static constexpr size_t MaxBytes = 2 * 1024 * 1024;
    struct Block { Block* next; size_t used; uint8_t bytes[BlockBytes]; };
    const WeReadClient& client_;
    Block* head_ = nullptr;
    Block* tail_ = nullptr;
    size_t written_ = 0;
    WeReadCatalogIssue issue_ = WeReadCatalogIssue::None;
    bool prefixOnly_ = false;
    size_t prefixUsed_ = 0;
    char errorPrefix_[512];
};

String jsonStringAt(const String& json, size_t& at) {
    String value;
    if (at >= json.length() || json[at] != '"') return value;
    ++at;
    while (at < json.length()) {
        const char c = json[at++];
        if (c == '"') break;
        if (c != '\\' || at >= json.length()) {
            value += c;
            continue;
        }
        const char escaped = json[at++];
        if (escaped == 'u' && at + 4 <= json.length()) {
            uint32_t codepoint = 0;
            for (int i = 0; i < 4; ++i) {
                const char digit = json[at++];
                codepoint = codepoint * 16 + (digit >= '0' && digit <= '9' ? digit - '0' :
                    digit >= 'a' && digit <= 'f' ? digit - 'a' + 10 : digit - 'A' + 10);
            }
            if (codepoint < 0x80) value += char(codepoint);
            else if (codepoint < 0x800) {
                value += char(0xC0 | (codepoint >> 6));
                value += char(0x80 | (codepoint & 0x3F));
            } else {
                value += char(0xE0 | (codepoint >> 12));
                value += char(0x80 | ((codepoint >> 6) & 0x3F));
                value += char(0x80 | (codepoint & 0x3F));
            }
            continue;
        }
        switch (escaped) {
            case 'n': value += '\n'; break;
            case 'r': value += '\r'; break;
            case 't': value += '\t'; break;
            default: value += escaped; break;
        }
    }
    return value;
}

int fieldOffset(const String& object, const char* name) {
    const String key = String('"') + name + '"';
    const int found = object.indexOf(key);
    if (found < 0) return -1;
    int at = object.indexOf(':', found + key.length());
    if (at < 0) return -1;
    ++at;
    while (at < object.length() && isspace(static_cast<unsigned char>(object[at]))) ++at;
    return at;
}

String stringField(const String& object, const char* name) {
    const int start = fieldOffset(object, name);
    if (start < 0) return String();
    size_t at = start;
    return jsonStringAt(object, at);
}

String tokenField(const String& object, const char* name) {
    const int start = fieldOffset(object, name);
    if (start < 0) return String();
    size_t at = start;
    if (at >= object.length() || object[at] != '"') return String();
    ++at;
    String value;
    while (at < object.length()) {
        const char c = object[at++];
        if (c == '"') return value;
        if (c == '\\' && at < object.length()) {
            const char escaped = object[at++];
            value += escaped;
        } else value += c;
    }
    return String();
}

class ReaderPageSink : public Stream {
public:
    explicit ReaderPageSink(const WeReadClient& operation, bool captureProgress = false)
        : operation_(operation), captureProgress_(captureProgress) {}
    using Print::write;
    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t* data, size_t size) override {
        if (operation_.cancelled()) return 0;
        for (size_t i = 0; i < size && prefix_.length() < 256; ++i) prefix_ += char(data[i]);
        if (parametersReady()) return size;
        for (size_t scanned = 0; scanned < size;) {
            const size_t count = min(size - scanned, size_t(1024));
            if (!window_.concat(reinterpret_cast<const char*>(data + scanned), count)) return 0;
            if (parameter_.isEmpty()) parameter_ = tokenField(window_, "psvts");
            if (captureProgress_) {
                if (progressCode_.isEmpty()) progressCode_ = tokenField(window_, "pclts");
                if (progressToken_.isEmpty()) progressToken_ = tokenField(window_, "token");
            }
            scanned += count;
            if (parametersReady()) break;
            if (window_.length() > 256) window_.remove(0, window_.length() - 256);
        }
        return size;
    }
    const String& parameter() const { return parameter_; }
    const String& progressCode() const { return progressCode_; }
    const String& progressToken() const { return progressToken_; }
    const String& prefix() const { return prefix_; }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}

private:
    bool parametersReady() const {
        return !parameter_.isEmpty() && (!captureProgress_ || (!progressCode_.isEmpty() && !progressToken_.isEmpty()));
    }

    const WeReadClient& operation_;
    const bool captureProgress_;
    String parameter_;
    String progressCode_;
    String progressToken_;
    String prefix_;
    String window_;
};

String idField(const String& object, const char* name) {
    const int start = fieldOffset(object, name);
    if (start < 0) return String();
    size_t at = start;
    if (object[at] == '"') return jsonStringAt(object, at);
    while (at < object.length() && object[at] >= '0' && object[at] <= '9') ++at;
    return object.substring(start, at);
}

bool boolField(const String& object, const char* name) {
    const int at = fieldOffset(object, name);
    return at >= 0 && (object.startsWith("true", at) || object.startsWith("1", at) ||
                       object.startsWith("\"true\"", at) || object.startsWith("\"1\"", at));
}

uint32_t numberField(const String& object, const char* name) {
    const String key = String('"') + name + '"';
    int at = object.indexOf(key);
    if (at < 0) return 0;
    at = object.indexOf(':', at + key.length());
    if (at < 0) return 0;
    return strtoul(object.c_str() + at + 1, nullptr, 10);
}

bool onlyTrialAccess(const String& info) {
    // WeRead's paid-member books can offer a free chapter range to other readers.
    constexpr uint32_t FreeOrMember = (1U << 5) | (1U << 6) | (1U << 12);
    return idField(info, "paid") == "0" && !boolField(info, "free") &&
        numberField(info, "payingStatus") == 2 && !(numberField(info, "payType") & FreeOrMember) &&
        numberField(info, "maxFreeChapter") > 0;
}

String cookieHeader(const String& vid, const String& skey, const String& refreshToken) {
    String cookie = String("wr_vid=") + vid + "; wr_skey=" + skey;
    if (refreshToken.length()) cookie += String("; wr_rt=") + refreshToken;
    return cookie;
}

String md5Hex(const uint8_t* data, size_t length) {
    MD5Builder md5;
    md5.begin();
    md5.add(const_cast<uint8_t*>(data), static_cast<uint16_t>(length));
    md5.calculate();
    return md5.toString();
}

String encodeId(const String& value) {
    const String digest = md5Hex(reinterpret_cast<const uint8_t*>(value.c_str()), value.length());
    String encoded = digest.substring(0, 3);
    bool numeric = value.length() != 0;
    for (size_t i = 0; i < value.length(); ++i) numeric &= value[i] >= '0' && value[i] <= '9';
    encoded += numeric ? "32" : "42";
    encoded += digest.substring(30, 32);
    if (numeric) {
        for (size_t offset = 0; offset < value.length(); offset += 9) {
            if (offset) encoded += 'g';
            const String part = value.substring(offset, min(offset + 9, value.length()));
            char chunk[16];
            const int count = snprintf(chunk, sizeof(chunk), "%x", static_cast<unsigned>(strtoul(part.c_str(), nullptr, 10)));
            char lengthHex[3];
            snprintf(lengthHex, sizeof(lengthHex), "%02x", count);
            encoded += lengthHex;
            encoded += chunk;
        }
    } else {
        String bytes;
        for (size_t i = 0; i < value.length(); ++i) {
            char byteHex[3];
            snprintf(byteHex, sizeof(byteHex), "%x", static_cast<uint8_t>(value[i]));
            bytes += byteHex;
        }
        char lengthHex[3];
        snprintf(lengthHex, sizeof(lengthHex), "%02x", bytes.length());
        encoded += lengthHex;
        encoded += bytes;
    }
    while (encoded.length() < 20) encoded += digest.substring(0, min(20 - encoded.length(), digest.length()));
    return encoded + md5Hex(reinterpret_cast<const uint8_t*>(encoded.c_str()), encoded.length()).substring(0, 3);
}

String signQuery(const String& query) {
    const size_t length = query.length();
    int64_t a = 0x15051505;
    int64_t b = a;
    size_t i = length;
    while (i > 1) {
        const auto current = static_cast<uint8_t>(query[i - 1]);
        const auto previous = static_cast<uint8_t>(query[i - 2]);
        a = (a ^ (static_cast<int64_t>(current) << ((length - i + 1) % 30))) & 0x7fffffff;
        b = (b ^ (static_cast<int64_t>(previous) << ((i - 1) % 30))) & 0x7fffffff;
        i -= 2;
    }
    char result[24];
    snprintf(result, sizeof(result), "%llx", static_cast<unsigned long long>(a + b));
    return result;
}

String urlEncode(const String& value) {
    static const char hex[] = "0123456789ABCDEF";
    String result;
    for (size_t i = 0; i < value.length(); ++i) {
        const uint8_t c = value[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') result += char(c);
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}

String jsonEscape(const String& value) {
    String result;
    result.reserve(value.length() + 8);
    for (size_t i = 0; i < value.length(); ++i) {
        const char c = value[i];
        switch (c) {
            case '\\': result += "\\\\"; break;
            case '"': result += "\\\""; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default: result += c; break;
        }
    }
    return result;
}

String contentBody(const String& bookId, const String& chapterUid, const String& psvts) {
    const uint32_t now = static_cast<uint32_t>(time(nullptr));
    if (now < 1600000000) return String();
    const String encodedBook = encodeId(bookId);
    const String encodedChapter = encodeId(chapterUid);
    uint32_t timestamp = now;
    String timestampText = String(timestamp);
    String encodedTimestamp = encodeId(timestampText);
    if (encodedTimestamp == psvts) {
        timestampText = String(++timestamp);
        encodedTimestamp = encodeId(timestampText);
    }
    const uint32_t randomValue = static_cast<uint32_t>(random(0, 10000));
    const uint32_t requestRandom = randomValue * randomValue;
    const String query = String("b=") + encodedBook + "&c=" + encodedChapter + "&ct=" + timestamp +
        "&pc=" + encodedTimestamp + "&prevChapter=false&ps=" + urlEncode(psvts) + "&r=" + requestRandom + "&sc=1&st=0";
    const String signature = signQuery(query);
    return String("{\"b\":\"") + encodedBook + "\",\"c\":\"" + encodedChapter + "\",\"r\":" +
        requestRandom + ",\"ct\":" + timestamp + ",\"ps\":\"" + psvts + "\",\"pc\":\"" +
        encodedTimestamp + "\",\"sc\":1,\"prevChapter\":\"false\",\"st\":0,\"s\":\"" + signature + "\"}";
}

String sha256Hex(const String& value) {
    uint8_t digest[32] = {};
    if (mbedtls_sha256_ret(reinterpret_cast<const unsigned char*>(value.c_str()), value.length(), digest, 0) != 0) {
        return String();
    }
    String result;
    result.reserve(64);
    for (const auto byte : digest) {
        char hex[3] = {};
        snprintf(hex, sizeof(hex), "%02x", byte);
        result += hex;
    }
    return result;
}

String webAppId() {
    String prefix;
    const char* cursor = UserAgent;
    while (*cursor && prefix.length() < 12) {
        while (*cursor == ' ') ++cursor;
        const char* start = cursor;
        while (*cursor && *cursor != ' ') ++cursor;
        if (cursor == start) break;
        prefix += char('0' + ((cursor - start) % 10));
    }
    uint32_t hash = 0;
    for (const auto* p = reinterpret_cast<const uint8_t*>(UserAgent); *p; ++p) hash = (131U * hash + *p) & 0x7fffffffU;
    return String("wb") + prefix + "h" + hash;
}

String tocPathFor(fs::FS& storage, const String& path) {
    const String bundled = WeReadClient::cacheFile(storage, path, "toc");
    return bundled.isEmpty() ? path.substring(0, path.lastIndexOf('.')) + ".toc" : bundled;
}

struct ProgressMapRecord {
    uint32_t spineIndex = 0;
    uint32_t nativeOffset = 0;
    uint32_t textOffset = 0;
};

bool readProgressMapRecord(File& file, ProgressMapRecord& record) {
    while (file.available()) {
        const String line = file.readStringUntil('\n');
        const int first = line.indexOf('\t');
        const int second = line.indexOf('\t', first + 1);
        if (first <= 0 || second <= first) continue;
        record.spineIndex = strtoul(line.c_str(), nullptr, 10);
        record.nativeOffset = strtoul(line.c_str() + first + 1, nullptr, 10);
        record.textOffset = strtoul(line.c_str() + second + 1, nullptr, 10);
        return true;
    }
    return false;
}

bool countProgressTextUnits(File& text, uint32_t start, uint32_t end, uint32_t& units) {
    if (end < start || !text.seek(start)) return false;
    units = 0;
    while (text.position() < end) {
        const int byte = text.read();
        if (byte < 0) return false;
        if (byte != '\f' && (byte & 0xC0) != 0x80) units += byte >= 0xF0 ? 2 : 1;
    }
    return true;
}

bool mapVisibleProgressToNative(fs::FS& storage, const String& path, uint32_t spineIndex,
                                uint32_t visibleOffset, uint32_t& nativeOffset) {
    File map = storage.open(WeReadClient::cacheFile(storage, path, "progress.map"));
    File text = storage.open(WeReadClient::textPath(storage, path));
    if (!map || !text) return false;
    ProgressMapRecord record, previous;
    bool found = false;
    while (readProgressMapRecord(map, record)) {
        if (record.spineIndex != spineIndex) continue;
        if (record.textOffset > visibleOffset) break;
        previous = record;
        found = true;
    }
    if (!found) return false;
    uint32_t units = 0;
    if (!countProgressTextUnits(text, previous.textOffset, visibleOffset, units)) return false;
    nativeOffset = previous.nativeOffset + units;
    return true;
}

bool mapNativeProgressToVisible(fs::FS& storage, const String& path, uint32_t spineIndex,
                               uint32_t nativeOffset, uint32_t chapterStart, uint32_t chapterEnd,
                               uint32_t& visibleOffset) {
    File map = storage.open(WeReadClient::cacheFile(storage, path, "progress.map"));
    File text = storage.open(WeReadClient::textPath(storage, path));
    if (!map || !text) return false;
    ProgressMapRecord record, previous, next;
    bool found = false, hasNext = false;
    while (readProgressMapRecord(map, record)) {
        if (record.spineIndex != spineIndex) continue;
        if (record.nativeOffset > nativeOffset) {
            next = record;
            hasNext = true;
            break;
        }
        previous = record;
        found = true;
    }
    if (!found) {
        if (!hasNext) return false;
        visibleOffset = next.textOffset;
        return true;
    }
    if (previous.nativeOffset == nativeOffset) {
        visibleOffset = previous.textOffset;
        return true;
    }

    const uint32_t scanEnd = hasNext ? next.textOffset : chapterEnd;
    if (!text.seek(previous.textOffset)) return false;
    uint32_t remaining = nativeOffset - previous.nativeOffset;
    while (text.position() < scanEnd) {
        const uint32_t at = text.position();
        const int byte = text.read();
        if (byte < 0) return false;
        if (byte == '\f' || (byte & 0xC0) == 0x80) continue;
        const uint32_t width = byte >= 0xF0 ? 2 : 1;
        if (remaining < width) {
            visibleOffset = at;
            return true;
        }
        remaining -= width;
    }
    visibleOffset = hasNext ? next.textOffset : (chapterEnd > chapterStart ? chapterEnd - 1 : chapterStart);
    return true;
}

struct ChapterWords {
    uint32_t count = 0;
    uint64_t before = 0, total = 0;
};
ChapterWords chapterWords(fs::FS& storage, const String& path, const String& chapterId);

bool readProgressToc(fs::FS& storage, const String& path, uint32_t offset, WeReadPosition& position, bool idOnly = false) {
    File toc = storage.open(tocPathFor(storage, path));
    File text = storage.open(WeReadClient::textPath(storage, path));
    if (!toc || !text) return false;
    const bool bundled = !WeReadClient::cacheFile(storage, path, "toc").isEmpty();
    uint32_t start = 0, end = 0, index = 0;
    while (toc.available()) {
        const String line = toc.readStringUntil('\n');
        const int first = line.indexOf('\t');
        const int second = line.indexOf('\t', first + 1);
        const int third = line.indexOf('\t', second + 1);
        if (first <= 0 || second <= first || third <= second) continue;
        const int fourth = bundled ? line.indexOf('\t', third + 1) : -1;
        const int fifth = fourth > third ? line.indexOf('\t', fourth + 1) : -1;
        start = strtoul(line.c_str() + first + 1, nullptr, 10);
        end = strtoul(line.c_str() + second + 1, nullptr, 10);
        if (offset < start) break;
        if (offset >= end) { ++index; continue; }
        position.chapterId = line.substring(0, first);
        if (idOnly) return true;
        position.index = fourth > third ? strtoul(line.c_str() + third + 1, nullptr, 10) : index;
        position.spineIndex = fifth > fourth ? strtoul(line.c_str() + fourth + 1, nullptr, 10) : position.index;
        position.title = line.substring((fifth > fourth ? fifth : fourth > third ? fourth : third) + 1);
        break;
    }
    if (position.chapterId.isEmpty() || !text.seek(start)) return false;
    position.offset = 0;
    if (mapVisibleProgressToNative(storage, path, position.spineIndex, offset, position.offset)) return true;
    uint8_t buffer[1024];
    uint32_t remaining = min(offset, end) > start ? min(offset, end) - start : 0;
    while (remaining) {
        const size_t count = text.read(buffer, min(size_t(remaining), sizeof(buffer)));
        if (!count) return false;
        for (size_t i = 0; i < count; ++i) {
            const uint8_t byte = buffer[i];
            if (byte != '\f' && (byte & 0xC0) != 0x80) ++position.offset;
        }
        remaining -= count;
    }
    const auto words = chapterWords(storage, path, position.chapterId);
    if (words.count) {
        position.offset = min(position.offset, words.count);
        position.percent = (words.before + position.offset) * 100 / words.total;
    }
    return true;
}

bool mapProgressToc(fs::FS& storage, const String& path, const String& chapterUid,
                    uint32_t chapterOffset, uint32_t& offset) {
    File toc = storage.open(tocPathFor(storage, path));
    File text = storage.open(WeReadClient::textPath(storage, path));
    if (!toc || !text) return false;
    const bool bundled = !WeReadClient::cacheFile(storage, path, "toc").isEmpty();
    while (toc.available()) {
        const String line = toc.readStringUntil('\n');
        const int first = line.indexOf('\t');
        const int second = line.indexOf('\t', first + 1);
        const int third = line.indexOf('\t', second + 1);
        const int fourth = bundled && third > second ? line.indexOf('\t', third + 1) : -1;
        const int fifth = fourth > third ? line.indexOf('\t', fourth + 1) : -1;
        if (first <= 0 || second <= first || line.substring(0, first) != chapterUid) continue;
        const uint32_t start = strtoul(line.c_str() + first + 1, nullptr, 10);
        const uint32_t end = strtoul(line.c_str() + second + 1, nullptr, 10);
        const uint32_t spineIndex = fifth > fourth ? strtoul(line.c_str() + fourth + 1, nullptr, 10) :
            (fourth > third ? strtoul(line.c_str() + third + 1, nullptr, 10) : 0);
        if (mapNativeProgressToVisible(storage, path, spineIndex, chapterOffset, start, end, offset)) return true;
        const auto words = chapterWords(storage, path, chapterUid);
        if (words.count && end > start) {
            // CrossMux places an unmarked chapter by its fraction of the catalog word count.
            offset = start + uint64_t(end - start - 1) * min(chapterOffset, words.count) / words.count;
            return true;
        }
        if (!text.seek(start)) return false;
        while (text.position() < end) {
            const uint32_t at = text.position();
            const int byte = text.read();
            if (byte < 0) return false;
            if (byte == '\f' || (byte & 0xC0) == 0x80) continue;
            if (!chapterOffset) { offset = at; return true; }
            --chapterOffset;
        }
        offset = end ? end - 1 : start;
        return true;
    }
    return false;
}

int base64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

}

void WeReadClient::begin(Preferences& preferences, fs::FS& storage) {
    preferences_ = &preferences;
    storage_ = &storage;
    vid_ = preferences.getString("wrVid", "");
    shelfOwner_ = preferences.getString("wrOwner", vid_);
    skey_ = preferences.getString("wrSkey", "");
    refreshToken_ = preferences.getString("wrRt", "");
    if (storage.exists(ShelfPath)) {
        File file = storage.open(ShelfPath, FILE_READ);
        if (file) {
            String json = file.readString();
            file.close();
            readShelf(json);
        }
    }
}

namespace {
long responseError(const String& response) {
    for (const char* field : {"errCode", "errcode"}) {
        const int at = fieldOffset(response, field);
        if (at < 0) continue;
        const char* value = response.c_str() + at;
        if (*value == '"') ++value;
        const long error = strtol(value, nullptr, 10);
        if (error) return error;
    }
    return 0;
}

bool requiresLogin(int status, const String& response, bool chapter = false) {
    if (status == 401 || (!chapter && status == 403)) return true;
    const long error = responseError(response);
    return error == -2010 || error == -2012;
}

bool progressLoginDenied(int status, const String& response) {
    if (requiresLogin(status, response) || responseError(response) == -2013) return true;
    const String reason = stringField(response, "errMsg");
    return reason.indexOf("重新登录") >= 0 || reason.indexOf("未登录") >= 0 || reason.indexOf("登录已过期") >= 0;
}

bool progressRedirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

String requestWeRead(const char* method, const String& path, const String& body,
                     const String& cookie, uint16_t timeout, int& code, const String& referer = String(),
                     String* refreshToken = nullptr, Preferences* preferences = nullptr, String* skey = nullptr,
                     WeReadTlsClient* session = nullptr, HTTPClient* sessionHttp = nullptr,
                     ReaderPageSink* readerPage = nullptr, CatalogSink* catalogSink = nullptr) {
    WeReadTlsClient owned;
    auto& client = session ? *session : owned;
    HTTPClient ownedHttp;
    auto& http = sessionHttp ? *sessionHttp : ownedHttp;
    client.setHandshakeTimeout(8);
    http.setConnectTimeout(8000);
    http.setTimeout(timeout);
    http.setReuse(session != nullptr);
    const char* responseHeaders[] = {"Set-Cookie"};
    http.collectHeaders(responseHeaders, 1);
    code = 0;
    if (!http.begin(client, String(Host) + path)) return String();
    http.setUserAgent(UserAgent);
    http.addHeader("Accept", "application/json, text/plain, */*");
    http.addHeader("Origin", Host);
    http.addHeader("Referer", referer.length() ? referer : String(Host) + "/");
    if (cookie.length()) http.addHeader("Cookie", cookie);
    if (strcmp(method, "POST") == 0) {
        http.addHeader("Content-Type", "application/json;charset=UTF-8");
        code = http.POST(body);
    } else code = http.GET();
    const String setCookie = http.header("Set-Cookie");
    const auto updateCookie = [&](const char* name, const char* key, String* value) {
        const int at = setCookie.indexOf(name);
        if (at < 0 || !value) return;
        const int start = at + strlen(name);
        int end = start;
        while (end < int(setCookie.length()) && setCookie[end] != ';' && setCookie[end] != ',') ++end;
        if (end == start) return;
        const String cookieValue = setCookie.substring(start, end);
        if (*value == cookieValue) return;
        *value = cookieValue;
        if (preferences) preferences->putString(key, *value);
    };
    updateCookie("wr_rt=", "wrRt", refreshToken);
    updateCookie("wr_skey=", "wrSkey", skey);
    String response;
    if (catalogSink) {
        const int expected = http.getSize();
        int received = 0;
        if (code == 200 && catalogSink->acceptsLength(expected)) received = http.writeToStream(catalogSink);
        else if (code >= 400 && code != 401 && code != 403) {
            // Only the error prefix is needed, not an unbounded HTTP error body.
            catalogSink->onlyErrorPrefix();
            http.writeToStream(catalogSink);
        }
        Serial.printf("Y1 WR catalog stream http=%d expected=%d received=%d\n", code, expected, received);
        if (code == 200 && (received <= 0 || (expected >= 0 && received != expected))) code = -1;
        response = catalogSink->prefix();
    } else if (readerPage && code == 200) {
        const int received = http.writeToStream(readerPage);
        if (received < 0) http.setReuse(false);
        Serial.printf("Y1 WeRead reader HTTP=%d received=%d token=%d\n", code, received, !readerPage->parameter().isEmpty());
        response = readerPage->prefix();
    } else if (code >= 200) response = http.getString();
    http.end();
    return response;
}
}

void WeReadClient::invalidateSession() {
    sessionExpired_ = true;
    vid_.clear();
    skey_.clear();
    refreshToken_.clear();
    preferences_->remove("wrVid");
    preferences_->remove("wrSkey");
    preferences_->remove("wrRt");
    status_ = "登录已过期，请重新扫码";
}

bool WeReadClient::renewProgressSession() {
    if (refreshToken_.isEmpty()) {
        invalidateSession();
        return false;
    }
    int code = 0;
    const String response = requestWeRead("POST", "/web/login/renewal",
        "{\"rq\":\"%2Fweb%2Fbook%2Fread\",\"ql\":false}",
        cookieHeader(vid_, skey_, refreshToken_), 15000, code, String(), &refreshToken_, preferences_, &skey_);
    if (code == 200 && boolField(response, "succeed")) return true;
    if (requiresLogin(code, response) || responseError(response) == -2013 ||
        (code == 200 && fieldOffset(response, "succeed") >= 0))
        invalidateSession();
    return false;
}

bool WeReadClient::startLogin() {
    if (!WiFi.isConnected()) {
        status_ = "请先连接 Wi-Fi";
        state_ = State::Failed;
        return false;
    }
    if (state_ == State::Login && millis() - loginStarted_ < LoginWindowMs) return true;
    status_ = "正在获取登录二维码";
    int code = 0;
    const String json = requestWeRead("GET", "/api/auth/getLoginUid", String(), String(), 12000, code);
    uid_ = stringField(json, "uid");
    if (uid_.isEmpty()) {
        state_ = State::Failed;
        status_ = "获取二维码失败，请重试";
        return false;
    }
    qrUrl_ = String("https://weread.qq.com/web/confirm?uid=") + uid_;
    state_ = State::Login;
    loginStarted_ = millis();
    pollAt_ = loginStarted_ + 2000;
    status_ = "请用微信扫描二维码并确认登录";
    return true;
}

bool WeReadClient::clearShelf() {
    for (const char* path : {ShelfPartPath, ShelfPath}) {
        if (storage_->exists(path) && !storage_->remove(path)) return false;
    }
    books_.clear();
    return true;
}

bool WeReadClient::logout() {
    invalidateSession();
    cancelLogin();
    shelfOwner_.clear();
    preferences_->remove("wrOwner");
    return clearShelf();
}

String WeReadClient::pendingPath(const String& path) const {
    if (shelfOwner_.isEmpty() || !path.startsWith("/WeRead/")) return {};
    const String name = path.substring(path.lastIndexOf('/') + 1);
    if (name.isEmpty() || name.indexOf('/') >= 0) return {};
    return "/WeRead/.progress-" + shelfOwner_ + "/" + name;
}

void WeReadClient::pendingFiles(std::vector<String>& paths) const {
    if (!storage_ || !hasSession()) return;
    const String path = "/WeRead/.progress-" + shelfOwner_;
    File directory = storage_->open(path);
    if (!directory || !directory.isDirectory()) return;
    for (File entry = directory.openNextFile(); entry; entry = directory.openNextFile()) {
        if (!entry.isDirectory()) paths.emplace_back(entry.path());
    }
}

void WeReadClient::pollLogin(void* context) {
    auto& client = *static_cast<WeReadClient*>(context);
    {
        client.pollRefreshToken_.clear();
        const String path = String("/api/auth/getLoginInfo?uid=") + client.pollUid_ + "&otp=";
        client.pollResponse_ = requestWeRead("GET", path, String(), String(), LoginPollTimeoutMs,
                                              client.pollHttpCode_, String(), &client.pollRefreshToken_);
    }
    Serial.printf("Y1 WeRead login poll HTTP=%d bytes=%u\n", client.pollHttpCode_, client.pollResponse_.length());
    client.pollDone_.store(true);
    vTaskDelete(nullptr);
}

void WeReadClient::tick() {
    if (state_ != State::Login) return;
    if (millis() - loginStarted_ >= LoginWindowMs) {
        expireLogin();
        return;
    }
    if (!pollDone_.load()) return;
    if (pollUid_.isEmpty()) {
        if (int32_t(millis() - pollAt_) < 0) return;
        pollAt_ = millis() + 2000;
        pollUid_ = uid_;
        pollDone_.store(false);
        if (xTaskCreate(pollLogin, "weread-login", 8192, this, 1, nullptr) != pdPASS) {
            pollUid_.clear();
            pollDone_.store(true);
            status_ = "无法检查登录状态，正在重试";
        }
        return;
    }
    const bool current = pollUid_ == uid_;
    pollUid_.clear();
    String json = std::move(pollResponse_);
    if (!current) return;
    pollAt_ = millis() + 2000;
    if (requiresLogin(pollHttpCode_, json)) {
        expireLogin();
        return;
    }
    if (json.isEmpty()) {
        if (pollHttpCode_ != HTTPC_ERROR_READ_TIMEOUT || !WiFi.isConnected())
            status_ = "网络暂时不可用，正在重试";
        return;
    }
    if (pollHttpCode_ != 200 || !boolField(json, "succeed")) {
        const String logicCode = stringField(json, "logicCode");
        if (pollHttpCode_ == 200 && !logicCode.isEmpty() && logicCode != "LOGIN_TIMEOUT") {
            expireLogin();
            return;
        }
        if (logicCode == "LOGIN_TIMEOUT" || fieldOffset(json, "succeed") >= 0)
            status_ = "请用微信扫描二维码并确认登录";
        else status_ = "无法检查登录状态，正在重试";
        return;
    }
    String vid = idField(json, "webLoginVid");
    if (vid.isEmpty()) vid = idField(json, "vid");
    if (vid.isEmpty()) vid = idField(json, "userVid");
    if (vid.isEmpty()) vid = idField(json, "user_vid");
    String token = stringField(json, "accessToken");
    Serial.printf("Y1 WeRead login confirmed vid=%d token=%d\n", !vid.isEmpty(), !token.isEmpty());
    if (vid.isEmpty() || token.isEmpty()) {
        status_ = "登录响应不完整，请重新扫码";
        state_ = State::Failed;
        return;
    }
    if (vid != shelfOwner_ && !clearShelf()) {
        expireLogin("无法清理旧书架，请重试");
        return;
    }
    if (vid != shelfOwner_ && !preferences_->putString("wrOwner", vid)) {
        expireLogin("无法保存登录，请重试");
        return;
    }
    shelfOwner_ = vid;
    if (!preferences_->putString("wrVid", vid) || !preferences_->putString("wrSkey", token)) {
        invalidateSession();
        status_ = "无法保存登录，请重试";
        state_ = State::Failed;
        return;
    }
    vid_ = std::move(vid);
    skey_ = std::move(token);
    refreshToken_ = std::move(pollRefreshToken_);
    if (refreshToken_.isEmpty()) preferences_->remove("wrRt");
    else preferences_->putString("wrRt", refreshToken_);
    cancelLogin();
    state_ = State::Ready;
}

void WeReadClient::cancelLogin() {
    uid_.clear();
    qrUrl_.clear();
    status_.clear();
    state_ = State::Idle;
}

void WeReadClient::expireLogin(const char* reason) {
    cancelLogin();
    status_ = reason;
    state_ = State::Failed;
}

bool WeReadClient::syncShelf() {
    if (!hasSession()) return false;
    status_ = "正在同步微信读书书架";
    int code = 0;
    String json = requestWeRead("GET", "/web/shelf/sync", String(), cookieHeader(vid_, skey_, refreshToken_),
                                20000, code, String(), &refreshToken_, preferences_, &skey_);
    if (requiresLogin(code, json)) {
        invalidateSession();
        return false;
    }
    Serial.printf("Y1 WeRead shelf response bytes=%u\n", json.length());
    const bool parsed = code == 200 && !json.isEmpty() && readShelf(json);
    const bool saved = parsed && saveShelf(json);
    if (saved) {
        for (const auto& book : books_) if (book.trialOnly) markLegacyPreview(book);
    }
    Serial.printf("Y1 WeRead shelf HTTP=%d books=%u parsed=%d saved=%d\n", code, books_.size(), parsed, saved);
    if (!saved) {
        status_ = "书架同步失败，请检查网络后重试";
        return false;
    }
    status_ = String("书架已同步，共 ") + books_.size() + " 本";
    return true;
}

bool WeReadClient::readShelf(const String& json) {
    std::vector<WeReadBook> parsed;
    int at = fieldOffset(json, "books");
    if (at < 0 || json[at] != '[') return false;
    unsigned received = 0;
    bool complete = false;
    while (++at < json.length()) {
        if (json[at] == ']') {
            complete = true;
            break;
        }
        if (json[at] != '{') continue;
        int end = at + 1;
        bool quoted = false;
        bool escaped = false;
        int depth = 1;
        for (; end < json.length() && depth; ++end) {
            const char c = json[end];
            if (quoted) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') quoted = false;
            } else if (c == '"') quoted = true;
            else if (c == '{') ++depth;
            else if (c == '}') --depth;
        }
        if (depth) break;
        ++received;
        const String object = json.substring(at, end);
        WeReadBook book;
        book.bookId = idField(object, "bookId");
        book.title = stringField(object, "title");
        book.author = stringField(object, "author");
        book.cover = stringField(object, "cover");
        book.readUpdateTime = numberField(object, "readUpdateTime");
        book.trialOnly = onlyTrialAccess(object);
        if (book.bookId.length()) {
            if (book.title.isEmpty()) book.title = book.bookId;
            parsed.push_back(std::move(book));
        }
        at = end - 1;
    }
    Serial.printf("Y1 WeRead shelf body=%u objects=%u parsed=%u complete=%d\n",
                  json.length(), received, parsed.size(), complete);
    if (!complete || (received && parsed.empty())) return false;
    std::stable_sort(parsed.begin(), parsed.end(), [](const WeReadBook& a, const WeReadBook& b) {
        return a.readUpdateTime > b.readUpdateTime;
    });
    books_.swap(parsed);
    return true;
}

bool WeReadClient::saveShelf(const String& json) {
    if (storage_->exists(ShelfPartPath)) storage_->remove(ShelfPartPath);
    File file = storage_->open(ShelfPartPath, FILE_WRITE);
    if (!file) return false;
    const size_t written = file.write(reinterpret_cast<const uint8_t*>(json.c_str()), json.length());
    file.close();
    if (written != json.length()) {
        storage_->remove(ShelfPartPath);
        return false;
    }
    storage_->remove(ShelfPath);
    return storage_->rename(ShelfPartPath, ShelfPath);
}

String WeReadClient::cacheFile(fs::FS& storage, const String& path, const char* name) {
    if (!path.startsWith("/WeRead/") || (!path.endsWith(".txt") && !path.endsWith(".epub"))) return "";
    const String bundle = bundlePath(path);
    if (storage.exists(bundle)) return bundle + "/" + name;
    if (storage.exists(bundle + ".old")) return bundle + ".old/" + name;
    return "";
}

String WeReadClient::textPath(fs::FS& storage, const String& path) {
    const String cached = cacheFile(storage, path, "text");
    return cached.isEmpty() ? path : cached;
}

String WeReadClient::archivePath(fs::FS& storage, const String& path) {
    if (!path.startsWith("/WeRead/") || !path.endsWith(".epub")) return path;
    const String bundled = cacheFile(storage, path, "book.epub");
    return bundled.isEmpty() ? path : bundled;
}

String WeReadClient::prepareEpubText(fs::FS& storage, const String& path) {
    const String bundled = cacheFile(storage, path, "text");
    return bundled.isEmpty() ? String("/WeRead/.open-book.txt") : bundled;
}

namespace {
String progressChapterTitle(const String& title) {
    String key;
    key.reserve(title.length());
    const char* cursor = title.c_str();
    while (*cursor) {
        const char* start = cursor;
        const uint32_t letter = utf8Next(cursor);
        if ((letter < 128 && (isspace(letter) || ispunct(letter))) ||
            letter == 0xa0 || letter == 0x200b || (letter >= 0x3000 && letter <= 0x303f) ||
            (letter >= 0xff01 && letter <= 0xff0f) || (letter >= 0xff1a && letter <= 0xff20) ||
            letter == 0x2014 || letter == 0x2013 || letter == 0x00b7) continue;
        if (letter >= 0xff10 && letter <= 0xff19) key += char('0' + letter - 0xff10);
        else if (letter < 128) key += char(tolower(letter));
        else key.concat(start, cursor - start);
    }
    return key;
}

struct ProgressChapterLabel {
    String key;
    const Chapter* chapter;
};

std::vector<ProgressChapterLabel> chapterLabels(const std::vector<Chapter>& chapters) {
    std::vector<ProgressChapterLabel> labels;
    labels.reserve(chapters.size());
    for (const auto& chapter : chapters) labels.push_back({progressChapterTitle(chapter.name), &chapter});
    return labels;
}

const Chapter* matchChapterTitle(const std::vector<ProgressChapterLabel>& labels, const String& key, bool& ambiguous) {
    const Chapter* found = nullptr;
    for (const auto& label : labels) {
        if (label.key != key) continue;
        if (found && found->position != label.chapter->position) {
            ambiguous = true;
            return nullptr;
        }
        found = label.chapter;
    }
    return found;
}
}

void WeReadClient::indexEpub(fs::FS& storage, const String& path, const std::vector<Chapter>& chapters,
                            const EpubProgressChapters& progressChapters) {
    const String indexPath = cacheFile(storage, path, "toc");
    const String mapPath = cacheFile(storage, path, "chapters");
    if (mapPath.isEmpty()) return;
    File map = storage.open(mapPath);
    File text = storage.open(textPath(storage, path));
    if (!map || !text) return;
    const bool whole = map.readStringUntil('\n') == "whole";
    struct Match { String uid, catalogIndex, title, key; const Chapter* chapter; };
    std::vector<Match> catalog;
    while (map.available()) {
        const String line = map.readStringUntil('\n');
        const int first = line.indexOf('\t');
        const int second = line.indexOf('\t', first + 1);
        if (first <= 0 || second <= first + 1) continue;
        const String title = line.substring(second + 1);
        catalog.push_back({line.substring(0, first), line.substring(first + 1, second), title,
                           whole ? progressChapterTitle(title) : String(), nullptr});
    }
    const auto navigation = whole ? chapterLabels(progressChapters.navigation) : std::vector<ProgressChapterLabel>();
    const auto headings = whole ? chapterLabels(progressChapters.spine) : std::vector<ProgressChapterLabel>();
    const bool sameOrder = whole && catalog.size() == chapters.size() &&
        std::equal(catalog.begin(), catalog.end(), chapters.begin(), [](const Match& remote, const Chapter& local) {
            return !remote.key.isEmpty() && remote.key == progressChapterTitle(local.name);
        });
    std::vector<const Match*> matches;
    for (auto& entry : catalog) {
        if (!whole) {
            // The packager names each spine item with its original catalog index, including chapter-range downloads.
            const String filename = "/c" + entry.catalogIndex + ".xhtml";
            const auto& spine = progressChapters.spine;
            const auto document = std::find_if(spine.begin(), spine.end(),
                [&](const Chapter& chapter) { return chapter.document.endsWith(filename); });
            if (document != spine.end()) entry.chapter = &*document;
        } else if (sameOrder) {
            // When labels repeat, the complete, matching sequence still identifies each chapter.
            entry.chapter = &chapters[&entry - catalog.data()];
        } else if (!entry.key.isEmpty() && std::count_if(catalog.begin(), catalog.end(), [&](const Match& item) {
            return item.key == entry.key;
        }) == 1) {
            bool ambiguous = false;
            entry.chapter = matchChapterTitle(navigation, entry.key, ambiguous);
            if (!entry.chapter && !ambiguous) entry.chapter = matchChapterTitle(headings, entry.key, ambiguous);
        }
        // Keep verified rows even when the EPUB and the service expose different TOC levels.
        if (entry.chapter && (matches.empty() || matches.back()->chapter->position < entry.chapter->position))
            matches.push_back(&entry);
    }
    if (matches.empty()) {
        storage.remove(indexPath);
        return;
    }
    File index = storage.open(indexPath, FILE_WRITE);
    if (!index) return;
    for (size_t i = 0; i < matches.size(); ++i) {
        const auto& match = *matches[i];
        const uint32_t start = match.chapter->position;
        uint32_t end = i + 1 < matches.size() ? matches[i + 1]->chapter->position : text.size();
        if (whole) {
            // Stop at the next EPUB TOC target even if it has no match in the service catalog.
            const auto boundary = std::upper_bound(chapters.begin(), chapters.end(), start,
                [](uint32_t offset, const Chapter& chapter) { return offset < chapter.position; });
            if (boundary != chapters.end()) end = min(end, boundary->position);
        }
        const String row = match.uid + '\t' + String(start) + '\t' + String(end) + '\t' +
            match.catalogIndex + '\t' + String(match.chapter->spineIndex) + '\t' + match.title + '\n';
        if (index.print(row) != row.length()) {
            index.close();
            storage.remove(indexPath);
            return;
        }
    }
    Serial.printf("Y1 WeRead indexed %u chapter positions (EPUB navigation=%d)\n", unsigned(matches.size()), whole);
}

String WeReadClient::coverPath(const WeReadBook& book) {
    return String("/WeRead/.") + book.bookId + ".cover";
}

bool WeReadClient::hasCache(const WeReadBook& book) const {
    return !cachedBook(book).isEmpty();
}

void WeReadClient::markLegacyPreview(const WeReadBook& book) {
    const String path = epubPath(book);
    const String mapPath = cacheFile(*storage_, path, "chapters");
    if (mapPath.isEmpty() || !storage_->exists(mapPath)) return;
    File map = storage_->open(mapPath);
    if (!map || map.readStringUntil('\n') != "chapters") return;
    map.close();

    const String marker = cacheFile(*storage_, path, "preview");
    if (storage_->exists(marker)) {
        File previous = storage_->open(marker);
        if (!previous || previous.readString() != "0") return;
    }
    File file = storage_->open(marker, FILE_WRITE);
    if (file) file.print('1');
}

bool WeReadClient::hasPreview(const WeReadBook& book) const {
    return hasPreview(cachedBook(book));
}

bool WeReadClient::hasPreview(const String& path) const {
    if (!storage_) return false;
    const String marker = cacheFile(*storage_, path, "preview");
    if (marker.isEmpty()) return false;
    if (storage_->exists(marker)) {
        File file = storage_->open(marker);
        return file && file.readString().toInt() > 0;
    }
    if (!path.endsWith(".epub")) return false;

    // Earlier downloads could package excerpts without writing a preview marker.
    const String mapPath = cacheFile(*storage_, path, "chapters");
    if (!storage_->exists(mapPath)) return false;
    File map = storage_->open(mapPath);
    if (!map || map.readStringUntil('\n') != "chapters") return false;
    BookArchive archive(*storage_);
    if (!archive.open(archivePath(*storage_, path))) return false;
    bool preview = false;
    while (map.available()) {
        const String line = map.readStringUntil('\n');
        const int first = line.indexOf('\t');
        const int second = line.indexOf('\t', first + 1);
        if (first <= 0 || second <= first + 1) continue;
        String chapter = archive.readSmallEntry("OEBPS/c" + line.substring(first + 1, second) + ".xhtml", MaxExcerptBytes);
        const int body = chapter.indexOf("<body>");
        const int end = chapter.lastIndexOf("</body>");
        if (body < 0 || end <= body + 6) continue;
        chapter = chapter.substring(body + 6, end);
        chapter.replace("<p>", "");
        chapter.replace("</p>", "");
        chapter.trim();
        if (chapter.indexOf('<') < 0 && endsWithExcerptEllipsis(chapter)) {
            preview = true;
            break;
        }
    }
    File file = storage_->open(marker, FILE_WRITE);
    if (file) file.print(preview ? '1' : '0');
    return preview;
}

String WeReadClient::cachedBook(const WeReadBook& book) const {
    if (!storage_ || book.bookId.isEmpty()) return {};
    const String root = serialRoot(book);
    const String ref = root + "/last-" + shelfOwner_;
    if (storage_->exists(ref)) {
        File f = storage_->open(ref);
        const String path = f ? f.readString() : String();
        if (path.startsWith(root + "/") && storage_->exists(archivePath(*storage_, path))) return path;
    }
    if (storage_->exists(archivePath(*storage_, epubPath(book)))) return epubPath(book);
    const String path = bookPath(book);
    const String textPathname = textPath(*storage_, path);
    const String tocPathname = tocPathFor(*storage_, path);
    if (!storage_->exists(textPathname) || !storage_->exists(tocPathname)) return {};
    File text = storage_->open(textPathname);
    File toc = storage_->open(tocPathname);
    return text && text.size() && toc && toc.size() ? path : String();
}

std::vector<WeReadBook> WeReadClient::cachedBooks() const {
    std::vector<WeReadBook> books;
    if (!storage_) return books;
    File directory = storage_->open("/WeRead");
    if (!directory) return books;
    for (File file = directory.openNextFile(); file; file = directory.openNextFile()) {
        String name = file.name();
        WeReadBook book;
        if (file.isDirectory() && name.startsWith(".") && name.endsWith(".serial"))
            book.bookId = name.substring(1, name.length()-7);
        else if (file.isDirectory() && name.startsWith(".") && name.endsWith(".epub-data"))
            book.bookId = name.substring(1, name.length() - 10);
        else if (file.isDirectory() && name.startsWith(".") && name.endsWith(".data"))
            book.bookId = name.substring(1, name.length() - 5);
        else if (!name.startsWith(".") && (name.endsWith(".txt") || name.endsWith(".epub")))
            book.bookId = name.substring(0, name.lastIndexOf('.'));
        if (book.bookId.isEmpty() || !hasCache(book) || std::any_of(books.begin(), books.end(), [&](const WeReadBook& item) {
            return item.bookId == book.bookId;
        })) continue;
        const auto found = std::find_if(books_.begin(), books_.end(), [&](const WeReadBook& item) { return item.bookId == book.bookId; });
        if (found != books_.end()) book = *found;
        else {
            BookArchive archive(*storage_);
            if (archive.open(archivePath(*storage_, cachedBook(book))) && archive.readMetadata()) book.title = archive.title();
            if (book.title.isEmpty()) {
                File text = storage_->open(textPath(*storage_, bookPath(book)));
                if (text) book.title = text.readStringUntil('\n');
            }
            if (book.title.isEmpty()) book.title = book.bookId;
        }
        books.push_back(std::move(book));
    }
    return books;
}

bool WeReadClient::deleteDownload(const WeReadBook& book) {
    if (!hasCache(book)) return false;
    const String path = bookPath(book);
    const String bundle = bundlePath(path);
    bool removed = removeBundle(*storage_, bundle) && removeBundle(*storage_, bundle + ".old");
    removed = removeBundle(*storage_, serialRoot(book)) && removed;
    const String epub = bundlePath(epubPath(book));
    removed = removeBundle(*storage_, epub) && removeBundle(*storage_, epub + ".old") && removed;
    const String legacy[] = {path, path.substring(0, path.length() - 4) + ".toc", epubPath(book)};
    for (const String& file : legacy) {
        if (storage_->exists(file)) {
            if (file.endsWith(".epub")) removeLocalImageCaches(*storage_, file);
            removed = storage_->remove(file) && removed;
        }
    }
    return removed;
}

template <class Visitor>
bool visitChapters(File& file, Visitor visit, bool* outOfMemory = nullptr, const WeReadClient* operation = nullptr) {
    bool ok = false;
    unsigned count = 0;
    if (outOfMemory) *outOfMemory = false;
    try {
        auto fill = [&](char* buf, size_t size) -> size_t {
            if (operation && operation->cancelled()) return 0;
            return file.read(reinterpret_cast<uint8_t*>(buf), size);
        };
        fqcatalog::Reader<decltype(fill)> rows(fill);
        ok = rows.walkWeRead([&](const std::string& raw) {
            if ((++count & 255U) == 0) delay(1);
            String object(raw.c_str());
            if (object.isEmpty()) throw std::bad_alloc();
            const String uid = idField(object, "chapterUid");
            return uid.length() && visit(uid, object);
        });
    } catch (const std::bad_alloc&) {
        if (outOfMemory) *outOfMemory = true;
        Serial.printf("Y1 WR catalog parse ran out of memory at row=%u\n", count);
    }
    if (operation && operation->cancelled()) ok = false;
    if (outOfMemory) Serial.printf("Y1 WR catalog parse ok=%u rows=%u\n", unsigned(ok), count);
    return ok;
}

void releaseChapters(WeReadDetails& details) {
    decltype(details.chapterIds){}.swap(details.chapterIds);
    decltype(details.chapterTitles){}.swap(details.chapterTitles);
    decltype(details.chapterPaid){}.swap(details.chapterPaid);
}

bool parseChapters(File& json, WeReadDetails& details, bool& outOfMemory, const WeReadClient* operation = nullptr) {
    outOfMemory = false;
    if (!json) return false;
    const bool ok = visitChapters(json, [&](const String& chapterId, const String& object) {
        details.chapterIds.emplace_back(chapterId.c_str());
        details.chapterTitles.emplace_back(stringField(object, "title").c_str());
        const int priceAt = fieldOffset(object, "price");
        const char* price = priceAt < 0 ? "0" : object.c_str() + priceAt;
        if (*price == '"') ++price;
        // A book sold as a whole can have chapter price -1 and paid 0.
        details.chapterPaid.push_back(boolField(object, "paid") || strtof(price, nullptr) != 0);
        return true;
    }, &outOfMemory, operation);
    if (!ok) releaseChapters(details);
    return ok && !details.chapterIds.empty();
}

namespace {
ChapterWords chapterWords(fs::FS& storage, const String& path, const String& chapterId) {
    ChapterWords words;
    const String id = path.substring(path.lastIndexOf('/') + 1, path.lastIndexOf('.'));
    File catalog = storage.open("/WeRead/." + id + ".catalog");
    if (catalog && !visitChapters(catalog, [&](const String& uid, const String& record) {
        const uint32_t count = numberField(record, "wordCount");
        if (uid == chapterId) { words.before = words.total; words.count = count; }
        words.total += count;
        return true;
    })) return {};
    return words;
}
}

bool catalogChapterIndex(File& catalog, const String& chapterId, uint32_t& index) {
    bool found = false;
    const bool ok=visitChapters(catalog, [&](const String& id, const String& object) {
        if (id != chapterId) return true;
        const String value = idField(object, "chapterIdx");
        if (value.isEmpty()) return true;
        index = strtoul(value.c_str(), nullptr, 10);
        found = true;
        return true;
    });
    return ok && found;
}

bool restoreShuffle(fs::FS& storage, const String& path) {
    File encoded = storage.open(path, "r+");
    if (!encoded) return false;
    const size_t length = encoded.size();
    if (length < 4) return false;
    uint32_t positions[10] = {};
    size_t count = 0;
    if (length < 11) {
        positions[0] = 0;
        positions[1] = 2;
        count = 2;
    } else {
        const size_t tailLength = min<size_t>(4, (length + 9) / 10);
        char decimal[64] = {};
        size_t decimalLength = 0;
        uint8_t tail[4] = {};
        if (!encoded.seek(length - tailLength) || encoded.read(tail, tailLength) != static_cast<int>(tailLength)) return false;
        for (size_t i = tailLength; i > 0; --i) {
            const uint8_t value = tail[i - 1];
            uint32_t transformed = 0;
            for (uint8_t bit = 0; bit < 8; ++bit) if ((value >> bit) & 1U) transformed += 1U << (2U * bit);
            const int written = snprintf(decimal + decimalLength, sizeof(decimal) - decimalLength, "%u", transformed);
            if (written <= 0 || static_cast<size_t>(written) >= sizeof(decimal) - decimalLength) return false;
            decimalLength += static_cast<size_t>(written);
        }
        const size_t modulus = length - tailLength - 2;
        if (!modulus) return false;
        size_t digits = 1;
        for (size_t value = modulus; value >= 10; value /= 10) ++digits;
        for (size_t i = 0; count < 10 && i + digits < decimalLength; i += digits) {
            char number[16] = {};
            memcpy(number, decimal + i, digits);
            positions[count++] = strtoul(number, nullptr, 10) % modulus;
            memcpy(number, decimal + i + 1, digits);
            positions[count++] = strtoul(number, nullptr, 10) % modulus;
        }
    }
    if (!count || (count & 1U)) return false;
    for (size_t pair = count; pair >= 2; pair -= 2) {
        for (int delta = 1; delta >= 0; --delta) {
            const size_t left = positions[pair - 1] + static_cast<size_t>(delta);
            const size_t right = positions[pair - 2] + static_cast<size_t>(delta);
            if (left >= length || right >= length) continue;
            uint8_t leftByte = 0;
            uint8_t rightByte = 0;
            if (!encoded.seek(left) || encoded.read(&leftByte, 1) != 1 ||
                !encoded.seek(right) || encoded.read(&rightByte, 1) != 1 ||
                !encoded.seek(left) || encoded.write(&rightByte, 1) != 1 ||
                !encoded.seek(right) || encoded.write(&leftByte, 1) != 1) return false;
        }
        if (pair == 2) break;
    }
    encoded.close();
    return true;
}

bool waitForClock(const WeReadClient* operation = nullptr) {
    if (static_cast<uint32_t>(time(nullptr)) >= 1600000000) return true;
    configTime(0, 0, "pool.ntp.org", "time.nist.gov");
    const uint32_t started = millis();
    while (millis() - started < 10000 && (!operation || !operation->cancelled())) {
        if (static_cast<uint32_t>(time(nullptr)) >= 1600000000) return true;
        delay(200);
    }
    return false;
}

int downloadResponseToFile(fs::FS& storage, const String& path, const char* endpoint,
                            const String& body, const String& cookie, const String& referer,
                            const WeReadClient& operation, WeReadTlsClient& client, HTTPClient& http) {
    for (int attempt = 0; attempt < 2 && !operation.cancelled(); ++attempt) {
        client.setHandshakeTimeout(8);
        http.setConnectTimeout(8000);
        http.setTimeout(8000);
        http.setReuse(true);
        if (!http.begin(client, String(Host) + endpoint)) return 0;
        http.setUserAgent(UserAgent);
        http.addHeader("Accept", "application/json, text/plain, */*");
        http.addHeader("Referer", referer);
        http.addHeader("Origin", Host);
        http.addHeader("Cookie", cookie);
        http.addHeader("Content-Type", "application/json;charset=UTF-8");
        const int code = http.POST(body);
        int written = 0;
        if (code == HTTP_CODE_OK) {
            File output = storage.open(path, FILE_WRITE);
            if (!output) {
                http.setReuse(false);
                http.end();
                return 0;
            }
            DownloadSink sink(output, operation);
            written = http.writeToStream(&sink);
        }
        if (code != 200 || written < 0) http.setReuse(false);
        http.end();
        Serial.printf("Y1 WeRead shard %s HTTP=%d received=%d\n", endpoint, code, written);
        if (operation.cancelled()) return 0;
        if (code == 200 && written >= 0) return written ? 200 : 204;
        if (code >= 0 && written >= 0 && code != 429 && code < 500) return code;
        if (!WiFi.isConnected()) return 0;
        if (attempt == 0) delay(500);
    }
    return 0;
}

bool fetchImage(fs::FS& storage, const String& path, String url, const WeReadClient& operation) {
    if (url.startsWith("//")) url = "https:" + url;
    if (url.startsWith("http://")) url = "https://" + url.substring(7);
    if (!url.startsWith("https://") || operation.cancelled()) return false;
    WeReadTlsClient client;
    client.setHandshakeTimeout(8);
    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(8000);
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(client, url)) return false;
    http.setUserAgent(UserAgent);
    http.addHeader("Accept", "image/jpeg,image/png,image/gif,image/*;q=0.8");
    http.addHeader("Referer", String(Host) + "/");
    const int code = http.GET();
    bool ok = false;
    if (code == HTTP_CODE_OK && http.getSize() <= int(MaxImageBytes) && !operation.cancelled()) {
        File file = storage.open(path, "w+");
        if (file) {
            DownloadSink sink(file, operation, MaxImageBytes);
            const int bytes = http.writeToStream(&sink);
            ok = bytes > 0 && crossMuxImageExtension(file);
        }
    }
    http.end();
    ok = ok && !operation.cancelled();
    if (!ok && storage.exists(path)) storage.remove(path);
    return ok;
}

struct ChapterImageSource {
    String original, source;

    void set(const char* attribute, const char* value) {
        const bool prefer = !strcasecmp(attribute, "data-src") || !strcasecmp(attribute, "data-original");
        if (!prefer && strcasecmp(attribute, "src") && strcasecmp(attribute, "href") &&
            strcasecmp(attribute, "xlink:href")) return;
        String url(value);
        url.trim();
        url.replace("&amp;", "&");
        if (!(url.startsWith("https://") || url.startsWith("http://") || url.startsWith("//"))) return;
        if (prefer) original = std::move(url);
        else source = std::move(url);
    }

    bool fetch(fs::FS& storage, const String& path, const WeReadClient& operation, unsigned& missed) const {
        if (original.length() && fetchImage(storage, path, original, operation)) return true;
        if (source.length() && source != original && fetchImage(storage, path, source, operation)) return true;
        if ((source.length() || original.length()) && !operation.cancelled()) ++missed;
        return false;
    }
};

bool isImageTag(const char* name) {
    const char* prefix = strrchr(name, ':');
    if (prefix) name = prefix + 1;
    return !strcasecmp(name, "img") || !strcasecmp(name, "image");
}

ChapterImageSource imageSource(const String& tag) {
    const char* cursor = tag.c_str();
    const char* start = cursor;
    while (*cursor && !isspace(static_cast<unsigned char>(*cursor))) ++cursor;
    ChapterImageSource image;
    if (!isImageTag(tag.substring(0, cursor - start).c_str())) return image;
    while (*cursor) {
        while (*cursor == '/' || isspace(static_cast<unsigned char>(*cursor))) ++cursor;
        start = cursor;
        while (*cursor && *cursor != '=' && !isspace(static_cast<unsigned char>(*cursor))) ++cursor;
        const String name = tag.substring(start - tag.c_str(), cursor - tag.c_str());
        while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
        if (*cursor != '=') continue;
        ++cursor;
        while (isspace(static_cast<unsigned char>(*cursor))) ++cursor;
        const char quote = *cursor;
        if (quote != '\'' && quote != '"') {
            while (*cursor && !isspace(static_cast<unsigned char>(*cursor))) ++cursor;
            continue;
        }
        start = ++cursor;
        while (*cursor && *cursor != quote) ++cursor;
        image.set(name.c_str(), tag.substring(start - tag.c_str(), cursor - tag.c_str()).c_str());
        if (*cursor) ++cursor;
    }
    return image;
}

bool shardMd5(fs::FS& storage, const String& path) {
    File file = storage.open(path, FILE_READ);
    if (!file || file.size() <= 32) return false;
    char expected[33] = {};
    if (file.read(reinterpret_cast<uint8_t*>(expected), 32) != 32) {
        file.close();
        return false;
    }
    MD5Builder md5;
    md5.begin();
    uint8_t buffer[4096];
    while (file.available()) {
        const int got = file.read(buffer, sizeof(buffer));
        if (got <= 0) { file.close(); return false; }
        md5.add(buffer, got);
    }
    file.close();
    md5.calculate();
    return String(expected).equalsIgnoreCase(md5.toString());
}

bool writeByte(Print& output, const uint8_t value) {
    return output.write(&value, 1) == 1;
}

bool writeText(File& output, const String& value) {
    return output.print(value) == value.length();
}

bool copyShardBody(fs::FS& storage, const String& path, File& output, bool& skipFirst) {
    File input = storage.open(path, FILE_READ);
    if (!input || input.size() <= 32 || !input.seek(32)) return false;
    uint8_t buffer[4096];
    while (input.available()) {
        const int got = input.read(buffer, sizeof(buffer));
        if (got <= 0) { input.close(); return false; }
        size_t offset = 0;
        if (skipFirst) {
            offset = 1;
            skipFirst = false;
            if (got == 1) continue;
        }
        if (output.write(buffer + offset, static_cast<size_t>(got) - offset) != static_cast<size_t>(got) - offset) {
            input.close();
            return false;
        }
    }
    input.close();
    return true;
}

bool combineShards(fs::FS& storage, const String& shard0Path, const String& shard1Path,
                   const String& shard3Path, const String& encodedPath) {
    File output = storage.open(encodedPath, FILE_WRITE);
    if (!output) return false;
    bool skipFirst = true;
    const bool ok = copyShardBody(storage, shard0Path, output, skipFirst) &&
        copyShardBody(storage, shard1Path, output, skipFirst) &&
        (shard3Path.isEmpty() || copyShardBody(storage, shard3Path, output, skipFirst));
    output.close();
    if (!ok) storage.remove(encodedPath);
    return ok;
}

bool readChapterBlock(fs::FS& storage, File& file, const String& path, size_t offset, uint8_t* buffer, size_t count) {
    if (file.read(buffer, count) == count) return true;
    // A short SD read can leave the stream at EOF before the end of the file.
    file.close();
    delay(1);
    file = storage.open(path);
    return file && file.seek(offset) && file.read(buffer, count) == count;
}

bool decodeBase64File(fs::FS& storage, const String& inputPath, const String& outputPath) {
    File input = storage.open(inputPath, FILE_READ);
    File output = storage.open(outputPath, FILE_WRITE);
    if (!input || !output) {
        input.close();
        output.close();
        storage.remove(outputPath);
        return false;
    }
    uint8_t quartet[4] = {};
    unsigned quartetLength = 0;
    uint8_t buffer[1024];
    uint8_t decoded[sizeof(buffer) / 4 * 3];
    const size_t length = input.size();
    size_t written = 0;
    bool ok = true;
    for (size_t offset = 0; ok && offset < length;) {
        const size_t count = min(sizeof(buffer), length - offset);
        if (!readChapterBlock(storage, input, inputPath, offset, buffer, count)) {
            ok = false;
            break;
        }
        size_t used = 0;
        for (size_t i = 0; i < count; ++i) {
            const int value = base64Value(static_cast<char>(buffer[i]));
            if (value < 0) continue;
            quartet[quartetLength++] = static_cast<uint8_t>(value);
            if (quartetLength != 4) continue;
            decoded[used++] = static_cast<uint8_t>((quartet[0] << 2) | (quartet[1] >> 4));
            decoded[used++] = static_cast<uint8_t>((quartet[1] << 4) | (quartet[2] >> 2));
            decoded[used++] = static_cast<uint8_t>((quartet[2] << 6) | quartet[3]);
            quartetLength = 0;
        }
        if (used) ok = output.write(decoded, used) == used;
        written += used;
        offset += count;
        delay(1);
    }
    if (ok && quartetLength == 1) ok = false;
    if (ok && quartetLength > 1) {
        decoded[0] = static_cast<uint8_t>((quartet[0] << 2) | (quartet[1] >> 4));
        if (quartetLength == 3) decoded[1] = static_cast<uint8_t>((quartet[1] << 4) | (quartet[2] >> 2));
        written += quartetLength - 1;
        ok = output.write(decoded, quartetLength - 1) == quartetLength - 1;
    }
    input.close();
    output.close();
    if (ok) {
        File saved = storage.open(outputPath);
        ok = saved && saved.size() == written;
    }
    if (!ok) storage.remove(outputPath);
    return ok;
}

bool isChapterPreview(fs::FS& storage, const String& path, bool paid, bool plain) {
    File input = storage.open(path);
    if (!input || !input.size() || (plain && !paid)) return false;
    if (plain || !paid) {
        if (input.size() > MaxExcerptBytes) return false;
        String fragment = input.readString();
        fragment.trim();
        return (plain || fragment.indexOf('<') < 0) && endsWithExcerptEllipsis(fragment);
    }

    // CrossMux treats a paid EPUB chapter without a recognized XHTML body tag as a preview.
    static constexpr const char* BodyTags[] = {"p", "div", "section", "article", "h1", "h2", "h3", "h4", "h5",
        "h6", "blockquote", "ul", "ol", "li", "strong", "b", "em", "i", "br", "hr", "span", "img"};
    uint8_t buffer[512];
    char tag[16];
    size_t length = 0;
    bool readingTag = false;
    while (const size_t count = input.read(buffer, sizeof(buffer))) {
        for (size_t i = 0; i < count; ++i) {
            const unsigned char ch = buffer[i];
            if (ch == '<') {
                length = 0;
                readingTag = true;
            } else if (readingTag && isalnum(ch) && length < sizeof(tag) - 1) {
                tag[length++] = char(tolower(ch));
            } else if (readingTag) {
                readingTag = false;
                if (length && (isspace(ch) || ch == '>' || ch == '/')) {
                    tag[length] = '\0';
                    for (const char* name : BodyTags) if (strcmp(tag, name) == 0) return false;
                }
            }
        }
    }
    return true;
}

bool nonEmptyFile(fs::FS& storage, const String& path) {
    File file = storage.open(path, FILE_READ);
    if (!file) return false;
    const bool nonEmpty = file.size() > 0;
    file.close();
    return nonEmpty;
}

bool writeCodepoint(Print& output, uint32_t codepoint, bool& wrote, uint8_t& last) {
    if (codepoint == 0 || codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) codepoint = 0xFFFD;
    uint8_t bytes[4] = {};
    size_t length = 0;
    if (codepoint < 0x80) bytes[length++] = static_cast<uint8_t>(codepoint);
    else if (codepoint < 0x800) {
        bytes[length++] = static_cast<uint8_t>(0xC0 | (codepoint >> 6));
        bytes[length++] = static_cast<uint8_t>(0x80 | (codepoint & 0x3F));
    } else if (codepoint < 0x10000) {
        bytes[length++] = static_cast<uint8_t>(0xE0 | (codepoint >> 12));
        bytes[length++] = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3F));
        bytes[length++] = static_cast<uint8_t>(0x80 | (codepoint & 0x3F));
    } else {
        bytes[length++] = static_cast<uint8_t>(0xF0 | (codepoint >> 18));
        bytes[length++] = static_cast<uint8_t>(0x80 | ((codepoint >> 12) & 0x3F));
        bytes[length++] = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3F));
        bytes[length++] = static_cast<uint8_t>(0x80 | (codepoint & 0x3F));
    }
    if (output.write(bytes, length) != length) return false;
    wrote = true;
    last = bytes[length - 1];
    return true;
}

bool writeEntity(Print& output, const String& entity, bool& wrote, uint8_t& last) {
    if (entity == "amp;") return writeByte(output, '&') && (wrote = true) && (last = '&');
    if (entity == "lt;") return writeByte(output, '<') && (wrote = true) && (last = '<');
    if (entity == "gt;") return writeByte(output, '>') && (wrote = true) && (last = '>');
    if (entity == "quot;") return writeByte(output, '"') && (wrote = true) && (last = '"');
    if (entity == "apos;") return writeByte(output, '\'') && (wrote = true) && (last = '\'');
    if (entity.startsWith("#x") || entity.startsWith("#X") || entity.startsWith("#")) {
        const bool hex = entity[1] == 'x' || entity[1] == 'X';
        const char* start = entity.c_str() + (hex ? 2 : 1);
        char* end = nullptr;
        const uint32_t codepoint = strtoul(start, &end, hex ? 16 : 10);
        if (end && *end == ';') return writeCodepoint(output, codepoint, wrote, last);
    }
    if (!writeByte(output, '&')) return false;
    wrote = true;
    last = '&';
    for (size_t i = 0; i < entity.length(); ++i) {
        if (!writeByte(output, static_cast<uint8_t>(entity[i]))) return false;
        last = static_cast<uint8_t>(entity[i]);
    }
    return true;
}

class ChapterTextOutput : public Print {
public:
    explicit ChapterTextOutput(File& file) : file_(file) {}
    using Print::write;
    size_t write(uint8_t byte) override {
        if (used_ == sizeof(buffer_) && !finish()) return 0;
        buffer_[used_++] = byte;
        return 1;
    }
    bool finish() {
        if (used_) {
            const size_t count = file_.write(buffer_, used_);
            if (count != used_) {
                Serial.printf("Y1 WeRead chapter write wanted=%u wrote=%u at=%u errno=%d\n", used_, count, written_, errno);
                return false;
            }
        }
        written_ += used_;
        used_ = 0;
        return true;
    }
    size_t position() const { return written_ + used_; }

private:
    File& file_;
    uint8_t buffer_[2048];
    size_t used_ = 0;
    size_t written_ = 0;
};

struct ChapterAnchor { uint32_t textByte; uint32_t sourceUtf16; };

bool appendChapterTextFromFile(fs::FS& storage, const String& textPath, const String& decodedPath, const String& imageDir,
                               const WeReadClient& operation, unsigned& missedImages) {
    File input = storage.open(decodedPath, FILE_READ);
    File file = storage.open(textPath, FILE_WRITE);
    File anchors = storage.open(textPath + ".anchors", FILE_WRITE);
    if (!input || !file || !anchors) {
        Serial.printf("Y1 WeRead chapter open input=%d output=%d errno=%d\n", bool(input), bool(file), errno);
        return false;
    }
    ChapterTextOutput output(file);
    uint32_t nativeOffset = 0;
    bool startOfRun = true;
    bool tag = false;
    bool entity = false;
    bool wrote = false;
    uint8_t last = 0;
    String entityText, tagText;
    uint8_t buffer[1024];
    const size_t length = input.size();
    size_t offset = 0;
    size_t at = 0, available = 0;
    while (!operation.cancelled()) {
        if (at == available) {
            if (offset == length) break;
            available = min(sizeof(buffer), length - offset);
            if (!readChapterBlock(storage, input, decodedPath, offset, buffer, available)) return false;
            offset += available;
            at = 0;
            delay(1);
        }
        const char c = static_cast<char>(buffer[at++]);
        const uint8_t lead = static_cast<uint8_t>(c);
        if (offset == available && at == 1 && available >= 3 && !memcmp(buffer, "\xef\xbb\xbf", 3)) {
            at = 3;
            continue;
        }
        const uint32_t source = nativeOffset;
        if ((lead & 0xc0) != 0x80) nativeOffset += lead >= 0xf0 ? 2 : 1;
        if (tag) {
            if (c == '>') {
                tag = false;
                if (wrote && last != '\n' && !writeByte(output, '\n')) { input.close(); return false; }
                if (wrote && last != '\n') last = '\n';
                if (imageDir.length() && imageSource(tagText).fetch(storage,
                        imageDir + "-image-" + String(output.position()), operation, missedImages)) {
                    if (!writeByte(output, '\f')) return false;
                    wrote = true;
                    last = '\n';
                }
            } else if (c == '<') tagText.clear();
            else if (imageDir.length() && tagText.length() < 2048) tagText += c;
            continue;
        }
        if (entity) {
            entityText += c;
            if (c == ';' || entityText.length() >= 12) {
                if (!writeEntity(output, entityText, wrote, last)) { input.close(); return false; }
                entity = false;
                entityText.clear();
            }
            continue;
        }
        if (c == '<') { tag = true; tagText.clear(); startOfRun = true; continue; }
        if (c == '\f') { startOfRun = true; continue; }
        const bool boundary = c == '&' || lead <= 32;
        if ((startOfRun && lead > 32) || c == '&') {
            ChapterAnchor anchor{static_cast<uint32_t>(output.position()), source};
            if (anchors.write(reinterpret_cast<const uint8_t*>(&anchor), sizeof(anchor)) != sizeof(anchor)) return false;
        }
        startOfRun = boundary;
        if (c == '&') { entity = true; entityText.clear(); continue; }
        if (!writeByte(output, static_cast<uint8_t>(c))) {
            Serial.printf("Y1 WeRead text write failed, errno=%d, input offset=%u\n", errno, unsigned(input.position()));
            return false;
        }
        wrote = true;
        last = static_cast<uint8_t>(c);
    }
    input.close();
    if (operation.cancelled() || (entity && !writeEntity(output, entityText, wrote, last))) return false;
    if (wrote && last != '\n' && !writeByte(output, '\n')) return false;
    if (!writeByte(output, '\n') || !output.finish()) return false;
    file.flush();
    file.close();
    File saved = storage.open(textPath);
    const size_t savedSize = saved ? saved.size() : 0;
    if (savedSize != output.position())
        Serial.printf("Y1 WeRead chapter size wanted=%u saved=%u\n", output.position(), savedSize);
    return saved && savedSize == output.position();
}

String WeReadClient::chapterIdAt(const String& path, uint32_t offset) const {
    WeReadPosition position;
    if (storage_) readProgressToc(*storage_, path, offset, position, true);
    return position.chapterId;
}

void WeReadClient::cachedRange(const String& path, unsigned& first, unsigned& total) const {
    const String rangePath = cacheFile(*storage_, path, "range");
    if (rangePath.isEmpty()) return;
    File range = storage_->open(rangePath);
    if (!range) return;
    const unsigned count = range.parseInt(), selected = range.parseInt();
    if (selected != total || count <= selected) return;
    // A legacy bundle contains one contiguous range. Read only its first index.
    const bool epub = path.endsWith(".epub");
    File map = storage_->open(cacheFile(*storage_, path, epub ? "chapters" : "toc"));
    if (!map) return;
    if (epub && map.readStringUntil('\n') != "chapters") return;
    const String line = map.readStringUntil('\n');
    int start = 0;
    for (int i = 0; i < (epub ? 1 : 3); ++i) {
        start = line.indexOf('\t', start) + 1;
        if (!start) return;
    }
    const unsigned index = strtoul(line.c_str() + start, nullptr, 10);
    if (index <= count - selected) { first = index + 1; total = count; }
}

bool WeReadClient::localPosition(const String& path, uint32_t offset, WeReadPosition& position, unsigned percent) const {
    position.percent = percent;
    if (!storage_ || !path.startsWith("/WeRead/") || !readProgressToc(*storage_, path, offset, position)) return false;
    position.hasChapterOffset = true;
    // On partial downloads use the full catalog as the denominator.
    const String range = cacheFile(*storage_, path, "range");
    File file = range.length() ? storage_->open(range) : File();
    if (file) {
        const unsigned total = file.parseInt(), selected = file.parseInt();
        if (total && total != selected) {
            const auto words = chapterWords(*storage_, path, position.chapterId);
            position.percent = words.count ? (words.before + min(position.offset, words.count)) * 100 / words.total
                                           : min(100U, unsigned(uint64_t(position.index) * 100 / total));
        }
    }
    return true;
}

bool WeReadClient::locateProgress(const String& path, const WeReadPosition& position, uint32_t& offset) const {
    if (!storage_) return false;
    if (position.hasChapterOffset && position.chapterId.length())
        return mapProgressToc(*storage_, path, position.chapterId, position.offset, offset);
    if (!position.hasBookFraction) return false;
    File range = storage_->open(cacheFile(*storage_, path, "range"));
    if (range) {
        const unsigned total = range.parseInt();
        if (total != range.parseInt()) return false;
    }
    File text = storage_->open(textPath(*storage_, path));
    if (!text || !text.size()) return false;
    offset = (text.size() - 1) * (position.bookPercent / 100.0);
    return true;
}

bool WeReadClient::pullProgress(const String& path, WeReadPosition& position) {
    position = {};
    status_.clear();
    progressLoginSuggested_ = false;
    sessionExpired_ = !hasSession();
    if (sessionExpired_ || !storage_ || !WiFi.isConnected() || cancelled()) return false;
    const int slash = path.lastIndexOf('/');
    const int dot = path.lastIndexOf('.');
    if (slash < 0 || dot <= slash) return false;
    const String bookId = path.substring(slash + 1, dot);
    int code = 0;
    String progressPath = String("/web/book/getProgress?bookId=") + urlEncode(bookId);
    progressPath += String("&_=") + time(nullptr) + String(1000 + millis() % 1000).substring(1);
    std::unique_ptr<WeReadProtocol::RemoteProgressParser> parser;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        progressLoginSuggested_ = false;
        const String json = requestWeRead("GET", progressPath, String(), cookieHeader(vid_, skey_, refreshToken_),
                                          15000, code, String(), &refreshToken_, preferences_, &skey_);
        if (cancelled()) return false;
        if (!progressLoginDenied(code, json)) {
            if (code == 200) {
                parser.reset(new (std::nothrow) WeReadProtocol::RemoteProgressParser(bookId.c_str()));
                if (!parser) return false;
                if (parser->feed(reinterpret_cast<const uint8_t*>(json.c_str()), json.length()) &&
                    parser->complete() && !parser->errorCode()) break;
                parser.reset();
            } else if (!progressRedirect(code)) {
                status_ = "微信读书连接失败，请重试";
                Serial.printf("Y1 WeRead progress HTTP=%d\n", code);
                return false;
            }

            // An empty progress object can also mean this book has no cloud position.
            // Check the signed-in shelf without modifying its local index.
            int shelfCode = 0;
            const String shelf = requestWeRead("GET", "/web/shelf/sync", String(), cookieHeader(vid_, skey_, refreshToken_),
                                               15000, shelfCode, String(), &refreshToken_, preferences_, &skey_);
            if (cancelled()) return false;
            if (!progressLoginDenied(shelfCode, shelf)) {
                const int books = fieldOffset(shelf, "books");
                const bool validShelf = shelfCode == 200 && !responseError(shelf) && books >= 0 && shelf[books] == '[';
                progressLoginSuggested_ = !validShelf && (shelfCode == 200 || progressRedirect(shelfCode));
                if (validShelf) status_ = "书架可访问，该书进度暂不可用";
                else if (!progressLoginSuggested_) status_ = "微信读书连接失败，请重试";
                Serial.printf("Y1 WeRead progress HTTP=%d shelf=%d login=%d\n", code, shelfCode, progressLoginSuggested_);
                return false;
            }
        }
        Serial.printf("Y1 WeRead progress login rejected HTTP=%d error=%ld attempt=%u\n", code, responseError(json), attempt + 1);
        progressLoginSuggested_ = true;
        if (attempt) {
            invalidateSession();
            return false;
        }
        if (!renewProgressSession()) return false;
    }
    const auto& remote = parser->progress();
    position.chapterId = remote.chapterUid;
    position.hasChapterOffset = remote.hasChapterOffset;
    position.offset = remote.chapterOffset;
    position.percent = static_cast<unsigned>(remote.percent + 0.5f);
    position.bookPercent = remote.percent;
    position.hasBookFraction = true;
    position.appIdHash = remote.appIdHash;
    position.hasAppId = remote.hasAppId;
    position.updateTime = remote.updateTime;
    return !cancelled();
}

bool WeReadClient::pushProgress(const String& path, uint32_t offset, unsigned percent) {
    WeReadPosition local;
    if (!localPosition(path, offset, local, percent)) {
        status_ = "本机章节无法对应微信读书目录";
        return false;
    }
    return pushProgress(path, local);
}

bool WeReadClient::pushProgress(const String& path, const WeReadPosition& local) {
    status_.clear();
    sessionExpired_ = !hasSession();
    if (sessionExpired_ || !storage_ || local.chapterId.isEmpty() || !WiFi.isConnected()) return false;
    if (!waitForClock(this)) {
        status_ = "时间同步失败，无法上传进度";
        return false;
    }
    WeReadPosition before;
    if (!pullProgress(path, before)) return false;
    if (before.hasChapterOffset && before.chapterId == local.chapterId && before.offset == local.offset) {
        status_ = "阅读进度已一致";
        return true;
    }
    bool expired = false;
    bool acknowledged = false;
    if (!pushProgressOnce(path, local, expired, acknowledged)) {
        if (!expired || !renewProgressSession()) return false;
        expired = false;
        if (!pushProgressOnce(path, local, expired, acknowledged)) {
            if (expired) invalidateSession();
            return false;
        }
    }
    // The report response can acknowledge the write before getProgress reflects it.
    for (unsigned attempt = 0; attempt < (acknowledged ? 1U : 3U) && !cancelled() && WiFi.isConnected(); ++attempt) {
        if (!acknowledged) delay(1000);
        WeReadPosition remote;
        if (!pullProgress(path, remote)) {
            if (sessionExpired_) break;
            continue;
        }
        const bool samePosition = remote.hasChapterOffset && remote.chapterId == local.chapterId &&
            remote.offset == local.offset;
        Serial.printf("Y1 WeRead progress verification ack=%d same=%d chapter=%s offset=%lu\n",
            acknowledged, samePosition, remote.chapterId.c_str(), (unsigned long)remote.offset);
        if (samePosition) return true;
    }
    if (acknowledged) {
        status_.clear();
        return true;
    }
    if (sessionExpired_) return false;
    if (!cancelled()) status_ = "微信端尚未确认进度，请重试";
    return false;
}

bool WeReadClient::pushProgressOnce(const String& path, const WeReadPosition& local, bool& expired, bool& acknowledged) {
    const int slash = path.lastIndexOf('/');
    const int dot = path.lastIndexOf('.');
    if (slash < 0 || dot <= slash) return false;
    const String bookId = path.substring(slash + 1, dot);
    const String& chapterUid = local.chapterId;
    uint32_t chapterIndex = 0;
    {
        const String path = "/WeRead/." + bookId + ".catalog";
        File catalog = storage_->exists(path) ? storage_->open(path) : File();
        const bool indexed = catalog && catalogChapterIndex(catalog, chapterUid, chapterIndex);
        catalog.close();
        if (!indexed) {
            if (refreshCatalog(bookId, nullptr, expired) != WeReadCatalogIssue::None) return false;
            catalog=storage_->open(path);
            if(!catalog || !catalogChapterIndex(catalog,chapterUid,chapterIndex)) {
                status_="本机章节无法对应微信读书目录"; return false;
            }
        }
    }
    const uint32_t chapterOffset = local.offset;
    const unsigned percent = min(100U, local.percent);
    const String encodedBook = encodeId(bookId);
    const String encodedChapter = encodeId(chapterUid);
    const String readerPath = String("/web/reader/") + encodedBook + "k" + encodedChapter;
    const String referer = String(Host) + readerPath;
    WeReadTlsClient connection;
    HTTPClient http;
    int code = 0;
    ReaderPageSink signedPage(*this, true);
    const String page = requestWeRead("GET", readerPath, String(), cookieHeader(vid_, skey_, refreshToken_),
        15000, code, referer, &refreshToken_, preferences_, &skey_, &connection, &http, &signedPage);
    expired = requiresLogin(code, page, true);
    if (expired) return false;
    const String& psvts = signedPage.parameter();
    if (psvts.isEmpty() || code != 200) {
        Serial.printf("Y1 WeRead progress reader HTTP=%d token=%d\n", code, !psvts.isEmpty());
        return false;
    }
    const String& pclts = signedPage.progressCode();
    const String& readerToken = signedPage.progressToken();
    const String token = readerToken.isEmpty() ? String("3c5c8717f3daf09iop3423zafeqoi") : readerToken;
    const char* titleStart = local.title.c_str();
    const char* titleEnd = titleStart;
    for (unsigned length = 0; *titleEnd && length < 20; ++length) utf8Next(titleEnd);
    const String title(titleStart, titleEnd - titleStart);
    const String appId = webAppId();

    for (unsigned report = 0; report < 2; ++report) {
        if (cancelled()) return false;
        const uint32_t now = static_cast<uint32_t>(time(nullptr));
        const String pc = pclts.isEmpty() || pclts == "0" ? encodeId(String(now)) : pclts;
        const uint32_t randomNumber = report ? static_cast<uint32_t>(random(0, 1000)) : 0;
        const uint64_t timestampMs = uint64_t(now) * 1000 + millis() % 1000;
        const String digest = report ? sha256Hex(String(timestampMs) + randomNumber + token) : String();
        String query = "appId=" + appId + "&b=" + encodedBook + "&c=" + encodedChapter +
            "&ci=" + chapterIndex + "&co=" + chapterOffset + "&ct=" + now + "&pc=" + urlEncode(pc) +
            "&pr=" + percent + "&ps=" + urlEncode(psvts);
        if (report) query += "&rn=" + String(randomNumber) + "&sg=" + digest;
        query += "&sm=" + urlEncode(title);
        if (report) query += "&ts=" + String(timestampMs);
        String body = "{\"appId\":\"" + appId + "\",\"b\":\"" + encodedBook +
            "\",\"c\":\"" + encodedChapter + "\",\"ci\":" + chapterIndex + ",\"co\":" +
            chapterOffset + ",\"sm\":\"" + jsonEscape(title) + "\",\"pr\":" + percent +
            ",\"ct\":" + now + ",\"ps\":\"" + jsonEscape(psvts) + "\",\"pc\":\"" + jsonEscape(pc) + '"';
        if (report) body += ",\"ts\":" + String(timestampMs) + ",\"rn\":" + randomNumber +
            ",\"sg\":\"" + digest + '"';
        body += ",\"s\":\"" + signQuery(query) + "\"}";
        const String response = requestWeRead("POST", "/web/book/read", body,
            cookieHeader(vid_, skey_, refreshToken_), 15000, code, referer, &refreshToken_, preferences_, &skey_,
            &connection, &http);
        expired = requiresLogin(code, response);
        const long error = responseError(response);
        Serial.printf("Y1 WeRead progress %s chapter=%s index=%lu offset=%lu HTTP=%d error=%ld\n",
            report ? "report" : "enter", chapterUid.c_str(), (unsigned long)chapterIndex,
            (unsigned long)chapterOffset, code, error);
        if (expired || code != 200 || error) return false;
        if (response.length()) {
            std::unique_ptr<cJSON, decltype(&cJSON_Delete)> ack(cJSON_ParseWithOpts(response.c_str(), nullptr, true), cJSON_Delete);
            const auto* syncKey = cJSON_GetObjectItemCaseSensitive(ack.get(), "synckey");
            const bool accepted = boolField(response, "succ") || boolField(response, "succeed") ||
                cJSON_IsNumber(syncKey) || (cJSON_IsString(syncKey) && syncKey->valuestring[0]);
            if (!ack || !accepted) return false;
            if (report) acknowledged = true;
        }
    }
    return true;
}

String WeReadClient::fetchBookInfo(const WeReadBook& book) {
    const String resource = "/web/book/info?bookId=" + urlEncode(book.bookId);
    int code = 0;
    String info = requestWeRead("GET", resource, {}, cookieHeader(vid_, skey_, refreshToken_),
                                12000, code, {}, &refreshToken_, preferences_, &skey_);
    if (cancelled()) return {};
    if (requiresLogin(code, info)) invalidateSession();
    return code == 200 && !sessionExpired_ ? info : String();
}

WeReadCatalogIssue WeReadClient::refreshCatalog(const String& bookId, WeReadDetails* details, bool& expired) {
    using Issue = WeReadCatalogIssue;
    const String path = "/WeRead/." + bookId + ".catalog", tmp = path + ".part", old = path + ".old";
    expired = false;
    if (!storage_->exists(path) && storage_->exists(old) && !storage_->rename(old, path)) return Issue::Storage;

    CatalogSink sink(*this);
    int code = 0;
    const String prefix = requestWeRead("POST", "/web/book/chapterInfos", "{\"bookIds\":[\"" + bookId + "\"]}",
        cookieHeader(vid_, skey_, refreshToken_), 12000, code, {}, &refreshToken_, preferences_, &skey_, nullptr, nullptr, nullptr, &sink);
    expired = requiresLogin(code, prefix);
    if (cancelled() || expired) return Issue::Network;
    if (sink.issue() != Issue::None) return sink.issue();
    if (code != 200) return Issue::Network;

    const auto discard = [&](Issue issue) {
        storage_->remove(tmp);
        if (details) releaseChapters(*details);
        return issue;
    };
    const size_t accepted = sink.written();
    const bool committed = sink.persist(tmp);
    sink.clear();
    File f = committed ? storage_->open(tmp) : File();
    const size_t persisted = f ? f.size() : 0;
    const bool lengthOk = f && accepted && accepted == persisted;
    Serial.printf("Y1 WR catalog storage accepted=%u persisted=%u match=%u\n",
                  unsigned(accepted), unsigned(persisted), unsigned(lengthOk));
    Serial.printf("Y1 WR catalog book=%s http=%d bytes=%u\n", bookId.c_str(), code, unsigned(persisted));
    bool outOfMemory = false;
    bool parsed = false;
    if (lengthOk && !cancelled()) {
        parsed = details ? parseChapters(f, *details, outOfMemory, this)
                         : visitChapters(f, [](const String&, const String&) { return true; }, &outOfMemory, this);
    }
    f.close();
    if (cancelled()) return discard(Issue::Network);
    if (!lengthOk) return discard(Issue::Storage);
    if (!parsed) return discard(outOfMemory ? Issue::NoMemory : Issue::Invalid);

    const bool previous = storage_->exists(path);
    if (previous && ((storage_->exists(old) && !storage_->remove(old)) || !storage_->rename(path, old)))
        return discard(Issue::Storage);
    if (!storage_->rename(tmp, path)) {
        if (previous) storage_->rename(old, path);
        return discard(Issue::Storage);
    }
    if (previous) storage_->remove(old);
    Serial.println("Y1 WR catalog result=ok");
    return Issue::None;
}

bool WeReadClient::loadDetails(const WeReadBook& book, WeReadDetails& details) {
    details = {};
    if (!storage_) return false;
    const String prefix = "/WeRead/." + book.bookId;
    const auto read = [&](const String& path) {
        File file = storage_->open(path);
        return file ? file.readString() : String();
    };
    const auto save = [&](const String& path, const String& data) {
        File file = storage_->open(path, FILE_WRITE);
        if (file) file.print(data);
    };
    details.introduction = read(prefix + ".intro");
    details.trialOnly = book.trialOnly;
    if (hasSession() && WiFi.isConnected() && !cancelled()) {
        const String info = fetchBookInfo(book);
        if (info.length()) {
            details.trialOnly = onlyTrialAccess(info);
            if (details.trialOnly) markLegacyPreview(book);
        }
        const String intro = stringField(info, "intro");
        if (intro.length()) {
            details.introduction = intro;
            save(prefix + ".intro", intro);
        }
        WeReadBook withCover = book;
        if (withCover.cover.isEmpty()) withCover.cover = stringField(info, "cover");
        if (!sessionExpired_) fetchCover(withCover);
        if (!cancelled() && !sessionExpired_) {
            bool expired=false;
            details.catalogIssue = refreshCatalog(book.bookId, &details, expired);
            if(expired && !cancelled()) invalidateSession();
        }
    }
    details.sessionExpired = sessionExpired_ || !hasSession();
    if (details.chapterIds.empty() && !cancelled()) {
        const String path=prefix+".catalog";
        File cached = storage_->open(storage_->exists(path) ? path : path + ".old");
        bool outOfMemory = false;
        details.catalogFromCache = parseChapters(cached, details, outOfMemory, this);
        if (outOfMemory) details.catalogIssue = WeReadCatalogIssue::NoMemory;
    }
    return !cancelled();
}

bool WeReadClient::fetchCover(const WeReadBook& book) {
    if (!storage_ || book.cover.isEmpty() || !WiFi.isConnected() || cancelled()) return false;
    const String file = coverPath(book);
    if (storage_->exists(file)) return true;
    const String part = file + ".part";
    if (!fetchImage(*storage_, part, book.cover, *this)) return false;
    if (storage_->rename(part, file)) return true;
    storage_->remove(part);
    return false;
}

namespace {
String xmlEscape(String text) {
    text.replace("&", "&amp;");
    text.replace("<", "&lt;");
    text.replace(">", "&gt;");
    text.replace("\"", "&quot;");
    return text;
}

bool isZip(fs::FS& storage, const String& path) {
    File file = storage.open(path);
    uint8_t bytes[4];
    return file && file.read(bytes, sizeof(bytes)) == sizeof(bytes) && !memcmp(bytes, "PK\x03\x04", sizeof(bytes));
}

String imageExtension(File& file) {
    const char* extension = crossMuxImageExtension(file);
    return extension ? extension : "";
}

const char* imageMediaType(const String& path) {
    if (path.endsWith(".png")) return "image/png";
    if (path.endsWith(".gif")) return "image/gif";
    return "image/jpeg";
}

class WeReadEpub {
public:
    explicit WeReadEpub(File& output) {
        zip_.m_pIO_opaque = &output;
        zip_.m_pWrite = [](void* opaque, mz_uint64 offset, const void* data, size_t size) -> size_t {
            auto& file = *static_cast<File*>(opaque);
            if (file.position() != offset && !file.seek(offset)) return 0;
            return file.write(static_cast<const uint8_t*>(data), size);
        };
        open_ = output && mz_zip_writer_init(&zip_, 0);
    }
    ~WeReadEpub() { if (open_) mz_zip_writer_end(&zip_); }
    bool add(const String& path, const String& contents) {
        return open_ && mz_zip_writer_add_mem(&zip_, path.c_str(), contents.c_str(), contents.length(), 0);
    }
    bool addFile(const String& path, File& file) {
        return open_ && file && mz_zip_writer_add_read_buf_callback(&zip_, path.c_str(),
            [](void* opaque, mz_uint64 offset, void* data, size_t size) -> size_t {
                auto& input = *static_cast<File*>(opaque);
                if (input.position() != offset && !input.seek(offset)) return 0;
                const size_t read = input.read(static_cast<uint8_t*>(data), size);
                delay(1);
                return read;
            }, &file, file.size(), nullptr, nullptr, 0, 0, nullptr, 0, nullptr, 0);
    }
    bool finish() { return open_ && mz_zip_writer_finalize_archive(&zip_); }
private:
    mz_zip_archive zip_{};
    bool open_ = false;
};

constexpr char XhtmlStart[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\"><head><title>";

constexpr const char* ChapterTags[] = {"p", "div", "span", "br", "hr", "h1", "h2", "h3", "h4", "h5", "h6",
    "b", "strong", "i", "em", "u", "s", "sub", "sup", "blockquote", "ol", "ul", "li", "ruby", "rt", "rp",
    "pre", "code", "table", "thead", "tbody", "tr", "td", "th"};

struct ChapterXhtml {
    fs::FS& storage;
    File& output;
    File& assets;
    File& sourceOffsets;
    const WeReadClient& operation;
    const String& directory;
    const String& id;
    XML_Parser parser;
    uint64_t parserPrefixBytes;
    uint64_t sourceBytePosition;
    uint32_t sourceUtf16Offset;
    bool images;
    unsigned& missedImages;
    unsigned skip;
    unsigned image;
    bool failed;

    bool advanceSourceOffset(uint64_t target) {
        if (target < sourceBytePosition) return false;
        uint8_t buffer[256];
        while (sourceBytePosition < target) {
            const size_t wanted = min(sizeof(buffer), size_t(target - sourceBytePosition));
            const int count = sourceOffsets.read(buffer, wanted);
            if (count <= 0) return false;
            for (int i = 0; i < count; ++i) {
                const uint8_t byte = buffer[i];
                if ((byte & 0xC0) != 0x80) sourceUtf16Offset += byte >= 0xF0 ? 2 : 1;
            }
            sourceBytePosition += count;
        }
        return true;
    }

    void write(const String& text) { if (!failed) failed = !writeText(output, text); }

    void markOffset(uint32_t offset) {
        write("<y1-offset n=\"" + String(offset) + "\"/>");
    }

    static bool keep(const char* tag) {
        return std::any_of(std::begin(ChapterTags), std::end(ChapterTags),
                           [&](const char* candidate) { return strcmp(candidate, tag) == 0; });
    }

    static void start(void* opaque, const char* tag, const char** attributes) {
        auto& context = *static_cast<ChapterXhtml*>(opaque);
        if (context.skip || !strcmp(tag, "head") || !strcmp(tag, "style") || !strcmp(tag, "script")) {
            ++context.skip;
            return;
        }
        if (keep(tag)) context.write(String("<") + tag + ">");
        if (!context.images || context.failed || !isImageTag(tag)) return;
        ChapterImageSource image;
        for (; *attributes; attributes += 2) image.set(attributes[0], attributes[1]);
        const String base = context.id + "-asset-" + String(context.image++);
        const String part = context.directory + "/" + base;
        if (!image.fetch(context.storage, part, context.operation, context.missedImages)) return;
        File input = context.storage.open(part);
        const String extension = imageExtension(input);
        input.close();
        const String name = base + extension;
        if (extension.isEmpty() || !context.storage.rename(part, context.directory + "/" + name) ||
            !writeText(context.assets, name + '\n')) {
            context.storage.remove(part);
            context.failed = true;
            return;
        }
        context.write("<img src=\"" + name + "\" alt=\"\"/>");
    }

    static void end(void* opaque, const char* tag) {
        auto& context = *static_cast<ChapterXhtml*>(opaque);
        if (context.skip) --context.skip;
        else if (keep(tag)) context.write(String("</") + tag + ">");
    }

    static void text(void* opaque, const char* text, int length) {
        auto& context = *static_cast<ChapterXhtml*>(opaque);
        if (context.skip) return;
        const auto byteIndex = XML_GetCurrentByteIndex(context.parser);
        if (byteIndex < 0 || uint64_t(byteIndex) < context.parserPrefixBytes ||
            !context.advanceSourceOffset(uint64_t(byteIndex) - context.parserPrefixBytes)) {
            context.failed = true;
            return;
        }
        const char* cursor = text;
        const char* end = text + length;
        uint32_t nativeOffset = context.sourceUtf16Offset;
        context.markOffset(nativeOffset);
        while (cursor < end) {
            const char* next = cursor;
            const uint32_t codepoint = utf8Next(next);
            if (next > end) next = end;
            context.write(xmlEscape(String(cursor, next - cursor)));
            nativeOffset += codepoint >= 0x10000 ? 2 : 1;
            const bool whitespace = codepoint == ' ' || codepoint == '\t' || codepoint == '\r' || codepoint == '\n';
            const bool whitespaceRunEnded = whitespace &&
                (next == end || (next[0] != ' ' && next[0] != '\t' && next[0] != '\r' && next[0] != '\n'));
            if (whitespaceRunEnded) context.markOffset(nativeOffset);
            cursor = next;
        }
    }
};

bool saveChapterXhtml(fs::FS& sd, const String& directory, const String& id, const String& decoded,
                      const String& title, bool images, const WeReadClient& operation, unsigned& missedImages) {
    const String path = directory + "/" + id + ".xhtml";
    const String assetsPath = directory + "/" + id + ".assets";
    File input = sd.open(decoded);
    File output = sd.open(path, FILE_WRITE);
    File assets = images ? sd.open(assetsPath, FILE_WRITE) : File();
    File sourceOffsets = sd.open(decoded);
    if (!input || !output || !sourceOffsets || (images && !assets)) return false;
    XML_Parser parser = XML_ParserCreate(nullptr);
    if (!parser) return false;
    ChapterXhtml context{sd, output, assets, sourceOffsets, operation, directory, id, parser, 0, 0, 0,
                         images, missedImages, 0, 0, false};
    XML_SetUserData(parser, &context);
    XML_SetElementHandler(parser, ChapterXhtml::start, ChapterXhtml::end);
    XML_SetCharacterDataHandler(parser, ChapterXhtml::text);
    context.write(String(XhtmlStart) + xmlEscape(title) + "</title></head><body>");
    uint8_t buffer[2048];
    const size_t length = input.size();
    size_t size = min(sizeof(buffer), length);
    bool ok = size && readChapterBlock(sd, input, decoded, 0, buffer, size);
    const char* const bytes = reinterpret_cast<const char*>(buffer);
    const char* start = bytes;
    const bool hasBom = ok && size >= 3 && !memcmp(start, "\xef\xbb\xbf", 3);
    if (hasBom) {
        start += 3;
        context.sourceBytePosition = 3;
        sourceOffsets.seek(3);
    }
    while (ok && start < bytes + size && isspace(static_cast<unsigned char>(*start))) ++start;
    const size_t prefixSize = bytes + size - start;
    const bool document = ok && ((prefixSize >= 5 && (!memcmp(start, "<?xml", 5) || !memcmp(start, "<html", 5))) ||
        (prefixSize >= 9 && !memcmp(start, "<!DOCTYPE", 9)));
    context.parserPrefixBytes = document ? 0 : 9;
    if (ok && !document) ok = XML_Parse(parser, "<chapter>", 9, false) == XML_STATUS_OK;
    for (size_t offset = 0; ok && offset < length && !context.failed && !operation.cancelled();) {
        if (offset) {
            size = min(sizeof(buffer), length - offset);
            if (!readChapterBlock(sd, input, decoded, offset, buffer, size)) {
                ok = false;
                break;
            }
        }
        ok = XML_Parse(parser, bytes, size, false) == XML_STATUS_OK;
        offset += size;
        delay(1);
    }
    ok = ok && !context.failed && !operation.cancelled() &&
        XML_Parse(parser, document ? "" : "</chapter>", document ? 0 : 10, true) == XML_STATUS_OK;
    if (!ok && !operation.cancelled()) Serial.printf("Y1 WeRead chapter XHTML failed XML=%d at=%ld bytes=%u\n",
        int(XML_GetErrorCode(parser)), long(XML_GetCurrentByteIndex(parser)), unsigned(length));
    XML_ParserFree(parser);
    context.write("</body></html>");
    output.close();
    assets.close();
    if (ok && !context.failed) return true;
    sd.remove(path);
    sd.remove(assetsPath);
    return false;
}

bool packageWeReadBook(fs::FS& sd, const String& stage, const String& ready, const WeReadBook& book, const WeReadDetails& details,
                       unsigned first, unsigned last, const std::vector<bool>& previews, const WeReadClient& operation) {
    File output = sd.open(ready + "/book.epub", FILE_WRITE);
    WeReadEpub epub(output);
    if (!epub.add("mimetype", "application/epub+zip") || !epub.add("META-INF/container.xml",
        "<?xml version=\"1.0\"?><container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
        "<rootfiles><rootfile full-path=\"OEBPS/book.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>")) return false;
    const String title = xmlEscape(book.title);
    String manifest = "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>";
    String spine, navigation;
    // The bookshelf already shares one cover per book; do not duplicate it in each chapter.
    const String temporary = stage + "/chapter.xhtml";
    for (unsigned i = first; i <= last && !operation.cancelled(); ++i) {
        const String chapter = xmlEscape(details.chapterTitles[i].c_str());
        const String label = previews[i - first] ? "试读 · " + chapter : chapter;
        const String id = "c" + String(i);
        const String name = id + ".xhtml";
        manifest += "<item id=\"" + id + "\" href=\"" + name + "\" media-type=\"application/xhtml+xml\"/>";
        spine += "<itemref idref=\"" + id + "\"/>";
        navigation += "<li><a href=\"" + name + "\">" + label + "</a></li>";
        const String xhtmlPath = stage + "/" + name;
        File xhtml = sd.exists(xhtmlPath) ? sd.open(xhtmlPath) : File();
        if (xhtml) {
            if (!epub.addFile("OEBPS/" + name, xhtml)) return false;
            xhtml.close();
            File assets = sd.open(stage + "/" + id + ".assets");
            while (assets && assets.available() && !operation.cancelled()) {
                const String asset = assets.readStringUntil('\n');
                File image = sd.open(stage + "/" + asset);
                if (!epub.addFile("OEBPS/" + asset, image)) return false;
                manifest += "<item id=\"" + asset + "\" href=\"" + asset + "\" media-type=\"" +
                    imageMediaType(asset) + "\"/>";
            }
            continue;
        }
        const String textPath = stage + "/" + id + ".txt";
        File contents = sd.open(textPath);
        File anchors = sd.open(textPath + ".anchors");
        if (!anchors || anchors.size() % sizeof(ChapterAnchor)) return false;
        ChapterAnchor anchor{};
        auto readAnchor = [&]() { return anchors.read(reinterpret_cast<uint8_t*>(&anchor), sizeof(anchor)) == sizeof(anchor); };
        bool hasAnchor = readAnchor();
        File document = sd.open(temporary, FILE_WRITE);
        if (!document || !contents ||
            !writeText(document, String(XhtmlStart) + chapter + "</title></head><body><p>")) return false;
        String text;
        text.reserve(1032);
        uint8_t buffer[2048];
        const size_t length = contents.size();
        size_t offset = 0;
        while (offset < length && !operation.cancelled()) {
            const size_t count = min(sizeof(buffer), length - offset);
            if (!readChapterBlock(sd, contents, textPath, offset, buffer, count)) return false;
            for (size_t i = 0; i < count; ++i, ++offset) {
                if (hasAnchor && offset == anchor.textByte) {
                    text += "<y1-offset n=\"" + String(anchor.sourceUtf16) + "\"/>";
                    hasAnchor = readAnchor();
                }
                const uint8_t byte = buffer[i];
                if (byte == '\f') {
                    const String image = id + "-image-" + String(offset);
                    File source = sd.open(stage + "/" + image);
                    const String extension = imageExtension(source);
                    if (extension.length()) {
                        const String imageFile = image + extension;
                        if (!epub.addFile("OEBPS/" + imageFile, source)) return false;
                        manifest += "<item id=\"" + image + "\" href=\"" + imageFile + "\" media-type=\"" +
                            imageMediaType(extension) + "\"/>";
                        text += "</p><p><img src=\"" + imageFile + "\" alt=\"\"/></p><p>";
                    }
                } else if (byte == '\n') text += "</p><p>";
                else if (byte == '&') text += "&amp;";
                else if (byte == '<') text += "&lt;";
                else if (byte == '>') text += "&gt;";
                else if (byte >= 32 || byte == '\t') text += static_cast<char>(byte);
                if (text.length() >= 1024) {
                    if (!writeText(document, text)) return false;
                    text.clear();
                }
            }
            delay(1);
        }
        if (operation.cancelled() || !writeText(document, text) || !writeText(document, "</p></body></html>")) return false;
        document.close();
        document = sd.open(temporary);
        if (!epub.addFile("OEBPS/" + name, document)) return false;
        document.close();
    }
    sd.remove(temporary);
    return !operation.cancelled() && epub.add("OEBPS/nav.xhtml", String(XhtmlStart) + title +
        "</title></head><body><nav epub:type=\"toc\"><ol>" + navigation + "</ol></nav></body></html>") &&
        epub.add("OEBPS/book.opf", String("<?xml version=\"1.0\" encoding=\"utf-8\"?>") +
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"id\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:identifier id=\"id\">weread:" + xmlEscape(book.bookId) +
        "</dc:identifier><dc:title>" + title + "</dc:title><dc:creator>" + xmlEscape(book.author) +
        "</dc:creator><dc:language>zh</dc:language><meta property=\"dcterms:modified\">2000-01-01T00:00:00Z</meta>"
        "</metadata><manifest>" + manifest + "</manifest><spine>" + spine + "</spine></package>") && epub.finish();
}
}

String WeReadClient::serialPath(const WeReadBook& book, const String& cid) const {
    if (cid.isEmpty() || shelfOwner_.isEmpty()) return {};
    for (unsigned i=0;i<cid.length();++i) if (!isalnum((unsigned char)cid[i])) return {};
    return serialRoot(book) + "/" + shelfOwner_ + "-" + cid + "/" + book.bookId + ".epub";
}

bool WeReadClient::cachedCatalog(const WeReadBook& book, WeReadDetails& details) const {
    details = {};
    if (!storage_) return false;
    const String path="/WeRead/."+book.bookId+".catalog";
    File f=storage_->open(storage_->exists(path)?path:path+".old");
    details.trialOnly = book.trialOnly;
    bool outOfMemory = false;
    details.catalogFromCache = parseChapters(f, details, outOfMemory);
    if (outOfMemory) details.catalogIssue = WeReadCatalogIssue::NoMemory;
    return details.catalogFromCache;
}

void WeReadClient::rememberSerial(const String& path) const {
    int pos = path.indexOf(".serial/");
    if (!storage_ || pos < 0) return;
    String ref = path.substring(0,pos+7) + "/last-" + shelfOwner_;
    File f = storage_->open(ref, FILE_WRITE);
    if (f) f.print(path);
}

bool WeReadClient::downloadBook(const WeReadBook& book, const WeReadDetails& details, unsigned first,
                                unsigned last, bool images, String& path) {
    path.clear();
    if (!storage_ || first>last || last>=details.chapterIds.size() || last>=details.chapterTitles.size()) return false;
    const bool all = first==0 && last+1==details.chapterIds.size();
    const String root = serialRoot(book);
    if (all && storage_->exists(bundlePath(epubPath(book))+"/whole-"+shelfOwner_) && storage_->exists(archivePath(*storage_,epubPath(book)))) {
        path=epubPath(book); completed_.store(last-first+1); status_="整本 EPUB 已缓存"; return true;
    }
    if (!storage_->exists(root) && !storage_->mkdir(root)) { status_="无法创建章节目录"; return false; }
    for (unsigned i=first;i<=last && !cancelled();++i) {
        String unit = serialPath(book,details.chapterIds[i].c_str());
        if (unit.isEmpty()) return false;
        String flag = cacheFile(*storage_,unit,"complete");
        File f = flag.length() ? storage_->open(flag) : File();
        const int mode = f ? f.read() : -1; f.close();
        if ((mode!='I' && (images || mode!='T')) || !storage_->exists(archivePath(*storage_,unit))) {
            String dir = unit.substring(0,unit.lastIndexOf('/'));
            if (!storage_->exists(dir) && !storage_->mkdir(dir)) {status_="无法创建章节缓存"; return false;}
            if (!downloadUnit(book,details,i,images,all,unit)) return false;
            if (unit==epubPath(book)) { path=unit; completed_.store(last-first+1); return true; }
        }
        if (!storage_->exists(root + "/last-" + shelfOwner_)) rememberSerial(unit);
        if (i==first) path=unit;
        completed_.store(i-first+1);
    }
    if (cancelled()) { status_="已取消下载"; return false; }
    status_=previewChapters()?"下载完成，含试读内容":"所选章节已缓存";
    return true;
}

bool WeReadClient::downloadUnit(const WeReadBook& book,const WeReadDetails& details,unsigned first,
                                bool images,bool all,String& path) {
    unsigned last=first;
    String finalPath=path;
    path.clear();
    status_.clear();
    if (!storage_ || !hasSession() || !WiFi.isConnected()) {
        status_ = "微信读书需要 Wi-Fi 和有效登录";
        return false;
    }
    if (!waitForClock(this)) {
        status_ = "时间同步失败，无法下载正文";
        return false;
    }
    const auto& chapterIds = details.chapterIds;
    if (first > last || last >= chapterIds.size() || last >= details.chapterTitles.size()) return false;
    bool trialOnly = details.trialOnly;
    String bundle = bundlePath(finalPath);
    const String stage = bundle + ".part-" + vid_ + (images ? "-images" : "-text");
    const String ready = bundle + ".ready";
    String backup = bundle + ".old";
    auto& sd = *storage_;
    if ((!sd.exists(stage) && !sd.mkdir(stage)) || !removeBundle(sd, ready) || !sd.mkdir(ready)) {
        status_ = "无法创建微信读书缓存文件";
        return false;
    }
    const String shard0 = stage + "/shard0";
    const String shard1 = stage + "/shard1";
    const String shard3 = stage + "/shard3";
    const String encoded = stage + "/encoded";
    const String decoded = stage + "/decoded";
    String wholeBook;
    std::vector<bool> previews(last - first + 1, false);
    unsigned missedImages = 0;
    const bool saved = [&] {
        WeReadTlsClient connection;
        HTTPClient http;
        String psvts;
        const String encodedBook = encodeId(book.bookId);
        for (unsigned i = first; i <= last && !cancelled(); ++i) {
            const String prefix = stage + "/c" + String(i);
            const String text = prefix + ".txt";
            const String xhtml = prefix + ".xhtml";
            const String done = prefix + ".done";
            const bool paid = i < details.chapterPaid.size() && details.chapterPaid[i];
            const String markerValue = String("8:") + chapterIds[i].c_str();
            File marker = sd.open(done);
            const bool existing = marker && marker.readString() == markerValue &&
                (nonEmptyFile(sd, xhtml) || (nonEmptyFile(sd, text) && sd.exists(text + ".anchors")));
            marker.close();
            if (existing) {

                Serial.printf("Y1 WeRead chapter %u/%u resumed\n", i - first + 1, last - first + 1);
                continue;
            }
            const String readerPath = String("/web/reader/") + encodedBook + "k" + encodeId(chapterIds[i].c_str());
            const String referer = String(Host) + readerPath;
            bool downloaded = false;
            bool plain = false;
            for (unsigned attempt = 0; attempt < 3 && !cancelled(); ++attempt) {
                if (psvts.isEmpty()) {
                    int code = 0;
                    ReaderPageSink signedPage(*this);
                    const String page = requestWeRead("GET", readerPath, {}, cookieHeader(vid_, skey_, refreshToken_),
                        8000, code, referer, &refreshToken_, preferences_, &skey_, &connection, &http, &signedPage);
                    if (requiresLogin(code, page, true)) {
                        if (!renewProgressSession()) return false;
                        continue;
                    }
                    psvts = signedPage.parameter();
                    if (psvts.isEmpty() && !cancelled() && (code == 200 || code == 403)) {
                        ReaderPageSink anonymousPage(*this);
                        requestWeRead("GET", readerPath, {}, {}, 8000, code, referer,
                            nullptr, nullptr, nullptr, &connection, &http, &anonymousPage);
                        psvts = anonymousPage.parameter();
                    }
                    if (psvts.isEmpty()) continue;
                }
                const String body = contentBody(book.bookId, chapterIds[i].c_str(), psvts);
                bool expired = false;
                bool retry = false;
                plain = false;
                const auto fetch = [&](const String& file, const char* endpoint, bool primary = false) {
                    if (cancelled() || expired || retry || body.isEmpty()) return false;
                    const int code = downloadResponseToFile(sd, file, endpoint, body,
                        cookieHeader(vid_, skey_, refreshToken_), referer, *this, connection, http);
                    String response;
                    if (code == 200) {
                        if (primary && isZip(sd, file)) { wholeBook = file; return true; }
                        File input = sd.open(file);
                        while (input && input.available() && isspace(static_cast<unsigned char>(input.peek()))) input.read();
                        if (input && input.available() && input.peek() == '{') {
                            char prefix[1024];
                            const auto size = input.readBytes(prefix, sizeof(prefix) - 1);
                            prefix[size] = '\0';
                            response = prefix;
                        }
                        response.trim();
                    }
                    expired = requiresLogin(code, response, true);
                    String emptyProbe = response;
                    if (emptyProbe.length() <= 16) {
                        emptyProbe.replace(" ", "");
                        emptyProbe.replace("\r", "");
                        emptyProbe.replace("\n", "");
                        emptyProbe.replace("\t", "");
                    }
                    retry = code == 403 || code == 204 || code == 0 || emptyProbe == "{}";
                    if (expired || retry || code != 200) return false;
                    if (primary && idField(response, "bookId").length()) { plain = true; return true; }
                    const bool valid = shardMd5(sd, file);
                    if (!valid) Serial.printf("Y1 WeRead chapter=%u invalid shard %s err=%s\n", i + 1,
                        endpoint, idField(response, "errCode").c_str());
                    return valid;
                };
                const bool primary = fetch(shard0, "/web/book/chapter/e_0", true);
                if (wholeBook.length()) break;
                const bool shards = primary && (plain ?
                    fetch(shard0, "/web/book/chapter/t_0") && fetch(shard1, "/web/book/chapter/t_1") :
                    fetch(shard1, "/web/book/chapter/e_1") && fetch(shard3, "/web/book/chapter/e_3"));
                if (expired && !renewProgressSession()) return false;
                if (expired || retry) {
                    psvts.clear();
                    if (!cancelled()) delay(500 * (attempt + 1));
                    continue;
                }
                downloaded = shards && combineShards(sd, shard0, shard1, plain ? String() : shard3, encoded) &&
                    restoreShuffle(sd, encoded) && decodeBase64File(sd, encoded, decoded) && nonEmptyFile(sd, decoded);
                if (shards && !downloaded) Serial.printf("Y1 WeRead chapter=%u decode failed\n", i + 1);
                if (downloaded && isZip(sd, decoded)) wholeBook = decoded;
                break;
            }
            if (wholeBook.length()) break;
            if (!downloaded) {
                Serial.printf("Y1 WeRead download failed chapter=%u completed=%u\n", i + 1, completed_.load());
                status_ = "微信读书正文下载失败";
                return false;
            }
            const bool preview = isChapterPreview(sd, decoded, paid, plain);
            if (preview) {
                previews[i - first] = true;
                previewCount_.fetch_add(1);
                Serial.printf("Y1 WeRead chapter=%u preview included\n", i + 1);
            }
            sd.remove(done);
            sd.remove(xhtml);
            sd.remove(text);
            unsigned chapterImageFailures = 0;
            if (plain || preview || !saveChapterXhtml(sd, stage, "c" + String(i), decoded, details.chapterTitles[i].c_str(), images,
                                         *this, chapterImageFailures)) {
                if (cancelled()) return false;
                chapterImageFailures = 0;
                if (!appendChapterTextFromFile(sd, text, decoded, images ? prefix : String(), *this, chapterImageFailures)) {
                    Serial.printf("Y1 WeRead chapter %u write failed errno=%d\n", i + 1, errno);
                    status_ = "微信读书正文保存失败";
                    return false;
                }
            }
            missedImages += chapterImageFailures;
            if (!preview && !chapterImageFailures) {
                marker = sd.open(done, FILE_WRITE);
                if (!marker || !writeText(marker, markerValue)) return false;
            }

            Serial.printf("Y1 WeRead chapter %u/%u saved\n", i - first + 1, last - first + 1);
            delay(1);
        }
        if (cancelled()) return false;
        if (wholeBook.length()) {
            if (!all) {
                status_ = "此书提供整本 EPUB，请选择下载全书";
                return false;
            }
            first=0; last=chapterIds.size()-1;
            finalPath=epubPath(book); bundle=bundlePath(finalPath); backup=bundle+".old";
            if (!sd.rename(wholeBook, ready + "/book.epub")) return false;
            completed_.store(last + 1);
        } else if (!packageWeReadBook(sd, stage, ready, book, details, first, last, previews, *this)) {
            status_ = "微信读书 EPUB 打包失败";
            return false;
        }
        BookArchive archive(sd);
        if (!archive.open(ready + "/book.epub") || !archive.readMetadata()) {
            status_ = "微信读书 EPUB 无法打开";
            return false;
        }
        {
            File marker = sd.open(ready + "/preview", FILE_WRITE);
            const unsigned previewsSaved = wholeBook.isEmpty() && previews.front() ? 1 : 0;
            const String classification = previewsSaved ? String(previewsSaved) : (trialOnly ? "1" : "full");
            if (!marker || !writeText(marker, classification)) return false;
        }
        if (wholeBook.isEmpty() && !previews.front() && !missedImages && !trialOnly) {
            File flag = sd.open(ready+"/complete", FILE_WRITE);
            if (!flag || flag.write(images?'I':'T')!=1) return false;
        }
        if (wholeBook.length() && !trialOnly) {
            File flag=sd.open(ready+"/whole-"+shelfOwner_,FILE_WRITE);
            if (!flag || flag.write(1)!=1) return false;
        }
        File chapters = sd.open(ready + "/chapters", FILE_WRITE);
        File range = sd.open(ready + "/range", FILE_WRITE);
        if (!chapters || !range || !writeText(range, String(chapterIds.size()) + ' ' + String(last - first + 1)) ||
            !writeText(chapters, String(wholeBook.isEmpty() ? "chapters\n" : "whole\n"))) return false;
        for (unsigned i = first; i <= last; ++i) {
            String title = details.chapterTitles[i].c_str();
            title.replace('\n', ' ');
            title.replace('\t', ' ');
            if (!writeText(chapters, String(chapterIds[i].c_str()) + '\t' + String(i) + '\t' + title + '\n')) return false;
        }
        return true;
    }();
    for (const auto& file : {shard0, shard1, shard3, encoded, decoded}) sd.remove(file);
    if (saved && !cancelled()) {
        const bool hadBundle = sd.exists(bundle);
        if ((!hadBundle || (removeBundle(sd, backup) && sd.rename(bundle, backup))) && sd.rename(ready, bundle)) {
            removeBundle(sd, backup);
            removeBundle(sd, stage);
            if (wholeBook.length()) sd.remove(serialRoot(book)+"/last-"+shelfOwner_);
            path = finalPath;
            if (trialOnly || (wholeBook.isEmpty() && previewChapters())) status_ = "已保存试读版，购买后可重新下载";
            else status_ = missedImages ? "正文已下载，部分插图未能保存" : "微信读书正文下载完成";
            return true;
        }
        if (hadBundle && !sd.exists(bundle)) sd.rename(backup, bundle);
        status_ = "微信读书正文保存失败";
    }
    removeBundle(sd, ready);
    if (cancelled()) status_ = "已取消下载";
    else if (status_.isEmpty()) status_ = "微信读书正文保存失败";
    return false;
}
