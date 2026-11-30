#include "ProgressiveImage.h"
#include "DirectPixelWriter.h"
#include "DitherUtils.h"
#include "HalMemory.h"
#include "PixelCache.h"
#include <memory>
#include <new>
#include <lowzag.h>

#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_SIMD
#define STBI_MALLOC(n) heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_REALLOC(p,n) heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_FREE(p) free(p)
#define STB_IMAGE_IMPLEMENTATION
#include "../../../include/stb_image.h"

namespace {
struct Input {
    File& file;
    uint32_t lastYield;
};
const stbi_io_callbacks callbacks = {
    [](void* context, char* bytes, int count) -> int {
        auto& input = *static_cast<Input*>(context);
        ImageToFramebufferDecoder::yieldDuringDecode(input.lastYield);
        return input.file.read(reinterpret_cast<uint8_t*>(bytes), count);
    },
    [](void* context, int count) {
        auto& file = static_cast<Input*>(context)->file;
        file.seek(file.position() + count);
    },
    [](void* context) -> int {
        auto& file = static_cast<Input*>(context)->file;
        return file.position() >= file.size();
    }
};
using GrayPixels = std::unique_ptr<uint8_t, decltype(&free)>;

struct GrayPlane {
    GrayPixels pixels{nullptr, free};
    int width = 0;
    int height = 0;
};

bool decodeFull(Input& input, const ImageDimensions& source, GrayPlane& plane) {
    if (size_t(source.width) * source.height * 3 > HalMemory::getPsramHeap().freeBytes || !input.file.seek(0))
        return false;
    int channels;
    plane.pixels.reset(stbi_load_from_callbacks(&callbacks, &input, &plane.width, &plane.height, &channels, 1));
    return plane.pixels && plane.width == source.width && plane.height == source.height;
}

lowzag_err_t decodeReduced(Input& input, const ImageDimensions& source, int scale, GrayPlane& plane) {
    plane.width = (source.width + scale - 1) / scale;
    plane.height = (source.height + scale - 1) / scale;
    const size_t pixelBytes = size_t(plane.width) * plane.height;
    const auto heap = HalMemory::getPsramHeap();
    const size_t stateBytes = lowzag_state_size();
    if (pixelBytes > heap.largestBlockBytes || pixelBytes + stateBytes >= heap.freeBytes) return LOWZAG_ERR_NOMEM;
    plane.pixels.reset(static_cast<uint8_t*>(STBI_MALLOC(pixelBytes)));
    if (!plane.pixels) return LOWZAG_ERR_NOMEM;
    if (!input.file.seek(0)) return LOWZAG_ERR_IO;
    lowzag_cfg_t cfg = LOWZAG_CFG_INIT;
    cfg.force_scale = scale;
    cfg.mem_limit = heap.freeBytes - pixelBytes - stateBytes;
    cfg.alloc = [](void*, size_t n) -> void* { return STBI_MALLOC(n); };
    cfg.free = [](void*, void* p) { free(p); };
    cfg.read_ctx = &input.file;
    cfg.read = [](void* ctx, uint8_t* bytes, size_t n) -> int { return static_cast<File*>(ctx)->read(bytes, n); };
    cfg.cancel_ctx = &input;
    cfg.cancel = [](void* ctx) -> int {
        ImageToFramebufferDecoder::yieldDuringDecode(static_cast<Input*>(ctx)->lastYield);
        return 0;
    };
    cfg.row_ctx = &plane;
    cfg.row = [](void* ctx, int y, int width, const uint8_t* rgb) {
        auto& plane = *static_cast<GrayPlane*>(ctx);
        if (width != plane.width || y >= plane.height) return;
        auto* dest = plane.pixels.get() + y * width;
        for (int x = 0; x < width; ++x, rgb += 3)
            dest[x] = (77 * rgb[0] + 150 * rgb[1] + 29 * rgb[2] + 128) >> 8;
    };
    lowzag_info_t info = LOWZAG_INFO_INIT;
    const auto status = lowzag_decode(&cfg, &info);
    if (status == LOWZAG_OK && (info.out_w != plane.width || info.rows_delivered != plane.height))
        return LOWZAG_ERR_FORMAT;
    return status;
}

// Pixel-center coordinates for bilinear enlargement of a lower-resolution tier.
int samplePosition(int dst, int srcSize, int dstSize) {
    return std::clamp(int((int64_t(2 * dst + 1) * srcSize * 128) / dstSize) - 128, 0, (srcSize - 1) * 256);
}
}

