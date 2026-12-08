#pragma once
#include <CancelCheck.h>
#include <HalStorage.h>

#include <cstdint>
#include <memory>
#include <string>

class GfxRenderer;

struct ImageDimensions {
  int16_t width;
  int16_t height;
};

enum class DecodeOutput : uint8_t {
  FrameBufferAndCache,
  CacheOnly,
  NativeGrayscale16,  // Gray8 samples directly to a borrowed native frame; no pixel cache.
};

enum class ImageRenderError : uint8_t { None, OutOfMemory, Failed, Cancelled, UnsupportedEncoding };

struct RenderConfig {
  int x, y;
  int maxWidth, maxHeight;
  bool useGrayscale = true;
  bool useDithering = true;
  bool performanceMode = false;
  bool useExactDimensions = false;  // If true, use maxWidth/maxHeight as exact output size (no recalculation)
  float sourceCropX = 0.0f;         // Fraction cropped equally from the left and right edges
  float sourceCropY = 0.0f;         // Fraction cropped equally from the top and bottom edges
  bool preserveAlpha = false;       // Skip transparent pixels instead of compositing them against white
  // Resampling filter for the scale step: false = nearest neighbour (historical
  // behaviour, one source pixel per output pixel), true = bilinear blend of the
  // source neighbourhood. Callers that must keep the cheap path leave it false.
  bool bilinearScaling = false;
  std::string cachePath;  // If non-empty, decoder will write pixel cache to this path
  DecodeOutput output = DecodeOutput::FrameBufferAndCache;
  // Optional, caller-owned result for this synchronous decode.
  ImageRenderError* error = nullptr;
  CancelCheck cancellation;
};

class ImageToFramebufferDecoder {
 public:
  virtual ~ImageToFramebufferDecoder() = default;

  virtual bool decodeToFramebuffer(const std::string& imagePath, GfxRenderer& renderer, const RenderConfig& config) = 0;

  virtual bool getDimensions(const std::string& imagePath, ImageDimensions& dims) const = 0;

  virtual const char* getFormatName() const = 0;

  // Call from per-row/per-MCU decode callbacks (free functions, hence public):
  // yields one tick at most every 250 ms so multi-second decodes keep the idle
  // task (and its watchdog) fed. `lastYieldMs` is caller-held state,
  // initialized to the decode start time.
  static void yieldDuringDecode(uint32_t& lastYieldMs);

  // Validate decoder/header dimensions before narrowing them into the layout
  // representation. Shared by header probing and decoder fallbacks.
  static bool validateAndStoreDimensions(int64_t width, int64_t height, ImageDimensions& out, const char* format);

 protected:
  // JPEG and PNG downscale while decoding. Allow a 600-dpi A4 original;
  // individual codecs still enforce their row buffer and dimension limits.
  static constexpr int64_t MAX_SOURCE_DIMENSION = INT16_MAX;
  static constexpr int64_t MAX_SOURCE_PIXELS = 40LL * 1024 * 1024;

  void warnUnsupportedFeature(const std::string& feature, const std::string& imagePath);
};
