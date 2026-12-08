#pragma once
#include "ImageToFramebufferDecoder.h"
#include <memory>

struct NSVGimage;

class ExtraIllustration {
public:
    bool open(File& file, const char* entryName, ImageDimensions& dimensions);
    bool draw(File& file, GfxRenderer& renderer, const RenderConfig& config);
    const char* name() const { return svg_ ? "SVG" : "WebP"; }
private:
    struct DeleteSvg { void operator()(NSVGimage* image) const; };
    std::unique_ptr<NSVGimage, DeleteSvg> svg_;
};
