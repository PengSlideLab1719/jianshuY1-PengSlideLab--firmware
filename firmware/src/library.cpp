#include "library.h"
#include <BookImport.h>
#include <CrossMuxImage.h>
#include "weread.h"

#include <algorithm>
#include "miniz_tinfl.h"

extern const uint8_t defaultCover[] asm("_binary_assets_default_cover_z_start");
extern const uint8_t defaultCoverEnd[] asm("_binary_assets_default_cover_z_end");
extern const uint8_t defaultCoverDither[] asm("_binary_assets_default_cover_dither_z_start");
extern const uint8_t defaultCoverDitherEnd[] asm("_binary_assets_default_cover_dither_z_end");

namespace {
constexpr auto LocalFavoritePath = "/.y1-favorites";
constexpr auto WeReadFavoritePath = "/WeRead/.favorites";

bool drawImportedCover(fs::FS& storage, Screen& screen, const String& path, int x, int y, int mode) {
    if (mode == 2) return false;
    auto source = storage.open(path);
    if (!source) return false;
    const String pixels = path + ".y1img.cover." + String(source.size()) + "." + String(source.getLastWrite());
    source.close();
    constexpr int w = Library::CoverWidth, h = Library::CoverHeight;
    if (drawCrossMuxImageCache(storage, screen, pixels, x, y, w, h, mode)) return true;
    constexpr auto image = "/.y1-shelf-cover.part";
    if (!BookImport::extractCover(storage, path, image)) return false;
    const bool drawn = drawCrossMuxImage(storage, screen, image, x, y, w, h, mode, pixels, true);
    storage.remove(image);
    return drawn;
}

String fileTitle(const String& path) {
    const int slash = path.lastIndexOf('/');
    return path.substring(slash + 1, path.lastIndexOf('.'));
}
}

Library::~Library() {
    for (auto& cover : covers_) free(cover.pixels);
}

bool Library::isBook(const String& path) {
    String lower = path;
    lower.toLowerCase();
    return lower.endsWith(".txt") || lower.endsWith(".epub") || lower.endsWith(".cbz") || BookImport::accepts(lower);
}

void Library::collect(const String& folder, std::vector<ShelfBook>& books) {
    File directory = storage_.open(folder);
    if (!directory || !directory.isDirectory()) return;
    std::vector<String> subfolders;
    for (File file = directory.openNextFile(); file; file = directory.openNextFile()) {
        if (file.name()[0] == '.') continue;
        if (file.isDirectory()) subfolders.emplace_back(file.path());
        else if (isBook(file.name())) books.push_back({file.path(), fileTitle(file.path()), ""});
    }
    directory.close();
    for (const auto& subfolder : subfolders) collect(subfolder, books);
}

std::vector<ShelfBook> Library::catalog(bool readAuthors, const String& root) {
    std::vector<ShelfBook> books;
    collect(root, books);
    if (readAuthors) {
        BookArchive archive(storage_);
        for (auto& book : books) {
            String lower = book.path;
            lower.toLowerCase();
            if (lower.endsWith(".epub") && archive.open(book.path) && archive.readMetadata()) {
                book.author = archive.author();
                if (archive.title().length()) book.title = archive.title();
            }
            archive.close();
            yield();
        }
    }
    std::sort(books.begin(), books.end(), [](const ShelfBook& left, const ShelfBook& right) {
        return left.title.compareTo(right.title) < 0;
    });
    return books;
}

std::vector<String> Library::favorites(ReadingMode mode) {
    std::vector<String> selected;
    File file = storage_.open(mode == ReadingMode::WeRead ? WeReadFavoritePath : LocalFavoritePath);
    while (file && file.available()) {
        String record = file.readStringUntil('\n');
        if (record.endsWith("\r")) record.remove(record.length() - 1);
        if (record.length() < 3 || record[1] != '/') continue;
        String path = record.substring(1);
        if (modeForBookPath(path.c_str()) != mode) continue;
        const auto previous = std::find(selected.begin(), selected.end(), path);
        if (record[0] == '+' && previous == selected.end()) selected.push_back(path);
        else if (record[0] == '-' && previous != selected.end()) selected.erase(previous);
    }
    selected.erase(std::remove_if(selected.begin(), selected.end(), [&](const String& path) {
        return !storage_.exists(WeReadClient::textPath(storage_, path));
    }), selected.end());
    return selected;
}

