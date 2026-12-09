#include "reader.h"
#include "book_cache.h"
#include "txt_toc.h"
#include <BookImport.h>
#include "weread.h"
#include "y1_board.h"

#include <algorithm>
#include <cerrno>
#include <sys/stat.h>

extern const uint16_t gbkTable[] asm("_binary_assets_gbk_bin_start");

namespace {
constexpr const char* LocalProgressPath = "/.y1-reader-positions";
constexpr const char* WeReadProgressPath = "/WeRead/.reader-positions";
constexpr const char* LocalBookTextPath = "/.y1-open-book.txt";
constexpr const char* WeReadBookTextPath = "/WeRead/.open-book.txt";
// An EXTH-only cover has no byte position in the original MOBI body.
constexpr uint32_t CoverPosition = UINT32_MAX - 1;
constexpr uint32_t CheckpointMs = 120000;

void remember(std::vector<ReadingProgress>& history, const ReadingProgress& progress) {
    auto previous = std::find_if(history.begin(), history.end(), [&](const ReadingProgress& entry) {
        return entry.path == progress.path;
    });
    if (previous != history.end()) history.erase(previous);
    history.insert(history.begin(), progress);
}
}

const std::vector<ReadingProgress>& Reader::history() {
    if (historyLoaded_ || !storageMounted_) return history_;
    const char* path = mode_ == ReadingMode::WeRead ? WeReadProgressPath : LocalProgressPath;
    File file = storage_.open(path);
    if (!file) {
        // Only a missing file represents a new reading history.
        const String mountedPath = String(y1hw::SdMountPath) + path;
        struct stat info;
        historyLoaded_ = stat(mountedPath.c_str(), &info) != 0 && errno == ENOENT;
        return history_;
    }
    if (file.isDirectory()) return history_;
    const size_t length = file.size();
    while (file.position() < length) {
        const size_t before = file.position();
        String record = file.readStringUntil('\n');
        if (file.position() <= before) {
            history_.clear();
            return history_;
        }
        if (record.endsWith("\r")) record.remove(record.length() - 1);
        const int split = record.indexOf('\t');
        if (split < 1) continue;
        ReadingProgress entry;
        entry.offset = strtoul(record.c_str(), nullptr, 10);
        int start = split + 1;
        // Older builds wrote only the offset and the absolute path.
        if (record[start] != '/') {
            const int pagesEnd = record.indexOf('\t', start);
            if (pagesEnd < 0) continue;
            const int secondsEnd = record.indexOf('\t', pagesEnd + 1);
            if (secondsEnd < 0) continue;
            const int percentEnd = record.indexOf('\t', secondsEnd + 1);
            if (percentEnd < 0) continue;
            entry.pages = strtoul(record.c_str() + start, nullptr, 10);
            entry.seconds = strtoul(record.c_str() + pagesEnd + 1, nullptr, 10);
            entry.percent = min(100UL, strtoul(record.c_str() + secondsEnd + 1, nullptr, 10));
            start = percentEnd + 1;
            if (record[start] != '/') {
                const int jumpEnd = record.indexOf('\t', start);
                if (jumpEnd < 0) continue;
                entry.jumpOrigin = strtoul(record.c_str() + start, nullptr, 10);
                start = jumpEnd + 1;
            }
        }
        entry.path = record.substring(start);
        if (entry.path.startsWith("/") && modeForBookPath(entry.path.c_str()) == mode_) remember(history_, entry);
    }
    historyLoaded_ = true;
    return history_;
}

void Reader::setMode(ReadingMode mode) {
    if (mode_ == mode) return;
    close();
    mode_ = mode;
    history_.clear();
    historyLoaded_ = false;
    progress_ = {};
}

