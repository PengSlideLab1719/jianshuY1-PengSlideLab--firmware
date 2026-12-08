#include "PdfImage.h"
#include "ImportPlatform.h"

#include <PngWriter.h>

#include <cstring>
#include <algorithm>
#include <cstdlib>
#include <miniz.h>

using Kind = PdfObj::Kind;

namespace PdfImage {
namespace {

constexpr int MAX_CS_DEPTH = 4;
constexpr uint16_t PALETTE_ENTRIES = 256;  // always full: no index can be out of range

// Which of the unsupported formats has already been reported. Keyed by format,
// not by image, so a 300-page CCITT scan produces one log line, not 300.
enum class Skip : uint8_t { Jpx, Ccitt, Lzw, ChainedDct, Cmyk, Depth, ColorSpace, Mask, Count_ };
bool skipLogged[(size_t)Skip::Count_];

void logOnce(Skip s, const char* what) {
  if (skipLogged[(size_t)s]) return;
  skipLogged[(size_t)s] = true;
  LOG_ERR("PDF", "image: %s", what);
}

enum class CS : uint8_t { Gray, Rgb, Indexed };

struct Layout {
  CS space = CS::Gray;
  int comps = 1;  // source components per pixel
};

int32_t intField(PdfDoc& doc, const PdfObj& d, const char* key, int32_t def) {
  PdfObj store;
  const PdfObj* v = doc.resolve(d.find(key), store);
  return v && v->isNum() ? v->asInt() : def;
}

// Fills `palette` (PALETTE_ENTRIES * 3 bytes) from an /Indexed lookup table.
bool buildPalette(PdfDoc& doc, const PdfObj* lookup, const Layout& base, int32_t hival, uint8_t* palette) {
  if (hival < 0 || hival > 255) return false;
  ByteBuf streamBytes;
  const uint8_t* src = nullptr;
  size_t srcLen = 0;
  if (lookup->kind == Kind::String) {
    src = (const uint8_t*)lookup->str.data();
    srcLen = lookup->str.size();
  } else if (lookup->kind == Kind::Stream) {
    if (!doc.getStreamData(*lookup, streamBytes, 256u * 1024)) return false;
    src = streamBytes.data();
    srcLen = streamBytes.size();
  } else {
    return false;
  }
  const size_t bc = (size_t)base.comps;  // 1 (gray) or 3 (rgb)
  memset(palette, 0, (size_t)PALETTE_ENTRIES * 3);
  for (size_t i = 0; i <= (size_t)hival; i++) {
    if (srcLen / bc <= i) break;  // truncated table: remaining entries stay black
    const uint8_t* e = src + i * bc;
    if (bc == 3) {
      palette[i * 3 + 0] = e[0];
      palette[i * 3 + 1] = e[1];
      palette[i * 3 + 2] = e[2];
    } else {
      palette[i * 3 + 0] = palette[i * 3 + 1] = palette[i * 3 + 2] = e[0];
    }
  }
  return true;
}

// Classifies a colour space object into the three PNG shapes we can emit.
// Recurses for /ICCBased alternates, /Indexed bases and names that resolve
// through the resource dict's /ColorSpace map.
bool classify(PdfDoc& doc, const PdfObj* cs, const PdfObj* res, int depth, Layout& out, uint8_t* palette) {
  if (!cs || depth > MAX_CS_DEPTH) return false;

  if (cs->kind == Kind::Name) {
    const std::string& n = cs->str;
    if (n == "DeviceGray" || n == "G" || n == "CalGray") {
      out = {CS::Gray, 1};
      return true;
    }
    if (n == "DeviceRGB" || n == "RGB" || n == "CalRGB") {
      out = {CS::Rgb, 3};
      return true;
    }
    if (n == "DeviceCMYK" || n == "CMYK") {
      logOnce(Skip::Cmyk, "/DeviceCMYK not supported, skipped");
      return false;
    }
    // A resource-dict colour space name (/CS0 -> [/ICCBased 12 0 R] etc).
    if (!res) return false;
    PdfObj mapStore, entryStore;
    const PdfObj* map = doc.resolve(res->find("ColorSpace"), mapStore);
    if (!map || !map->isDict()) return false;
    const PdfObj* entry = doc.resolve(map->find(n.c_str()), entryStore);
    if (!entry) return false;
    return classify(doc, entry, res, depth + 1, out, palette);
  }

  if (cs->kind != Kind::Array || cs->arr.empty()) return false;
  PdfObj famStore;
  const PdfObj* fam = doc.resolve(&cs->arr[0], famStore);
  if (!fam || fam->kind != Kind::Name) return false;
  const std::string family = fam->str;  // copied: famStore is reused below

  if (cs->arr.size() == 1) {  // [/DeviceGray] and friends
    PdfObj wrap;
    wrap.kind = Kind::Name;
    wrap.str = family;
    return classify(doc, &wrap, res, depth + 1, out, palette);
  }

  if (family == "ICCBased") {
    PdfObj store;
    const PdfObj* stm = doc.resolve(&cs->arr[1], store);
    if (!stm || !stm->isDict()) return false;
    const int32_t n = intField(doc, *stm, "N", 0);
    if (n == 1) {
      out = {CS::Gray, 1};
      return true;
    }
    if (n == 3) {
      out = {CS::Rgb, 3};
      return true;
    }
    if (n == 4) logOnce(Skip::Cmyk, "/ICCBased 4-component (CMYK) not supported, skipped");
    return false;
  }

  if (family == "Indexed" || family == "I") {
    if (cs->arr.size() < 4 || !palette) return false;
    PdfObj baseStore;
    const PdfObj* base = doc.resolve(&cs->arr[1], baseStore);
    Layout baseLay;
    if (!classify(doc, base, res, depth + 1, baseLay, nullptr)) return false;
    if (baseLay.space == CS::Indexed) return false;  // /Indexed of /Indexed: nonsense
    PdfObj hiStore, lutStore;
    const PdfObj* hi = doc.resolve(&cs->arr[2], hiStore);
    const PdfObj* lut = doc.resolve(&cs->arr[3], lutStore);
    if (!hi || !hi->isNum() || !lut) return false;
    if (!buildPalette(doc, lut, baseLay, hi->asInt(), palette)) return false;
    out = {CS::Indexed, 1};
    return true;
  }

  if (family == "DeviceGray" || family == "CalGray") {
    out = {CS::Gray, 1};
    return true;
  }
  if (family == "DeviceRGB" || family == "CalRGB") {
    out = {CS::Rgb, 3};
    return true;
  }
  if (family == "DeviceCMYK") {
    logOnce(Skip::Cmyk, "/DeviceCMYK not supported, skipped");
    return false;
  }
  logOnce(Skip::ColorSpace, "colour space not supported (Lab/Separation/DeviceN/Pattern), skipped");
  return false;
}

// Collects the /Filter chain names (PdfDoc supports at most 4 stages).
int collectFilters(PdfDoc& doc, const PdfObj& img, std::string names[4]) {
  PdfObj store;
  const PdfObj* f = doc.resolve(img.find("Filter"), store);
  if (!f) return 0;
  if (f->kind == Kind::Name) {
    names[0] = f->str;
    return 1;
  }
  if (f->kind != Kind::Array) return 0;
  int n = 0;
  for (const auto& el : f->arr) {
    if (n >= 4) break;
    PdfObj es;  // separate storage, so `store` (and therefore `f`) stays valid
    const PdfObj* nm = doc.resolve(&el, es);
    if (!nm || nm->kind != Kind::Name) return 0;  // unreadable chain: treat as raw
    names[n++] = nm->str;
  }
  return n;
}

bool isDct(const std::string& n) { return n == "DCTDecode" || n == "DCT"; }

// Read only enough compressed input to produce the next scanline. The PDF
// parser may seek elsewhere between image lookups, so each refill uses its offset.
class ScanReader {
 public:
  ScanReader(PdfDoc& doc, const PdfObj& img) : doc(doc), img(img) {}
  bool start(bool flate) {
    if (!flate) return true;
    input = makeUniqueNoThrow<uint8_t[]>(blockSize);
    compressed = input && mz_inflateInit(&stream) == MZ_OK;
    return compressed;
  }
  ~ScanReader() { if (compressed) mz_inflateEnd(&stream); }
  bool read(uint8_t* dst, size_t len) {
    if (!compressed) {
      if (!doc.readStreamPart(img, pos, dst, len)) return false;
      pos += len;
      return true;
    }
    stream.next_out = dst;
    stream.avail_out = len;
    while (stream.avail_out) {
      if (!stream.avail_in && pos < img.streamLen) {
        size_t count = std::min<size_t>(blockSize, img.streamLen - pos);
        if (!doc.readStreamPart(img, pos, input.get(), count)) return false;
        pos += count;
        stream.next_in = input.get();
        stream.avail_in = count;
      }
      int status = mz_inflate(&stream, MZ_NO_FLUSH);
      if (status == MZ_STREAM_END) return !stream.avail_out;
      if (status != MZ_OK) return false;
    }
    return true;
  }
 private:
  static constexpr size_t blockSize = 16384;
  PdfDoc& doc;
  const PdfObj& img;
  uint32_t pos = 0;
  bool compressed = false;
  mz_stream stream{};
  std::unique_ptr<uint8_t[]> input;
};

bool unfilter(uint8_t* row, const uint8_t* prev, size_t len, size_t step, int filter) {
  if (!filter) return true;
  if (filter > 4) return false;
  for (size_t i = 0; i < len; ++i) {
    int left = i >= step ? row[i-step] : 0, up = prev[i], ul = i >= step ? prev[i-step] : 0;
    if (filter == 1) row[i] += left;
    else if (filter == 2) row[i] += up;
    else if (filter == 3) row[i] += (left + up) / 2;
    else {
      int a = abs(up-ul), b = abs(left-ul), c = abs(left+up-2*ul);
      row[i] += a <= b && a <= c ? left : (b <= c ? up : ul);
    }
  }
  return true;
}

uint8_t sample(const uint8_t* row, unsigned i, unsigned bits) {
  if (bits == 8) return row[i];
  unsigned bit = i * bits;
  return (row[bit/8] >> (8 - bits - bit%8)) & ((1u << bits) - 1);
}

}  // namespace

void resetSkipLog() { memset(skipLogged, 0, sizeof(skipLogged)); }

bool decode(PdfDoc& doc, const PdfObj& img, const PdfObj* res, Decoded& out, bool describeOnly) {
  out.jpeg = false;
  out.png.clear();
  out.width = out.height = 0;
  if (img.kind != Kind::Stream) return false;

  const int32_t wI = intField(doc, img, "Width", 0);
  const int32_t hI = intField(doc, img, "Height", 0);
  if (wI <= 0 || hI <= 0 || wI > 65535 || hI > 65535) return false;
  const uint64_t w = (uint64_t)wI;
  const uint64_t h = (uint64_t)hI;
  std::string filters[4];
  const int nf = collectFilters(doc, img, filters);

  // JPEG: the encoded stream *is* the wanted output. Only when DCTDecode is the
  // whole chain — behind an ASCII85/Flate stage we would have to decode it.
  if (nf >= 1 && isDct(filters[nf - 1])) {
    if (nf > 1) {
      logOnce(Skip::ChainedDct, "/DCTDecode behind another filter not supported, skipped");
      return false;
    }
    uint8_t header[2];
    if (!doc.readStreamPart(img, 0, header, 2) || header[0] != 0xff || header[1] != 0xd8) return false;
    out.jpeg = true;
    out.width = (uint32_t)w;
    out.height = (uint32_t)h;
    return true;
  }
  for (int i = 0; i < nf; i++) {
    if (filters[i] == "JPXDecode") {
      logOnce(Skip::Jpx, "/JPXDecode (JPEG 2000) not supported, skipped");
      return false;
    }
    if (filters[i] == "CCITTFaxDecode" || filters[i] == "CCF") {
      logOnce(Skip::Ccitt, "/CCITTFaxDecode not supported, skipped");
      return false;
    }
    if (filters[i] == "LZWDecode" || filters[i] == "LZW") {
      logOnce(Skip::Lzw, "/LZWDecode not supported, skipped");
      return false;
    }
    if (isDct(filters[i])) {
      logOnce(Skip::ChainedDct, "/DCTDecode behind another filter not supported, skipped");
      return false;
    }
  }

  // Raster path: raw samples (no filter, Flate, RunLength or ASCIIHex) -> PNG.
  bool imageMask = false;
  {
    PdfObj store;
    const PdfObj* m = doc.resolve(img.find("ImageMask"), store);
    if (m && m->kind == Kind::Bool) imageMask = m->boolVal;
  }
  const int32_t bpc = imageMask ? 1 : intField(doc, img, "BitsPerComponent", 8);
  if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8) {
    logOnce(Skip::Depth, "/BitsPerComponent other than 1/2/4/8 not supported, skipped");
    return false;
  }

