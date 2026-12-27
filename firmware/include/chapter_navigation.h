#pragma once
#include <algorithm>
#include <cstdint>

namespace chapternav {
// Rows are zero-based. Display numbers are one-based, independent of menu actions.
template<class Rows>
unsigned atOffset(const Rows& rows, uint32_t offset) {
    const auto after = std::upper_bound(rows.begin(), rows.end(), offset,
        [](uint32_t value, const auto& row) { return value < row.position; });
    return after == rows.begin() ? 0 : unsigned(after - rows.begin() - 1);
}

// Downloaded rows keep catalog order. Orphans with unknown numbers follow them.
template<class NumberAt>
unsigned findRow(unsigned number, unsigned count, NumberAt numberAt) {
    unsigned lo = 0, hi = count;
    while (lo < hi) {
        const unsigned mid = lo + (hi - lo) / 2;
        const unsigned n = numberAt(mid);
        if (n && n < number) lo = mid + 1;
        else hi = mid;
    }
    return number && lo < count && numberAt(lo) == number ? lo : count;
}

template<class Rows, class IdAt>
int byId(const Rows& rows, const char* id, IdAt idAt) {
    const auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return idAt(row) == id; });
    return it == rows.end() ? -1 : int(it - rows.begin());
}
}
