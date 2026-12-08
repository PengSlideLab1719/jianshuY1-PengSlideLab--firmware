#pragma once
#include <cstdlib>
#include <cstdint>
#include <esp_heap_caps.h>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

template <typename T, typename... Args, std::enable_if_t<!std::is_array_v<T>, int> = 0>
std::unique_ptr<T> makeUniqueNoThrow(Args&&... args) {
    return std::unique_ptr<T>(new (std::nothrow) T(std::forward<Args>(args)...));
}
template <typename T, std::enable_if_t<std::is_array_v<T>, int> = 0>
std::unique_ptr<T> makeUniqueNoThrow(size_t count) {
    using Element = std::remove_extent_t<T>;
    return std::unique_ptr<T>(new (std::nothrow) Element[count]());
}
template <typename F>
struct ScopedCleanup {
    const F fn;
    explicit ScopedCleanup(F f) : fn(std::move(f)) {}
    ScopedCleanup(const ScopedCleanup&) = delete;
    ~ScopedCleanup() { fn(); }
};

#define CROSSPOINT_MEMORY_HAS_HEAP_CAPS
namespace memory {

// Large render buffers cannot live on the task stack and need selectable heap
// capabilities. free() is the documented owner release for heap_caps_calloc().
struct FreeDeleter final {
  void operator()(uint8_t* ptr) const noexcept { std::free(ptr); }
};

using ByteBuffer = std::unique_ptr<uint8_t, FreeDeleter>;

constexpr size_t PSRAM_FREE_RESERVE = 256 * 1024;

constexpr bool hasAllocationHeadroom(const size_t freeBytes, const size_t largestBlock, const size_t totalBytes,
                                     const size_t contiguousBytes, const size_t freeReserve,
                                     const size_t contiguousReserve) {
  return freeBytes >= freeReserve && largestBlock >= contiguousReserve && totalBytes <= freeBytes - freeReserve &&
         contiguousBytes <= largestBlock - contiguousReserve;
}

static_assert(hasAllocationHeadroom(300, 100, 40, 20, 256, 8));
static_assert(!hasAllocationHeadroom(255, 100, 0, 20, 256, 8));
static_assert(!hasAllocationHeadroom(300, 27, 40, 20, 256, 8));

inline ByteBuffer makeInternalByteBufferNoThrow(const size_t size) {
  if (size == 0) return {};
#if defined(CROSSPOINT_MEMORY_HAS_HEAP_CAPS)
  return ByteBuffer{static_cast<uint8_t*>(heap_caps_calloc(1, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))};
#else
  return ByteBuffer{static_cast<uint8_t*>(std::calloc(1, size))};
#endif
}

inline ByteBuffer makePsramByteBufferNoThrow(const size_t size) {
#if defined(BOARD_HAS_PSRAM) && defined(CROSSPOINT_MEMORY_HAS_HEAP_CAPS)
  if (size == 0) return {};
  return ByteBuffer{static_cast<uint8_t*>(heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))};
#else
  (void)size;
  return {};
#endif
}

inline ByteBuffer makePsramByteBufferUninitializedNoThrow(const size_t size) {
#if defined(BOARD_HAS_PSRAM) && defined(CROSSPOINT_MEMORY_HAS_HEAP_CAPS)
  if (size == 0) return {};
  return ByteBuffer{static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))};
#else
  (void)size;
  return {};
#endif
}

inline bool psramHasHeadroom(const size_t totalBytes, const size_t contiguousBytes, const size_t contiguousReserve) {
#if defined(BOARD_HAS_PSRAM) && defined(CROSSPOINT_MEMORY_HAS_HEAP_CAPS)
  return hasAllocationHeadroom(heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                               heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), totalBytes, contiguousBytes,
                               PSRAM_FREE_RESERVE, contiguousReserve);
#else
  (void)totalBytes;
  (void)contiguousBytes;
  (void)contiguousReserve;
  return false;
#endif
}

template <typename T>
struct DecoderDeleter {
  void operator()(T* decoder) const {
    decoder->~T();
    std::free(decoder);
  }
};

template <typename T>
using DecoderPtr = std::unique_ptr<T, DecoderDeleter<T>>;

// Decoder objects contain their inflate/LZW/MCU buffers. Prefer external RAM
// for that contiguous allocation, retaining internal memory for SD and display I/O.
template <typename T>
DecoderPtr<T> makeDecoder() {
  ByteBuffer storage;
  if (psramHasHeadroom(sizeof(T), sizeof(T), 0)) {
    storage = makePsramByteBufferUninitializedNoThrow(sizeof(T));
  }
  if (!storage && heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= sizeof(T) + 16 * 1024) {
    storage = makeInternalByteBufferNoThrow(sizeof(T));
  }
  if (!storage) return {};
  return DecoderPtr<T>(::new (static_cast<void*>(storage.release())) T());
}

}  // namespace memory

#undef CROSSPOINT_MEMORY_HAS_HEAP_CAPS