  // 768 bytes: too big for the stack budget, and only /Indexed needs it.
  std::unique_ptr<uint8_t[]> palette;
  Layout lay{CS::Gray, 1};
  if (imageMask) {
    // A stencil mask paints where the sample is 0, so it rasterises exactly as
    // a 1-bit greyscale image: 0 -> black, 1 -> white (unpainted paper).
    lay = {CS::Gray, 1};
  } else {
    palette = makeUniqueNoThrow<uint8_t[]>((size_t)PALETTE_ENTRIES * 3);
    if (!palette) {
      LOG_ERR("PDF", "OOM: image palette");
      return false;
    }
    PdfObj csStore;
    const PdfObj* cs = doc.resolve(img.find("ColorSpace"), csStore);
    if (!cs || cs->kind == Kind::Null) {
      lay = {CS::Gray, 1};  // absent /ColorSpace: assume grey rather than drop
    } else if (!classify(doc, cs, res, 0, lay, palette.get())) {
      return false;  // classify() logged the reason
    }
    if (lay.space != CS::Indexed) palette.reset();
  }

  if (img.find("SMask") || img.find("Mask")) {
    logOnce(Skip::Mask, "/SMask or /Mask transparency ignored, image drawn opaque");
  }

  const size_t rowBytes = (w * lay.comps * bpc + 7) / 8;
  const bool flate = nf == 1 && (filters[0] == "FlateDecode" || filters[0] == "Fl");
  ScanReader reader(doc, img);
  ByteBuf other;
  const bool streamed = nf == 0 || flate;
  int predictor = 1;
  if (streamed) {
    if (!reader.start(flate)) return false;
    PdfObj holder, first;
    auto* dp = doc.resolve(img.find("DecodeParms") ? img.find("DecodeParms") : img.find("DP"), holder);
    if (dp && dp->kind == Kind::Array && !dp->arr.empty()) dp = doc.resolve(&dp->arr[0], first);
    if (flate && dp && dp->isDict()) {
      predictor = intField(doc, *dp, "Predictor", 1);
      if (predictor != 1 && (intField(doc, *dp, "Colors", 1) != lay.comps ||
          intField(doc, *dp, "Columns", 1) != wI || intField(doc, *dp, "BitsPerComponent", 8) != bpc)) return false;
      if (predictor != 1 && predictor != 2 && (predictor < 10 || predictor > 15)) return false;
    }
  } else {
    // Less common filter chains share the bounded, general-purpose stream decoder.
    if (rowBytes * h > 512 * 1024 || !doc.getStreamData(img, other, 512 * 1024) || other.size() < rowBytes * h)
      return false;
  }
  PdfObj decodeStore;
  const auto* decode = doc.resolve(img.find("Decode"), decodeStore);
  const bool invert = lay.space != CS::Indexed && decode && decode->kind == Kind::Array && decode->arr.size() >= 2 &&
                      decode->arr[0].num > decode->arr[1].num;
  if (describeOnly) { out.width = w; out.height = h; return true; }
  // Fit the panel without upscaling. Average the source pixels covered by each
  // output pixel so that thin text strokes on a high-resolution scan survive.
  uint32_t dw = std::min<uint32_t>(568, w), dh = std::min<uint32_t>(758, h);
  if (dw * h > dh * w) dw = std::max<uint32_t>(1, dh * w / h);
  else dh = std::max<uint32_t>(1, dw * h / w);
  std::vector<uint8_t> row(rowBytes + 1), prev(rowBytes), gray((dw + 1) * dh);
  std::vector<uint32_t> edges(dw + 1);
  std::vector<uint64_t> sums(dw);
  for (unsigned x = 0; x <= dw; ++x) edges[x] = uint64_t(x) * w / dw;
  const unsigned mask = (1u << bpc) - 1;
  unsigned sy = 0;
  for (unsigned y = 0; y < dh; ++y) {
    std::fill(sums.begin(), sums.end(), 0);
    const unsigned startY = sy, endY = uint64_t(y+1) * h / dh;
    for (; sy < endY; ++sy) {
      uint8_t* pixels = row.data() + (predictor >= 10 ? 1 : 0);
      if (streamed) {
        if (!reader.read(row.data(), rowBytes + (predictor >= 10))) return false;
        if (predictor >= 10) {
          if (!unfilter(pixels, prev.data(), rowBytes, (lay.comps * bpc + 7) / 8, row[0])) return false;
          memcpy(prev.data(), pixels, rowBytes);
        } else if (predictor == 2) {
          for (unsigned i = lay.comps; i < w * lay.comps; ++i) {
            if (bpc == 8) pixels[i] += pixels[i-lay.comps];
            else {
              unsigned shift = 8 - bpc - (i * bpc) % 8;
              auto& byte = pixels[i * bpc / 8];
              unsigned value = (sample(pixels, i, bpc) + sample(pixels, i-lay.comps, bpc)) & mask;
              byte = (byte & ~(mask << shift)) | (value << shift);
            }
          }
        }
      } else pixels = other.data() + size_t(sy) * rowBytes;
      for (unsigned x = 0; x < dw; ++x) {
        uint32_t sum = 0;
        const unsigned left = edges[x], right = edges[x+1];
        if (lay.space == CS::Gray && bpc == 8) {
          for (unsigned sx = left; sx < right; ++sx) sum += pixels[sx];
        } else if (lay.space == CS::Rgb && bpc == 8) {
          const uint8_t* rgb = pixels + 3 * left;
          for (unsigned sx = left; sx < right; ++sx, rgb += 3)
            sum += (77*rgb[0] + 150*rgb[1] + 29*rgb[2] + 128) >> 8;
        } else {
          for (unsigned sx = left; sx < right; ++sx) {
            if (lay.space == CS::Gray) sum += sample(pixels, sx, bpc) * 255 / mask;
            else {
              unsigned r, g, b;
              if (lay.space == CS::Indexed) {
                auto rgb = palette.get() + 3 * sample(pixels, sx, bpc);
                r = rgb[0]; g = rgb[1]; b = rgb[2];
              } else {
                r = sample(pixels, 3*sx, bpc) * 255 / mask;
                g = sample(pixels, 3*sx+1, bpc) * 255 / mask;
                b = sample(pixels, 3*sx+2, bpc) * 255 / mask;
              }
              sum += (77*r + 150*g + 29*b + 128) >> 8;
            }
          }
        }
        sums[x] += sum;
      }
      if ((sy & 63) == 63) vTaskDelay(1);
    }
    for (unsigned x = 0; x < dw; ++x) {
      uint32_t area = (edges[x+1] - edges[x]) * (endY - startY);
      uint8_t value = (sums[x] + area/2) / area;
      gray[y*(dw+1)+1+x] = invert ? 255-value : value;
    }
  }
  out.width = dw;
  out.height = dh;
  return png::encodeGrayRows(gray, dw, dh, out.png);
}

}  // namespace PdfImage