bool Reader::open(String path, void (*progress)(unsigned, unsigned)) {
    openError_.clear();
    const auto& recent = history();
    if (!historyLoaded_) return false;
    close();
    const auto previous = std::find_if(recent.begin(), recent.end(), [&](const ReadingProgress& entry) {
        return entry.path == path;
    });
    const bool wereadSpace = mode_ == ReadingMode::WeRead;
    String lower = path;
    lower.toLowerCase();
    const bool imported = BookImport::accepts(lower);
    String importedPath;
    if (lower.endsWith(".pdf") && !BookImport::findPrepared(storage_, path, importedPath)) {
        pdf_.reset(new (std::nothrow) PdfPages(storage_, path));
        if (!pdf_ || !pdf_->open(openError_)) { close(); return false; }
        screen_.layout(settings_.get(Setting::Orientation), settings_.get(Setting::Invert));
        screen_.useCustomFont(true);
        if (!pdf_->prepareOpening(screen_, inlineImageWidth(), inlineImageHeight(), settings_.get(Setting::Picture), progress)) {
            openError_ = "无法准备 PDF 页面，请检查 SD 卡空间后重开";
            close();
            return false;
        }
        const uint32_t saved = previous == recent.end() ? 0 : previous->offset;
        const unsigned page = pdfposition::encoded(saved) ? min(pdfposition::page(saved), pdf_->count() - 1) : 0;
        if (!loadPdfPage(page)) { close(); return false; }
        bookTitle_ = pdf_->title();
        for (unsigned pg = 0; pg < pdf_->count(); pg += 10) {
            const unsigned last = min(pg + 10, pdf_->count());
            chapters_.push_back({"第 " + String(pg + 1) + "–" + String(last) + " 页", pdfposition::pack(pg, 0)});
        }
    } else if (imported || lower.endsWith(".epub") || lower.endsWith(".cbz")) {
        if (imported && importedPath.isEmpty() && !BookImport::prepare(storage_, path, importedPath, openError_, progress)) {
            close();
            return false;
        }
        const String archivePath = imported ? importedPath : WeReadClient::archivePath(storage_, path);
        if (!archive_.open(archivePath, imported ? path : archivePath)) { close(); return false; }
        if (!lower.endsWith(".cbz")) {
            String bookTextPath = wereadSpace ? WeReadClient::prepareEpubText(storage_, path) : String(LocalBookTextPath);
            const String progressMapPath = wereadSpace ? WeReadClient::cacheFile(storage_, path, "progress.map") : String();
            EpubProgressChapters progressChapters;
            bool opened;
            if (mode_ == ReadingMode::Local && lower.endsWith(".epub")) {
                pageCacheBase_ = bookcache::base(path);
                opened = archive_.openLocalEpub(pageCacheBase_, chapters_, bookTextPath, previous == recent.end() ? 0 : previous->offset);
            } else {
                opened = archive_.extractEpub(bookTextPath, chapters_, progressMapPath, wereadSpace ? &progressChapters : nullptr);
            }
            if (!opened) {
                close();
                return false;
            }
            if (wereadSpace) WeReadClient::indexEpub(storage_, path, chapters_, progressChapters);
            source_ = storage_.open(bookTextPath);
            separateCover_ = lower.endsWith(".mobi") && archive_.hasSeparateCover();
        } else comic_ = archive_.openComic();
    } else {
        source_ = storage_.open(WeReadClient::textPath(storage_, path));
        if (wereadSpace && lower.endsWith(".txt")) {
            imageDirectory_ = WeReadClient::cacheFile(storage_, path, "image-");
            String tocPath = WeReadClient::cacheFile(storage_, path, "toc");
            if (tocPath.isEmpty()) tocPath = path.substring(0, path.length() - 4) + ".toc";
            File toc = storage_.open(tocPath);
            while (toc && toc.available()) {
                const String line = toc.readStringUntil('\n');
                const int first = line.indexOf('\t');
                const int second = line.indexOf('\t', first + 1);
                const int third = line.indexOf('\t', second + 1);
                const int titleAt = imageDirectory_.length() ? line.indexOf('\t', third + 1) : third;
                if (first > 0 && second > first && third > second && titleAt >= third) {
                    const auto offset = uint32_t(strtoul(line.c_str() + first + 1, nullptr, 10));
                    chapters_.push_back({line.substring(titleAt + 1), offset});
                }
            }
            if (source_) {
                bookTitle_ = source_.readStringUntil('\n');
                bookTitle_.trim();
            }
        } else if (source_ && mode_ == ReadingMode::Fanqie) {
            bookTitle_ = source_.readStringUntil('\n');
            bookTitle_.trim();
        }
    }
    if (!ready() || (!comic_ && (source_.isDirectory() || !source_.size()))) {
        close();
        return false;
    }
    path_ = path;
    const char* recentKey = modeRecentKey(mode_);
    if (settings_.storage().getString(recentKey, "") != path) settings_.storage().putString(recentKey, path);
    progress_ = previous == recent.end() ? ReadingProgress{} : *previous;
    progress_.path = path;
    if (!pdf_ && lower.endsWith(".pdf")) {
        if (pdfposition::encoded(progress_.offset)) progress_.offset = 0;
        if (pdfposition::encoded(progress_.jumpOrigin)) progress_.jumpOrigin = UINT32_MAX;
    }
    jumpOrigin_ = progress_.jumpOrigin;
    progressDirty_ = recent.empty() || recent.front().path != path;
    if (comic_) {
        restorePosition(progress_.offset);
        complete_ = true;
        return true;
    }
    length_ = source_.size();
    cached_ = 0;
    cacheStart_ = UINT32_MAX;
    start_ = byteAt(0) == 0xef && byteAt(1) == 0xbb && byteAt(2) == 0xbf ? 3 : 0;
    gbk_ = false;
    if (lower.endsWith(".txt") && !start_) {
        uint32_t probe = 0;
        const auto end = min(length_, uint32_t(64 * 1024));
        while (probe < end) {
            const auto before = probe;
            if (readUtf8(probe) == 0xfffd && probe == before + 1) {
                gbk_ = true;
                break;
            }
        }
    }
    if (mode_ == ReadingMode::Local && lower.endsWith(".txt")) {
        pageCacheBase_ = bookcache::base(path);
        if (txttoc::isLocalTxt(path)) {
            File index = storage_.open(pageCacheBase_ + txttoc::Suffix);
            txttoc::read(index, length_, &chapters_);
        }
    }
    resetPages();
    if (!pageCacheBase_.isEmpty()) loadPageCache();
    restorePosition(separateCover_ && previous == recent.end() ? CoverPosition : progress_.offset);
    if (pdf_ && !pdfposition::encoded(jumpOrigin_)) jumpOrigin_ = UINT32_MAX;
    return true;
}

