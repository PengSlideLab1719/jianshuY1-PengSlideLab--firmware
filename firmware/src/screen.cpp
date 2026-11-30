#include <GfxRenderer.h>
#include "screen.h"
#include "ui_font_manifest.h"
#include <algorithm>
#include "miniz_tinfl.h"
#include <memory>
#include <vector>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

extern const uint8_t unifontCompressed[] asm("_binary_assets_unifont_z_start");
extern const uint8_t unifontCompressedEnd[] asm("_binary_assets_unifont_z_end");
extern const uint8_t notoSans[] asm("_binary_assets_noto_sc_otf_start");

namespace {
constexpr int MaxGlyphSize = 48;
constexpr size_t GlyphCacheSize = 192;
struct Glyph {
    uint32_t code = 0;
    uint8_t size = 0;
    bool custom = false;
    uint8_t width = 0, height = 0;
    int16_t left = 0, top = 0;
    uint8_t coverage[MaxGlyphSize * MaxGlyphSize];
};
Glyph* glyphCache = nullptr;
size_t nextGlyph = 0;
stbtt_fontinfo builtIn{};
stbtt_fontinfo imported{};
bool builtInReady = false;
uint8_t* unifont = nullptr;
struct DecodedPack {
    uint8_t* data = nullptr;
    size_t capacity = 0;
    size_t at = SIZE_MAX;
};
DecodedPack largePack, smallPack, previousSmallPack;
void releasePackBuffers() {
    for (auto* cache : {&largePack, &smallPack, &previousSmallPack}) {
        free(cache->data);
        *cache = {};
    }
}
fs::FS* packStorage = nullptr;
String packPath;
constexpr size_t UnifontSize = 65536 * 33;

const uint8_t* loadUnifont() {
    if (!unifont) {
        unifont = static_cast<uint8_t*>(ps_malloc(UnifontSize));
        if (unifont) {
            const size_t size = tinfl_decompress_mem_to_mem(
                unifont, UnifontSize, unifontCompressed,
                unifontCompressedEnd - unifontCompressed,
                TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            if (size != UnifontSize) {
                free(unifont);
                unifont = nullptr;
            }
        }
    }
    return unifont;
}

uint16_t pack16(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }
uint32_t pack32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

struct PackSegment {
    size_t bodyAt;
    size_t end;
    size_t rawLength;
    uint32_t count;
    int size;
    int16_t ascender;
    bool compressed;
};

std::vector<PackSegment> packSegments;

struct PackGlyph {
    const uint8_t* metadata;
    const uint8_t* bitmap;
    int size;
    int16_t ascender;
};

bool readPackSegment(File& file, size_t length, size_t at, PackSegment& segment) {
    uint8_t header[28];
    const size_t bytes = min(sizeof(header), length - at);
    if (bytes < 24 || !file.seek(at) || file.read(header, bytes) != bytes) return false;
    if (memcmp(header, "Y1FB", 4) != 0) return false;
    const uint32_t count = pack32(header + 8);
    if (!header[5] || !count || count > SIZE_MAX / 16) return false;
    const size_t glyphDataLength = size_t(count) * 16;
    const size_t storedLength = pack32(header + 18);
    const bool compressed = header[4] == 2;
    const size_t bodyAt = at + (compressed ? 28 : 24);
    if (bodyAt > length || storedLength > length - bodyAt) return false;
    size_t rawLength;
    size_t end = bodyAt + storedLength;
    if (compressed) {
        rawLength = pack32(header + 22);
        if (rawLength < glyphDataLength) return false;
    } else {
        if (header[4] != 1 || glyphDataLength > length - end) return false;
        end += glyphDataLength;
        rawLength = end - bodyAt;
    }
    segment = {bodyAt, end, rawLength, count, header[5], static_cast<int16_t>(pack16(header + 12)), compressed};
    return true;
}

bool inflatePack(File& file, const PackSegment& segment, uint8_t* data) {
    constexpr size_t BlockSize = 8192;
    std::unique_ptr<tinfl_decompressor, decltype(&free)> inflater(
        static_cast<tinfl_decompressor*>(ps_malloc(sizeof(tinfl_decompressor))), free);
    std::unique_ptr<uint8_t, decltype(&free)> block(static_cast<uint8_t*>(ps_malloc(BlockSize)), free);
    if (!inflater || !block) return false;
    tinfl_init(inflater.get());
    size_t remaining = segment.end - segment.bodyAt;
    size_t written = 0;
    while (remaining) {
        const size_t bytes = min(remaining, BlockSize);
        if (file.read(block.get(), bytes) != bytes) return false;
        remaining -= bytes;
        size_t input = bytes;
        size_t output = segment.rawLength - written;
        const auto status = tinfl_decompress(inflater.get(), block.get(), &input, data,
            data + written, &output, TINFL_FLAG_PARSE_ZLIB_HEADER |
            TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | (remaining ? TINFL_FLAG_HAS_MORE_INPUT : 0));
        written += output;
        if (status == TINFL_STATUS_DONE) return !remaining && input == bytes && written == segment.rawLength;
        if (status != TINFL_STATUS_NEEDS_MORE_INPUT || input != bytes) return false;
    }
    return false;
}

DecodedPack& packBuffer(const PackSegment& segment) {
    // Keep the reading size resident while drawing status, footers, and ruby text.
    if (segment.size >= 20 || segment.rawLength > 1024 * 1024) return largePack;
    if (smallPack.at != segment.bodyAt) std::swap(smallPack, previousSmallPack);
    return smallPack;
}

const uint8_t* readPackData(File& file, const PackSegment& segment, DecodedPack& cache) {
    cache.at = SIZE_MAX;
    if (cache.capacity < segment.rawLength) {
        free(cache.data);
        cache.data = static_cast<uint8_t*>(ps_malloc(segment.rawLength));
        cache.capacity = cache.data ? segment.rawLength : 0;
    }
    if (!cache.data || !file.seek(segment.bodyAt)) return nullptr;
    const bool ok = segment.compressed ? inflatePack(file, segment, cache.data) :
        file.read(cache.data, segment.rawLength) == segment.rawLength;
    if (!ok) return nullptr;
    cache.at = segment.bodyAt;
    return cache.data;
}

const PackSegment& closestSegment(const std::vector<PackSegment>& segments, int size) {
    const PackSegment* nearest = &segments.front();
    for (const auto& segment : segments) {
        if (segment.size == size) return segment;
        if (abs(segment.size - size) < abs(nearest->size - size)) nearest = &segment;
    }
    return *nearest;
}

const uint8_t* decodePackSegment(const PackSegment& segment) {
    auto& cache = packBuffer(segment);
    if (cache.at == segment.bodyAt) return cache.data;
    File file = packStorage->open(packPath);
    return file ? readPackData(file, segment, cache) : nullptr;
}

bool lookupGlyph(const PackSegment& closest, const uint8_t* body, uint32_t code, PackGlyph& result, bool* listed = nullptr) {
    size_t low = 0, high = closest.count;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (pack32(body + middle * 4) < code) low = middle + 1;
        else high = middle;
    }
    if (low == closest.count || pack32(body + low * 4) != code) return false;
    if (listed) *listed = true;
    const auto* metadata = body + size_t(closest.count) * 4 + low * 12;
    const size_t glyphDataLength = size_t(closest.count) * 16;
    const size_t bitmapLength = closest.rawLength - glyphDataLength;
    const uint32_t offset = pack32(metadata + 6);
    const size_t bytes = size_t((metadata[2] + 3) / 4) * metadata[3];
    if (offset > bitmapLength || bytes > bitmapLength - offset) return false;
    result = {metadata, body + glyphDataLength + offset, closest.size, closest.ascender};
    return true;
}

using PsBytes = std::unique_ptr<uint8_t, decltype(&free)>;
struct UiGroup {
    PackSegment segment{};
    PsBytes body{nullptr, free};
};
std::vector<UiGroup> uiGroups;
constexpr char UiFile[] = "/.y1-ui-font.bin";
constexpr char UiTemp[] = "/.y1-ui-font.tmp";

bool clearSavedFontCache(fs::FS& storage) {
    for (const char* path : {UiTemp, UiFile}) {
        if (storage.exists(path) && !storage.remove(path)) return false;
    }
    return true;
}

// A compact group uses the same sorted code points, metrics, and 2-bit bitmaps
// as a Y1FB segment. UINT32_MAX records a known missing glyph, including symbols.
bool makeUiGroup(const PackSegment& source, const uint8_t* body,
                 const std::vector<uint32_t>& codes, UiGroup& group) {
    const size_t tables = codes.size() * 16;
    size_t bytes = tables;
    for (auto code : codes) {
        PackGlyph glyph{};
        if (lookupGlyph(source, body, code, glyph))
            bytes += size_t((glyph.metadata[2] + 3) / 4) * glyph.metadata[3];
    }
    group.body.reset(static_cast<uint8_t*>(ps_malloc(bytes)));
    if (!group.body) return false;
    group.segment = source;
    group.segment.count = codes.size();
    group.segment.rawLength = bytes;
    uint32_t offset = 0;
    for (size_t i = 0; i < codes.size(); ++i) {
        memcpy(group.body.get() + i * 4, &codes[i], 4);
        auto* meta = group.body.get() + codes.size() * 4 + i * 12;
        PackGlyph glyph{};
        if (!lookupGlyph(source, body, codes[i], glyph)) {
            memset(meta, 0, 12);
            memset(meta + 6, 0xff, 4);
            continue;
        }
        memcpy(meta, glyph.metadata, 12);
        memcpy(meta + 6, &offset, 4);
        const size_t n = size_t((meta[2] + 3) / 4) * meta[3];
        memcpy(group.body.get() + tables + offset, glyph.bitmap, n);
        offset += n;
    }
    return true;
}

bool buildUiGroups(File& font) {
    for (const auto& segment : packSegments) {
        std::vector<uint32_t> codes;
        for (const auto& run : ui_font::Manifest) {
            if (&closestSegment(packSegments, run.size) != &segment) continue;
            for (const char* p = run.characters; *p;) codes.push_back(utf8Next(p));
        }
        if (codes.empty()) continue;
        std::sort(codes.begin(), codes.end());
        codes.erase(std::unique(codes.begin(), codes.end()), codes.end());
        // Only one full source size is needed while extracting the menu glyphs.
        const auto* body = largePack.at == segment.bodyAt ? largePack.data : readPackData(font, segment, largePack);
        UiGroup group;
        if (!body || !makeUiGroup(segment, body, codes, group)) return false;
        uiGroups.push_back(std::move(group));
    }
    return !uiGroups.empty();
}

bool saveUiGroups(fs::FS& storage, const String& path, const uint32_t (&identity)[3]) {
    File out = storage.open(UiTemp, FILE_WRITE);
    if (!out || out.write(reinterpret_cast<const uint8_t*>(identity), sizeof(identity)) != sizeof(identity) ||
        out.print(path + "\n") != path.length() + 1) return false;
    for (const auto& group : uiGroups) {
        const uint32_t header[] = {uint32_t(group.segment.size), group.segment.count, uint32_t(group.segment.rawLength)};
        if (out.write(reinterpret_cast<const uint8_t*>(header), sizeof(header)) != sizeof(header) ||
            out.write(group.body.get(), header[2]) != header[2]) return false;
    }
    const uint32_t end = 0;
    if (out.write(reinterpret_cast<const uint8_t*>(&end), sizeof(end)) != sizeof(end)) return false;
    out.close();
    if (storage.exists(UiFile)) storage.remove(UiFile);
    return storage.rename(UiTemp, UiFile);
}

bool restoreUiGroups(fs::FS& storage, const String& path, const uint32_t (&identity)[3]) {
    if (!storage.exists(UiFile)) return false;
    File in = storage.open(UiFile);
    uint32_t saved[3];
    if (!in || in.read(reinterpret_cast<uint8_t*>(saved), sizeof(saved)) != sizeof(saved) ||
        memcmp(saved, identity, sizeof(saved)) || in.readStringUntil('\n') != path) return false;
    uint32_t size;
    while (in.read(reinterpret_cast<uint8_t*>(&size), 4) == 4) {
        if (!size) return !uiGroups.empty() && in.position() == in.size();
        const auto& source = closestSegment(packSegments, size);
        uint32_t data[2];
        if (size != uint32_t(source.size) || in.read(reinterpret_cast<uint8_t*>(data), sizeof(data)) != sizeof(data)) return false;
        const auto count = data[0], bytes = data[1];
        if (!count || count > bytes / 16 || bytes > in.size() - in.position()) return false;
        UiGroup group;
        group.segment = source;
        group.segment.count = count;
        group.segment.rawLength = bytes;
        group.body.reset(static_cast<uint8_t*>(ps_malloc(bytes)));
        if (!group.body || in.read(group.body.get(), bytes) != bytes) return false;
        uiGroups.push_back(std::move(group));
    }
    return false;
}

void prepareUiCache(fs::FS& storage, File& font, const String& path, Screen::FontLoad mode) {
    uiGroups.clear();
    const uint32_t identity[] = {0x59315500 + ui_font::CacheVersion, uint32_t(font.size()), uint32_t(font.getLastWrite())};
    const bool restored = mode != Screen::FontLoad::Apply && restoreUiGroups(storage, path, identity);
    if (!restored) {
        uiGroups.clear();
        if (mode == Screen::FontLoad::Wake || !buildUiGroups(font)) { uiGroups.clear(); return; }
        if (!saveUiGroups(storage, path, identity)) {
            storage.remove(UiTemp);
            Serial.printf("Y1 UI glyph cache write failed\n");
        }
    }
    size_t total = 0;
    for (const auto& group : uiGroups) total += group.segment.rawLength;
    Serial.printf("Y1 UI glyphs %s bytes=%u\n", restored ? "restored" : "built", unsigned(total));
}

bool findPackGlyph(uint32_t code, int size, PackGlyph& result) {
    const auto& segment = closestSegment(packSegments, size);
    for (const auto& group : uiGroups) {
        if (group.segment.size != segment.size) continue;
        bool listed = false;
        const bool found = lookupGlyph(group.segment, group.body.get(), code, result, &listed);
        if (listed) return found;
        break;
    }
    const auto* body = decodePackSegment(segment);
    return body && lookupGlyph(segment, body, code, result);
}

int scalePackMetric(int value, int size, int sourceSize) {
    const int rounding = value < 0 ? -(sourceSize / 2) : sourceSize / 2;
    return (value * size + rounding) / sourceSize;
}

float fontScale(const stbtt_fontinfo& font, int size) {
    return stbtt_ScaleForMappingEmToPixels(&font, size);
}

const stbtt_fontinfo* findFont(uint32_t code, bool useCustom, int& index) {
    if (useCustom && (index = stbtt_FindGlyphIndex(&imported, code)) != 0) return &imported;
    if (builtInReady && (index = stbtt_FindGlyphIndex(&builtIn, code)) != 0) return &builtIn;
    return nullptr;
}

bool initBuiltIn() {
    if (!builtInReady) builtInReady = stbtt_InitFont(&builtIn, notoSans, 0);
    return builtInReady;
}

int composite(int ink, uint8_t coverage) {
    const uint8_t codes[] = {1, 3, 2, 0};
    const uint8_t darkness[] = {3, 0, 2, 1};
    return codes[(darkness[ink] * coverage + 127) / 255];
}

const uint8_t* record(uint32_t ch) {
    static const uint8_t emptyGlyph[33]{};
    const uint8_t* font = loadUnifont();
    if (!font) return emptyGlyph;
    const uint8_t* glyph = font + (ch < 65536 ? ch : 0xfffd) * 33;
    return glyph[0] ? glyph : font + 0xfffd * 33;
}
}

