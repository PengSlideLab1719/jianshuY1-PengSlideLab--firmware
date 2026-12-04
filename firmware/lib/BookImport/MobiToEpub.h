#pragma once
#include <FS.h>
#include <string>

class MobiToEpub {
 public:
  static bool extractCover(fs::FS& storage, const char* path, fs::File& output);
  static bool convert(fs::FS& storage, const std::string& mobiPath, const char* epubPath, std::string& error);
};
