#pragma once
#include <FS.h>

namespace BookImport {
bool accepts(const String& path);
bool prepare(fs::FS& fs, const String& source, String& archive, String& error, void (*progress)(unsigned, unsigned) = nullptr);
bool extractCover(fs::FS& storage, const String& source, const char* destination);
bool findPrepared(fs::FS& fs, const String& source, String& archive);
String pdfPageDirectory(const String& source);
bool removePdfPages(fs::FS& fs, const String& directory);
void invalidate(fs::FS& fs, const String& source);
}
