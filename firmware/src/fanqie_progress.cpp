#include "fanqie_progress.h"
#include <algorithm>
#include <cstdlib>

namespace fqprogress {
Reply check(const JsonDocument& json) {
    if (!json["code"].is<int>()) return Reply::Error;
    const int code = json["code"];
    if (!code) return Reply::Ok;
    const std::string message = json["message"] | "";
    return code == 101108 || message.find("登录") != std::string::npos ? Reply::Login : Reply::Error;
}

static std::string id(JsonVariantConst value) {
    if (value.is<const char*>()) return value.as<const char*>();
    return value.is<uint64_t>() ? value.as<std::string>() : std::string();
}

static std::optional<uint32_t> cursorField(JsonVariantConst value) {
    if (value.is<uint32_t>()) return value.as<uint32_t>();
    const auto* text = value.as<const char*>();
    if (!text || !*text || std::string_view(text).find_first_not_of("0123456789") != std::string_view::npos) return {};
    const auto number = std::strtoull(text, nullptr, 10);
    return number <= UINT32_MAX ? std::optional<uint32_t>(number) : std::nullopt;
}

Reply read(const JsonDocument& json, const std::string& book, Position& result) {
    const Reply status = check(json);
    if (status != Reply::Ok) return status;
    if (!json["data"].is<JsonArrayConst>()) return Reply::Error;
    Position found;
    for (JsonObjectConst row : json["data"].as<JsonArrayConst>()) {
        if (id(row["book_id"]) != book) continue;
        const auto chapter = id(row["item_id"]);
        if (chapter.empty() || chapter.find_first_not_of("0123456789") != std::string::npos) return Reply::Error;
        const auto stamp = row["read_timestamp_ms"].as<uint64_t>();
        if (stamp < found.timestamp) continue;
        found = {chapter == "0" ? "" : chapter, stamp, {}};
        const auto paragraph = cursorField(row["paragraph_id"]);
        const auto offset = cursorField(row["paragraph_offset"]);
        if (!found.chapter.empty() && paragraph && offset) found.cursor = Cursor{*paragraph, *offset};
    }
    result = found;
    return Reply::Ok;
}

void addLookupBook(JsonDocument& json, const char* book) {
    json["book_ids"]["0"].add(std::strtoull(book, nullptr, 10));
}

void makeUpdate(JsonDocument& json, const char* book, const Position& local, uint64_t nowMs) {
    auto row = json["books"].to<JsonArray>().add<JsonObject>();
    row["book_id"] = book;
    row["book_type"] = 0;
    row["item_id"] = local.chapter;
    row["read_timestamp_ms"] = nowMs;
    row["progress_type"] = 0;
    row["page_index"] = 0;
    if (local.cursor) {
        // The mobile upload endpoint expects an ID string, even for a numeric paragraph.
        row["paragraph_id"] = std::to_string(local.cursor->paragraph);
        row["paragraph_offset"] = local.cursor->offset;
    }
    row["page_progress_rate"] = 0;
    row["is_listen_mode"] = false;
    row["is_local_book"] = false;
    row["check_timestamp"] = true;
}

static size_t nextCodePoint(std::string_view text, size_t at) {
    const auto lead = static_cast<unsigned char>(text[at]);
    const size_t bytes = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    return std::min(at + bytes, text.size());
}

static size_t bodyStart(std::string_view text) {
    const size_t end = text.find('\n');
    return end == text.npos ? text.size() : text.find_first_not_of('\n', end);
}

std::optional<Cursor> cursorAt(std::string_view text, size_t byteOffset) {
    size_t at = bodyStart(text);
    if (at >= text.size()) return {};
    Cursor result;
    while (at < byteOffset && at < text.size()) {
        const size_t end = text.find("\n\n", at);
        const size_t stop = std::min({end, byteOffset, text.size()});
        while (at < stop) {
            const auto next = nextCodePoint(text, at);
            if (next > stop) return result;
            result.offset += next - at == 4 ? 2 : 1;
            at = next;
        }
        if (at != end || end + 2 > byteOffset) break;
        const auto next = text.find_first_not_of('\n', end + 2);
        if (next == text.npos || next > byteOffset) break;
        at = next;
        ++result.paragraph;
        result.offset = 0;
    }
    return result;
}

std::optional<size_t> offsetAt(std::string_view text, Cursor cursor) {
    size_t at = bodyStart(text);
    for (uint32_t i = 0; i < cursor.paragraph && at < text.size(); ++i) {
        const auto end = text.find("\n\n", at);
        at = end == text.npos ? text.npos : text.find_first_not_of('\n', end + 2);
    }
    if (at >= text.size()) return {};
    const size_t end = std::min(text.find("\n\n", at), text.size());
    while (cursor.offset && at < end) {
        const auto next = nextCodePoint(text, at);
        const uint32_t units = next - at == 4 ? 2 : 1;
        if (cursor.offset < units) return at;
        cursor.offset -= units;
        at = next;
    }
    return cursor.offset ? std::nullopt : std::optional<size_t>(at);
}

void makeHistory(JsonDocument& json, const char* book, uint64_t stamp) {
    auto row = json["update_datas"].to<JsonArray>().add<JsonObject>();
    row["book_id"] = std::strtoull(book, nullptr, 10);
    row["book_type"] = 0;
    row["read_timestamp_ms"] = stamp;
    row["is_delete"] = false;
}
}
