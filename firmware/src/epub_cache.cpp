#include "archive.h"
#include "book_cache.h"
#include <ArduinoJson.h>
#include <esp_heap_caps.h>

namespace {
class CacheJsonAllocator final : public ArduinoJson::Allocator {
public:
    uint32_t caps() const { return psramFound() ? MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT : MALLOC_CAP_8BIT; }
    void* allocate(size_t bytes) override { return heap_caps_malloc(bytes, caps()); }
    void deallocate(void* ptr) override { heap_caps_free(ptr); }
    void* reallocate(void* ptr, size_t bytes) override { return heap_caps_realloc(ptr, bytes, caps()); }
};
CacheJsonAllocator cacheJsonAllocator;
}

// Keep the extracted text and its offsets together. The index is published last.
bool BookArchive::transferLocalIndex(File& file, bool writing, uint32_t textSize, std::vector<Chapter>& chapters, bool partial) {
    struct Stamp { uint32_t format, length, modified, central, entries; };
    Stamp expected{partial ? 0x59315205u : 0x59315204u, uint32_t(zipFile_.size()), uint32_t(zipFile_.getLastWrite()),
                   uint32_t(zip_.m_central_directory_file_ofs), zip_.m_total_files};
    bookcache::Stream io{file, writing};
    Stamp stamp = expected;
    uint32_t length = textSize;
    io.bytes(&stamp, sizeof(stamp)); io.number(length);
    if (!io.ok || memcmp(&stamp, &expected, sizeof(stamp)) || !length || length != textSize) return false;
    io.text(title_); io.text(author_); io.text(cover_);
    io.list(chapters, [&](Chapter& ch) { io.number(ch.position); io.number(ch.spineIndex); io.text(ch.name); }, Chapter("", 0));
    io.list(illustrations_, [&](Illustration& img) {
        io.number(img.offset); io.number(img.after); io.text(img.path);
        uint8_t full = img.fullPage; io.bytes(&full, 1); img.fullPage = full != 0;
    }, Illustration{});
    io.list(ruby_, [&](Ruby& r) { io.bytes(&r, sizeof(r)); }, Ruby{});
    io.list(tableDividers_, [&](uint32_t& offset) { io.number(offset); }, uint32_t(0));
    return io.ok && !chapters.empty() && (writing || partial || file.position() == file.size());
 }

void BookArchive::importUploadedEpubCache(const String& path) {
    if (!open(path)) return;
    std::vector<Chapter> chapters;
    importPrecomputedLocalEpub(bookcache::base(path), chapters);
}