uint32_t utf8Next(const char*& text) {
    const uint8_t first = *text++;
    if (first < 0x80) return first;
    const unsigned count = first >= 0xf0 && first <= 0xf4 ? 3 :
        (first >= 0xe0 && first < 0xf0 ? 2 : (first >= 0xc2 && first < 0xe0 ? 1 : 0));
    if (!count) return 0xfffd;
    uint32_t value = first & (0x7f >> (count + 1));
    for (unsigned i = 0; i < count; ++i) {
        if ((static_cast<uint8_t>(*text) & 0xc0) != 0x80) return 0xfffd;
        value = (value << 6) | (*text++ & 0x3f);
    }
    return value;
}

int Screen::width() const { return rotation_ % 2 ? y1hw::Height : y1hw::Width; }
int Screen::height() const { return rotation_ % 2 ? y1hw::Width : y1hw::Height; }
int Screen::advance(uint32_t ch, int size) const {
    initBuiltIn();
    PackGlyph packed{};
    if (useCustom_ && packStorage && findPackGlyph(ch, size, packed))
        return max(1, scalePackMetric(pack16(packed.metadata), size, packed.size * 16));
    int index;
    if (const auto* font = findFont(ch, useCustom_ && customFont_, index)) {
        int width;
        stbtt_GetGlyphHMetrics(font, index, &width, nullptr);
        return max(1, int(width * fontScale(*font, size) + 0.5f));
    }
    return size * record(ch)[0] / 16;
}