bool Reader::setOffset(uint32_t offset) {
    if (!ready()) return false;
    restorePosition(offset);
    jumpOrigin_ = UINT32_MAX;
    progressDirty_ = true;
    return true;
}

void Reader::alignSyncedParagraphEnd() {
    // Both bytes of a TXT paragraph separator represent the same cloud cursor. If the
    // screen breaks between them, prefer the page whose first position is that cursor.
    if (current_ + 1 < pages_.size() && pages_[current_ + 1] == position_ + 1 &&
        byteAt(position_) == '\n' && byteAt(position_ + 1) == '\n') {
        setOffset(position_ + 1);
        save();
    }
}

void Reader::close() {
    setReading(false);
    if (ready() && path_.length()) save();
    source_.close();
    pdf_.reset();
    pdfPage_ = 0;
    cacheReadFailed_ = false;
    pageCacheBase_.clear();
    pageCachePath_.clear();
    pageLayout_.clear();
    archive_.close();
    imageDirectory_.clear();
    bookTitle_.clear();
    comic_ = false;
    separateCover_ = false;
    path_ = "";
    pages_.clear();
    chapters_.clear();
    current_ = 0;
    position_ = 0;
    jumpOrigin_ = UINT32_MAX;
    readingRemainder_ = 0;
}

void Reader::save() {
    if (!historyLoaded_ || path_.isEmpty() || !ready() || (!comic_ && pages_.empty())) return;
    savePageCache();
    if (pdf_) pdf_->checkpoint();
    accountTime(millis());
    checkpointAt_ = millis();
    const unsigned currentPercent = percent();
    if (!progressDirty_ && progress_.offset == position_ && progress_.percent == currentPercent &&
        progress_.jumpOrigin == jumpOrigin_) return;
    File log = storage_.open(mode_ == ReadingMode::WeRead ? WeReadProgressPath : LocalProgressPath, FILE_APPEND);
    if (!log) return;
    const String record = String(position_) + '\t' + String(progress_.pages) + '\t' +
        String(progress_.seconds) + '\t' + String(currentPercent) + '\t' +
        String(jumpOrigin_) + '\t' + path_ + '\n';
    if (log.print(record) != record.length()) return;
    log.close();
    progress_.offset = position_;
    progress_.percent = currentPercent;
    progress_.jumpOrigin = jumpOrigin_;
    progressDirty_ = false;
    remember(history_, progress_);
}

void Reader::accountTime(uint32_t now) {
    if (!reading_) return;
    const uint32_t elapsed = now - readingSince_ + readingRemainder_;
    readingSince_ = now;
    readingRemainder_ = elapsed % 1000;
    if (elapsed >= 1000) {
        progress_.seconds += elapsed / 1000;
        progressDirty_ = true;
    }
}

void Reader::setReading(bool active) {
    if (active == reading_) return;
    const auto now = millis();
    if (active) readingSince_ = checkpointAt_ = now;
    else {
        accountTime(now);
        savePageCache();
        if (pdf_) pdf_->checkpoint();
    }
    reading_ = active;
}

void Reader::checkpoint() {
    if (reading_ && millis() - checkpointAt_ >= CheckpointMs) save();
}

String Reader::title() const {
    if (archive_.title().length()) return archive_.title();
    if (bookTitle_.length()) return bookTitle_;
    String title = path_.substring(path_.lastIndexOf('/') + 1);
    const int dot = title.lastIndexOf('.');
    return dot > 0 ? title.substring(0, dot) : title;
}

unsigned Reader::percent() const {
    if (comic_) return static_cast<unsigned>((current_ + 1) * 100 / archive_.pictureCount());
    if (pdf_) return (pdfPage_ + 1) * 100 / pdf_->count();
    if (archive_.extending()) return progress_.percent;
    if (position_ == CoverPosition || !length_ || pages_.empty()) return 0;
    if (complete_ && current_ + 1 == pages_.size()) return 100;
    return static_cast<unsigned>((uint64_t(position_) * 100) / length_);
}

