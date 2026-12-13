#pragma once
#include <esp_heap_caps.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Small malloc/realloc requests prefer internal RAM by default. Put both the
// records and their text in PSRAM so long catalogs leave room for Wi-Fi.
template<class T, bool AllowInternal = true>
struct OnlineCatalogAllocator {
    using value_type = T;
    using is_always_equal = std::true_type;
    OnlineCatalogAllocator() = default;
    template<class U> struct rebind { using other = OnlineCatalogAllocator<U, AllowInternal>; };
    template<class U> OnlineCatalogAllocator(const OnlineCatalogAllocator<U, AllowInternal>&) noexcept {}
    T* allocate(size_t count) {
        if (count > SIZE_MAX / sizeof(T)) std::__throw_bad_alloc();
        if (auto* p = heap_caps_malloc(count * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
            return static_cast<T*>(p);
        // Preserve normal allocator behavior if PSRAM is unavailable or full.
        if constexpr (AllowInternal) {
            if (auto* p = heap_caps_malloc(count * sizeof(T), MALLOC_CAP_8BIT)) return static_cast<T*>(p);
        }
        std::__throw_bad_alloc();
    }
    void deallocate(T* p, size_t) noexcept { heap_caps_free(p); }
    template<class U> bool operator==(const OnlineCatalogAllocator<U, AllowInternal>&) const noexcept { return true; }
    template<class U> bool operator!=(const OnlineCatalogAllocator<U, AllowInternal>&) const noexcept { return false; }
};

template<class T> using OnlineCatalogRows = std::vector<T, OnlineCatalogAllocator<T>>;
using OnlineCatalogText = std::basic_string<char, std::char_traits<char>, OnlineCatalogAllocator<char>>;
