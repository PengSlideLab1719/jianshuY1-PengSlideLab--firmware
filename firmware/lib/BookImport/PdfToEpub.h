#pragma once
#include <FS.h>
#include <string>

class PdfToEpub {
 public:
  static bool extractCover(fs::FS& storage, const char* path, fs::File& output);
  static bool convert(fs::FS& storage, const std::string& pdfPath, const char* epubPath, std::string& error);
};
