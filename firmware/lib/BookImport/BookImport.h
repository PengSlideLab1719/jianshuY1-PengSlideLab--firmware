#pragma once
#include <FS.h>

namespace BookImport {
bool accepts(const String& path);
bool prepare(fs::FS& fs, const String& source, String& archive, String& error);
bool extractCover(fs::FS& storage, const String& source, const char* destination);
void invalidate(fs::FS& fs, const String& source);
}
