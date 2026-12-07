#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fqpages {
// Only downloaded text appears here, in offline reading order. A zero count means
// that a downloaded file has not been measured, never a missing chapter to estimate.
struct Row { uint64_t id; uint32_t count = 0; };
struct Place { unsigned page = 0, total = 0, percent = 0; };
struct Index {
    std::vector<Row> rows;
    Place at(size_t chapter, unsigned local) const {
        if (chapter >= rows.size() || !local || local > rows[chapter].count) return {};
        Place p;
        for (size_t i = 0; i < rows.size(); ++i) {
            if (!rows[i].count) return {};
            if (i == chapter) p.page = p.total + local;
            p.total += rows[i].count;
        }
        p.percent = p.total == 1 ? 100 : uint64_t(p.page - 1) * 100 / (p.total - 1);
        return p;
    }
    bool locate(unsigned page, size_t& chapter, unsigned& local) const {
        if (!page) return false;
        bool found = false;
        for (size_t i = 0; i < rows.size(); ++i) {
            if (!rows[i].count) return false;
            if (found) continue;
            if (page <= rows[i].count) { chapter = i; local = page; found = true; }
            else page -= rows[i].count;
        }
        return found;
    }
};
}
