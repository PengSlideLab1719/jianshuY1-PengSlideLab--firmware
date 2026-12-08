#include "archive.h"
#include "book_cache.h"
#include "svg_raster_cover.h"

#include <algorithm>
#include <CrossMuxImage.h>
#include <expat.h>
#include <PdfToEpub.h>

namespace {
const char* property(const char** attrs, const char* name) {
    for (; *attrs; attrs += 2) if (!strcmp(*attrs, name)) return attrs[1];
    return "";
}

const char* xmlLocalName(const char* name) {
    const char* colon = strrchr(name, ':');
    return colon ? colon + 1 : name;
}

String resolve(const String& baseFile, const char* relative) {
    if (*relative == '#') return baseFile;
    String path = *relative == '/' ? String(relative + 1) :
        baseFile.substring(0, baseFile.lastIndexOf('/') + 1) + relative;
    const int fragment = path.indexOf('#');
    if (fragment >= 0) path.remove(fragment);
    const int query = path.indexOf('?');
    if (query >= 0) path.remove(query);
    String result;
    while (path.length()) {
        const int sep = path.indexOf('/');
        String part = sep < 0 ? path : path.substring(0, sep);
        path = sep < 0 ? "" : path.substring(sep + 1);
        if (part == "..") {
            const int last = result.lastIndexOf('/');
            result = last >= 0 ? result.substring(0, last) : "";
        } else if (part != "." && part.length()) {
            if (result.length()) result += '/';
            result += part;
        }
    }
    String decoded;
    for (unsigned i = 0; i < result.length(); ++i) {
        if (result[i] == '%' && i + 2 < result.length() && isxdigit(result[i + 1]) && isxdigit(result[i + 2])) {
            char hex[] = {result[i + 1], result[i + 2], 0};
            decoded += static_cast<char>(strtol(hex, nullptr, 16));
            i += 2;
        } else decoded += result[i];
    }
    return decoded;
}

struct Item { String id, path, media, properties; };
struct Package {
    std::vector<Item> items;
    std::vector<String> spine;
    String title, author, cover, ncx;
    String* metadata = nullptr;

    static void start(void* data, const char* tag, const char** attrs) {
        auto& book = *static_cast<Package*>(data);
        tag = xmlLocalName(tag);
        if (!strcmp(tag, "item")) {
            book.items.push_back({property(attrs, "id"), property(attrs, "href"),
                property(attrs, "media-type"), property(attrs, "properties")});
        } else if (!strcmp(tag, "itemref") && strcmp(property(attrs, "linear"), "no")) {
            book.spine.emplace_back(property(attrs, "idref"));
        } else if (!strcmp(tag, "spine")) {
            book.ncx = property(attrs, "toc");
        } else if (!strcmp(tag, "title") && book.title.isEmpty()) {
            book.metadata = &book.title;
        } else if (!strcmp(tag, "creator") && book.author.isEmpty()) {
            book.metadata = &book.author;
        } else if (!strcmp(tag, "meta") && !strcmp(property(attrs, "name"), "cover")) {
            book.cover = property(attrs, "content");
        }
    }

    static void end(void* data, const char* tag) {
        tag = xmlLocalName(tag);
        if (!strcmp(tag, "title") || !strcmp(tag, "creator")) static_cast<Package*>(data)->metadata = nullptr;
    }

    static void text(void* data, const char* chars, int count) {
        auto& book = *static_cast<Package*>(data);
        if (book.metadata) book.metadata->concat(chars, count);
    }

    String coverPath(const String& opf) const {
        for (const auto& item : items) {
            if (item.properties.indexOf("cover-image") >= 0 || (cover.length() && item.id == cover)) {
                return resolve(opf, item.path.c_str());
            }
        }
        return "";
    }
};

struct Contents {
    struct Link { String name, href; };
    std::vector<Link> links;
    const bool ncx;
    bool inContents = false;
    bool capturing = false;
    Link current;

    explicit Contents(bool legacy) : ncx(legacy) {}

