#pragma once

#include <vector>

#include "screen.h"
#include "settings.h"
#include "archive.h"
#include "reading_mode.h"
#include "pdf_pages.h"

struct ReadingProgress {
    String path;
    uint32_t offset = 0;
    uint32_t pages = 0;
    uint32_t seconds = 0;
    unsigned percent = 0;
    uint32_t jumpOrigin = UINT32_MAX;
};

class Reader {
public:
    Reader(Screen& screen, Settings& settings, fs::FS& storage)
        : screen_(screen), settings_(settings), storage_(storage), archive_(storage) {}
    bool open(String path, void (*progress)(unsigned, unsigned) = nullptr);
    const String& openError() const { return openError_; }
    bool setOffset(uint32_t offset);
    void alignSyncedParagraphEnd();
    void close();
    void save();
    void setReading(bool active);
    void setMode(ReadingMode mode);
    void storageMounted() { storageMounted_ = true; }
    void checkpoint();
    const std::vector<ReadingProgress>& history();
    bool move(int direction, bool wrap = true);
    bool jump(unsigned percent);
    void goToTextEdge(bool last);
    bool jumpPage(unsigned page);
    bool jumpChapter(unsigned chapter);
    bool returnFromJump();
    bool canReturnFromJump() const { return jumpOrigin_ != UINT32_MAX; }
    void reflow();
    void indexMore(unsigned pages);
    bool beginTextMeasurement(File file);
    bool draw(int top, int bottom);
    const String& path() const { return path_; }
    uint32_t textOffset() const { return position_; }
    String title() const;
    String meter() const;
    String chapter() const;
    unsigned currentChapterIndex() const;
    size_t pageNumber() const { return pdf_ ? pdfPage_ + 1 : current_ + 1; }
    uint32_t pageRefreshKey() const;
    bool fullPageImage() const;
    bool isComic() const { return comic_; }
    size_t pageCount() const { return pdf_ ? pdf_->count() : (comic_ ? archive_.pictureCount() : pages_.size()); }
    bool indexComplete() const { return pdf_ || complete_; }
    const std::vector<Chapter>& chapters();
    void prepareMoreText();
    bool cacheReadFailed() const { return cacheReadFailed_; }
    unsigned percent() const;
    bool ready() const { return bool(source_) || comic_; }

private:
    uint32_t pageEnd(uint32_t start, bool draw, int top, int bottom, bool* hasImage = nullptr);
    uint32_t readGlyph(uint32_t& offset);
    uint32_t readUtf8(uint32_t& offset);
    int byteAt(uint32_t offset);
    int bodyTop() const { return 47; }
    int bodyBottom() const;
    void resetPages();
    void seekContent(uint32_t offset);
    void restorePosition(uint32_t offset);
    void accountTime(uint32_t now);
    Screen& screen_;
    Settings& settings_;
    fs::FS& storage_;
    BookArchive archive_;
    File source_;
    std::unique_ptr<PdfPages> pdf_;
    unsigned pdfPage_ = 0;
    bool pdfFullImage_ = false;
    bool loadPdfPage(unsigned page);
    int inlineImageWidth() const;
    int inlineImageHeight() const;
    String path_;
    String imageDirectory_;
    bool extendBook(uint32_t target);
    uint32_t extendedAt_ = 0;
    void loadPageCache();
    void savePageCache();
    String pageCacheBase_, pageLayout_, pageCachePath_;
    uint32_t pagesSaved_ = 0, savedPageLength_ = 0, pageSourceTime_ = 0;
    bool savedComplete_ = false;
    String openError_;
    String bookTitle_;
    std::vector<ReadingProgress> history_;
    ReadingProgress progress_;
    bool storageMounted_ = false;
    bool historyLoaded_ = false;
    bool reading_ = false;
    bool progressDirty_ = false;
    uint32_t readingSince_ = 0;
    uint32_t readingRemainder_ = 0;
    uint32_t checkpointAt_ = 0;
    uint32_t jumpOrigin_ = UINT32_MAX;
    std::vector<uint32_t> pages_;
    std::vector<Chapter> chapters_;
    size_t current_ = 0;
    uint32_t length_ = 0;
    uint32_t start_ = 0;
    uint32_t position_ = 0;
    uint32_t cacheStart_ = UINT32_MAX;
    size_t cached_ = 0;
    uint8_t cache_[4096]{};
    bool cacheReadFailed_ = false;
    bool complete_ = false;
    bool comic_ = false;
    bool separateCover_ = false;
    bool gbk_ = false;
    ReadingMode mode_ = ReadingMode::Local;
};