bool Screen::loadFont(fs::FS& storage, const String& path, int size, FontLoad mode) {
    if (path.isEmpty()) {
        if (!clearSavedFontCache(storage)) return false;
        resetFont();
        return true;
    }
    File file = storage.open(path);
    if (!file || file.isDirectory() || file.size() < 12) return false;
    const size_t length = file.size();
    uint8_t magic[4];
    if (file.read(magic, sizeof(magic)) != sizeof(magic)) return false;
    if (memcmp(magic, "Y1FB", sizeof(magic)) == 0) {
        std::vector<PackSegment> segments;
        for (size_t at = 0; at < length;) {
            PackSegment segment;
            if (!readPackSegment(file, length, at, segment)) return false;
            segments.push_back(segment);
            at = segment.end;
        }
        largePack.at = smallPack.at = previousSmallPack.at = SIZE_MAX;
        const auto& segment = closestSegment(segments, size);
        if (mode == FontLoad::Apply) {
            if (!readPackData(file, segment, packBuffer(segment))) return false;
            if (!clearSavedFontCache(storage)) { releasePackBuffers(); return false; }
        }
        free(customFont_);
        customFont_ = nullptr;
        packSegments.swap(segments);
        packStorage = &storage;
        packPath = path;
        prepareUiCache(storage, file, path, mode);
        releasePackBuffers();
        return true;
    }
    if (!file.seek(0)) return false;
    auto* data = static_cast<uint8_t*>(ps_malloc(length));
    if (!data) return false;
    if (file.read(data, length) != length) {
        free(data);
        return false;
    }
    stbtt_fontinfo font{};
    // Import a single SFNT face (TTF or OTF).
    const auto read16 = [](const uint8_t* p) { return unsigned(p[0]) << 8 | p[1]; };
    const auto read32 = [](const uint8_t* p) {
        return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    };
    const unsigned tables = read16(data + 4);
    bool valid = tables && tables <= (length - 12) / 16 &&
        (read32(data) == 0x00010000 || read32(data) == 0x4f54544f);
    for (unsigned i = 0; valid && i < tables; ++i) {
        const auto* table = data + 12 + 16 * i;
        const auto offset = read32(table + 8);
        valid = offset <= length && read32(table + 12) <= length - offset;
    }
    if (!valid || !stbtt_InitFont(&font, data, 0)) {
        free(data);
        return false;
    }
    if (!clearSavedFontCache(storage)) { free(data); return false; }
    resetFont();
    customFont_ = data;
    imported = font;
    if (glyphCache) memset(glyphCache, 0, GlyphCacheSize * sizeof(Glyph));
    return true;
}