bool Library::toggleFavorite(const String& path) {
    if (path.isEmpty()) return false;
    const auto mode = modeForBookPath(path.c_str());
    const auto saved = favorites(mode);
    const bool added = std::find(saved.begin(), saved.end(), path) == saved.end();
    File log = storage_.open(mode == ReadingMode::WeRead ? WeReadFavoritePath : LocalFavoritePath, FILE_APPEND);
    if (!log) return false;
    const String record = String(added ? '+' : '-') + path + '\n';
    return log.print(record) == record.length();
}

String Library::drawCover(Screen& screen, const String& path, int x, int y, int mode) {
    auto preview = std::find_if(covers_.begin(), covers_.end(), [&](const Cover& cover) {
        return cover.path == path && cover.mode == mode;
    });
    if (preview == covers_.end()) {
        preview = covers_.begin() + nextCover_;
        nextCover_ = (nextCover_ + 1) % covers_.size();
        preview->path = path;
        preview->title = path.isEmpty() ? String() : fileTitle(path);
        preview->mode = mode;
        preview->hasImage = false;
        preview->placeholderLoaded = false;
        BookArchive archive(storage_);
        String lower = path;
        lower.toLowerCase();
        if ((lower.endsWith(".epub") || lower.endsWith(".cbz")) && archive.open(WeReadClient::archivePath(storage_, path))) {
            const bool ready = lower.endsWith(".epub") ? archive.readMetadata() : archive.openComic();
            if (archive.title().length()) preview->title = archive.title();
            preview->hasImage = ready && archive.cover(screen, x, y, CoverWidth, CoverHeight, mode);
        } else if (lower.endsWith(".jpg")) {
            preview->hasImage = drawImageFile(storage_, screen, path, x, y, CoverWidth, CoverHeight, mode);
        } else if (BookImport::accepts(lower)) {
            preview->hasImage = drawImportedCover(storage_, screen, path, x, y, mode);
        }
        if (preview->hasImage) {
            if (!preview->pixels) preview->pixels = static_cast<uint8_t*>(ps_malloc(CoverWidth * CoverHeight / 4));
            if (!preview->pixels) {
                preview->path.clear();
                return preview->title;
            }
            screen.readPortraitPixels(x, y, CoverWidth, CoverHeight, preview->pixels);
        }
    }
    if (preview->hasImage) {
        screen.drawPortraitPixels(x, y, CoverWidth, CoverHeight, preview->pixels);
    } else {
        if (!preview->pixels) preview->pixels = static_cast<uint8_t*>(ps_malloc(CoverWidth * CoverHeight / 4));
        if (preview->pixels) {
            const auto* compressed = mode ? defaultCoverDither : defaultCover;
            const auto* end = mode ? defaultCoverDitherEnd : defaultCoverEnd;
            if (!preview->placeholderLoaded) {
                const size_t size = tinfl_decompress_mem_to_mem(
                    preview->pixels, CoverWidth * CoverHeight / 4, compressed, end - compressed,
                    TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
                preview->placeholderLoaded = size == CoverWidth * CoverHeight / 4;
            }
            if (preview->placeholderLoaded) {
                screen.drawPortraitPixels(x, y, CoverWidth, CoverHeight, preview->pixels);
            }
        }
    }
    return preview->title;
}

void Library::clearCovers() {
    for (auto& cover : covers_) cover.mode = -1;
    nextCover_ = 0;
}

bool Library::hasCover(const String& path, int mode) const {
    return std::any_of(covers_.begin(), covers_.end(), [&](const Cover& cover) {
        return cover.path == path && cover.mode == mode && cover.hasImage;
    });
}