String Reader::meter() const {
    if (pdf_) return String(percent()) + "%   " + String(pageNumber()) + " / " + String(pageCount());
    if (archive_.extending()) return String(current_ + 1) + " / 计算中";
    return String(percent()) + "%   " + String(current_ + 1) + " / " +
        (complete_ ? String(pageCount()) : String("计算中"));
}

String Reader::chapter() const {
    if (position_ == CoverPosition) return "封面";
    if (comic_ || chapters_.empty() || pages_.empty()) return "";
    const auto location = pdf_ ? pdfposition::pack(pdfPage_, 0) : position_;
    auto next = std::upper_bound(chapters_.begin(), chapters_.end(), location,
        [](uint32_t offset, const Chapter& chapter) { return offset < chapter.position; });
    return next == chapters_.begin() ? chapters_.front().name : (next - 1)->name;
}

int Reader::byteAt(uint32_t offset) {
    if (offset >= length_) return -1;
    if (offset < cacheStart_ || offset - cacheStart_ >= cached_) {
        cacheStart_ = offset;
        cached_ = 0;
        if (!source_.seek(offset)) return -1;
        const int count = source_.read(cache_, sizeof(cache_));
        cached_ = count > 0 ? count : 0;
        if (!cached_) return -1;
    }
    return cache_[offset - cacheStart_];
}

uint32_t Reader::readGlyph(uint32_t& offset) {
    if (!gbk_) return readUtf8(offset);
    const int first = byteAt(offset++);
    if (first < 0x80) return first < 0 ? 0 : first;
    const int second = byteAt(offset);
    if (first < 0x81 || first > 0xfe || second < 0x40 || second == 0x7f || second > 0xfe)
        return 0xfffd;
    ++offset;
    const size_t index = (first - 0x81) * 190 + second - 0x40 - (second > 0x7f);
    return gbkTable[index];
}

uint32_t Reader::readUtf8(uint32_t& offset) {
    const int first = byteAt(offset++);
    if (first < 0) return 0;
    if (first < 128) return first;
    const unsigned following = first >= 0xf0 && first <= 0xf4 ? 3 :
        (first >= 0xe0 && first < 0xf0 ? 2 : (first >= 0xc2 && first < 0xe0 ? 1 : 0));
    if (!following) return 0xfffd;
    uint32_t value = first & (0x7f >> (following + 1));
    for (unsigned i = 0; i < following; ++i) {
        const int next = byteAt(offset);
        if (next < 0 || (next & 0xc0) != 0x80) {
            offset -= i;
            return 0xfffd;
        }
        ++offset;
        value = (value << 6) | (next & 0x3f);
    }
    return value;
}

int Reader::bodyBottom() const {
    return screen_.height() - (settings_.get(Setting::Hints) ? 51 : 0) -
        (settings_.get(Setting::Progress) ? 36 : 15);
}

int Reader::inlineImageWidth() const { return screen_.width() - 2 * (20 + 12 * settings_.get(Setting::Margin)); }
int Reader::inlineImageHeight() const { return (bodyBottom() - bodyTop()) * 3 / 5; }

