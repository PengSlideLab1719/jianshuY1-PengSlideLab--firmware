#pragma once

#include <Arduino.h>
#include <FS.h>
#include <memory>
#include "miniz_tinfl.h"

inline bool inflateZlibFile(File& file, size_t remaining, uint8_t* data, size_t outputSize) {
    constexpr size_t BlockSize = 8192;
    std::unique_ptr<tinfl_decompressor, decltype(&free)> inflater(
        static_cast<tinfl_decompressor*>(ps_malloc(sizeof(tinfl_decompressor))), free);
    std::unique_ptr<uint8_t, decltype(&free)> block(static_cast<uint8_t*>(ps_malloc(BlockSize)), free);
    if (!inflater || !block) return false;
    tinfl_init(inflater.get());
    size_t written = 0;
    while (remaining) {
        const size_t bytes = min(remaining, BlockSize);
        if (file.read(block.get(), bytes) != bytes) return false;
        remaining -= bytes;
        size_t input = bytes;
        size_t output = outputSize - written;
        const auto status = tinfl_decompress(inflater.get(), block.get(), &input, data,
            data + written, &output, TINFL_FLAG_PARSE_ZLIB_HEADER |
            TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | (remaining ? TINFL_FLAG_HAS_MORE_INPUT : 0));
        written += output;
        if (status == TINFL_STATUS_DONE) return !remaining && input == bytes && written == outputSize;
        if (status != TINFL_STATUS_NEEDS_MORE_INPUT || input != bytes) return false;
    }
    return false;
}
