#include "txt_toc.h"

namespace txttoc {
namespace {
uint32_t le32(const uint8_t* bytes) {
    return uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
}
}

bool isLocalTxt(const String& path) {
    return path.substring(0, 7).equalsIgnoreCase("/Books/") &&
           path.length() > 11 && path.substring(path.length() - 4).equalsIgnoreCase(".txt");
}

bool read(File& index, uint32_t bookSize, std::vector<Chapter>* chapters) {
    if (!index || index.isDirectory() || index.size() <= 8 || index.size() > MaxBytes) return false;
    uint8_t header[8];
    if (index.read(header, sizeof(header)) != sizeof(header) ||
        memcmp(header, "YTC1", 4) != 0 || le32(header + 4) != bookSize) return false;
    uint32_t previous = 0;
    size_t count = 0;
    std::vector<Chapter> rows;
    while (index.available()) {
        uint8_t row[6];
        if (index.read(row, sizeof(row)) != sizeof(row)) return false;
        const auto offset = le32(row);
        const size_t length = row[4] | size_t(row[5]) << 8;
        if (!length || length > MaxTitleBytes || offset >= bookSize ||
            (count && offset <= previous) || ++count > MaxChapters) return false;
        char title[MaxTitleBytes + 1];
        if (index.read(reinterpret_cast<uint8_t*>(title), length) != length) return false;
        title[length] = '\0';
        if (chapters) rows.emplace_back(title, offset);
        previous = offset;
    }
    if (chapters) *chapters = std::move(rows);
    return true;
}
}
