#include "CrossMuxImage.h"

#include "GfxRenderer.h"
#include "ExtraIllustration.h"
#include "ProgressiveImage.h"
#include "ImageDecoderFactory.h"
#include "ImageDimsProbe.h"

ImageStorage Storage;

namespace {
ImageDimsProbe probeImage(File& file) {
    ImageDimsProbe probe;
    const auto position = file.position();
    if (!file.seek(0)) return probe;
    uint8_t buffer[256];
    while (const auto count = file.read(buffer, sizeof(buffer))) {
        if (probe.write(buffer, count) < count) break;
    }
    file.seek(position);
    return probe;
}
}

const char* crossMuxImageExtension(File& file) {
    return file ? ImageDimsProbe::extensionForFormat(probeImage(file).detectedFormat()) : nullptr;
}

bool drawCrossMuxImageCache(fs::FS& storage, Screen& screen, const String& path, int x, int y, int w, int h,
                            int mode) {
    if (mode == 2 || path.isEmpty()) return false;
    File file = storage.open(path);
    uint16_t size[2];
    if (!file || file.read(reinterpret_cast<uint8_t*>(size), sizeof(size)) != sizeof(size)) return false;
    const int width = size[0], height = size[1];
    const size_t stride = (width + 3) / 4;
    if (!width || !height || width > w || height > h || file.size() != sizeof(size) + stride * height) return false;
    const int rowsPerRead = std::min(height, std::max(1, int(2048 / stride)));
    std::unique_ptr<uint8_t[]> buffer(new (std::nothrow) uint8_t[stride * rowsPerRead]);
    if (!buffer) return false;
    x += (w - width) / 2;
    y += (h - height) / 2;
    GfxRenderer renderer(screen, mode == 1);
    bool read = true;
    for (int line = 0; line < height; line += rowsPerRead) {
        const int count = std::min(rowsPerRead, height - line);
        if (file.read(buffer.get(), stride * count) != stride * count) {
            read = false;
            break;
        }
        for (int i = 0; i < count; ++i) {
            const auto* row = buffer.get() + i * stride;
            for (int col = 0; col < width; ++col) {
                renderer.writePixel(x + col, y + line + i, (row[col / 4] >> (6 - 2 * (col & 3))) & 3);
            }
        }
    }
    if (read) Serial.printf("Y1 CrossMux image cache hit: %s\n", path.c_str());
    return read;
}

bool drawCrossMuxImage(fs::FS& storage, Screen& screen, const String& path, int x, int y, int w, int h,
                       int mode, const String& cachePath, bool enlarge, const char* entryName, bool paint) {
    if (mode == 2 || path.isEmpty()) return false;
    File file = storage.open(path);
    if (!file) return false;
    const auto probe = probeImage(file);
    const auto extension = ImageDimsProbe::extensionForFormat(probe.detectedFormat());
    ImageDimensions dimensions{};
    ExtraIllustration extra;
    const bool isExtra = !extension && extra.open(file, entryName ? entryName : path.c_str(), dimensions);
    auto* decoder = isExtra ? nullptr : ImageDecoderFactory::getDecoder(extension ? std::string(extension) : path.c_str());
    Storage.fs = &storage;
    if (!isExtra && (!decoder || (!probe.getDimensions(dimensions) &&
        !decoder->getDimensions(path.c_str(), dimensions)))) return false;

    RenderConfig config{};
    const int width = enlarge ? w : std::min(w, int(dimensions.width));
    const int height = enlarge ? h : std::min(h, int(dimensions.height));
    config.maxWidth = std::max(1, std::min(width, int(int64_t(height) * dimensions.width / dimensions.height)));
    config.maxHeight = std::max(1, std::min(height, int(int64_t(width) * dimensions.height / dimensions.width)));
    config.x = x + (w - config.maxWidth) / 2;
    config.y = y + (h - config.maxHeight) / 2;
    config.useExactDimensions = true;
    config.bilinearScaling = true;
    const String temporary = cachePath.isEmpty() ? String() : cachePath + ".part";
    if (!temporary.isEmpty() && storage.exists(temporary)) storage.remove(temporary);
    config.cachePath = temporary.c_str();
    GfxRenderer renderer(screen, mode == 1, paint);
    bool drawn = isExtra && extra.draw(file, renderer, config);
    if (probe.isProgressiveJpeg()) {
        drawn = drawProgressiveImage(file, dimensions, renderer, config);
        // A temporary PSRAM shortage must not permanently cache the DC preview.
        if (!drawn) config.cachePath.clear();
    }
    file.close();
    if (!drawn && decoder) {
        ImageRenderError error = ImageRenderError::None;
        config.error = &error;
        drawn = decoder->decodeToFramebuffer(path.c_str(), renderer, config);
        if (!drawn && error == ImageRenderError::UnsupportedEncoding) {
            File original = storage.open(path);
            if (original && probe.detectedFormat() == ImageDimsProbe::Format::Png)
                drawn = drawScanlinePng(original, dimensions, renderer, config);
            else if (original)
                drawn = drawBufferedIllustration(original, dimensions, renderer, config);
        }
    }
    if (!temporary.isEmpty() && storage.exists(temporary)) {
        if (drawn && !config.cachePath.empty()) {
            if (storage.exists(cachePath)) storage.remove(cachePath);
            if (!storage.rename(temporary, cachePath)) storage.remove(temporary);
        } else storage.remove(temporary);
    }
    if (drawn) Serial.printf("Y1 CrossMux %s image rendered %dx%d\n", isExtra ? extra.name() : decoder->getFormatName(),
                             config.maxWidth, config.maxHeight);
    return drawn;
}