bool BookArchive::importPrecomputedLocalEpub(const String& base, std::vector<Chapter>& chapters) {
    const int index = mz_zip_reader_locate_file(&zip_, "META-INF/y1-reader-cache.txt", nullptr, 0);
    mz_zip_archive_file_stat entry{};
    if (index < 0 || !mz_zip_reader_file_stat(&zip_, index, &entry) || !entry.m_uncomp_size ||
        entry.m_uncomp_size > UINT32_MAX) return false;
    const uint32_t size = entry.m_uncomp_size;
    const String json = readSmallEntry("META-INF/y1-reader-cache.json", 2 * 1024 * 1024);
    JsonDocument doc(&cacheJsonAllocator);
    if (json.isEmpty() || deserializeJson(doc, json) || doc["v"].as<unsigned>() != 1) return false;

    auto ordered = [](const auto& rows, auto position) {
        return std::is_sorted(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return position(a) < position(b); });
    };
    std::vector<Chapter> importedChapters;
    std::vector<Illustration> images;
    std::vector<Ruby> notes;
    std::vector<uint32_t> dividers;
    for (JsonObjectConst item : doc["chapters"].as<JsonArrayConst>()) {
        const uint32_t position = item["position"] | UINT32_MAX;
        if (position >= size) return false;
        importedChapters.emplace_back(item["name"] | "", position, item["spineIndex"].as<uint32_t>());
    }
    for (JsonObjectConst item : doc["illustrations"].as<JsonArrayConst>()) {
        const uint32_t from = item["offset"] | UINT32_MAX, after = item["after"].as<uint32_t>();
        if (from >= after || after > size) return false;
        images.push_back({from, after, String(item["path"] | ""), item["fullPage"] | false});
    }
    for (JsonArrayConst item : doc["ruby"].as<JsonArrayConst>()) {
        Ruby note{item[0].as<uint32_t>(), item[1].as<uint32_t>(), item[2].as<uint32_t>(),
                  item[3].as<uint32_t>(), item[4].as<uint32_t>()};
        if (!(note.start < note.baseEnd && note.baseEnd <= note.noteStart && note.noteStart < note.noteEnd &&
              note.noteEnd <= note.after && note.after <= size)) return false;
        notes.push_back(note);
    }
    for (JsonVariantConst item : doc["tableDividers"].as<JsonArrayConst>()) {
        const uint32_t position = item | UINT32_MAX;
        if (position >= size) return false;
        dividers.push_back(position);
    }
    if (importedChapters.empty() || !ordered(importedChapters, [](const Chapter& ch) { return ch.position; }) ||
        !ordered(images, [](const Illustration& image) { return image.offset; }) ||
        !ordered(notes, [](const Ruby& note) { return note.start; }) || !std::is_sorted(dividers.begin(), dividers.end())) return false;
    const String title = doc["title"] | "", author = doc["author"] | "", cover = doc["cover"] | "";
    doc.clear();

    const String textPath = base + ".text";
    File output = storage_.open(textPath, FILE_WRITE);
    if (!output) return false;
    const auto writeText = [](void* context, mz_uint64, const void* data, size_t count) -> size_t {
        yield();
        return static_cast<File*>(context)->write(static_cast<const uint8_t*>(data), count);
    };
    const bool copied = mz_zip_reader_extract_to_callback(&zip_, index, writeText, &output, 0) && output.position() == size;
    output.close();
    const String indexPath = base + ".idx", pending = indexPath + ".part";
    if (copied) {
        title_ = title; author_ = author; cover_ = cover;
        illustrations_.swap(images); ruby_.swap(notes); tableDividers_.swap(dividers);
        File cache = storage_.open(pending, FILE_WRITE);
        const bool saved = cache && transferLocalIndex(cache, true, size, importedChapters);
        cache.close();
        if (saved) {
            bookcache::remove(storage_, indexPath);
            if (storage_.rename(pending, indexPath)) {
                chapters.swap(importedChapters);
                bookcache::remove(storage_, base + ".resume");
                Serial.printf("Y1 EPUB phone index imported: %u text bytes, %u chapters\n", unsigned(size), unsigned(chapters.size()));
                return true;
            }
        }
    }
    bookcache::remove(storage_, pending);
    bookcache::remove(storage_, textPath);
    return false;
}

bool BookArchive::openLocalEpub(const String& base, std::vector<Chapter>& chapters, String& textPath, uint32_t offset) {
    const String index = base + ".idx";
    textPath = base + ".text";
    if (storage_.exists(index)) {
        File file = storage_.open(index), text = storage_.open(textPath);
        if (file && text && transferLocalIndex(file, false, text.size(), chapters)) {
            Serial.printf("Y1 EPUB cache hit: %u text bytes, %u chapters\n", unsigned(text.size()), unsigned(chapters.size()));
            return true;
        }
    }
    if (storage_.exists(base + ".resume")) {
        File text = storage_.open(textPath);
        const uint32_t length = text ? text.size() : 0;
        text.close();
        if (length && resumeLocalText(base, chapters, length)) {
            Serial.printf("Y1 EPUB resumed extraction at %u bytes\n", unsigned(length));
            return offset < length || extendLocalText(base, chapters, std::min(offset, UINT32_MAX - 8192) + 8192);
        }
        bookcache::remove(storage_, base + ".resume");
    }
    bookcache::remove(storage_, index);
    bookcache::invalidatePages(storage_, base);
    if (importPrecomputedLocalEpub(base, chapters)) return true;
    chapters.clear(); illustrations_.clear(); ruby_.clear(); tableDividers_.clear();
    return beginLocalText(base, chapters, offset);
}

void BookArchive::storeLocalIndex(const String& base, std::vector<Chapter>& chapters) {
    const String index = base + ".idx", textPath = base + ".text";
    File text = storage_.open(textPath);
    uint32_t size = text ? text.size() : 0;
    text.close();
    const String pending = index + ".part";
    File file = storage_.open(pending, FILE_WRITE);
    const bool saved = file && transferLocalIndex(file, true, size, chapters);
    file.close();
    if (!saved || !storage_.rename(pending, index)) bookcache::remove(storage_, pending);
    Serial.printf("Y1 EPUB extracted: %u text bytes, %u chapters\n", unsigned(size), unsigned(chapters.size()));
}