    static void start(void* data, const char* tag, const char** attrs) {
        auto& toc = *static_cast<Contents*>(data);
        tag = xmlLocalName(tag);
        if (toc.ncx) {
            if (!strcmp(tag, "navPoint")) toc.current = Link{};
            else if (!strcmp(tag, "navLabel")) toc.capturing = true;
            else if (!strcmp(tag, "content")) {
                toc.current.href = property(attrs, "src");
                toc.finish();
            }
        } else if (!strcmp(tag, "nav")) {
            toc.inContents = !strcmp(property(attrs, "epub:type"), "toc") ||
                !strcmp(property(attrs, "role"), "doc-toc");
        } else if (toc.inContents && !strcmp(tag, "a")) {
            toc.current = Link{};
            toc.current.href = property(attrs, "href");
            toc.capturing = true;
        }
    }

    static void end(void* data, const char* tag) {
        auto& toc = *static_cast<Contents*>(data);
        tag = xmlLocalName(tag);
        if (toc.ncx) {
            if (!strcmp(tag, "navLabel")) toc.capturing = false;
        } else if (toc.capturing && !strcmp(tag, "a")) {
            toc.capturing = false;
            toc.finish();
        } else if (!strcmp(tag, "nav")) toc.inContents = false;
    }

    static void text(void* data, const char* chars, int count) {
        auto& toc = *static_cast<Contents*>(data);
        if (toc.capturing) toc.current.name.concat(chars, count);
    }

    void finish() {
        current.name.trim();
        if (current.name.length() && current.href.length()) links.push_back(current);
    }
};

struct Body {
    File& file;
    const String& document;
    std::vector<Illustration>& illustrations;
    std::vector<Ruby>& annotations;
    std::vector<uint32_t>& tableDividers;
    std::vector<Chapter>& anchors;
    File* progressMap;
    uint32_t spineIndex;
    uint8_t* buffer;
    size_t used = 0;
    uint32_t position;
    String heading;
    Ruby ruby{};
    bool inRuby = false;
    bool inNote = false;
    int ignoring = 0;
    bool headingText = false;
    bool hasText = false;
    bool space = false;
    bool lineEmpty = true;
    bool cellEnded = false;
    bool failed = false;
    bool inBody = false;

    Body(File& destination, const String& source, std::vector<Illustration>& images,
         std::vector<Ruby>& notes, std::vector<uint32_t>& dividers, std::vector<Chapter>& ids,
         File* progress, uint32_t index, uint8_t* scratch)
        : file(destination), document(source), illustrations(images), annotations(notes),
          tableDividers(dividers), anchors(ids), progressMap(progress), spineIndex(index), buffer(scratch), position(file.position()) {}

    void flush() {
        if (!failed && used) failed = file.write(buffer, used) != used;
        used = 0;
    }

    void put(const char* text, size_t length) {
        if (failed || !length) return;
        position += length;
        if (!buffer) {
            failed = file.write(reinterpret_cast<const uint8_t*>(text), length) != length;
            return;
        }
        while (length && !failed) {
            const size_t count = std::min(length, 8192 - used);
            memcpy(buffer + used, text, count);
            text += count;
            length -= count;
            used += count;
            if (used == 8192) flush();
        }
    }

    void newline() {
        space = false;
        cellEnded = false;
        if (!lineEmpty) put("\n", 1);
        lineEmpty = true;
    }

    void putSpace() {
        if (!space) return;
        if (cellEnded) tableDividers.push_back(position);
        put(" ", 1);
        space = cellEnded = false;
    }

    static bool block(const char* tag) {
        return !strcmp(tag, "p") || !strcmp(tag, "li") || !strcmp(tag, "div") ||
            !strcmp(tag, "section") || !strcmp(tag, "blockquote") || !strcmp(tag, "tr") || headingTag(tag);
    }

    static bool headingTag(const char* tag) {
        return tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6' && !tag[2];
    }

