#pragma once
#include "ImageToFramebufferDecoder.h"

bool drawProgressiveImage(File& file, const ImageDimensions& source, GfxRenderer& renderer,
                          RenderConfig& config);
