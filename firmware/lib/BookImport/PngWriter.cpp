#include "PngWriter.h"
#include "ImportPlatform.h"
#include <miniz.h>


#include <cstring>

namespace png {
namespace {

void be32(std::vector<uint8_t>& v, uint32_t x) {
  v.push_back((uint8_t)(x >> 24));
  v.push_back((uint8_t)(x >> 16));
  v.push_back((uint8_t)(x >> 8));
  v.push_back((uint8_t)x);
}

void chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data, size_t len) {
  be32(out, (uint32_t)len);
  const size_t crcStart = out.size();
  out.insert(out.end(), type, type + 4);
  if (len) out.insert(out.end(), data, data + len);
  const uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, out.data() + crcStart, out.size() - crcStart);
  be32(out, crc);
}

}  // namespace

bool encodeGrayRows(const std::vector<uint8_t>& rows, uint32_t width, uint32_t height, std::vector<uint8_t>& out) {
  if (!width || !height || rows.size() != (size_t(width) + 1) * height) return false;
  const uint8_t signature[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
  out.assign(signature, signature + sizeof(signature));
  std::vector<uint8_t> header;
  be32(header, width);
  be32(header, height);
  header.insert(header.end(), {8, 0, 0, 0, 0});  // 8-bit grayscale
  chunk(out, "IHDR", header.data(), header.size());
  mz_ulong length = mz_compressBound(rows.size());
  const size_t offset = out.size();
  out.resize(offset + 8 + length);
  memcpy(out.data() + offset + 4, "IDAT", 4);
  if (mz_compress2(out.data() + offset + 8, &length, rows.data(), rows.size(), MZ_BEST_SPEED) != MZ_OK) return false;
  for (unsigned i = 0; i < 4; ++i) out[offset + i] = uint8_t(length >> (24 - 8*i));
  out.resize(offset + 8 + length);
  uint32_t crc = mz_crc32(MZ_CRC32_INIT, out.data() + offset + 4, length + 4);
  be32(out, crc);
  chunk(out, "IEND", nullptr, 0);
  return true;
}
}  // namespace png
