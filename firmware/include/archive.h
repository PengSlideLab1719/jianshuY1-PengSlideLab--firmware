#pragma once

#include <Arduino.h>
#include <FS.h>
#include <vector>
#include <memory>
struct EpubExtractState;
#include <miniz.h>
#include "screen.h"

bool drawImageFile(fs::FS& storage, Screen& screen, const String& path, int x, int y, int w, int h, int mode, bool cache = false);
void removeLocalImageCaches(fs::FS& storage, const String& bookPath);

struct Chapter {
    String name;
    uint32_t position;
    uint32_t spineIndex;
    Chapter(String title, uint32_t offset, uint32_t spine = 0, String path = {})
        : name(std::move(title)), position(offset), spineIndex(spine), document(std::move(path)) {}
    String document;
};

struct EpubProgressChapters {
    std::vector<Chapter> spine;
    std::vector<Chapter> navigation;
};

struct Illustration {
    uint32_t offset;
    uint32_t after;
    String path;
    bool fullPage = false;
};

struct Ruby {
    uint32_t start, baseEnd, noteStart, noteEnd, after;
};

class BookArchive {
public:
    explicit BookArchive(fs::FS& storage) : storage_(storage) {}
    ~BookArchive() { close(); }
    bool open(const String& path, const String& sourcePath = {});
    void close();
    bool extractEpub(const String& destination, std::vector<Chapter>& chapters, const String& progressMap = "",
                     EpubProgressChapters* progressChapters = nullptr);
    void importUploadedEpubCache(const String& path);
    bool openLocalEpub(const String& base, std::vector<Chapter>& chapters, String& textPath, uint32_t offset);
    bool checkpointLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t length);
    bool extending() const { return bool(pending_); }
    bool extendLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t target);
    bool readMetadata();
    bool hasSeparateCover() const;
    bool drawFullPage(Screen& screen, const Illustration* image, int mode);
    String readSmallEntry(const String& name, size_t limit);
    bool openComic();
    bool drawComicPage(Screen& screen, size_t index, int mode);
    size_t pictureCount() const { return images_.size(); }
    const String& title() const { return title_; }
    const String& author() const { return author_; }
    bool cover(Screen& screen, int x, int y, int w, int h, int mode);
    const Illustration* illustration(uint32_t offset) const;
    const Ruby* ruby(uint32_t offset) const;
    bool tableDivider(uint32_t offset) const;
    bool illustration(Screen& screen, const Illustration& image, int x, int y, int w, int h, int mode);
    bool illustration(Screen& screen, const Illustration& image, int x, int y, int w, int h, int mode,
                      bool cache);

private:
    std::shared_ptr<EpubExtractState> pending_;
    bool extractUntil(EpubExtractState& state, const String& destination, std::vector<Chapter>& chapters,
                      uint32_t target, const String& progressMap, EpubProgressChapters* progressChapters);
    bool beginLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t offset);
    bool resumeLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t length);
    bool transferLocalIndex(File& file, bool writing, uint32_t length, std::vector<Chapter>& chapters, bool partial = false);
    bool importPrecomputedLocalEpub(const String& base, std::vector<Chapter>& chapters);
    void storeLocalIndex(const String& base, std::vector<Chapter>& chapters);
    BookArchive(const BookArchive&) = delete;
    BookArchive& operator=(const BookArchive&) = delete;
    struct Image { String name; unsigned index; };
    mz_zip_archive zip_{};
    fs::FS& storage_;
    File zipFile_;
    String sourcePath_;
    bool opened_ = false;
    std::vector<Image> images_;
    std::vector<Illustration> illustrations_;
    std::vector<Ruby> ruby_;
    std::vector<uint32_t> tableDividers_;
    String title_;
    String author_;
    String cover_;
    String packagePath();
    bool drawImage(Screen& screen, unsigned index, int x, int y, int w, int h, int mode,
                   bool cache, bool enlarge = false);
    bool xml(const String& name, void* work, void (*open)(void*, const char*, const char**),
             void (*close)(void*, const char*), void (*text)(void*, const char*, int));
};
