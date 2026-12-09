#pragma once
#include <FS.h>
#include <vector>

namespace bookcache {
inline String base(const String& path) {
    const int slash = path.lastIndexOf('/') + 1;
    return path.substring(0, slash) + "." + path.substring(slash) + ".y1read";
}
inline void remove(fs::FS& fs, const String& path) {
    if (fs.exists(path)) fs.remove(path);
}
constexpr unsigned PageSlots = 4;
inline String pageSlot(const String& prefix, unsigned slot) { return prefix + ".pages." + String(slot); }
inline void invalidatePages(fs::FS& fs, const String& prefix) {
    remove(fs, prefix + ".pages");
    for (unsigned slot = 0; slot < PageSlots; ++slot) remove(fs, pageSlot(prefix, slot));
}
inline void invalidate(fs::FS& fs, const String& book) {
    const auto prefix = base(book);
    for (auto suffix : {".idx", ".text", ".resume", ".toc"}) remove(fs, prefix + suffix);
    invalidatePages(fs, prefix);
}
struct Stream {
    File& file;
    bool writing;
    bool ok = true;
    void bytes(void* data, size_t count) {
        if (!ok || !count) return;
        auto p = static_cast<uint8_t*>(data);
        ok = (writing ? file.write(p, count) : file.read(p, count)) == count;
    }
    void number(uint32_t& n) { bytes(&n, sizeof(n)); }
    void text(String& value) {
        uint32_t size = writing ? value.length() : 0;
        number(size);
        if (!ok) return;
        if (writing) { bytes(value.begin(), size); return; }
        if (size > 65535) { ok = false; return; }
        value.clear();
        if (!value.reserve(size)) { ok = false; return; }
        char chunk[128];
        while (size && ok) {
            size_t n = std::min<size_t>(size, sizeof(chunk));
            bytes(chunk, n);
            if (ok) ok = value.concat(chunk, n);
            size -= n;
        }
    }
    template<class T, class Visit> void list(std::vector<T>& rows, Visit visit, T initial) {
        uint32_t count = writing ? rows.size() : 0;
        number(count);
        if (!ok || count > 100000) { ok = false; return; }
        if (!writing) rows.clear();
        for (uint32_t i = 0; i < count && ok; ++i) {
            if (!writing) rows.push_back(initial);
            visit(rows[i]);
        }
    }
};
}
