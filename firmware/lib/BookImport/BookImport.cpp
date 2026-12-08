#include "BookImport.h"
#include "MobiToEpub.h"
#include "PdfToEpub.h"

namespace BookImport {
bool accepts(const String& path) {
  const String extension = path.substring(path.lastIndexOf('.') + 1);
  return extension.equalsIgnoreCase("pdf") || extension.equalsIgnoreCase("mobi");
}

namespace {
String cachePath(const String& source) {
  const int start = source.lastIndexOf('/') + 1;
  return source.substring(0, start) + "." + source.substring(start) + ".y1book";
}

// Store source size, FAT modification time and format version in the standard ZIP
// comment. Copying a book onto the card normally updates the first two fields.
struct CacheStamp { uint32_t version, size, modified; };
constexpr uint32_t CacheVersion = 0x59314904;
constexpr const char* WorkingFile = "/.y1-open-import.epub";
}

bool extractCover(fs::FS& storage, const String& source, const char* destination) {
  auto file = storage.open(destination, FILE_WRITE);
  if (!file) return false;
  const bool pdf = source.substring(source.lastIndexOf('.') + 1).equalsIgnoreCase("pdf");
  const bool ok = pdf ? PdfToEpub::extractCover(storage, source.c_str(), file)
                      : MobiToEpub::extractCover(storage, source.c_str(), file);
  file.close();
  if (!ok) storage.remove(destination);
  return ok;
}

void invalidate(fs::FS& storage, const String& source) {
  if (!accepts(source)) return;
  const String path = cachePath(source);
  if (storage.exists(path.c_str())) storage.remove(path.c_str());
}

bool prepare(fs::FS& storage, const String& source, String& archive, String& error, void (*progress)(unsigned, unsigned)) {
  auto book = storage.open(source.c_str());
  if (!book) { error = "无法读取原书"; return false; }
  const CacheStamp stamp{CacheVersion, uint32_t(book.size()), uint32_t(book.getLastWrite())};
  book.close();
  archive = cachePath(source);
  auto cache = storage.open(archive.c_str());
  CacheStamp saved{};
  if (cache && cache.size() >= sizeof(saved) && cache.seek(cache.size() - sizeof(saved)) &&
      cache.read(reinterpret_cast<uint8_t*>(&saved), sizeof(saved)) == sizeof(saved) &&
      saved.version == stamp.version && saved.size == stamp.size && saved.modified == stamp.modified) return true;
  cache.close();
  invalidate(storage, source);

  std::string reason;
  const bool pdf = source.substring(source.lastIndexOf('.') + 1).equalsIgnoreCase("pdf");
  const bool ok = pdf ? PdfToEpub::convert(storage, source.c_str(), WorkingFile, reason, progress)
                      : MobiToEpub::convert(storage, source.c_str(), WorkingFile, reason);
  if (ok) {
    auto stage = storage.open(WorkingFile, "r+");
    const uint8_t length[2] = {sizeof(stamp), 0};
    const bool stamped = stage && stage.size() >= 22 && stage.seek(stage.size() - 2) &&
        stage.write(length, sizeof(length)) == sizeof(length) &&
        stage.write(reinterpret_cast<const uint8_t*>(&stamp), sizeof(stamp)) == sizeof(stamp);
    stage.close();
    if (stamped && storage.rename(WorkingFile, archive.c_str())) return true;
    reason = "cache write failed";
  }
  storage.remove(WorkingFile);
  Serial.printf("Y1 book import: %s\n", reason.c_str());
  if (reason.find("encrypt") != std::string::npos || reason.find("DRM") != std::string::npos)
    error = "无法打开加密书籍";
  else if (reason.find("KF8") != std::string::npos) error = "仅含 KF8 的书籍请转成 EPUB";
  else if (reason.find("memory") != std::string::npos) error = "书籍过大，可用内存不足";
  else if (reason.find("write") != std::string::npos) error = "写入失败，请检查 SD 卡空间";
  else if (reason.find("offsets") != std::string::npos) error = "PDF 超过单文件读取范围（2 GiB）";
  else if (reason.find("5000 pages") != std::string::npos) error = "PDF 超过 5000 页";
  else if (reason.find("extractable") != std::string::npos) error = "PDF 中没有可读取的文字或图片";
  else error = pdf ? "无法解析这份 PDF" : "无法解析这本 MOBI";
  return false;
}
}