    static void start(void* data, const char* tag, const char** attrs) {
        auto& page = *static_cast<Body*>(data);
        tag = xmlLocalName(tag);
        if (!strcmp(tag, "body")) page.inBody = true;
        if (!page.inBody) return;
        if (!strcmp(tag, "script") || !strcmp(tag, "style") || !strcmp(tag, "rp")) { ++page.ignoring; return; }
        if (page.ignoring) return;
        if (!strcmp(tag, "y1-offset")) {
            page.putSpace();
            if (page.progressMap) {
                const char* value = property(attrs, "n");
                const String record = String(page.spineIndex) + '\t' + String(strtoul(value, nullptr, 10)) +
                    '\t' + String(page.position) + '\n';
                if (page.progressMap->print(record) != record.length()) page.progressMap = nullptr;
            }
            return;
        }
        if (block(tag) || !strcmp(tag, "br")) page.newline();
        const char* id = property(attrs, "id");
        if (*id && page.anchors.size() < 4096) {
            page.anchors.push_back({page.document + '#' + id, uint32_t(page.position)});
        }
        if (headingTag(tag) && page.heading.isEmpty()) page.headingText = true;
        if (!strcmp(tag, "ruby")) {
            page.putSpace();
            page.inRuby = true;
            page.ruby.start = page.position;
        }
        if (!strcmp(tag, "img") || !strcmp(tag, "image")) {
            const String alt = property(attrs, "alt");
            page.newline();
            const auto start = page.position;
            const String marker = alt.length() ? "[图片 " + alt + "]" : "[图片]";
            page.put(marker.c_str(), marker.length());
            page.put("\n", 1);
            const char* source = property(attrs, !strcmp(tag, "img") ? "src" : "xlink:href");
            if (!*source) source = property(attrs, "href");
            if (*source) page.illustrations.push_back({uint32_t(start), uint32_t(page.position),
                                                      resolve(page.document, source), !strcmp(property(attrs, "data-y1-page"), "1")});
        }
        if (!strcmp(tag, "rt")) {
            page.ruby.baseEnd = page.position;
            page.put("（", 3);
            page.ruby.noteStart = page.position;
            page.inNote = true;
        }
    }

    static void end(void* data, const char* tag) {
        auto& page = *static_cast<Body*>(data);
        tag = xmlLocalName(tag);
        if (!page.inBody) return;
        if (!strcmp(tag, "script") || !strcmp(tag, "style") || !strcmp(tag, "rp")) { --page.ignoring; return; }
        if (page.ignoring) return;
        if (headingTag(tag)) page.headingText = false;
        if (!strcmp(tag, "rt")) {
            page.ruby.noteEnd = page.position;
            page.put("）", 3);
            page.ruby.after = page.position;
            if (page.inRuby && page.ruby.start < page.ruby.baseEnd &&
                page.ruby.noteStart < page.ruby.noteEnd) page.annotations.push_back(page.ruby);
            page.ruby.start = page.ruby.after;
            page.inNote = false;
        }
        if (!strcmp(tag, "ruby")) page.inRuby = false;
        if (!strcmp(tag, "td") || !strcmp(tag, "th")) page.space = page.cellEnded = !page.lineEmpty;
        if (block(tag) || !strcmp(tag, "body")) page.newline();
        if (!strcmp(tag, "body")) page.inBody = false;
    }

    static void text(void* data, const char* chars, int count) {
        auto& page = *static_cast<Body*>(data);
        if (!page.inBody || page.ignoring) return;
        const char* end = chars + count;
        while (chars < end) {
            const auto white = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
            if (white(*chars)) { page.space = !page.lineEmpty; ++chars; continue; }
            const char* start = chars++;
            while (chars < end && !white(*chars)) ++chars;
            if (page.space) {
                page.putSpace();
                if (page.headingText && !page.inNote) page.heading += ' ';
            }
            // A non-breaking space is often the only text between MOBI scans.
            for (const char* p = start; !page.hasText && p < chars;) {
                if (chars - p >= 2 && uint8_t(p[0]) == 0xc2 && uint8_t(p[1]) == 0xa0) p += 2;
                else page.hasText = true;
            }
            page.put(start, chars - start);
            if (page.headingText && !page.inNote && page.heading.length() < 180)
                page.heading.concat(start, chars - start);
            page.lineEmpty = false;
            page.space = false;
        }
    }
};

}

