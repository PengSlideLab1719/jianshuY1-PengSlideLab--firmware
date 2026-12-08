#include "pdf_pages.h"
#include "screen.h"
#include <BookImport.h>
#include <CrossMuxImage.h>
#include <PdfDoc.h>
#include <PdfFont.h>
#include <PdfImage.h>
#include <PdfText.h>
#include <PdfToEpub.h>

namespace {
constexpr uint32_t CacheVersion = 0x59314401;
constexpr unsigned MaxPages = 5000;
struct Stamp { uint32_t version, size, modified, pages; };

String imagePixels(const String& path, int w, int h, bool full) {
    return path + ".px." + String(w) + "x" + String(h) + (full ? ".fit" : "");
}

struct ExtractPage {
    fs::FS& storage;
    String prefix;
    std::string text;
    std::vector<uint32_t> images;
    bool writeFailed = false;

    static void image(void* context, PdfDoc& doc, const PdfObj& img, uint32_t, const PdfObj* res) {
        auto& page = *static_cast<ExtractPage*>(context);
        if (page.writeFailed) return;
        PdfImage::Decoded decoded;
        if (!PdfImage::decode(doc, img, res, decoded)) return;
        const uint32_t offset = page.text.size();
        const String path = page.prefix + ".i" + String(offset);
        File output = page.storage.open(path, FILE_WRITE);
        const bool written = output && (decoded.jpeg ? doc.copyStream(img, output) :
            output.write(decoded.png.data(), decoded.png.size()) == decoded.png.size());
        output.close();
        if (!written) { page.writeFailed = true; return; }
        page.images.push_back(offset);
        page.text += '\f';
    }
};
}

PdfPages::PdfPages(fs::FS& storage, const String& path)
    : storage_(storage), source_(path), directory_(BookImport::pdfPageDirectory(path)) {}
PdfPages::~PdfPages() = default;

bool PdfPages::openDocument(String* error) {
    if (doc_) return true;
    std::unique_ptr<PdfDoc> doc(new (std::nothrow) PdfDoc);
    std::string reason;
    if (!doc) reason = "out of memory";
    if (!doc || !doc->open(storage_, source_.c_str(), &reason)) {
        if (error) {
            if (reason.find("encrypted") != std::string::npos) *error = "无法打开加密书籍";
            else if (reason.find("offsets") != std::string::npos) *error = "PDF 超过单文件读取范围（2 GiB）";
            else if (reason.find("5000 pages") != std::string::npos) *error = "PDF 超过 5000 页";
            else if (reason.find("memory") != std::string::npos) *error = "书籍过大，可用内存不足";
            else *error = "无法解析这份 PDF";
        }
        return false;
    }
    if (count_ && count_ != doc->pages().size()) return false;
    fonts_.reset(new (std::nothrow) PdfFontCache);
    if (!fonts_) { if (error) *error = "书籍过大，可用内存不足"; return false; }
    doc_ = std::move(doc);
    PdfImage::resetSkipLog();
    return true;
}

bool PdfPages::open(String& error) {
    File book = storage_.open(source_);
    if (!book || book.isDirectory()) { error = "无法读取原书"; return false; }
    Stamp wanted{CacheVersion, uint32_t(book.size()), uint32_t(book.getLastWrite()), 0}, saved{};
    book.close();
    const String meta = directory_ + "/meta";
    File file = storage_.open(meta);
    if (file && file.read(reinterpret_cast<uint8_t*>(&saved), sizeof(saved)) == sizeof(saved) &&
        saved.version == wanted.version && saved.size == wanted.size && saved.modified == wanted.modified &&
        saved.pages && saved.pages <= MaxPages) {
        count_ = saved.pages;
        title_ = file.readStringUntil('\n');
        file.close();
        File cursor = storage_.open(directory_ + "/cursor");
        uint32_t next = 0;
        if (cursor && cursor.read(reinterpret_cast<uint8_t*>(&next), sizeof(next)) == sizeof(next) &&
            next <= count_ && (!next || hasPage(next - 1))) frontier_ = savedFrontier_ = next;
        return true;
    }
    file.close();
    if (!openDocument(&error)) return false;
    wanted.pages = doc_->pages().size();
    if (BookImport::removePdfPages(storage_, directory_) && storage_.mkdir(directory_)) {
        const std::string title = PdfToEpub::title(*doc_);
        const String part = meta + ".part";
        auto output = storage_.open(part, FILE_WRITE);
        const bool written = output && output.write(reinterpret_cast<const uint8_t*>(&wanted), sizeof(wanted)) == sizeof(wanted) &&
            (title.empty() || output.write(reinterpret_cast<const uint8_t*>(title.data()), title.size()) == title.size());
        output.close();
        if (written && storage_.rename(part, meta)) {
            count_ = wanted.pages;
            title_ = title.c_str();
            return true;
        }
    }
    error = "写入失败，请检查 SD 卡空间";
    return false;
}