bool Screen::hasFont() const { return customFont_ || packStorage; }

bool Screen::prepareFontSize(int size) const {
    return customFont_ || (packStorage && decodePackSegment(closestSegment(packSegments, size)));
}

void Screen::resetFont() {
    free(customFont_);
    uiGroups.clear();
    releasePackBuffers();
    packStorage = nullptr;
    packPath.clear();
    packSegments.clear();
    customFont_ = nullptr;
    if (glyphCache) memset(glyphCache, 0, GlyphCacheSize * sizeof(Glyph));
}
void Screen::layout(int rotation, bool inverse) {
    rotation_ = rotation;
    inverse_ = inverse;
}

void Screen::clear() { panel_.clear(inverse_ ? 0 : 1); }

void Screen::dot(int x, int y, int ink) {
    if (inverse_) {
        const int inverted[] = {1, 0, 3, 2};
        ink = inverted[ink];
    }
    switch (rotation_) {
        case 1: panel_.pixel(y, y1hw::Height - 1 - x, ink); break;
        case 2: panel_.pixel(y1hw::Width - 1 - x, y1hw::Height - 1 - y, ink); break;
        case 3: panel_.pixel(y1hw::Width - 1 - y, x, ink); break;
        default: panel_.pixel(x, y, ink); break;
    }
}