static String imageCachePath(const String& source, int width, int height) {
    return source + ".y1img.v2." + String(width) + "x" + String(height);
}

void removeLocalImageCaches(fs::FS& storage, const String& bookPath) {
    bookcache::invalidate(storage, bookPath);
    const int slash = bookPath.lastIndexOf('/');
    if (slash < 0) return;
    const String parent = slash ? bookPath.substring(0, slash) : "/";
    const String prefix = bookPath.substring(slash + 1) + ".y1img.";
    File directory = storage.open(parent);
    if (!directory || !directory.isDirectory()) return;
    for (File item = directory.openNextFile(); item; item = directory.openNextFile()) {
        const String name = item.name();
        const int itemSlash = name.lastIndexOf('/');
        const String base = itemSlash >= 0 ? name.substring(itemSlash + 1) : name;
        const String itemPath = item.path();
        item.close();
        if (!itemPath.isEmpty() && base.startsWith(prefix)) storage.remove(itemPath);
    }
    directory.close();
}

bool drawImageFile(fs::FS& storage, Screen& screen, const String& path, int x, int y, int w, int h, int mode, bool cache) {
    const String pixels = cache ? imageCachePath(path, w, h) : String();
    return drawCrossMuxImageCache(storage, screen, pixels, x, y, w, h, mode) ||
           drawCrossMuxImage(storage, screen, path, x, y, w, h, mode, pixels);
}

bool BookArchive::open(const String& path, const String& sourcePath) {
    close();
    sourcePath_ = sourcePath.length() ? sourcePath : path;
    zipFile_ = storage_.open(path);
    if (!zipFile_ || zipFile_.isDirectory()) return false;
    zip_.m_pIO_opaque = &zipFile_;
    zip_.m_pRead = [](void* opaque, mz_uint64 offset, void* buffer, size_t size) -> size_t {
        auto& file = *static_cast<File*>(opaque);
        if (offset > UINT32_MAX || (file.position() != offset && !file.seek(offset))) return 0;
        return file.read(static_cast<uint8_t*>(buffer), size);
    };
    opened_ = mz_zip_reader_init(&zip_, zipFile_.size(), 0);
    if (!opened_) zipFile_.close();
    return opened_;
}

void BookArchive::close() {
    pending_.reset();
    if (opened_) mz_zip_reader_end(&zip_);
    zipFile_.close();
    sourcePath_.clear();
    mz_zip_zero_struct(&zip_);
    opened_ = false;
    images_.clear();
    illustrations_.clear();
    ruby_.clear();
    tableDividers_.clear();
    title_ = "";
    author_ = "";
    cover_ = "";
}

bool BookArchive::xml(const String& name, void* work,
                      void (*open)(void*, const char*, const char**),
                      void (*close)(void*, const char*), void (*text)(void*, const char*, int)) {
    const int index = mz_zip_reader_locate_file(&zip_, name.c_str(), nullptr, 0);
    if (index < 0) return false;
    auto* stream = mz_zip_reader_extract_iter_new(&zip_, index, 0);
    if (!stream) return false;
    auto parser = XML_ParserCreate(nullptr);
    if (!parser) { mz_zip_reader_extract_iter_free(stream); return false; }
    XML_SetUserData(parser, work);
    XML_SetElementHandler(parser, open, close);
    if (text) XML_SetCharacterDataHandler(parser, text);
    bool ok = true;
    for (;;) {
        char* bytes = static_cast<char*>(XML_GetBuffer(parser, 4096));
        if (!bytes) { ok = false; break; }
        const size_t read = mz_zip_reader_extract_iter_read(stream, bytes, 4096);
        ok = XML_ParseBuffer(parser, read, read == 0) == XML_STATUS_OK;
        if (!ok || read == 0) break;
    }
    XML_ParserFree(parser);
    return mz_zip_reader_extract_iter_free(stream) && ok;
}

String BookArchive::packagePath() {
    String opf;
    const auto root = [](void* data, const char* name, const char** attrs) {
        auto& path = *static_cast<String*>(data);
        if (!strcmp(xmlLocalName(name), "rootfile") && path.isEmpty()) path = property(attrs, "full-path");
    };
    if (!xml("META-INF/container.xml", &opf, root, nullptr, nullptr)) opf.clear();
    return opf;
}

