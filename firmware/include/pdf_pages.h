#pragma once
#include <FS.h>
#include <memory>

class PdfDoc;
class PdfFontCache;
class Screen;

// PDF source pages are independently addressable, including unprepared pages.
// A tagged history position distinguishes them from old converted EPUB offsets.
namespace pdfposition {
constexpr uint32_t Tag = 0x80000000;
constexpr uint32_t OffsetBits = 18;
constexpr uint32_t OffsetMask = (1u << OffsetBits) - 1;
inline bool encoded(uint32_t position) { return position >= Tag && position < 0xff000000; }
inline uint32_t pack(unsigned page, uint32_t offset) {
    return Tag | (page << OffsetBits) | (offset < OffsetMask ? offset : OffsetMask);
}
inline unsigned page(uint32_t position) { return (position & ~Tag) >> OffsetBits; }
inline uint32_t offset(uint32_t position) { return position & OffsetMask; }
}

class PdfPages {
public:
    PdfPages(fs::FS& storage, const String& path);
    ~PdfPages();
    bool open(String& error);
    bool prepare(unsigned page, Screen& screen, int width, int height, int picture);
    bool prepareOpening(Screen& screen, int width, int height, int picture, void (*progress)(unsigned, unsigned));
    void prepareNext(unsigned current, Screen& screen, int width, int height, int picture);
    void checkpoint();
    unsigned count() const { return count_; }
    const String& title() const { return title_; }
    File text(unsigned page) const;
    bool drawImage(Screen& screen, unsigned page, uint32_t offset, int x, int y, int w, int h, int mode, bool full);

private:
    bool openDocument(String* error = nullptr);
    bool hasPage(unsigned page) const;
    String prefix(unsigned page) const;
    void warmImage(Screen& screen, const String& path, int w, int h, bool full);
    fs::FS& storage_;
    String source_, directory_, title_;
    std::unique_ptr<PdfDoc> doc_;
    std::unique_ptr<PdfFontCache> fonts_;
    unsigned count_ = 0, frontier_ = 0, savedFrontier_ = 0;
    bool stopped_ = false;
};
