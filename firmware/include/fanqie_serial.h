#pragma once
#include <ArduinoJson.h>
#include <algorithm>
#include <cstdint>
#include <vector>

namespace fqserial {
inline JsonObjectConst adjacentChapter(JsonArrayConst rows, uint64_t current, int direction) {
    JsonObjectConst previous;
    bool takeNext = false;
    for (JsonObjectConst row : rows) {
        if (takeNext) return row;
        if (row["itemId"].as<uint64_t>() == current) {
            if (direction < 0) return previous;
            takeNext = true;
        }
        previous = row;
    }
    return {};
}

inline bool setRangeChapter(unsigned number, unsigned count, bool editingEnd, unsigned& first, unsigned& last) {
    if (!number || number > count) return false;
    if (editingEnd) {
        last = number - 1;
        first = std::min(first, last);
    } else {
        first = number - 1;
        last = std::max(first, last);
    }
    return true;
}

// An existing chapter can still be waiting for download after an earlier refresh.
class CatalogSnapshot {
public:
    CatalogSnapshot() = default;
    void note(uint64_t id, bool pending) { if (id) { ids_.push_back(id); if (pending) pending_.push_back(id); } }
    void finish() { std::sort(ids_.begin(), ids_.end()); std::sort(pending_.begin(), pending_.end()); }
    explicit CatalogSnapshot(const JsonDocument& cache) {
        auto rows = cache.is<JsonArrayConst>() ? cache.as<JsonArrayConst>() : cache["chapters"].as<JsonArrayConst>();
        ids_.reserve(rows.size());
        for (JsonObjectConst row : rows) {
            auto id = row["itemId"].as<uint64_t>();
            note(id, row["newArrival"] == true);
        }
        finish();
    }

    bool pending(uint64_t id) const {
        return !ids_.empty() && (!std::binary_search(ids_.begin(), ids_.end(), id) ||
            std::binary_search(pending_.begin(), pending_.end(), id));
    }
private:
    std::vector<uint64_t> ids_, pending_;
};
}