String BookArchive::readSmallEntry(const String& name, size_t limit) {
    const int index = mz_zip_reader_locate_file(&zip_, name.c_str(), nullptr, 0);
    mz_zip_archive_file_stat entry{};
    if (index < 0 || !mz_zip_reader_file_stat(&zip_, index, &entry) || entry.m_uncomp_size > limit) return {};
    size_t size = 0;
    auto* data = static_cast<char*>(mz_zip_reader_extract_to_heap(&zip_, index, &size, 0));
    if (!data) return {};
    String text(data, size);
    mz_free(data);
    return text;
}

bool BookArchive::readMetadata() {
    const String opf = packagePath();
    Package package;
    if (opf.isEmpty() || !xml(opf, &package, Package::start, Package::end, Package::text)) return false;
    title_ = package.title;
    title_.trim();
    author_ = package.author;
    author_.trim();
    cover_ = package.coverPath(opf);
    return true;
}

struct EpubExtractState {
    String opf;
    Package package;
    std::vector<Chapter> documents, anchors;
    size_t next = 0;
    bool done = false;
    uint32_t savedLength = 0;

    bool transferCursor(File& file, bool writing) {
        bookcache::Stream io{file, writing};
        uint32_t cursor = next;
        io.number(cursor);
        auto location = [&](Chapter& c) { io.text(c.name); io.number(c.position); io.number(c.spineIndex); };
        io.list(documents, location, Chapter("", 0));
        io.list(anchors, location, Chapter("", 0));
        if (!io.ok || !cursor || documents.empty() || (!writing && file.position() != file.size())) return false;
        next = cursor;
        return true;
    }
};

bool BookArchive::resumeLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t length) {
    File file = storage_.open(base + ".resume");
    auto state = std::make_shared<EpubExtractState>();
    if (!file || !transferLocalIndex(file, false, length, chapters, true) || !state->transferCursor(file, false)) return false;
    state->savedLength = length;
    pending_ = std::move(state);
    return true;
}

bool BookArchive::checkpointLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t length) {
    if (!pending_ || pending_->savedLength == length) return true;
    const String path = base + ".resume", temp = path + ".part";
    File file = storage_.open(temp, FILE_WRITE);
    bool ok = file && transferLocalIndex(file, true, length, chapters, true) && pending_->transferCursor(file, true);
    file.close();
    if (ok) {
        bookcache::remove(storage_, path);
        ok = storage_.rename(temp, path);
    }
    if (ok) pending_->savedLength = length;
    else bookcache::remove(storage_, temp);
    return ok;
}

bool BookArchive::extractEpub(const String& destination, std::vector<Chapter>& chapters, const String& progressMapPath,
                              EpubProgressChapters* progressChapters) {
    EpubExtractState state;
    return extractUntil(state, destination, chapters, UINT32_MAX, progressMapPath, progressChapters);
}

