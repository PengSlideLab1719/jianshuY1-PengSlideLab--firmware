#include "online_catalog_memory.h"
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <unordered_set>
static std::unordered_set<void*> external;
static bool externalFull = false;
void* heap_caps_malloc(std::size_t n, unsigned caps) {
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (externalFull) return nullptr;
    void* p = std::malloc(n);
    assert(p && external.insert(p).second);
    return p;
}
void heap_caps_free(void* p) {
    assert(external.erase(p) == 1);
    std::free(p);
}
struct Row { OnlineCatalogText id, title; bool available; };
int main() {
    OnlineCatalogRows<Row> rows;
    OnlineCatalogRows<bool> paid;
    for (int i = 0; i < 3500; ++i) {
        rows.push_back({std::to_string(7290000000000000000ULL + i).c_str(), "Long chapter title that survives SD reload", i % 3 == 0});
        paid.push_back(i % 2 != 0);
    }
    assert(external.count(rows.data()) && paid[3499]);
    for (auto& row : rows) {
        assert(external.count(const_cast<char*>(row.id.data())));
        assert(external.count(const_cast<char*>(row.title.data())));
    }
    rows.erase(std::remove_if(rows.begin(), rows.end(), [](const Row& row) { return !row.available; }), rows.end());
    assert(rows.size() == 1167 && rows.back().id == "7290000000000003498");
    decltype(rows){}.swap(rows);
    decltype(paid){}.swap(paid);
    assert(external.empty());
    {
        std::vector<int, OnlineCatalogAllocator<int, false>> strict;
        strict.reserve(8);
        strict.push_back(7);
        externalFull = true;
        bool caught = false;
        try { strict.reserve(16); }
        catch (const std::bad_alloc&) { caught = true; }
        assert(caught && strict.size() == 1 && strict.front() == 7);
        assert(external.size() == 1);
    }
    assert(external.empty());
    std::cout << "PSRAM exhaustion reports bad_alloc without spilling into internal RAM\n";
    std::cout << "3500 catalog records, external allocation, filtered order and release OK\n";
}