void Screen::box(int x, int y, int w, int h, int ink) {
    for (int row = y; row < y + h; ++row) {
        for (int col = x; col < x + w; ++col) dot(col, row, ink);
    }
}

void Screen::glyph(int x, int y, uint32_t ch, int size, int ink, bool bold) {
    initBuiltIn();
    PackGlyph packed{};
    if (useCustom_ && packStorage && findPackGlyph(ch, size, packed)) {
        const auto* meta = packed.metadata;
        const int sourceWidth = meta[2], sourceHeight = meta[3];
        if (!sourceWidth || !sourceHeight) return;
        const bool scaled = packed.size != size;
        const int width = max(1, scalePackMetric(sourceWidth, size, packed.size));
        const int height = max(1, scalePackMetric(sourceHeight, size, packed.size));
        const int left = scalePackMetric(static_cast<int8_t>(meta[4]), size, packed.size);
        const int top = scalePackMetric(packed.ascender + static_cast<int8_t>(meta[5]), size, packed.size);
        const int rowBytes = (sourceWidth + 3) / 4;
        for (int row = 0; row < height; ++row) {
            const int sourceRow = scaled ? row * sourceHeight / height : row;
            const auto* bitmapRow = packed.bitmap + sourceRow * rowBytes;
            for (int col = 0; col < width; ++col) {
                const int sourceCol = scaled ? col * sourceWidth / width : col;
                const uint8_t value = (bitmapRow[sourceCol / 4] >> (6 - (sourceCol % 4) * 2)) & 3;
                if (value) {
                    dot(x + left + col, y + top + row, composite(ink, value * 85));
                    if (bold && col + 1 < width) dot(x + left + col + 1, y + top + row, composite(ink, value * 85));
                }
            }
        }
        return;
    }
    int index;
    const auto* font = findFont(ch, useCustom_ && customFont_, index);
    if (font && size <= MaxGlyphSize) {
        if (!glyphCache) glyphCache = static_cast<Glyph*>(ps_calloc(GlyphCacheSize, sizeof(Glyph)));
        if (glyphCache) {
            const bool custom = font == &imported;
            Glyph* mask = nullptr;
            for (size_t i = 0; i < GlyphCacheSize; ++i) {
                auto& entry = glyphCache[i];
                if (entry.code == ch && entry.size == size && entry.custom == custom) { mask = &entry; break; }
            }
            if (!mask) {
                mask = &glyphCache[nextGlyph++ % GlyphCacheSize];
                const float scale = fontScale(*font, size);
                int left, top, right, bottom;
                stbtt_GetGlyphBitmapBox(font, index, scale, scale, &left, &top, &right, &bottom);
                mask->code = ch;
                mask->size = size;
                mask->custom = custom;
                mask->left = left;
                mask->top = top;
                mask->width = min(MaxGlyphSize, right - left);
                mask->height = min(MaxGlyphSize, bottom - top);
                memset(mask->coverage, 0, sizeof(mask->coverage));
                if (mask->width && mask->height) {
                    stbtt_MakeGlyphBitmap(font, mask->coverage, mask->width, mask->height,
                                         MaxGlyphSize, scale, scale, index);
                }
            }
            const int baseline = y + (size * 9 + 5) / 10;
            for (int row = 0; row < mask->height; ++row) {
                const auto* coverage = mask->coverage + row * MaxGlyphSize;
                for (int col = 0; col < mask->width; ++col) {
                    const uint8_t opacity = bold && col > 0 ? max(coverage[col], coverage[col - 1]) : coverage[col];
                    if (opacity >= 43) dot(x + mask->left + col, baseline + mask->top + row, composite(ink, opacity));
                }
            }
            return;
        }
    }
    const uint8_t* data = record(ch);
    const int w = size * data[0] / 16;
    for (int row = 0; row < size; ++row) {
        const int index = row * 16 / size;
        const uint16_t bits = (data[index * 2 + 1] << 8) | data[index * 2 + 2];
        for (int col = 0; col < w; ++col) {
            if (bits & (0x8000 >> (col * 16 / size))) {
                dot(x + col, y + row, ink);
                if (bold && col + 1 < w) dot(x + col + 1, y + row, ink);
            }
        }
    }
}