bool drawProgressiveImage(File& file, const ImageDimensions& source, GfxRenderer& renderer,
                          RenderConfig& config) {
    const int w = config.maxWidth, h = config.maxHeight;
    Input input{file, static_cast<uint32_t>(millis())};
    GrayPlane plane;
    int scale = 1;
    while (scale < 8 && (source.width + 2 * scale - 1) / (2 * scale) >= w &&
                         (source.height + 2 * scale - 1) / (2 * scale) >= h) scale *= 2;
    const int preferred = scale;
    for (; scale <= 8; scale *= 2) {
        if (scale == 1) {
            if (decodeFull(input, source, plane)) break;
        } else {
            const auto result = decodeReduced(input, source, scale, plane);
            if (result == LOWZAG_OK) break;
            plane.pixels.reset();
            if (result != LOWZAG_ERR_NOMEM) {
                // The full decoder also supports JPEG layouts outside lowzag's subset.
                if (preferred == 1 || !decodeFull(input, source, plane)) return false;
                scale = 1;
                break;
            }
        }
        plane.pixels.reset();
    }
    if (scale > 8) return false;
    Serial.printf("Y1 progressive JPEG 1/%d: %dx%d -> %dx%d\n", scale, source.width, source.height, w, h);
    const int width = plane.width, height = plane.height;
    const bool enlarge = width < w || height < h;
    if (enlarge) config.cachePath.clear();
    std::unique_ptr<int[]> columns(new (std::nothrow) int[w + 1]);
    if (!columns) return false;
    for (int x = 0; x <= w; ++x)
        columns[x] = enlarge ? samplePosition(x, width, w) : (x * width + w / 2) / w;
    PixelCache cache{};
    bool caching = !config.cachePath.empty() && cache.begin(config.cachePath, w, h, config.x, config.y, 1);
    DirectCacheWriter writer{};
    if (caching) writer.init(cache.buffer, cache.bytesPerRow, cache.bandRows, config.x);
    for (int y = 0; y < h; ++y) {
        ImageToFramebufferDecoder::yieldDuringDecode(input.lastYield);
        if (caching && y == cache.bandStart + cache.bandRows) caching = cache.advanceTo(y);
        if (caching) writer.beginRow(config.y + y, config.y + cache.bandStart);
        const int top = (y * height + h / 2) / h;
        const int bottom = ((y + 1) * height + h / 2) / h;
        const int sy = enlarge ? samplePosition(y, height, h) : 0;
        for (int x = 0; x < w; ++x) {
            uint8_t luminance;
            if (enlarge) {
                const int sx = columns[x], x0 = sx >> 8, x1 = std::min(x0 + 1, width - 1);
                const auto* first = plane.pixels.get() + (sy >> 8) * width;
                const auto* next = plane.pixels.get() + std::min((sy >> 8) + 1, height - 1) * width;
                const int fx = sx & 255, fy = sy & 255;
                const int a = first[x0] * (256 - fx) + first[x1] * fx;
                const int b = next[x0] * (256 - fx) + next[x1] * fx;
                luminance = (a * (256 - fy) + b * fy + 32768) >> 16;
            } else {
                uint32_t total = 0;
                for (int row = top; row < bottom; ++row) {
                    const auto* pixels = plane.pixels.get() + row * width;
                    for (int col = columns[x]; col < columns[x + 1]; ++col) total += pixels[col];
                }
                const unsigned count = (columns[x + 1] - columns[x]) * (bottom - top);
                luminance = (total + count / 2) / count;
            }
            const uint8_t level = applyBayerDither4Level(luminance, x, y);
            renderer.writePixel(config.x + x, config.y + y, level);
            if (caching) writer.writePixel(config.x + x, level);
        }
    }
    if (caching) cache.finalize();
    return true;
}