uint32_t Reader::pageEnd(uint32_t offset, bool draw, int top, int bottom, bool* hasImage) {
    const auto pageStart = offset;
    const int fontSize = 20 + 4 * settings_.get(Setting::Size);
    const int noteSize = max(11, fontSize / 2);
    const int lineHeight = fontSize + 5 + 5 * settings_.get(Setting::Line);
    const int paragraphGap = 5 * settings_.get(Setting::Paragraph);
    const int margin = 20 + 12 * settings_.get(Setting::Margin);
    const int maxWidth = screen_.width() - 2 * margin;
    const bool center = settings_.get(Setting::Alignment);
    const bool bold = settings_.get(Setting::Weight);
    bool startsParagraph = offset == start_ || byteAt(offset - 1) == '\n';
    struct Cell { uint32_t code; int width; const Ruby* note; };
    Cell cells[128];
    auto rubyWidth = [&](uint32_t from, uint32_t to, int size) {
        int width = 0;
        while (from < to) width += screen_.advance(readGlyph(from), size);
        return width;
    };
    auto drawRubyText = [&](uint32_t from, uint32_t to, int left, int y, int width, int size) {
        int x = left + (width - rubyWidth(from, to, size)) / 2;
        while (from < to) {
            const uint32_t code = readGlyph(from);
            screen_.glyph(x, y, code, size, 0, size == fontSize && bold);
            x += screen_.advance(code, size);
        }
    };
    const int picture = settings_.get(Setting::Picture);
    for (int y = top; y + fontSize <= bottom && offset < length_;) {
        const auto* image = archive_.illustration(offset);
        if (image && image->fullPage && picture != 2) {
            return offset == pageStart ? image->after : offset;
        }
        const bool cachedImage = (pdf_ || imageDirectory_.length()) && byteAt(offset) == '\f';
        if (image || cachedImage) {
            if (picture != 2) {
                const int height = (bottom - top) * 3 / 5;
                if (y + height > bottom) break;
                if (hasImage) *hasImage = true;
                if (draw) {
                    const bool drawn = pdf_ ? pdf_->drawImage(screen_, pdfPage_, offset, margin, y, maxWidth, height, picture, false) :
                        cachedImage ? drawImageFile(storage_, screen_, imageDirectory_ + String(offset),
                            margin, y, maxWidth, height, picture, true) :
                        archive_.illustration(screen_, *image, margin, y, maxWidth, height, picture, true);
                    if (!drawn) screen_.centered(screen_.width() / 2, y + height / 2, "图片", 21);
                }
                y += height + 12;
            }
            offset = cachedImage ? offset + 1 : image->after;
            startsParagraph = true;
            continue;
        }
        size_t count = 0;
        const int indent = startsParagraph && settings_.get(Setting::Indent) ? fontSize * 2 : 0;
        int used = indent;
        bool paragraph = false;
        bool hasRuby = false;
        const uint32_t lineStart = offset;
        while (offset < length_ && count < sizeof(cells) / sizeof(cells[0])) {
            if (archive_.illustration(offset) || ((pdf_ || imageDirectory_.length()) && byteAt(offset) == '\f')) break;
            if (const auto* note = archive_.ruby(offset)) {
                const int width = max(rubyWidth(note->start, note->baseEnd, fontSize),
                                      rubyWidth(note->noteStart, note->noteEnd, noteSize));
                if (width <= maxWidth - indent) {
                    if (used + width > maxWidth) break;
                    cells[count++] = {0, width, note};
                    used += width;
                    offset = note->after;
                    hasRuby = true;
                    continue;
                }
            }
            const uint32_t start = offset;
            uint32_t ch = readGlyph(offset);
            if (ch == '\r' || ch == 0) continue;
            if (ch == '\n') { paragraph = true; break; }
            if (ch == '\t') ch = ' ';
            if (ch == ' ' && archive_.tableDivider(start)) {
                if (!count) continue;
                ch = 0x2502;
            }
            const int width = screen_.advance(ch, fontSize);
            if (used + width > maxWidth) { offset = start; break; }
            cells[count++] = {ch, width, nullptr};
            used += width;
        }
        const int extra = hasRuby ? noteSize + 2 : 0;
        if (y + fontSize + extra > bottom) {
            offset = lineStart;
            break;
        }
        if (draw) {
            int x = margin + indent + (center ? (maxWidth - used) / 2 : 0);
            for (size_t i = 0; i < count; ++i) {
                const auto& cell = cells[i];
                if (cell.note) {
                    const auto& note = *cell.note;
                    drawRubyText(note.start, note.baseEnd, x, y + extra, cell.width, fontSize);
                    drawRubyText(note.noteStart, note.noteEnd, x, y, cell.width, noteSize);
                } else screen_.glyph(x, y + extra, cell.code, fontSize, 0, bold);
                x += cell.width;
            }
        }
        startsParagraph = paragraph;
        y += lineHeight + extra + (paragraph ? paragraphGap : 0);
    }
    return offset;
}

bool Reader::fullPageImage() const {
    if (comic_) return true;
    if (current_ >= pages_.size() || settings_.get(Setting::Picture) == 2) return false;
    if (pdf_) return pdfFullImage_;
    if (pages_[current_] == CoverPosition) return true;
    const auto* image = archive_.illustration(pages_[current_]);
    return image && image->fullPage;
}

uint32_t Reader::pageRefreshKey() const {
    // One source PDF page can span multiple screens while retaining its printed page number.
    if (pdf_ && current_ < pages_.size()) return pdfposition::pack(pdfPage_, pages_[current_]);
    return pageNumber();
}

bool Reader::draw(int top, int bottom) {
    if (!ready()) return false;
    if (fullPageImage()) {
        const int mode = settings_.get(Setting::Picture);
        const bool drawn = pdf_ ? pdf_->drawImage(screen_, pdfPage_, 0, 0, 0, screen_.width(), screen_.height(), mode, true)
            : comic_ ? archive_.drawComicPage(screen_, current_, mode)
            : archive_.drawFullPage(screen_, archive_.illustration(pages_[current_]), mode);
        if (!drawn)
            screen_.centered(screen_.width() / 2, screen_.height() / 2, "图片加载失败", 24);
        return true;
    }
    if (pdf_ && pdfFullImage_ && settings_.get(Setting::Picture) == 2) {
        screen_.centered(screen_.width() / 2, (top + bottom) / 2, "[page " + String(pdfPage_ + 1) + "]", 21);
        return false;
    }
    bool hasImage = false;
    if (ready()) pageEnd(pages_[current_], true, top, bottom, &hasImage);
    return hasImage;
}

