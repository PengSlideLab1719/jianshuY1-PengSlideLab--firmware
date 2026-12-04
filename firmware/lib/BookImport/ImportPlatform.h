#pragma once
#include <Arduino.h>
#include <FS.h>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#define LOG_ERR(tag, fmt, ...) Serial.printf(tag ": " fmt "\n", ##__VA_ARGS__)
#define LOG_INF(tag, fmt, ...) Serial.printf(tag ": " fmt "\n", ##__VA_ARGS__)
#define LOG_DBG(tag, fmt, ...) ((void)0)

template <typename T, typename... Args>
std::enable_if_t<!std::is_array_v<T>, std::unique_ptr<T>> makeUniqueNoThrow(Args&&... args) {
  return std::unique_ptr<T>(new (std::nothrow) T(std::forward<Args>(args)...));
}

template <typename T>
std::enable_if_t<std::is_array_v<T>, std::unique_ptr<T>> makeUniqueNoThrow(size_t count) {
  using Element = std::remove_extent_t<T>;
  return std::unique_ptr<T>(new (std::nothrow) Element[count]());
}

inline bool copyToFile(fs::File& source, uint32_t offset, uint32_t length, fs::File& out) {
  constexpr size_t chunk = 8192;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(chunk);
  if (!buffer || !source.seek(offset)) return false;
  while (length) {
    const size_t n = length < chunk ? length : chunk;
    if (source.read(buffer.get(), n) != n || out.write(buffer.get(), n) != n) return false;
    length -= n;
  }
  return true;
}
