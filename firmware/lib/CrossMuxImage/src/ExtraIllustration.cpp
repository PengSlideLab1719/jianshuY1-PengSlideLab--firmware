#include "ExtraIllustration.h"
#include "GfxRenderer.h"
#include "DitherUtils.h"
#include "PixelCache.h"
#include "HalMemory.h"
#include <Y1WebP.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cctype>

#define malloc(n) heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define realloc(p,n) heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#define NANOSVG_ALL_COLOR_KEYWORDS
#include "nanosvg/nanosvg.h"
#include "nanosvg/nanosvgrast.h"
#undef malloc
#undef realloc

namespace {
using Buffer = std::unique_ptr<uint8_t, decltype(&free)>;
Buffer allocate(size_t n) {
    return Buffer(static_cast<uint8_t*>(heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), free);
}

bool readWebP(File& file, uint8_t* rgba, int width, int height) {
    WebPDecoderConfig cfg{};
    if (!WebPInitDecoderConfig(&cfg) || !file.seek(0)) return false;
    cfg.options.use_scaling = 1;
    cfg.options.scaled_width = width;
    cfg.options.scaled_height = height;
    cfg.output.colorspace = MODE_RGBA;
    cfg.output.is_external_memory = 1;
    cfg.output.u.RGBA.rgba = rgba;
    cfg.output.u.RGBA.stride = width * 4;
    cfg.output.u.RGBA.size = size_t(width) * height * 4;
    std::unique_ptr<WebPIDecoder, decltype(&WebPIDelete)> decoder(WebPIDecode(nullptr, 0, &cfg), WebPIDelete);
    auto chunk = allocate(8192);
    if (!decoder || !chunk) return false;
    uint32_t lastYield = millis();
    VP8StatusCode status = VP8_STATUS_SUSPENDED;
    while (status == VP8_STATUS_SUSPENDED) {
        const auto size = file.read(chunk.get(), 8192);
        if (!size) break;
        status = WebPIAppend(decoder.get(), chunk.get(), size);
        ImageToFramebufferDecoder::yieldDuringDecode(lastYield);
    }
    return status == VP8_STATUS_OK;
}
}

void ExtraIllustration::DeleteSvg::operator()(NSVGimage* image) const { nsvgDelete(image); }

bool ExtraIllustration::open(File& file, const char* entryName, ImageDimensions& dims) {
    uint8_t header[64];
    if (!file.seek(0)) return false;
    const auto count = file.read(header, sizeof(header));
    if (count >= 16 && !memcmp(header, "RIFF", 4) && !memcmp(header + 8, "WEBP", 4)) {
        WebPBitstreamFeatures features{};
        return WebPGetFeatures(header, count, &features) == VP8_STATUS_OK && !features.has_animation &&
            ImageToFramebufferDecoder::validateAndStoreDimensions(features.width, features.height, dims, "WebP");
    }
    const char* dot = strrchr(entryName, '.');
    if (!dot || strcasecmp(dot, ".svg") || !file.seek(0)) return false;
    const size_t size = file.size();
    if (!size || size > 192 * 1024) return false;
    auto source = allocate(size + 1);
    if (!source || file.read(source.get(), size) != size) return false;
    source.get()[size] = 0;
    svg_.reset(nsvgParse(reinterpret_cast<char*>(source.get()), "px", 96));
    if (!svg_ || !svg_->shapes || svg_->unsupportedContent || !(svg_->width > 0 && svg_->width <= 32767 &&
        svg_->height > 0 && svg_->height <= 32767)) return false;
    // SVG uses a virtual canvas. Only the fitted screen pixels are allocated.
    dims.width = std::max(1, int(std::round(svg_->width)));
    dims.height = std::max(1, int(std::round(svg_->height)));
    return true;
}

bool ExtraIllustration::draw(File& file, GfxRenderer& renderer, const RenderConfig& cfg) {
    const int w = cfg.maxWidth, h = cfg.maxHeight;
    auto rgba = allocate(size_t(w) * h * 4);
    if (!rgba) return false;
    if (svg_) {
        std::unique_ptr<NSVGrasterizer, decltype(&nsvgDeleteRasterizer)> raster(nsvgCreateRasterizer(), nsvgDeleteRasterizer);
        if (!raster) return false;
        const float scale = std::min(w / svg_->width, h / svg_->height);
        nsvgRasterize(raster.get(), svg_.get(), 0, 0, scale, rgba.get(), w, h, w * 4);
    } else if (!readWebP(file, rgba.get(), w, h)) {
        return false;
    }
    uint32_t lastYield = millis();
    PixelCache cache{};
    bool caching = !cfg.cachePath.empty() && cache.begin(cfg.cachePath, w, h, cfg.x, cfg.y, 1);
    auto* pixel = rgba.get();
    for (int y = 0; y < h; ++y) {
        if (caching && y == cache.bandStart + cache.bandRows) caching = cache.advanceTo(y);
        for (int x = 0; x < w; ++x, pixel += 4) {
            const int gray = (77 * pixel[0] + 150 * pixel[1] + 29 * pixel[2] + 128) >> 8;
            const int paper = 255 - ((255 - gray) * pixel[3] + 127) / 255;
            const auto value = applyBayerDither4Level(paper, x, y);
            renderer.writePixel(cfg.x + x, cfg.y + y, value);
            if (caching) {
                auto& packed = cache.buffer[(y - cache.bandStart) * cache.bytesPerRow + x / 4];
                packed |= value << (6 - 2 * (x & 3));
            }
        }
        ImageToFramebufferDecoder::yieldDuringDecode(lastYield);
    }
    if (caching) cache.finalize();
    return true;
}
