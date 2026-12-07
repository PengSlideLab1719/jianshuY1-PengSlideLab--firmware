#include "fanqie_pages.h"
#include <cassert>
#include <iostream>

int main() {
    // Chapter 72 is absent; 73 contains only a one-page saved preview.
    fqpages::Index m{{{71,3}, {73,1}, {74,5}}};
    size_t ch; unsigned local;
    for (unsigned i = 1; i <= 9; ++i) {
        assert(m.locate(i, ch, local));
        auto p = m.at(ch, local);
        assert(p.page == i && p.total == 9 && p.percent == (i-1)*100/8);
    }
    assert(m.at(1,1).page == 4 && m.at(2,1).page == 5);
    assert(!m.locate(0,ch,local) && !m.locate(10,ch,local) && !m.at(1,2).total);
    m.rows.back().count = 0; // Even a jump into an earlier chapter must wait for a consistent index.
    assert(!m.at(0,1).total && !m.locate(1,ch,local));
    m.rows.back().count = 2; m.rows.insert(m.rows.begin()+1,{72,4});
    assert(m.at(2,1).page == 8 && m.at(2,1).total == 10);
    m.rows.erase(m.rows.begin()); assert(m.at(1,1).page == 5 && m.at(1,1).total == 7);
    fqpages::Index one{{{9,1}}}, empty;
    assert(one.at(0,1).percent == 100 && one.locate(1,ch,local));
    assert(!empty.at(0,1).total && !empty.locate(1,ch,local));
    std::cout << "PASS: downloaded-only pages, preview, gaps, inverse jumps, boundaries, pending, append/remove\n";
}
