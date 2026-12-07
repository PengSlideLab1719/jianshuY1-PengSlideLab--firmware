#include "fanqie_serial.h"
#include <cassert>
#include <fstream>
#include <iostream>

using fqserial::CatalogSnapshot;

static void add(JsonArray arr, uint64_t id, bool pending = false) {
    auto row = arr.add<JsonObject>();
    row["itemId"] = std::to_string(id);
    if (pending) row["newArrival"] = true;
}

static void replayPublication(const std::vector<uint64_t>& ids) {
    assert(ids.size() >= 4);
    const auto inserted = ids[1];
    const auto appended = ids.back();
    JsonDocument none;
    CatalogSnapshot baseline(none);
    for (auto id : ids) assert(!baseline.pending(id));

    JsonDocument before;
    auto legacy = before.to<JsonArray>(); // Older firmware saved a flat array.
    for (auto id : ids) if (id != inserted && id != appended) add(legacy, id);
    CatalogSnapshot prev(before);
    JsonDocument fresh;
    auto chapters = fresh["chapters"].to<JsonArray>();
    unsigned newCount = 0;
    for (auto id : ids) {
        bool pending = prev.pending(id);
        assert(pending == (id == inserted || id == appended));
        if (pending) ++newCount;
        add(chapters, id, pending);
    }
    assert(newCount == 2);
    CatalogSnapshot afterRefresh(fresh);
    // The inserted chapter has now been cached. Simulate cancellation before the last download.
    JsonDocument resumed;
    auto rows = resumed["chapters"].to<JsonArray>();
    for (auto id : ids) add(rows, id, afterRefresh.pending(id) && id != inserted);
    CatalogSnapshot next(resumed);
    for (auto it = ids.rbegin(); it != ids.rend(); ++it) assert(next.pending(*it) == (*it == appended));
    JsonDocument complete;
    auto done = complete["chapters"].to<JsonArray>();
    for (auto id : ids) add(done, id);
    assert(fqserial::adjacentChapter(done, ids.front(), -1).isNull());
    assert(fqserial::adjacentChapter(done, ids.back(), 1).isNull());
    assert(fqserial::adjacentChapter(done, ids[1], -1)["itemId"].as<uint64_t>() == ids.front());
    assert(fqserial::adjacentChapter(done, ids[1], 1)["itemId"].as<uint64_t>() == ids[2]);
    unsigned first = 0, last = ids.size() - 1;
    assert(fqserial::setRangeChapter(2, ids.size(), false, first, last) && first == 1);
    assert(fqserial::setRangeChapter(3, ids.size(), true, first, last) && last == 2);
    assert(!fqserial::setRangeChapter(0, ids.size(), true, first, last) && last == 2);
    CatalogSnapshot latest(complete);
    for (auto id : ids) assert(!latest.pending(id));
}

int main(int argc, char** argv) {
    replayPublication({7069952706521236001ULL,7069952706521236002ULL,7069952706521236003ULL,7069952706521236004ULL});
    if (argc == 2) {
        std::ifstream input(argv[1]);
        JsonDocument directory;
        assert(!deserializeJson(directory, input));
        std::vector<uint64_t> ids;
        const auto volumes = directory["data"]["chapterListWithVolume"].as<JsonArrayConst>();
        for (auto volume : volumes)
            for (auto row : volume.as<JsonArrayConst>()) ids.push_back(row["itemId"].as<uint64_t>());
        replayPublication(ids);
        std::cout << "Live catalog replay: " << ids.size() << " chapters, 2 arrivals, 1 after resume, 0 after completion\n";
    }
    std::cout << "Serial update tests passed\n";
}
