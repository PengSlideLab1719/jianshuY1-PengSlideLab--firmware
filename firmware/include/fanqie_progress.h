#pragma once

#include <ArduinoJson.h>
#include <optional>
#include <string>
#include <string_view>

namespace fqprogress {
struct Cursor {
    uint32_t paragraph = 0;
    uint32_t offset = 0;
    bool operator==(const Cursor& rhs) const { return paragraph == rhs.paragraph && offset == rhs.offset; }
};
struct Position {
    std::string chapter;
    uint64_t timestamp = 0;
    std::optional<Cursor> cursor;
    bool samePlace(const Position& rhs) const { return chapter == rhs.chapter && cursor == rhs.cursor; }
    bool operator==(const Position& rhs) const { return samePlace(rhs) && timestamp == rhs.timestamp; }
};
enum class Reply { Ok, Login, Error };
Reply check(const JsonDocument& json);
Reply read(const JsonDocument& json, const std::string& book, Position& result);
void makeUpdate(JsonDocument& json, const char* book, const Position& local, uint64_t nowMs);

// Cached TXT starts with the chapter title. Cursor offsets count UTF-16 units in the body.
std::optional<Cursor> cursorAt(std::string_view text, size_t byteOffset);
std::optional<size_t> offsetAt(std::string_view text, Cursor cursor);

void makeHistory(JsonDocument& json, const char* book, uint64_t stamp);
void addLookupBook(JsonDocument& json, const char* book);

enum class Upload { Confirmed, Conflict, Unconfirmed, Failed };

template<class Read, class Write, class Pause>
Upload uploadPosition(const Position& expected, const Position& local, Read readCurrent, Write writeLocal, Pause waitForServer) {
    Position current;
    if (!readCurrent(current)) return Upload::Failed;
    if (!(current == expected)) return Upload::Conflict;
    if (current.samePlace(local)) return Upload::Confirmed;
    if (!writeLocal()) return Upload::Failed;
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        if (attempt) waitForServer();
        if (!readCurrent(current)) return Upload::Failed;
        if (current.samePlace(local)) return Upload::Confirmed;
        if (!(current == expected)) {
            // The API may accept a chapter and timestamp while discarding its position.
            if (current.chapter == local.chapter && !current.cursor) return Upload::Unconfirmed;
            return Upload::Conflict;
        }
    }
    return Upload::Unconfirmed;
}
}
