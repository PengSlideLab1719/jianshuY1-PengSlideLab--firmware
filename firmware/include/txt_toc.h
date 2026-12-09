#pragma once

#include "archive.h"

namespace txttoc {
constexpr auto Suffix = ".toc";
constexpr size_t MaxTitleBytes = 216, MaxChapters = 10000;
constexpr size_t MaxBytes = 8 + MaxChapters * (6 + MaxTitleBytes);
bool isLocalTxt(const String& path);
bool read(File& index, uint32_t bookSize, std::vector<Chapter>* chapters = nullptr);
}