int Screen::measure(const String& text, int size) const {
    int pixels = 0;
    const char* next = text.c_str();
    while (*next) pixels += advance(utf8Next(next), size);
    return pixels;
}

void Screen::label(int x, int y, const String& text, int size, int limit, int ink, bool bold) {
    if (!limit) limit = width() - x;
    const char* next = text.c_str();
    while (*next) {
        const uint32_t ch = utf8Next(next);
        const int w = advance(ch, size);
        if (w > limit) break;
        glyph(x, y, ch, size, ink, bold);
        x += w;
        limit -= w;
    }
}

void Screen::centered(int x, int y, const String& text, int size, int ink, bool bold) {
    label(max(0, x - measure(text, size) / 2), y, text, size, 0, ink, bold);
}

bool Screen::image(File& file, int mode) {
    if (!file || file.size() != y1hw::SystemImageBytes || !file.seek(mode * y1hw::GrayFrameBytes)) return false;
    auto* bytes = static_cast<uint8_t*>(ps_malloc(y1hw::GrayFrameBytes));
    if (!bytes) return false;
    const bool ok = file.read(bytes, y1hw::GrayFrameBytes) == y1hw::GrayFrameBytes &&
        panel_.load(bytes, y1hw::GrayFrameBytes);
    free(bytes);
    return ok;
}