// Dedicated read-only paginator: no recent-book or position writes.
bool Reader::beginTextMeasurement(File file) {
    close();
    if (!file || !file.size()) return false;
    mode_ = ReadingMode::Fanqie;
    source_ = file;
    length_ = source_.size(); cached_ = 0; cacheStart_ = UINT32_MAX;
    start_ = byteAt(0) == 0xef && byteAt(1) == 0xbb && byteAt(2) == 0xbf ? 3 : 0;
    gbk_ = false; // Fanqie saves UTF-8 text.
    resetPages();
    return true;
}

bool Reader::extendBook(uint32_t target) {
    if (!archive_.extending()) return true;
    // FAT readers may retain the size at open. Reopen after the writer closes.
    source_.close();
    bool ok = archive_.extendLocalText(pageCacheBase_, chapters_, target);
    if (ok) source_ = storage_.open(pageCacheBase_ + ".text");
    if (!source_) {
        openError_ = "无法继续读取，请检查 SD 卡空间后重开";
        cacheReadFailed_ = true;
        complete_ = true; // Stop pagination loops; the failed session must not be saved.
        return false;
    }
    length_ = source_.size();
    cached_ = 0;
    pageSourceTime_ = source_.getLastWrite();
    return true;
}

bool Reader::loadPdfPage(unsigned page) {
    screen_.layout(settings_.get(Setting::Orientation), settings_.get(Setting::Invert));
    screen_.useCustomFont(true);
    if (pdf_->prepare(page, screen_, inlineImageWidth(), inlineImageHeight(), settings_.get(Setting::Picture))) {
        File text = pdf_->text(page);
        if (text && text.size()) {
            source_.close();
            source_ = std::move(text);
            pdfPage_ = page;
            length_ = source_.size();
            cached_ = 0;
            cacheStart_ = UINT32_MAX;
            start_ = 0;
            gbk_ = false;
            pdfFullImage_ = length_ == 1 && byteAt(0) == '\f';
            position_ = pdfposition::pack(page, 0);
            current_ = 0;
            resetPages();
            return true;
        }
    }
    openError_ = "无法准备 PDF 页面，请检查 SD 卡空间后重开";
    if (ready()) cacheReadFailed_ = true;
    return false;
}

void Reader::prepareMoreText() {
    if (pdf_) {
        if (reading_ && millis() - extendedAt_ >= 120) {
            pdf_->prepareNext(pdfPage_, screen_, inlineImageWidth(), inlineImageHeight(), settings_.get(Setting::Picture));
            extendedAt_ = millis();
        }
        return;
    }
    if (ready() && archive_.extending() && millis() - extendedAt_ >= 120) {
        extendBook(length_ + 1);
        extendedAt_ = millis();
    }
}

const std::vector<Chapter>& Reader::chapters() {
    if (archive_.extending()) extendBook(UINT32_MAX);
    return chapters_;
}

void Reader::indexMore(unsigned budget) {
    if (complete_ || !ready() || pages_.empty()) return;
    if (pdf_ && pdfFullImage_) { complete_ = true; return; }
    // Navigation can request more pages while the portrait menu is still on screen.
    screen_.layout(settings_.get(Setting::Orientation), settings_.get(Setting::Invert));
    screen_.useCustomFont(true);
    while (!complete_ && budget--) {
        if (archive_.extending() && length_ - pages_.back() < 4096 && !extendBook(length_ + 4096)) return;
        const uint32_t end = pageEnd(pages_.back(), false, bodyTop(), bodyBottom());
        if (end >= length_ && archive_.extending()) {
            if (!extendBook(length_ + 4096)) return;
            continue; // Reflow the last partial page with the next chapter present.
        }
        if (end >= length_ || end <= pages_.back()) complete_ = true;
        else pages_.push_back(end);
    }
}

void Reader::resetPages() {
    pages_.clear();
    if (separateCover_ && settings_.get(Setting::Picture) != 2) pages_.push_back(CoverPosition);
    pages_.push_back(start_);
    complete_ = false;
}

void Reader::seekContent(uint32_t offset) {
    while (!complete_ && pages_.back() <= offset) {
        indexMore(1);
        if ((pages_.size() & 63) == 0) yield();
    }
    const auto firstBody = pages_.begin() + (pages_.front() == CoverPosition);
    auto next = std::upper_bound(firstBody, pages_.end(), offset);
    current_ = next - pages_.begin() - 1;
}

