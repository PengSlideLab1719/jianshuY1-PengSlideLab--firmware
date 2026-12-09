#include "fanqie_body.h"
#include "miniz.h"
#include <cstdint>

namespace fqapp {
namespace {
constexpr size_t MaxChapterBytes = 512 * 1024;

uint32_t read32(const unsigned char* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

bool inflateBody(std::string_view payload, int window, std::string& html) {
    mz_stream stream{};
    if (mz_inflateInit2(&stream, window) != MZ_OK) return false;
    stream.next_in = reinterpret_cast<const unsigned char*>(payload.data());
    stream.avail_in = static_cast<mz_uint>(payload.size());
    unsigned char chunk[2048];
    int result;
    do {
        stream.next_out = chunk;
        stream.avail_out = sizeof(chunk);
        result = mz_inflate(&stream, MZ_NO_FLUSH);
        html.append(reinterpret_cast<const char*>(chunk), sizeof(chunk) - stream.avail_out);
    } while (result == MZ_OK && html.size() <= MaxChapterBytes);
    mz_inflateEnd(&stream);
    return result == MZ_STREAM_END && html.size() <= MaxChapterBytes;
}

bool inflateGzip(std::string_view payload, std::string& html) {
    // miniz can decode the DEFLATE stream after removing the gzip wrapper.
    const auto* bytes = reinterpret_cast<const unsigned char*>(payload.data());
    if (payload.size() < 18 || bytes[2] != MZ_DEFLATED || (bytes[3] & 0xe0)) return false;
    const size_t end = payload.size() - 8;
    size_t start = 10;
    const unsigned flags = bytes[3];
    if (flags & 4) {
        if (end - start < 2) return false;
        start += 2 + unsigned(bytes[start]) + (unsigned(bytes[start + 1]) << 8);
        if (start > end) return false;
    }
    for (const unsigned flag : {8u, 16u}) {
        if (!(flags & flag)) continue;
        const auto zero = payload.find('\0', start);
        if (zero >= end) return false;
        start = zero + 1;
    }
    if (flags & 2) start += 2;
    const auto size = read32(bytes + end + 4);
    if (start >= end || size > MaxChapterBytes) return false;
    return inflateBody(payload.substr(start, end - start), -MZ_DEFAULT_WINDOW_BITS, html) &&
           html.size() == size && mz_crc32(0, reinterpret_cast<const unsigned char*>(html.data()), size) == read32(bytes + end);
}
}

bool decodeBody(std::string_view payload, bool compressed, std::string& html) {
    html.clear();
    if (payload.empty()) return false;
    const auto* bytes = reinterpret_cast<const unsigned char*>(payload.data());
    const bool gzip = payload.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
    const bool zlib = payload.size() >= 2 && (bytes[0] & 0x0f) == MZ_DEFLATED &&
        (bytes[0] >> 4) <= 7 && ((bytes[0] << 8) + bytes[1]) % 31 == 0;
    const auto first = payload.find_first_not_of(" \r\n\t");
    if (!gzip && !zlib && (!compressed || (first != payload.npos && payload[first] == '<'))) {
        html.assign(payload.data(), payload.size());
        return true;
    }
    if (gzip ? inflateGzip(payload, html) : inflateBody(payload, zlib ? MZ_DEFAULT_WINDOW_BITS : -MZ_DEFAULT_WINDOW_BITS, html))
        return true;
    html.clear();
    return false;
}
}
