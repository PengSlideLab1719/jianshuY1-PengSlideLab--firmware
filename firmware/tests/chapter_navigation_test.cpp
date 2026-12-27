#include "chapter_navigation.h"
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

struct Chapter {
    uint32_t position;
    std::string id;
    unsigned ordinal;
    Chapter(unsigned n) : position(n * 200), id(std::to_string(900000 - 7*n)), ordinal(n) {}
    Chapter(const Chapter&) = delete;
    Chapter(Chapter&&) = default;
};

int main() {
    std::vector<Chapter> rows;
    assert(chapternav::atOffset(rows, 33) == 0);
    for (unsigned n = 1; n <= 10000; ++n) rows.emplace_back(n);
    assert(chapternav::atOffset(rows, 0) == 0);
    for (unsigned n : {1u, 2u, 2700u, 3500u, 10000u}) {
        assert(chapternav::atOffset(rows, n * 200) == n-1);
        assert(chapternav::atOffset(rows, n * 200 + 199) == n-1);
        const auto idAt = [](const Chapter& ch) -> const auto& { return ch.id; };
        assert(chapternav::byId(rows, rows[n-1].id.c_str(), idAt) == int(n-1));
        unsigned probes = 0;
        const auto row = chapternav::findRow(n, rows.size(), [&](unsigned i) { ++probes; return rows.at(i).ordinal; });
        assert(row == n-1 && probes <= 15);
        for (unsigned actions : {0u, 1u, 3u}) assert(actions + row == n + actions - 1);
    }
    // Offline gaps plus an orphan with no catalog number.
    std::vector<unsigned> kept {71, 73, 74, 2700, 9999, 0};
    auto offline = [&](unsigned n) { return chapternav::findRow(n, kept.size(), [&](unsigned i){return kept.at(i);}); };
    assert(offline(71)==0 && offline(73)==1 && offline(2700)==3 && offline(9999)==4);
    for (unsigned n : {0u, 1u, 72u, 10000u, 10001u}) assert(offline(n)==kept.size());
    // A legacy range stored original chapters 2001..2100 in one EPUB.
    const auto legacy = [](unsigned row) { return row + 2001; };
    assert(chapternav::findRow(2001, 100, legacy)==0);
    assert(chapternav::findRow(2100, 100, legacy)==99);
    assert(chapternav::findRow(1999, 100, legacy)==100);
    assert(chapternav::findRow(2101, 100, legacy)==100);
    std::cout << "10000 rows: offsets, nonsequential IDs, sparse downloads and range numbering OK\n";
}