void Reader::restorePosition(uint32_t offset) {
    if (pdf_) {
        const bool encoded = pdfposition::encoded(offset);
        const unsigned page = encoded ? min(pdfposition::page(offset), pdf_->count() - 1) : 0;
        if (page != pdfPage_ && !loadPdfPage(page)) return;
        const uint32_t within = encoded ? min(pdfposition::offset(offset), length_ - 1) : 0;
        seekContent(within);
        position_ = pdfposition::pack(pdfPage_, within);
    } else if (comic_) {
        current_ = min(archive_.pictureCount() - 1, static_cast<size_t>(offset));
        position_ = current_;
    } else if (offset == CoverPosition && pages_.front() == CoverPosition) {
        current_ = 0;
        position_ = offset;
    } else {
        if (offset == CoverPosition) offset = start_;
        if (archive_.extending() && offset >= length_) extendBook(std::min(offset, UINT32_MAX - 4096) + 4096);
        position_ = constrain(offset, start_, max(start_, length_ - 1));
        seekContent(position_);
    }
}

// Open adjacent downloaded chapters at an actual page boundary, not at a magic byte offset.
void Reader::goToTextEdge(bool last) {
    if (pdf_) {
        const unsigned page = last ? pdf_->count() - 1 : 0;
        if (!loadPdfPage(page)) return;
        if (last) while (!complete_) { indexMore(16); yield(); }
        current_ = last ? pages_.size() - 1 : 0;
        position_ = pdfposition::pack(pdfPage_, pages_[current_]);
        jumpOrigin_ = UINT32_MAX;
        progressDirty_ = true;
        return;
    }
    if (last) while (!complete_) { indexMore(16); yield(); }
    current_ = last ? pages_.size() - 1 : 0;
    position_ = pages_[current_];
    jumpOrigin_ = UINT32_MAX;
    progressDirty_ = true;
}

bool Reader::move(int direction, bool wrap) {
    if (!ready()) return false;
    if (pdf_) {
        if (direction > 0 && current_ + 1 >= pages_.size()) indexMore(1);
        if ((direction < 0 && current_ > 0) || (direction > 0 && current_ + 1 < pages_.size())) {
            current_ += direction;
        } else {
            int next = int(pdfPage_) + direction;
            if (next < 0 || next >= int(pdf_->count())) {
                if (!wrap || pdf_->count() == 1) return false;
                next = next < 0 ? pdf_->count() - 1 : 0;
            }
            if (!loadPdfPage(next)) return false;
            if (direction < 0) {
                while (!complete_) { indexMore(16); yield(); }
                current_ = pages_.size() - 1;
            }
        }
        position_ = pdfposition::pack(pdfPage_, pages_[current_]);
        ++progress_.pages;
        progressDirty_ = true;
        return true;
    }
    if (direction < 0 && current_ == 0) {
        if (!wrap) return false;
        while (!complete_) { indexMore(16); delay(1); }
        if (pageCount() <= 1) return false;
        current_ = pageCount() - 1;
    } else {
        if (direction > 0 && current_ + 1 >= pageCount() && !comic_) indexMore(1);
        if (direction > 0 && current_ + 1 >= pageCount()) {
            if (!wrap) return false;
            if (pageCount() <= 1) return false;
            current_ = 0;
        } else current_ += direction;
    }
    position_ = comic_ ? current_ : pages_[current_];
    ++progress_.pages;
    progressDirty_ = true;
    return true;
}

bool Reader::jump(unsigned percent) {
    if (!ready() || percent > 100) return false;
    if (archive_.extending() && !extendBook(UINT32_MAX)) return false;
    const auto origin = position_;
    const uint32_t extent = comic_ ? archive_.pictureCount() - 1 : length_;
    restorePosition(pdf_ ? pdfposition::pack((pdf_->count() - 1) * percent / 100, 0) :
        !percent && separateCover_ ? CoverPosition : uint64_t(extent) * percent / 100);
    if (position_ != origin) jumpOrigin_ = origin;
    return true;
}

bool Reader::jumpPage(unsigned page) {
    if (!ready() || page == 0) return false;
    if (pdf_) {
        if (page > pdf_->count()) return false;
        const uint32_t origin = position_;
        restorePosition(pdfposition::pack(page - 1, 0));
        if (position_ != origin) jumpOrigin_ = origin;
        return !cacheReadFailed_;
    }
    while (!complete_ && pageCount() < page) { indexMore(32); yield(); }
    if (pageCount() < page) return false;
    if (page - 1 != current_) {
        jumpOrigin_ = position_;
        restorePosition(comic_ ? page - 1 : pages_[page - 1]);
    }
    return true;
}