bool BookArchive::extractUntil(EpubExtractState& state, const String& destination, std::vector<Chapter>& chapters,
                               uint32_t target, const String& progressMapPath, EpubProgressChapters* progressChapters) {
    if (state.opf.isEmpty()) {
        state.opf = packagePath();
        auto& opf = state.opf;
        auto& package = state.package;
        if (opf.isEmpty() || !xml(opf, &package, Package::start, Package::end, Package::text)) return false;
        title_ = package.title;
        title_.trim();
        author_ = package.author;
        author_.trim();
        cover_ = package.coverPath(opf);
    }
    const auto& opf = state.opf;
    const auto& package = state.package;
    File file = storage_.open(destination, state.next ? FILE_APPEND : FILE_WRITE);
    if (!file || (state.next && !file.seek(0, SeekEnd))) return false;
    File progressMap;
    if (progressMapPath.length()) {
        storage_.remove(progressMapPath);
        progressMap = storage_.open(progressMapPath, FILE_WRITE);
    }
    auto& documents = state.documents;
    auto& anchors = state.anchors;
    const auto extension = sourcePath_.substring(sourcePath_.lastIndexOf('.') + 1);
    const bool mobi = extension.equalsIgnoreCase("mobi");
    const bool localEpub = !progressChapters && extension.equalsIgnoreCase("epub");
    std::unique_ptr<uint8_t, decltype(&free)> scratch(static_cast<uint8_t*>(ps_malloc(8192)), free);
    for (; state.next < package.spine.size();) {
        const auto& id = package.spine[state.next++];
        auto found = std::find_if(package.items.begin(), package.items.end(), [&](const Item& item) { return item.id == id; });
        if (found == package.items.end()) continue;
        const auto offset = file.position();
        const String document = resolve(opf, found->path.c_str());
        Body body(file, document, illustrations_, ruby_, tableDividers_, anchors,
                  progressMap ? &progressMap : nullptr, chapters.size(), scratch.get());
        const size_t firstImage = illustrations_.size();
        bool parsed = true;
        if (localEpub && found->media == "image/svg+xml") {
            static constexpr char marker[] = "[图片]\n";
            body.put(marker, sizeof(marker) - 1);
            illustrations_.push_back({uint32_t(offset), body.position, document, true});
        } else {
            parsed = xml(document, &body, Body::start, Body::end, Body::text);
        }
        if (!parsed) body.newline();
        body.flush();
        if (body.failed) { file.close(); storage_.remove(destination); return false; }
        if (body.position == offset) continue;
        if ((mobi || localEpub) && parsed && !body.hasText && firstImage < illustrations_.size()) {
            // Assign whitespace to the adjacent scan without moving saved text offsets.
            illustrations_[firstImage].offset = offset;
            for (size_t i = firstImage; i < illustrations_.size(); ++i) {
                illustrations_[i].fullPage = true;
                illustrations_[i].after = i + 1 < illustrations_.size() ? illustrations_[i + 1].offset : file.position();
            }
        } else if (mobi && parsed) {
            // Some comics put the title/credits and a run of scans in one chapter.
            // Keep single illustrations and pairs with the surrounding prose.
            for (size_t first = firstImage; first < illustrations_.size();) {
                size_t end = first + 1;
                while (end < illustrations_.size() && illustrations_[end - 1].after == illustrations_[end].offset) ++end;
                if (end - first >= 3) {
                    for (size_t i = first; i < end; ++i) illustrations_[i].fullPage = true;
                }
                first = end;
            }
        }
        body.heading.trim();
        if (body.heading.isEmpty()) body.heading = "章节 " + String(chapters.size() + 1);
        documents.push_back({document, offset, uint32_t(chapters.size())});
        chapters.push_back({body.heading, offset, uint32_t(chapters.size()), progressChapters ? document : String()});
        yield();
        if (state.next < package.spine.size() && body.position >= target) {
            file.close();
            return true;
        }
    }
    state.done = true;
    file.close();
    progressMap.close();
    if (progressChapters) progressChapters->spine = chapters;
    if (!chapters.empty()) {
        for (const auto& item : package.items) {
            if (String(" " + item.properties + " ").indexOf(" nav ") < 0 && item.id != package.ncx) continue;
            const String nav = resolve(opf, item.path.c_str());
            Contents toc(item.id == package.ncx);
            if (!xml(nav, &toc, Contents::start, Contents::end, Contents::text)) continue;
            std::vector<Chapter> linked;
            for (const auto& link : toc.links) {
                const String document = resolve(nav, link.href.c_str());
                const auto spine = std::find_if(documents.begin(), documents.end(),
                    [&](const Chapter& entry) { return entry.name == document; });
                if (spine == documents.end()) continue;
                uint32_t position = spine->position;
                const int hash = link.href.indexOf('#');
                bool resolvedAnchor = hash < 0;
                if (hash >= 0) {
                    const String id = document + link.href.substring(hash);
                    const auto anchor = std::find_if(anchors.begin(), anchors.end(),
                        [&](const Chapter& entry) { return entry.name == id; });
                    if (anchor != anchors.end()) {
                        position = anchor->position;
                        resolvedAnchor = true;
                    }
                }
                Chapter chapter{link.name, position, spine->spineIndex, progressChapters ? document : String()};
                linked.push_back(chapter);
                if (progressChapters && resolvedAnchor) progressChapters->navigation.push_back(std::move(chapter));
            }
            if (linked.empty()) continue;
            std::stable_sort(linked.begin(), linked.end(), [](const Chapter& a, const Chapter& b) {
                return a.position < b.position;
            });
            linked.erase(std::unique(linked.begin(), linked.end(), [](const Chapter& a, const Chapter& b) {
                return a.position == b.position;
            }), linked.end());
            chapters.swap(linked);
            break;
        }
        return true;
    }
    storage_.remove(destination);
    return false;
}

