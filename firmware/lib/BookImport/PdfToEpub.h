#pragma once
#include <FS.h>

#include <string>

class PdfDoc;

class PdfToEpub {
 public:
  static std::string title(PdfDoc& doc);
  static bool renderObject(fs::FS& storage, const char* path, const uint32_t (&location)[3], fs::File& output);
  static bool extractCover(fs::FS& storage, const char* path, fs::File& output);
  static bool convert(fs::FS& storage, const std::string& pdfPath, const char* epubPath, std::string& error, void (*progress)(unsigned, unsigned) = nullptr);
};
