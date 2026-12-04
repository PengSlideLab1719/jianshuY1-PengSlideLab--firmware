#pragma once
#include <cstdint>
#include <vector>

namespace png {
// Each grayscale row starts with the PNG filter byte (zero for unfiltered rows).
bool encodeGrayRows(const std::vector<uint8_t>& rows, uint32_t width, uint32_t height, std::vector<uint8_t>& out);
}