bool BookArchive::beginLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t offset) {
    pending_ = std::make_shared<EpubExtractState>();
    // Keep at least several pages beyond the resume point ready before presenting the book.
    return extendLocalText(base, chapters, std::min(offset, UINT32_MAX - 8192) + 8192);
}

bool BookArchive::extendLocalText(const String& base, std::vector<Chapter>& chapters, uint32_t target) {
    if (!pending_) return true;
    const String text = base + ".text";
    bool ok = extractUntil(*pending_, text, chapters, target, "", nullptr);
    if (!ok || pending_->done) {
        pending_.reset();
        if (ok) storeLocalIndex(base, chapters);
        bookcache::remove(storage_, base + ".resume");
    }
    return ok;
}

bool BookArchive::hasSeparateCover() const {
    return cover_.length() && std::none_of(illustrations_.begin(), illustrations_.end(),
        [&](const Illustration& image) { return image.path == cover_; });
}

bool BookArchive::drawFullPage(Screen& screen, const Illustration* image, int mode) {
    const String& path = image ? image->path : cover_;
    const int index = mz_zip_reader_locate_file(&zip_, path.c_str(), nullptr, 0);
    return index >= 0 && drawImage(screen, index, 0, 0, screen.width(), screen.height(), mode, true, true);
}

