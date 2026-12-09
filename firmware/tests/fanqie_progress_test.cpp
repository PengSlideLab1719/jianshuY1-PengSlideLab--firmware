#include "fanqie_progress.h"
#include <cassert>
#include <iostream>

using namespace fqprogress;

int main() {
    JsonDocument json;
    Position p;
    auto parse = [&](const char* body) {
        assert(!deserializeJson(json, body));
        return read(json, "7069948840148732967", p);
    };
    assert(parse(R"({"code":0,"data":[{"book_id":"99","item_id":"1"},{"book_id":7069948840148732967,"item_id":"7141275795896402469","read_timestamp_ms":"1700000000123"}]})") == Reply::Ok);
    assert(p.chapter == "7141275795896402469" && p.timestamp == 1700000000123ULL);
    assert(!p.cursor);
    assert(parse(R"({"code":0,"data":[{"book_id":"7069948840148732967","item_id":"72","paragraph_id":"3","paragraph_offset":19,"read_timestamp_ms":1700000000123}]})") == Reply::Ok);
    const Cursor phone{3, 19};
    assert(p.cursor == phone);
    assert(parse(R"({"code":0,"data":[]})") == Reply::Ok && p.chapter.empty());
    assert(parse(R"({"code":-1,"message":"请先登录","data":{}})") == Reply::Login);
    assert(parse(R"({"code":0,"data":{}})") == Reply::Error);
    json.clear();
    addLookupBook(json, "7069948840148732967");
    assert(json["book_ids"]["0"][0].as<uint64_t>() == 7069948840148732967ULL);
    json.clear();
    makeUpdate(json, "71", Position{"72", 0, phone}, 1700000000123ULL);
    auto row = json["books"][0];
    assert(row["book_id"] == "71" && row["item_id"] == "72" && row["book_type"] == 0);
    assert(row["read_timestamp_ms"].as<uint64_t>() == 1700000000123ULL && row["check_timestamp"] == true);
    assert(row["paragraph_id"].is<const char*>() && row["paragraph_id"] == "3" && row["paragraph_offset"] == 19);
    json.clear();
    makeHistory(json, "71", 1700000000123ULL);
    assert(json["update_datas"][0]["book_id"] == 71 && json["update_datas"][0]["is_delete"] == false);

    const std::string chapter = u8"Title\n\n\u7532\U0001f600\u4e59\n\n\u4e19\u4e01\n\n";
    const size_t first = chapter.find(u8"\u7532"), second = chapter.find(u8"\u4e19");
    const Cursor start{0, 0}, afterEmoji{0, 3}, nextParagraph{1, 1};
    assert(cursorAt(chapter, 0) == start && cursorAt(chapter, first + 7) == afterEmoji);
    assert(offsetAt(chapter, afterEmoji) == first + 7);
    assert(cursorAt(chapter, second + 3) == nextParagraph && offsetAt(chapter, nextParagraph) == second + 3);
    assert(!offsetAt(chapter, Cursor{1, 3}));

    Position expected{"71", 1, start}, server = expected;
    const Position sameChapter{"71", 0, phone}, nextChapter{"72", 0, start};
    unsigned reads = 0, writes = 0;
    auto fetch = [&](Position& dest) { ++reads; dest = server; return true; };
    auto pause = [] {};
    auto write = [&] { ++writes; server = {"71", 2, phone}; return true; };
    assert(uploadPosition(expected, expected, fetch, [] { return true; }, pause) == Upload::Unconfirmed);
    assert(uploadPosition(expected, expected, fetch, [&] {
        server.timestamp = 2;
        return true;
    }, pause) == Upload::Confirmed);
    server = expected;
    reads = 0;
    assert(uploadPosition(expected, sameChapter, fetch, write, pause) == Upload::Confirmed && reads == 2 && writes == 1);
    assert(uploadPosition(expected, nextChapter, fetch, write, pause) == Upload::Conflict && writes == 1);
    const auto unchanged = server;
    assert(uploadPosition(unchanged, nextChapter, fetch, [&] { server = {"72", 3, {}}; return true; }, pause) == Upload::Unconfirmed);
    const auto withoutCursor = server;
    assert(uploadPosition(withoutCursor, nextChapter, fetch, [] { return true; }, pause) == Upload::Unconfirmed);
    assert(uploadPosition(withoutCursor, nextChapter, fetch, [] { return false; }, pause) == Upload::Failed);
    unsigned waits = 0;
    const auto old = server;
    assert(uploadPosition(old, nextChapter, fetch, [] { return true; }, [&] {
        if (++waits == 2) server = {"72", 4, start};
    }) == Upload::Confirmed && waits == 2);
    std::cout << "Passed: account response, 64-bit IDs, no record, login, invalid response, upload fields, "
                 "UTF-8/UTF-16 mapping, same-chapter update, upload readback, concurrent change, unconfirmed write\n";
}