bool Reader::jumpChapter(unsigned chapter) {
    if (archive_.extending() && !extendBook(UINT32_MAX)) return false;
    if (chapter >= chapters_.size()) return false;
    if (chapters_[chapter].position != position_) {
        jumpOrigin_ = position_;
        restorePosition(chapters_[chapter].position);
    }
    return !cacheReadFailed_;
}

bool Reader::returnFromJump() {
    if (!canReturnFromJump()) return false;
    restorePosition(jumpOrigin_);
    jumpOrigin_ = UINT32_MAX;
    return !cacheReadFailed_;
}

void Reader::reflow() {
    if (!ready() || comic_) return;
    savePageCache();
    resetPages();
    if (!pageCacheBase_.isEmpty()) loadPageCache();
    restorePosition(position_);
}

void Reader::loadPageCache() {
    // Capture the active layout now. The home/menu screen can have a different rotation when saving.
    String font = screen_.hasFont() ? settings_.storage().getString("fontPath", "") : String();
    File fontFile = font.length() && screen_.hasFont() ? storage_.open(font) : File();
    pageLayout_ = String(screen_.width()) + '/' + String(bodyBottom()) + '/' + String(fontFile ? fontFile.size() : 0) + '/' +
                  String(fontFile ? uint32_t(fontFile.getLastWrite()) : 0) + '/' + font + '/';
    for (auto setting : {Setting::Size, Setting::Line, Setting::Paragraph, Setting::Margin, Setting::Indent, Setting::Picture})
        pageLayout_ += char('0' + settings_.get(setting));
    pagesSaved_ = 0;
    savedComplete_ = false;
    pageSourceTime_ = source_.getLastWrite();
    pageCachePath_.clear();
    fontFile.close();
    const String legacy = pageCacheBase_ + ".pages";
    String emptySlot, replacement;
    time_t oldest = 0;
    for (unsigned slot = 0; slot <= bookcache::PageSlots; ++slot) {
        const bool isLegacy = slot == bookcache::PageSlots;
        const String path = isLegacy ? legacy : bookcache::pageSlot(pageCacheBase_, slot);
        if (!storage_.exists(path)) {
            if (!isLegacy && emptySlot.isEmpty()) emptySlot = path;
            continue;
        }
        File file = storage_.open(path);
        if (!file) continue;
        bookcache::Stream io{file, false};
        uint32_t head[5]{};
        io.bytes(head, sizeof(head));
        String layout;
        io.text(layout);
        const uint32_t count = head[3];
        if (!isLegacy) {
            // Prefer replacing the obsolete index for this layout, then an empty slot,
            // then the slot whose pagination was saved longest ago.
            const auto modified = file.getLastWrite();
            if (layout == pageLayout_) pageCachePath_ = path;
            else if (replacement.isEmpty() || modified < oldest) {
                replacement = path;
                oldest = modified;
            }
        }
        if (!io.ok || head[0] != 0x59315002 || head[1] != length_ || head[2] != pageSourceTime_ ||
            layout != pageLayout_ || !count || count > length_ || uint64_t(file.size() - file.position()) != uint64_t(count) * 4) continue;
        pages_.resize(count);
        io.bytes(pages_.data(), size_t(count) * sizeof(uint32_t));
        if (!io.ok || pages_.front() != start_ || pages_.back() >= length_ || !std::is_sorted(pages_.begin(), pages_.end())) {
            resetPages();
            continue;
        }
        savedPageLength_ = length_;
        pagesSaved_ = isLegacy ? 0 : count;
        savedComplete_ = complete_ = head[4] != 0;
        Serial.printf("Y1 page cache hit: %u pages\n", unsigned(count));
        break;
    }
    if (pageCachePath_.isEmpty()) pageCachePath_ = emptySlot.isEmpty() ? replacement : emptySlot;
}

void Reader::savePageCache() {
    if (pageCachePath_.isEmpty() || pages_.empty() || !source_) return;
    if (archive_.extending() && !archive_.checkpointLocalText(pageCacheBase_, chapters_, length_)) return;
    if (pages_.size() == pagesSaved_ && complete_ == savedComplete_ && savedPageLength_ == length_) return;
    const String& path = pageCachePath_;
    const String pending = path + ".part";
    File file = storage_.open(pending, FILE_WRITE);
    if (!file) return;
    bookcache::Stream io{file, true};
    uint32_t head[] = {0x59315002, length_, pageSourceTime_, uint32_t(pages_.size()), complete_ ? 1u : 0u};
    io.bytes(head, sizeof(head));
    io.text(pageLayout_);
    io.bytes(pages_.data(), pages_.size() * sizeof(uint32_t));
    file.close();
    if (io.ok) {
        bookcache::remove(storage_, path);
        if (storage_.rename(pending, path)) {
            savedPageLength_ = length_;
            pagesSaved_ = pages_.size();
            savedComplete_ = complete_;
            return;
        }
    }
    bookcache::remove(storage_, pending);
}