bool BookArchive::openComic() {
    for (unsigned i = 0; i < mz_zip_reader_get_num_files(&zip_); ++i) {
        mz_zip_archive_file_stat stat;
        if (!mz_zip_reader_file_stat(&zip_, i, &stat) || stat.m_is_directory) continue;
        String name(stat.m_filename);
        String lower = name;
        lower.toLowerCase();
        if (lower.startsWith("__macosx/")) continue;
        if (lower.endsWith(".jpg") || lower.endsWith(".jpeg") || lower.endsWith(".png") || lower.endsWith(".gif")) {
            images_.push_back({name, i});
        }
    }
    std::sort(images_.begin(), images_.end(), [](const Image& a, const Image& b) {
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    return !images_.empty();
}

bool BookArchive::drawComicPage(Screen& screen, size_t index, int mode) {
    return index < images_.size() &&
        drawImage(screen, images_[index].index, 0, 0, screen.width(), screen.height(), mode, true, true);
}

bool BookArchive::cover(Screen& screen, int x, int y, int w, int h, int mode) {
    const int index = cover_.length() ? mz_zip_reader_locate_file(&zip_, cover_.c_str(), nullptr, 0) : -1;
    if (index >= 0) return drawImage(screen, index, x, y, w, h, mode, false);
    if (!images_.empty()) return drawImage(screen, images_.front().index, x, y, w, h, mode, false);
    return false;
}

const Illustration* BookArchive::illustration(uint32_t offset) const {
    const auto image = std::lower_bound(illustrations_.begin(), illustrations_.end(), offset,
        [](const Illustration& candidate, uint32_t position) { return candidate.offset < position; });
    return image != illustrations_.end() && image->offset == offset ? &*image : nullptr;
}

const Ruby* BookArchive::ruby(uint32_t offset) const {
    const auto found = std::lower_bound(ruby_.begin(), ruby_.end(), offset,
        [](const Ruby& annotation, uint32_t position) { return annotation.start < position; });
    return found != ruby_.end() && found->start == offset ? &*found : nullptr;
}

bool BookArchive::tableDivider(uint32_t offset) const {
    return std::binary_search(tableDividers_.begin(), tableDividers_.end(), offset);
}

bool BookArchive::illustration(Screen& screen, const Illustration& image, int x, int y, int w, int h, int mode) {
    return illustration(screen, image, x, y, w, h, mode, false);
}

bool BookArchive::illustration(Screen& screen, const Illustration& image, int x, int y, int w, int h, int mode,
                               bool cache) {
    const int index = mz_zip_reader_locate_file(&zip_, image.path.c_str(), nullptr, 0);
    if (index < 0) {
        Serial.printf("Y1 EPUB illustration entry missing: %s\n", image.path.c_str());
        return false;
    }
    return drawImage(screen, index, x, y, w, h, mode, cache);
}

bool BookArchive::drawImage(Screen& screen, unsigned index, int x, int y, int w, int h, int mode,
                            bool cache, bool enlarge) {
    if (mode == 2) return false;
    String cachePath;
    mz_zip_archive_file_stat entry{};
    if (!mz_zip_reader_file_stat(&zip_, index, &entry)) return false;
    const char* extension = strrchr(entry.m_filename, '.');
    if (extension && !strcasecmp(extension, ".svg")) {
        SvgRasterCover cover;
        if (xml(entry.m_filename, &cover, SvgRasterCover::start, nullptr, nullptr) && cover.valid && !cover.href.empty()) {
            const String raster = resolve(entry.m_filename, cover.href.c_str());
            const char* suffix = strrchr(raster.c_str(), '.');
            int target = mz_zip_reader_locate_file(&zip_, raster.c_str(), nullptr, 0);
            if (target >= 0 && suffix && strcasecmp(suffix, ".svg")) {
                float scale = std::min(w / cover.width, h / cover.height);
                if (!enlarge) scale = std::min(1.0f, scale);
                const int width = std::max(1, int(std::round(cover.width * scale)));
                const int height = std::max(1, int(std::round(cover.height * scale)));
                return drawImage(screen, target, x + (w - width) / 2, y + (h - height) / 2,
                                 width, height, mode, cache, true);
            }
        }
    }
    const bool pdfObject = extension && !strcasecmp(extension, ".y1pdf") &&
        sourcePath_.substring(sourcePath_.lastIndexOf('.') + 1).equalsIgnoreCase("pdf");
    if (cache) {
        // The ZIP already stores this content identifier. Replacing a picture invalidates its pixels.
        cachePath = imageCachePath(sourcePath_, w, h) + (enlarge ? ".fit." : ".") + String(entry.m_crc32, HEX);
        if (pdfObject) cachePath += "." + String(uint32_t(zipFile_.getLastWrite()));
    }
    if (drawCrossMuxImageCache(storage_, screen, cachePath, x, y, w, h, mode)) return true;

    // CrossMux decoders read from a seekable SD file, including JPEG scan data.
    constexpr const char* imagePath = "/.y1-book-image.part";
    File image = storage_.open(imagePath, FILE_WRITE);
    if (!image) return false;
    auto write = [](void* context, mz_uint64, const void* bytes, size_t count) -> size_t {
        return static_cast<File*>(context)->write(static_cast<const uint8_t*>(bytes), count);
    };
    bool extracted;
    if (pdfObject) {
        uint32_t object[3]{};
        extracted = entry.m_uncomp_size == sizeof(object) && mz_zip_reader_extract_to_mem(&zip_, index, &object, sizeof(object), 0) &&
            PdfToEpub::renderObject(storage_, sourcePath_.c_str(), object, image);
    } else extracted = mz_zip_reader_extract_to_callback(&zip_, index, write, &image, 0);
    image.close();
    const bool drawn = extracted && drawCrossMuxImage(storage_, screen, imagePath, x, y, w, h, mode, cachePath, enlarge, entry.m_filename);
    storage_.remove(imagePath);
    if (!drawn) {
        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(&zip_, index, &stat))
            Serial.printf("Y1 book image failed: %s\n", stat.m_filename);
    }
    return drawn;
}