String PdfPages::prefix(unsigned page) const { return directory_ + "/p" + String(page + 1); }
bool PdfPages::hasPage(unsigned page) const { return storage_.exists(prefix(page) + ".txt"); }
File PdfPages::text(unsigned page) const { return storage_.open(prefix(page) + ".txt"); }

void PdfPages::warmImage(Screen& screen, const String& path, int w, int h, bool full) {
    const String cache = imagePixels(path, w, h, full);
    // Decode all the way to display pixels without touching the current framebuffer.
    drawCrossMuxImage(storage_, screen, path, 0, 0, w, h, 0, cache, full, nullptr, false);
}

bool PdfPages::drawImage(Screen& screen, unsigned page, uint32_t offset, int x, int y, int w, int h, int mode, bool full) {
    const String path = prefix(page) + ".i" + String(offset);
    const String cache = imagePixels(path, w, h, full);
    return drawCrossMuxImageCache(storage_, screen, cache, x, y, w, h, mode) ||
        drawCrossMuxImage(storage_, screen, path, x, y, w, h, mode, cache, full);
}

bool PdfPages::prepare(unsigned page, Screen& screen, int width, int height, int picture) {
    if (page >= count_) return false;
    if (hasPage(page)) return true;
    if (!openDocument()) return false;
    ExtractPage output{storage_, prefix(page)};
    const PdfText::ImageSink sink{&output, ExtractPage::image};
    PdfText::extractPage(*doc_, doc_->pages()[page], *fonts_, output.text, nullptr, &sink, true);
    if (output.writeFailed) return false;
    const bool full = output.images.size() == 1 && output.text.find_first_not_of(" \n\f") == std::string::npos;
    if (full) {
        const unsigned offset = output.images.front();
        if (offset) {
            const String first = output.prefix + ".i0";
            if (storage_.exists(first)) storage_.remove(first);
            if (!storage_.rename(output.prefix + ".i" + String(offset), first)) return false;
        }
        output.images.front() = 0;
        output.text.assign(1, '\f');
    } else if (output.images.empty() && output.text.find_first_not_of(" \n") == std::string::npos) {
        output.text = "[page " + std::to_string(page + 1) + "]\n";
    }
    if (picture != 2) {
        for (const auto offset : output.images) {
            const String path = output.prefix + ".i" + String(offset);
            warmImage(screen, path, full ? screen.width() : width, full ? screen.height() : height, full);
            yield();
        }
    }
    // Rename the text last: a visible .txt means its referenced images were written.
    const String part = output.prefix + ".part";
    auto file = storage_.open(part, FILE_WRITE);
    const bool written = file && file.write(reinterpret_cast<const uint8_t*>(output.text.data()), output.text.size()) == output.text.size();
    file.close();
    if (!written || !storage_.rename(part, output.prefix + ".txt")) return false;
    Serial.printf("Y1 PDF prepared %u / %u\n", page + 1, count_);
    return true;
}

bool PdfPages::prepareOpening(Screen& screen, int width, int height, int picture, void (*progress)(unsigned, unsigned)) {
    constexpr unsigned OpeningPages = 30;
    const unsigned limit = min(count_, OpeningPages);
    bool processing = false;
    while (frontier_ < limit) {
        if (!hasPage(frontier_)) {
            if (!processing && progress) progress(frontier_, limit);
            processing = true;
            if (!prepare(frontier_, screen, width, height, picture)) {
                checkpoint();
                return false;
            }
        }
        ++frontier_;
        if (processing && progress && (frontier_ % 5 == 0 || frontier_ == limit)) progress(frontier_, limit);
        yield();
    }
    checkpoint();
    if (frontier_ == count_) { doc_.reset(); fonts_.reset(); }
    return true;
}

void PdfPages::prepareNext(unsigned current, Screen& screen, int width, int height, int picture) {
    if (stopped_ || frontier_ >= count_) return;
    // Resume the sequential pass, but first make the next turn quick after a jump.
    for (unsigned checked = 0; checked < 8 && frontier_ < count_ && hasPage(frontier_); ++checked) ++frontier_;
    if (frontier_ >= count_) { doc_.reset(); fonts_.reset(); checkpoint(); return; }
    const unsigned next = current + 1;
    const unsigned target = next < count_ && next > frontier_ && !hasPage(next) ? next : frontier_;
    if (!prepare(target, screen, width, height, picture)) {
        stopped_ = true;
        Serial.printf("Y1 PDF preparation paused at %u: unable to cache page\n", target + 1);
    } else if (target == frontier_) ++frontier_;
    if (frontier_ == count_) { doc_.reset(); fonts_.reset(); checkpoint(); }
}

void PdfPages::checkpoint() {
    if (frontier_ == savedFrontier_) return;
    auto file = storage_.open(directory_ + "/cursor", FILE_WRITE);
    const uint32_t next = frontier_;
    if (file && file.write(reinterpret_cast<const uint8_t*>(&next), sizeof(next)) == sizeof(next)) savedFrontier_ = frontier_;
}
