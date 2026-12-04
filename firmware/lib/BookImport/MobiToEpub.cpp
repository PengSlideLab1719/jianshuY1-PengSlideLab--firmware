#include "MobiToEpub.h"
#include "ImportPlatform.h"

#include <algorithm>
#include <ZipWriter.h>

#include <cctype>
#include <cstring>
#include <string>
#include <vector>

#include "MobiParser.h"

namespace {


constexpr size_t CHAPTER_SOFT_LIMIT = 160 * 1024;  // split oversized flows at block boundaries
// Hard ceiling: a book whose whole body sits inside one never-closed <div> has
// no block boundary to split at, so the soft limit alone would grow the buffer
// to the entire book and abort() on OOM. At the ceiling we split mid-flow and
// re-open the tag stack in the next chapter.
constexpr size_t CHAPTER_HARD_LIMIT = 320 * 1024;
constexpr size_t MAX_TAG_NAME = 64;
constexpr size_t MAX_ATTR_NAME = 64;
constexpr size_t MAX_ATTR_VALUE = 512;

// ---------------------------------------------------------------------------
// Entities: named -> Unicode codepoint. Unknown names are emitted as literal
// "&amp;name;" so no text is ever lost and expat never sees a bad entity.
struct NamedEntity {
  const char* name;
  uint16_t cp;
};
constexpr NamedEntity ENTITIES[] = {
    {"amp", '&'},      {"lt", '<'},       {"gt", '>'},       {"quot", '"'},     {"apos", '\''},
    {"nbsp", 160},     {"iexcl", 161},    {"cent", 162},     {"pound", 163},    {"curren", 164},
    {"yen", 165},      {"brvbar", 166},   {"sect", 167},     {"uml", 168},      {"copy", 169},
    {"ordf", 170},     {"laquo", 171},    {"not", 172},      {"shy", 173},      {"reg", 174},
    {"macr", 175},     {"deg", 176},      {"plusmn", 177},   {"sup2", 178},     {"sup3", 179},
    {"acute", 180},    {"micro", 181},    {"para", 182},     {"middot", 183},   {"cedil", 184},
    {"sup1", 185},     {"ordm", 186},     {"raquo", 187},    {"frac14", 188},   {"frac12", 189},
    {"frac34", 190},   {"iquest", 191},   {"Agrave", 192},   {"Aacute", 193},   {"Acirc", 194},
    {"Atilde", 195},   {"Auml", 196},     {"Aring", 197},    {"AElig", 198},    {"Ccedil", 199},
    {"Egrave", 200},   {"Eacute", 201},   {"Ecirc", 202},    {"Euml", 203},     {"Igrave", 204},
    {"Iacute", 205},   {"Icirc", 206},    {"Iuml", 207},     {"ETH", 208},      {"Ntilde", 209},
    {"Ograve", 210},   {"Oacute", 211},   {"Ocirc", 212},    {"Otilde", 213},   {"Ouml", 214},
    {"times", 215},    {"Oslash", 216},   {"Ugrave", 217},   {"Uacute", 218},   {"Ucirc", 219},
    {"Uuml", 220},     {"Yacute", 221},   {"THORN", 222},    {"szlig", 223},    {"agrave", 224},
    {"aacute", 225},   {"acirc", 226},    {"atilde", 227},   {"auml", 228},     {"aring", 229},
    {"aelig", 230},    {"ccedil", 231},   {"egrave", 232},   {"eacute", 233},   {"ecirc", 234},
    {"euml", 235},     {"igrave", 236},   {"iacute", 237},   {"icirc", 238},    {"iuml", 239},
    {"eth", 240},      {"ntilde", 241},   {"ograve", 242},   {"oacute", 243},   {"ocirc", 244},
    {"otilde", 245},   {"ouml", 246},     {"divide", 247},   {"oslash", 248},   {"ugrave", 249},
    {"uacute", 250},   {"ucirc", 251},    {"uuml", 252},     {"yacute", 253},   {"thorn", 254},
    {"yuml", 255},     {"OElig", 338},    {"oelig", 339},    {"Scaron", 352},   {"scaron", 353},
    {"Yuml", 376},     {"fnof", 402},     {"circ", 710},     {"tilde", 732},    {"ndash", 8211},
    {"mdash", 8212},   {"lsquo", 8216},   {"rsquo", 8217},   {"sbquo", 8218},   {"ldquo", 8220},
    {"rdquo", 8221},   {"bdquo", 8222},   {"dagger", 8224},  {"Dagger", 8225},  {"bull", 8226},
    {"hellip", 8230},  {"permil", 8240},  {"prime", 8242},   {"Prime", 8243},   {"lsaquo", 8249},
    {"rsaquo", 8250},  {"oline", 8254},   {"frasl", 8260},   {"euro", 8364},    {"trade", 8482},
    {"minus", 8722},   {"infin", 8734},   {"ne", 8800},      {"le", 8804},      {"ge", 8805},
};

int lookupEntity(const char* name, size_t len) {
  for (const auto& e : ENTITIES) {
    if (strlen(e.name) == len && memcmp(e.name, name, len) == 0) return e.cp;
  }
  return -1;
}

// cp1252 0x80-0x9F -> Unicode (0 = undefined -> U+FFFD later).
constexpr uint16_t CP1252_HIGH[32] = {8364, 0,    8218, 402,  8222, 8230, 8224, 8225, 710,  8240, 352,
                                      8249, 338,  0,    381,  0,    0,    8216, 8217, 8220, 8221, 8226,
                                      8211, 8212, 732,  8482, 353,  8250, 339,  0,    382,  376};

void appendUtf8(std::string& out, uint32_t cp) {
  // A numeric character reference can name anything; past U+10FFFF the
  // four-byte branch would emit malformed UTF-8.
  if (cp == 0 || cp > 0x10FFFF) cp = 0xFFFD;
  if (cp < 0x80) {
    out += (char)cp;
  } else if (cp < 0x800) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  } else {
    out += (char)(0xF0 | (cp >> 18));
    out += (char)(0x80 | ((cp >> 12) & 0x3F));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

// XML-escape a codepoint into the chapter buffer.
void appendTextChar(std::string& out, uint32_t cp) {
  switch (cp) {
    case '&': out += "&amp;"; break;
    case '<': out += "&lt;"; break;
    case '>': out += "&gt;"; break;
    default: appendUtf8(out, cp);
  }
}

// Title/author carry the same encoding as the body, so they need the same
// decoding: passing UTF-8 bytes through and mapping cp1252 high bytes, rather
// than replacing every non-ASCII byte with U+FFFD.
std::string metadataToXml(const std::string& in, bool isUtf8) {
  std::string out;
  for (char ch : in) {
    const uint8_t u = (uint8_t)ch;
    if (u < 0x80) {
      appendTextChar(out, u);
    } else if (isUtf8) {
      out += ch;  // continuation bytes are never '&', '<' or '>'
    } else {
      appendUtf8(out, u < 0xA0 ? CP1252_HIGH[u - 0x80] : u);
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Tag policy

enum class TagKind : uint8_t { Strip, Inline, Block, Void, Image, Anchor, PageBreak };

struct TagRule {
  const char* name;
  TagKind kind;
  const char* rename;  // nullptr = keep name
};

// Whitelist. Anything not listed is stripped (tag dropped, content kept).
constexpr TagRule TAG_RULES[] = {
    {"p", TagKind::Block, nullptr},        {"h1", TagKind::Block, nullptr},
    {"h2", TagKind::Block, nullptr},       {"h3", TagKind::Block, nullptr},
    {"h4", TagKind::Block, nullptr},       {"h5", TagKind::Block, nullptr},
    {"h6", TagKind::Block, nullptr},       {"div", TagKind::Block, nullptr},
    {"blockquote", TagKind::Block, nullptr}, {"center", TagKind::Block, "div"},
    {"ul", TagKind::Block, nullptr},       {"ol", TagKind::Block, nullptr},
    {"li", TagKind::Block, nullptr},       {"pre", TagKind::Block, "p"},
    {"b", TagKind::Inline, nullptr},       {"strong", TagKind::Inline, nullptr},
    {"i", TagKind::Inline, nullptr},       {"em", TagKind::Inline, nullptr},
    {"u", TagKind::Inline, nullptr},       {"s", TagKind::Inline, nullptr},
    {"strike", TagKind::Inline, "s"},      {"small", TagKind::Inline, nullptr},
    {"big", TagKind::Inline, "span"},      {"span", TagKind::Inline, nullptr},
    {"sup", TagKind::Inline, nullptr},     {"sub", TagKind::Inline, nullptr},
    {"font", TagKind::Inline, "span"},     {"code", TagKind::Inline, nullptr},
    {"cite", TagKind::Inline, nullptr},    {"tt", TagKind::Inline, "code"},
    {"br", TagKind::Void, nullptr},        {"hr", TagKind::Void, nullptr},
    {"img", TagKind::Image, nullptr},      {"a", TagKind::Anchor, nullptr},
    {"mbp:pagebreak", TagKind::PageBreak, nullptr},
};

const TagRule* findRule(const std::string& name) {
  for (const auto& r : TAG_RULES) {
    if (name == r.name) return &r;
  }
  return nullptr;
}

bool isBlockKind(TagKind k) { return k == TagKind::Block; }

struct Attr {
  std::string name;
  std::string value;
};

// ---------------------------------------------------------------------------

struct EpubBuilder {
  ZipWriter zip;
  MobiParser& mobi;
  std::string chapterBuf;
  std::vector<std::string> chapterTitles;
  std::vector<std::string> openTags; // emitted-tag stack for auto-close
  std::string pendingHeadingText;    // first heading text of current chapter
  bool inHeading = false;
  size_t bodyStart = 0;
  int chapterCount = 0;
  bool failed = false;

  explicit EpubBuilder(MobiParser& m) : mobi(m) {}


  // recindex -> zip-local name. Extension resolved lazily from record bytes
  // (cached), so chapter references and manifest entries agree.
  struct ImgInfo {
    uint16_t recindex;
    std::string name;
    std::string media;
  };
  std::vector<ImgInfo> images;

  const ImgInfo* ensureImage(uint16_t recindex) {
    for (const auto& im : images) {
      if (im.recindex == recindex) return &im;
    }
    const char* ext = mobi.imageExtension(recindex);
    if (!ext) return nullptr;
    const std::string media = std::string("image/") + (strcmp(ext, "jpg") == 0 ? "jpeg" : ext);
    char name[32];
    snprintf(name, sizeof(name), "images/img%05u.%s", recindex, ext);
    if (!mobi.copyImage(recindex, zip, (std::string("OEBPS/") + name).c_str())) {
      failed = true;
      return nullptr;
    }
    images.push_back({recindex, name, media});
    return &images.back();
  }

  void openChapter() {
    chapterBuf.clear();
    chapterBuf +=
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n<head><title>c</title></head>\n<body>\n";
    bodyStart = chapterBuf.size();
    pendingHeadingText.clear();
    inHeading = false;
    openTags.clear();
  }

  void closeAllTags() {
    while (!openTags.empty()) {
      chapterBuf += "</" + openTags.back() + ">";
      openTags.pop_back();
    }
  }

  bool flushChapter() {
    if (chapterCount >= 9999) {
      // Never silently drop the tail and then cache it as a good conversion.
      failed = true;
      return false;
    }
    closeAllTags();
    chapterBuf += "\n</body>\n</html>\n";
    char name[40];
    snprintf(name, sizeof(name), "OEBPS/chapter%04d.xhtml", chapterCount);
    if (!zip.addFile(name, (const uint8_t*)chapterBuf.data(), chapterBuf.size())) {
      failed = true;
      return false;
    }
    chapterTitles.push_back(pendingHeadingText);
    chapterCount++;
    openChapter();
    vTaskDelay(1);  // yield: keep the watchdog + render task happy on big books
    return true;
  }

  // Chapter has real content beyond the skeleton?
  bool chapterHasContent() const { return chapterBuf.size() > bodyStart; }

  // Split mid-flow when no block boundary has appeared: close the open tags,
  // flush, then re-open the same tags in the fresh chapter so formatting and
  // nesting survive the cut.
  void forceSplit() {
    std::vector<std::string> saved = openTags;
    flushChapter();
    for (const auto& t : saved) {
      chapterBuf += "<" + t + ">";
      openTags.push_back(t);
    }
  }
};

// Parses one tag starting at html[i] == '<'. Returns index past '>'.
// The tokenizer looks ahead up to 16 bytes for entities. Keep that overlap so
// quotes, comment terminators and character references may cross PDB records.
class TextCursor {
 public:
  explicit TextCursor(MobiParser& book) : book(book), bytes(book.textBlockSize() + overlap) {}
  char operator[](size_t pos) {
    while (pos >= end && !failed) {
      size_t keep = std::min(end - start, overlap);
      memmove(bytes.data(), bytes.data() + (end - start - keep), keep);
      start = end - keep;
      size_t received = 0;
      if (!book.nextTextRecord(bytes.data() + keep, book.textBlockSize(), received)) { failed = true; break; }
      end += received;
    }
    return failed ? 0 : static_cast<char>(bytes[pos - start]);
  }
  bool failed = false;
 private:
  static constexpr size_t overlap = 24;
  MobiParser& book;
  std::vector<uint8_t> bytes;
  size_t start = 0, end = 0;
};

size_t parseTag(TextCursor& html, size_t len, size_t i, std::string& name, std::vector<Attr>& attrs, bool& closing,
                bool& selfClose) {
  name.clear();
  attrs.clear();
  closing = false;
  selfClose = false;
  i++;  // past '<'
  if (i < len && html[i] == '/') {
    closing = true;
    i++;
  }
  while (i < len && (isalnum((unsigned char)html[i]) || html[i] == ':' || html[i] == '-')) {
    if (name.size() < MAX_TAG_NAME) name += (char)tolower((unsigned char)html[i]);
    i++;
  }
  // Attributes
  while (i < len && html[i] != '>') {
    if (html[i] == '/') {
      // '/' inside a tag: '/>' closes it, a stray '/' (e.g. "<hr / >", a URL in
      // a comment) must still advance or the loop spins forever.
      if (i + 1 < len && html[i + 1] == '>') selfClose = true;
      i++;
      continue;
    }
    if (isspace((unsigned char)html[i])) {
      i++;
      continue;
    }
    Attr a;
    while (i < len && html[i] != '=' && html[i] != '>' && html[i] != '/' && !isspace((unsigned char)html[i])) {
      if (a.name.size() < MAX_ATTR_NAME) a.name += (char)tolower((unsigned char)html[i]);
      i++;
    }
    if (a.name.empty() && i < len && html[i] != '=' && html[i] != '>') {
      i++;  // junk char — must advance or we spin forever
      continue;
    }
    while (i < len && isspace((unsigned char)html[i])) i++;
    if (i < len && html[i] == '=') {
      i++;
      while (i < len && isspace((unsigned char)html[i])) i++;
      if (i < len && (html[i] == '"' || html[i] == '\'')) {
        const char q = html[i++];
        // An unterminated quote would otherwise copy the rest of the book into
        // this string; only the first MAX_ATTR_VALUE bytes are ever used.
        while (i < len && html[i] != q) {
          if (a.value.size() < MAX_ATTR_VALUE) a.value += html[i];
          i++;
        }
        if (i < len) i++;
      } else {
        while (i < len && html[i] != '>' && !isspace((unsigned char)html[i])) {
          if (a.value.size() < MAX_ATTR_VALUE) a.value += html[i];
          i++;
        }
      }
    }
    if (!a.name.empty()) attrs.push_back(std::move(a));
  }
  return i < len ? i + 1 : len;
}

bool skipDeclaration(TextCursor& html, size_t len, size_t& i) {
  if (i + 1 >= len || (html[i+1] != '!' && html[i+1] != '?')) return false;
  if (i + 3 < len && html[i+1] == '!' && html[i+2] == '-' && html[i+3] == '-') {
    i += 4;
    while (i + 2 < len && !(html[i] == '-' && html[i+1] == '-' && html[i+2] == '>')) ++i;
    i = std::min(i + 3, len);
  } else {
    while (i < len && html[i] != '>') ++i;
    if (i < len) ++i;
  }
  return true;
}

uint16_t imageIndex(const std::vector<Attr>& attrs) {
  for (const auto& attr : attrs) {
    if (attr.name != "src" && attr.name != "recindex") continue;
    const auto index = strtoul(attr.value.c_str(), nullptr, 10);
    if (index && index <= UINT16_MAX) return uint16_t(index);
  }
  return 0;
}

void emitAttrValue(std::string& out, const std::string& v) {
  for (char c : v) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '"': out += "&quot;"; break;
      default: out += c;
    }
  }
}

}  // namespace

bool MobiToEpub::extractCover(fs::FS& storage, const char* path, fs::File& output) {
  MobiParser mobi(path);
  if (!mobi.load(storage) || !mobi.hasImageRecords()) return false;
  const auto cover = mobi.coverRecindex();
  if (cover > 0 && cover <= UINT16_MAX && mobi.imageExtension(cover)) return mobi.copyImage(cover, output);

  TextCursor html(mobi);
  const size_t len = mobi.rawTextLength();
  std::string tag;
  std::vector<Attr> attrs;
  for (size_t i = 0; i < len && !html.failed;) {
    if (html[i] != '<') { ++i; continue; }
    if (skipDeclaration(html, len, i)) continue;
    bool closing, selfClose;
    i = parseTag(html, len, i, tag, attrs, closing, selfClose);
    if (!closing && tag == "img") {
      const uint16_t index = imageIndex(attrs);
      if (index && mobi.imageExtension(index)) return mobi.copyImage(index, output);
    }
  }
  return false;
}

bool MobiToEpub::convert(fs::FS& storage, const std::string& mobiPath, const char* epubPath, std::string& error) {
  auto setError = [&](const std::string& e) {
    error = e;
    LOG_ERR("MOBI", "%s", e.c_str());
  };

  MobiParser mobi(mobiPath);
  if (!mobi.load(storage)) {
    setError(mobi.errorString());
    return false;
  }

  LOG_INF("MOBI", "converting %s (text %lu bytes)", mobiPath.c_str(), (unsigned long)mobi.rawTextLength());

  const size_t len = mobi.rawTextLength();
  if (!len) { setError("book text missing"); return false; }
  TextCursor html(mobi);
  EpubBuilder b(mobi);
  if (!b.zip.begin(storage, epubPath)) {
    setError("cannot write EPUB");
    return false;
  }
  // EPUB structural entries. mimetype MUST be first + stored (it is: all
  // entries are stored).
  static const char MIMETYPE[] = "application/epub+zip";
  static const char CONTAINER[] =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
      "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>"
      "</rootfiles>\n</container>\n";
  if (!b.zip.addFile("mimetype", (const uint8_t*)MIMETYPE, sizeof(MIMETYPE) - 1) ||
      !b.zip.addFile("META-INF/container.xml", (const uint8_t*)CONTAINER, sizeof(CONTAINER) - 1)) {
    setError("cannot write EPUB");
    return false;
  }

  b.openChapter();
  std::string tagName;
  std::vector<Attr> attrs;

  size_t i = 0;
  while (i < len && !b.failed && !html.failed) {
    const char c = html[i];
    if (b.chapterBuf.size() > CHAPTER_HARD_LIMIT && (!mobi.isUtf8() || (uint8_t(c) & 0xc0) != 0x80)) b.forceSplit();
    if (c == '<') {
      bool closing = false, selfClose = false;
      if (skipDeclaration(html, len, i)) continue;
      i = parseTag(html, len, i, tagName, attrs, closing, selfClose);
      const TagRule* rule = findRule(tagName);
      if (!rule) continue;  // stripped tag, content flows through

      switch (rule->kind) {
        case TagKind::PageBreak:
          if (b.chapterHasContent()) b.flushChapter();
          break;
        case TagKind::Void:
          if (!closing) {
            b.chapterBuf += "<";
            b.chapterBuf += rule->rename ? rule->rename : tagName.c_str();
            b.chapterBuf += "/>";
          }
          break;
        case TagKind::Image: {
          if (closing) break;
          const uint16_t recindex = imageIndex(attrs);
          if (recindex) {
            const auto* im = b.ensureImage((uint16_t)recindex);
            if (!im) {
              LOG_ERR("MOBI", "image recindex %lu unavailable (missing record or non-raster)",
                      (unsigned long)recindex);
            }
            if (im) {
              b.chapterBuf += "<img src=\"";
              b.chapterBuf += im->name;
              b.chapterBuf += "\" alt=\"\"/>";
            }
          }
          break;
        }
        case TagKind::Anchor:
          // Links stripped (filepos targets don't survive conversion); text kept.
          break;
        case TagKind::Inline:
        case TagKind::Block: {
          const char* outName = rule->rename ? rule->rename : tagName.c_str();
          if (!closing) {
            // Oversized chapter: split before opening a new block.
            if (isBlockKind(rule->kind) && b.chapterBuf.size() > CHAPTER_SOFT_LIMIT && b.openTags.empty()) {
              b.flushChapter();
            } else if (b.chapterBuf.size() > CHAPTER_HARD_LIMIT) {
              b.forceSplit();
            }
            // Auto-close a dangling <p> when a new block opens (HTML allows
            // implicit </p>, XHTML doesn't).
            if (isBlockKind(rule->kind) && !b.openTags.empty() && b.openTags.back() == "p" &&
                strcmp(outName, "p") != 0 && strcmp(outName, "span") != 0) {
              b.chapterBuf += "</p>";
              b.openTags.pop_back();
            }
            b.chapterBuf += "<";
            b.chapterBuf += outName;
            // Alignment is the one presentational attr the reader honors.
            for (const auto& a : attrs) {
              if (a.name == "align" &&
                  (a.value == "center" || a.value == "right" || a.value == "left" || a.value == "justify")) {
                b.chapterBuf += " style=\"text-align:";
                emitAttrValue(b.chapterBuf, a.value);
                b.chapterBuf += "\"";
                break;
              }
            }
            b.chapterBuf += ">";
            b.openTags.push_back(outName);
            if (outName[0] == 'h' && outName[1] >= '1' && outName[1] <= '6' && b.pendingHeadingText.empty()) {
              b.inHeading = true;
            }
          } else {
            // Close: unwind to the matching tag if present; ignore stray closers.
            int found = -1;
            for (int k = (int)b.openTags.size() - 1; k >= 0; k--) {
              if (b.openTags[k] == outName) {
                found = k;
                break;
              }
            }
            if (found >= 0) {
              while ((int)b.openTags.size() > found) {
                b.chapterBuf += "</" + b.openTags.back() + ">";
                b.openTags.pop_back();
              }
            }
            if (outName[0] == 'h') b.inHeading = false;
          }
          break;
        }
        case TagKind::Strip:
          break;
      }
      continue;
    }

    // Text content
    if (c == '&') {
      // Entity
      size_t j = i + 1;
      if (j < len && html[j] == '#') {
        j++;
        uint32_t v = 0;
        if (j < len && (html[j] == 'x' || html[j] == 'X')) {
          j++;
          while (j < len && j - i < 16 && isxdigit((unsigned char)html[j])) {
            v = v * 16 + (isdigit((unsigned char)html[j]) ? html[j] - '0' : (tolower((unsigned char)html[j]) - 'a' + 10));
            j++;
          }
        } else {
          while (j < len && j - i < 16 && isdigit((unsigned char)html[j])) v = v * 10 + (html[j++] - '0');
        }
        if (j < len && html[j] == ';') {
          appendTextChar(b.chapterBuf, v ? v : 0xFFFD);
          i = j + 1;
        } else {
          b.chapterBuf += "&amp;";
          i++;
        }
        if (b.inHeading && b.pendingHeadingText.size() < 64) appendUtf8(b.pendingHeadingText, v);
        continue;
      }
      size_t nameLen = 0;
      while (j + nameLen < len && nameLen < 12 && isalnum((unsigned char)html[j + nameLen])) nameLen++;
      if (j + nameLen < len && html[j + nameLen] == ';' && nameLen > 0) {
        char name[13];
        for (size_t k = 0; k < nameLen; ++k) name[k] = html[j+k];
        const int ecp = lookupEntity(name, nameLen);
        if (ecp >= 0) {
          appendTextChar(b.chapterBuf, (uint32_t)ecp);
          if (b.inHeading && b.pendingHeadingText.size() < 64 && ecp >= 32)
            appendUtf8(b.pendingHeadingText, ecp);
        } else {
          b.chapterBuf += "&amp;";
          b.chapterBuf.append(name, nameLen);
          b.chapterBuf += ';';
        }
        i = j + nameLen + 1;
        continue;
      }
      b.chapterBuf += "&amp;";
      i++;
      continue;
    }

    const uint8_t uc = (uint8_t)c;
    if (uc < 0x80) {
      appendTextChar(b.chapterBuf, uc);
      if (b.inHeading && b.pendingHeadingText.size() < 64 && uc >= 32) b.pendingHeadingText += c;
    } else if (mobi.isUtf8()) {
      // Already UTF-8: pass the byte through untouched (ASCII specials were
      // escaped above; continuation bytes are never '<' or '&').
      b.chapterBuf += c;
      if (b.inHeading) {
        if (b.pendingHeadingText.size() >= 64 && (uc & 0xc0) != 0x80) b.inHeading = false;
        else b.pendingHeadingText += c;
      }
    } else {
      // cp1252 -> UTF-8
      const auto cp = uc < 0xA0 ? CP1252_HIGH[uc - 0x80] : uc;
      appendUtf8(b.chapterBuf, cp);
      if (b.inHeading && b.pendingHeadingText.size() < 64) appendUtf8(b.pendingHeadingText, cp);
    }
    i++;
  }

  if (html.failed) { setError(mobi.errorString()); return false; }
  if (b.chapterHasContent() || b.chapterCount == 0) b.flushChapter();
  if (b.failed) {
    setError("EPUB write failed (SD full?)");
    b.zip.abort();  // SdFat must not hold the file open across remove()
    return false;
  }

  // 3) Manifest + spine + TOC.
  std::string opf;
  opf.reserve(4096);
  opf +=
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<package xmlns=\"http://www.idpf.org/2007/opf\" unique-identifier=\"bookid\" version=\"2.0\">\n"
      "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:opf=\"http://www.idpf.org/2007/opf\">\n";
  opf += "<dc:title>";
  {
    opf += metadataToXml(mobi.title(), mobi.isUtf8());
  }
  opf += "</dc:title>\n<dc:creator>";
  {
    opf += metadataToXml(mobi.author(), mobi.isUtf8());
  }
  opf += "</dc:creator>\n<dc:language>en</dc:language>\n<dc:identifier id=\"bookid\">mobi-";
  opf += metadataToXml(mobiPath, true);
  opf += "</dc:identifier>\n";
  // Cover metadata (EXTH 201): reference the cover image if the book has one
  // and it was extracted.
  if (mobi.coverRecindex() > 0) {
    const auto* cover = b.ensureImage((uint16_t)mobi.coverRecindex());
    if (cover) {
      char meta[64];
      snprintf(meta, sizeof(meta), "<meta name=\"cover\" content=\"img%05u\"/>\n", (unsigned)mobi.coverRecindex());
      opf += meta;
    }
  }
  if (b.failed) { setError("EPUB write failed"); return false; }
  opf += "</metadata>\n<manifest>\n";
  opf += "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n";
  for (int c2 = 0; c2 < b.chapterCount; c2++) {
    char line[128];
    snprintf(line, sizeof(line),
             "<item id=\"ch%04d\" href=\"chapter%04d.xhtml\" media-type=\"application/xhtml+xml\"/>\n", c2, c2);
    opf += line;
  }
  for (const auto& im : b.images) {
    opf += "<item id=\"img";
    char n[16];
    snprintf(n, sizeof(n), "%05u", im.recindex);
    opf += n;
    opf += "\" href=\"" + im.name + "\" media-type=\"" + im.media + "\"/>\n";
  }
  opf += "</manifest>\n<spine toc=\"ncx\">\n";
  for (int c2 = 0; c2 < b.chapterCount; c2++) {
    char line[64];
    snprintf(line, sizeof(line), "<itemref idref=\"ch%04d\"/>\n", c2);
    opf += line;
  }
  opf += "</spine>\n</package>\n";
  if (!b.zip.addFile("OEBPS/content.opf", (const uint8_t*)opf.data(), opf.size())) {
    setError("EPUB write failed");
    b.zip.abort();
    return false;
  }

  std::string ncx;
  ncx.reserve(2048);
  ncx +=
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n<head/>\n<docTitle><text>";
  ncx += "book";
  ncx += "</text></docTitle>\n<navMap>\n";
  for (int c2 = 0; c2 < b.chapterCount; c2++) {
    char line[256];
    std::string label = b.chapterTitles[(size_t)c2];
    if (label.empty()) {
      char lbl[32];
      snprintf(lbl, sizeof(lbl), "Chapter %d", c2 + 1);
      label = lbl;
    }
    const std::string esc = metadataToXml(label, true);
    snprintf(line, sizeof(line),
             "<navPoint id=\"n%04d\" playOrder=\"%d\"><navLabel><text>", c2, c2 + 1);
    ncx += line;
    ncx += esc;
    snprintf(line, sizeof(line), "</text></navLabel><content src=\"chapter%04d.xhtml\"/></navPoint>\n", c2);
    ncx += line;
  }
  ncx += "</navMap>\n</ncx>\n";
  if (!b.zip.addFile("OEBPS/toc.ncx", (const uint8_t*)ncx.data(), ncx.size()) || !b.zip.finish()) {
    setError("EPUB write failed");
    b.zip.abort();
    return false;
  }

  LOG_INF("MOBI", "converted: %d chapters, %u images", b.chapterCount, (unsigned)b.images.size());
  return true;
}
