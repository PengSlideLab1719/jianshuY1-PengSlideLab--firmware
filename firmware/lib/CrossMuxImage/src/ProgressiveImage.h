#pragma once
#include "ImageToFramebufferDecoder.h"

bool drawProgressiveImage(File& file, const ImageDimensions& source, GfxRenderer& renderer,
                          RenderConfig& config);

bool drawBufferedIllustration(File& file, const ImageDimensions& source, GfxRenderer& renderer,
                              const RenderConfig& config);

bool drawScanlinePng(File& file, const ImageDimensions& source, GfxRenderer& renderer,
                     const RenderConfig& config);
