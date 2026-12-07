#pragma once

#include <array>
#include "archive.h"
#include "reading_mode.h"

struct ShelfBook {
    String path;
    String title;
    String author;
};

class Library {
public:
    static constexpr int CoverWidth = 104;
    static constexpr int CoverHeight = 141;
    explicit Library(fs::FS& storage) : storage_(storage) {}
    ~Library();
    static bool isBook(const String& path);
    std::vector<ShelfBook> catalog(bool readAuthors, const String& root = "/Books");
    std::vector<String> favorites(ReadingMode mode);
    bool toggleFavorite(const String& path);
    String drawCover(Screen& screen, const String& path, int x, int y, int mode);
    bool hasCover(const String& path, int mode) const;
    void clearCovers();

private:
    struct Cover {
        String path;
        String title;
        int mode = -1;
        bool hasImage = false;
        bool placeholderLoaded = false;
        uint8_t* pixels = nullptr;
    };
    void collect(const String& folder, std::vector<ShelfBook>& books);
    fs::FS& storage_;
    std::array<Cover, 7> covers_{};
    unsigned nextCover_ = 0;
};