bool Screen::image(const uint8_t* pixels, size_t size) {
    return panel_.load(pixels, size);
}

void Screen::readPortraitPixels(int x, int y, int width, int height, uint8_t* colors) const {
    for (int row = 0; row < height; ++row) {
        for (int col = 0; col < width; col += 4) {
            uint8_t packed = 0;
            for (int i = 0; i < 4; ++i) packed = (packed << 2) | panel_.readPixel(x + col + i, y + row);
            *colors++ = packed;
        }
    }
}

void Screen::drawPortraitPixels(int x, int y, int width, int height, const uint8_t* colors) {
    for (int row = 0; row < height; ++row) {
        for (int col = 0; col < width; col += 4) {
            const auto packed = *colors++;
            for (int i = 0; i < 4; ++i) panel_.pixel(x + col + i, y + row, (packed >> (6 - 2 * i)) & 3);
        }
    }
}

int GfxRenderer::getScreenWidth() const { return screen_.width(); }
int GfxRenderer::getScreenHeight() const { return screen_.height(); }

void GfxRenderer::writePixel(int x, int y, uint8_t level) const {
    constexpr uint8_t inks[] = {0, 2, 3, 1};
    if (monochrome_) {
        // CrossMux's BW mapping for its decoded two-bit pixels.
        constexpr uint8_t bayer[] = {0, 2, 3, 1};
        const auto threshold = bayer[((y & 1) << 1) | (x & 1)];
        level = level == 0 || (level == 1 && threshold < 3) || (level == 2 && threshold < 1) ? 0 : 3;
    }
    screen_.point(x, y, inks[level]);
}
