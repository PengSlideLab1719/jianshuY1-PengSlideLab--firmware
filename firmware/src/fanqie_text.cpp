#include "fanqie_text.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {
// Glyph map for the public reader font dc027189e0ba4cd, from
// fanqie.koplugin/fanqie/content.lua (GPL-3.0-only; see THIRD_PARTY.md).
constexpr uint16_t ReaderGlyphs[] = {
    0x0044, 0x5728, 0x4E3B, 0x7279, 0x5BB6, 0x519B, 0x7136, 0x8868, 0x573A, 0x0034, 0x8981, 0x53EA, 0x0076, 0x548C,
    0x003F, 0x0036, 0x522B, 0x8FD8, 0x0067, 0x73B0, 0x513F, 0x5C81, 0x003F, 0x003F, 0x6B64, 0x8C61, 0x6708, 0x0033,
    0x51FA, 0x6218, 0x5DE5, 0x76F8, 0x006F, 0x7537, 0x76F4, 0x5931, 0x4E16, 0x0046, 0x90FD, 0x5E73, 0x6587, 0x4EC0,
    0x0056, 0x004F, 0x5C06, 0x771F, 0x0054, 0x90A3, 0x5F53, 0x003F, 0x4F1A, 0x7ACB, 0x4E9B, 0x0075, 0x662F, 0x5341,
    0x5F20, 0x5B66, 0x6C14, 0x5927, 0x7231, 0x4E24, 0x547D, 0x5168, 0x540E, 0x4E1C, 0x6027, 0x901A, 0x88AB, 0x0031,
    0x5B83, 0x4E50, 0x63A5, 0x800C, 0x611F, 0x8F66, 0x5C71, 0x516C, 0x4E86, 0x5E38, 0x4EE5, 0x4F55, 0x53EF, 0x8BDD,
    0x5148, 0x0070, 0x0069, 0x53EB, 0x8F7B, 0x004D, 0x58EB, 0x0077, 0x7740, 0x53D8, 0x5C14, 0x5FEB, 0x006C, 0x4E2A,
    0x8BF4, 0x5C11, 0x8272, 0x91CC, 0x5B89, 0x82B1, 0x8FDC, 0x0037, 0x96BE, 0x5E08, 0x653E, 0x0074, 0x62A5, 0x8BA4,
    0x9762, 0x9053, 0x0053, 0x003F, 0x514B, 0x5730, 0x5EA6, 0x0049, 0x597D, 0x673A, 0x0055, 0x6C11, 0x5199, 0x628A,
    0x4E07, 0x540C, 0x6C34, 0x65B0, 0x6CA1, 0x4E66, 0x7535, 0x5403, 0x50CF, 0x65AF, 0x0035, 0x4E3A, 0x0079, 0x767D,
    0x51E0, 0x65E5, 0x6559, 0x770B, 0x4F46, 0x7B2C, 0x52A0, 0x5019, 0x4F5C, 0x4E0A, 0x62C9, 0x4F4F, 0x6709, 0x6CD5,
    0x0072, 0x4E8B, 0x5E94, 0x4F4D, 0x5229, 0x4F60, 0x58F0, 0x8EAB, 0x56FD, 0x95EE, 0x9A6C, 0x5973, 0x4ED6, 0x0059,
    0x6BD4, 0x7236, 0x0078, 0x0041, 0x0048, 0x004E, 0x0073, 0x0058, 0x8FB9, 0x7F8E, 0x5BF9, 0x6240, 0x91D1, 0x6D3B,
    0x56DE, 0x610F, 0x5230, 0x007A, 0x4ECE, 0x006A, 0x77E5, 0x53C8, 0x5185, 0x56E0, 0x70B9, 0x0051, 0x4E09, 0x5B9A,
    0x0038, 0x0052, 0x0062, 0x6B63, 0x6216, 0x592B, 0x5411, 0x5FB7, 0x542C, 0x66F4, 0x003F, 0x5F97, 0x544A, 0x5E76,
    0x672C, 0x0071, 0x8FC7, 0x8BB0, 0x004C, 0x8BA9, 0x6253, 0x0066, 0x4EBA, 0x5C31, 0x8005, 0x53BB, 0x539F, 0x6EE1,
    0x4F53, 0x505A, 0x7ECF, 0x004B, 0x8D70, 0x5982, 0x5B69, 0x0063, 0x0047, 0x7ED9, 0x4F7F, 0x7269, 0x003F, 0x6700,
    0x7B11, 0x90E8, 0x003F, 0x5458, 0x7B49, 0x53D7, 0x006B, 0x884C, 0x4E00, 0x6761, 0x679C, 0x52A8, 0x5149, 0x95E8,
    0x5934, 0x89C1, 0x5F80, 0x81EA, 0x89E3, 0x6210, 0x5904, 0x5929, 0x80FD, 0x4E8E, 0x540D, 0x5176, 0x53D1, 0x603B,
    0x6BCD, 0x7684, 0x6B7B, 0x624B, 0x5165, 0x8DEF, 0x8FDB, 0x5FC3, 0x6765, 0x0068, 0x65F6, 0x529B, 0x591A, 0x5F00,
    0x5DF2, 0x8BB8, 0x0064, 0x81F3, 0x7531, 0x5F88, 0x754C, 0x006E, 0x5C0F, 0x4E0E, 0x005A, 0x60F3, 0x4EE3, 0x4E48,
    0x5206, 0x751F, 0x53E3, 0x518D, 0x5988, 0x671B, 0x6B21, 0x897F, 0x98CE, 0x79CD, 0x5E26, 0x004A, 0x003F, 0x5B9E,
    0x60C5, 0x624D, 0x8FD9, 0x003F, 0x0045, 0x6211, 0x795E, 0x683C, 0x957F, 0x89C9, 0x95F4, 0x5E74, 0x773C, 0x65E0,
    0x4E0D, 0x4EB2, 0x5173, 0x7ED3, 0x0030, 0x53CB, 0x4FE1, 0x4E0B, 0x5374, 0x91CD, 0x5DF1, 0x8001, 0x0032, 0x97F3,
    0x5B57, 0x006D, 0x5462, 0x660E, 0x4E4B, 0x524D, 0x9AD8, 0x0050, 0x0042, 0x76EE, 0x592A, 0x0065, 0x0039, 0x8D77,
    0x7A1C, 0x5979, 0x4E5F, 0x0057, 0x7528, 0x65B9, 0x5B50, 0x82F1, 0x6BCF, 0x7406, 0x4FBF, 0x56DB, 0x6570, 0x671F,
    0x4E2D, 0x0043, 0x5916, 0x6837, 0x0061, 0x6D77, 0x4EEC, 0x4EFB,
};

void appendUtf8(std::string& text, uint32_t code) {
    if (code >= 0x10000) {
        text += char(0xf0 | (code >> 18));
        text += char(0x80 | ((code >> 12) & 0x3f));
    } else if (code >= 0x800) text += char(0xe0 | (code >> 12));
    if (code >= 0x800) text += char(0x80 | ((code >> 6) & 0x3f));
    else if (code >= 0x80) text += char(0xc0 | (code >> 6));
    text += char(code < 0x80 ? code : 0x80 | (code & 0x3f));
}

uint32_t readEntity(const char*& p) {
    struct Named { const char* name; char value; };
    constexpr Named named[] = {{"amp;", '&'}, {"lt;", '<'}, {"gt;", '>'},
        {"quot;", '"'}, {"apos;", '\''}, {"nbsp;", ' '}};
    for (const auto& entry : named) {
        const size_t size = strlen(entry.name);
        if (strncmp(p + 1, entry.name, size) == 0) { p += size + 1; return entry.value; }
    }
    if (p[1] == '#') {
        const bool hex = p[2] == 'x' || p[2] == 'X';
        const char* start = p + (hex ? 3 : 2);
        char* end;
        const auto code = strtoul(start, &end, hex ? 16 : 10);
        if (end != start && *end == ';' && code && code <= 0x10ffff) { p = end + 1; return code; }
    }
    ++p;
    return '&';
}
bool fanqieChapterText(const char* html, bool knownReaderFont, std::string& text) {
    text.clear();
    bool paragraph = false;
    for (const char* p = html; *p;) {
        if (*p == '<') {
            const char* end = strchr(p, '>');
            if (!end) return false;
            if (p[1] == 'p' && (p[2] == ' ' || p[2] == '>')) paragraph = true;
            // Some published books omit the final </p> before closing the section of footnotes.
            else if (strncmp(p, "</p>", 4) == 0 || (paragraph &&
                     (strncmp(p, "</section>", 10) == 0 || strncmp(p, "</body>", 7) == 0))) {
                paragraph = false;
                if (!text.empty() && text.back() != '\n') text += "\n\n";
            } else if (paragraph && strncmp(p, "<br", 3) == 0) text += '\n';
            p = end + 1;
        } else if (!paragraph) ++p;
        else {
            auto code = uint32_t(static_cast<unsigned char>(*p));
            if (code == '&') code = readEntity(p);
            else {
                ++p;
                if (code >= 0x80) {
                    const int extra = code < 0xe0 ? 1 : code < 0xf0 ? 2 : 3;
                    code &= 0x7f >> (extra + 1);
                    for (int i = 0; i < extra; ++i) {
                        if ((static_cast<unsigned char>(*p) & 0xc0) != 0x80) return false;
                        code = (code << 6) | (static_cast<unsigned char>(*p++) & 0x3f);
                    }
                }
            }
            if (code >= 0xe000 && code <= 0xf8ff) {
                if (!knownReaderFont || code < 0xe3e8 || code - 0xe3e8 >= sizeof(ReaderGlyphs) / sizeof(*ReaderGlyphs))
                    return false;
                code = ReaderGlyphs[code - 0xe3e8];
                if (code == '?') return false;
            }
            appendUtf8(text, code);
        }
    }
    return !paragraph && text.find_first_not_of(" \r\n\t") != std::string::npos;
}
}


FanqieTextResult parseFanqieAppContent(const char* html, std::string& text) {
    text.clear();
    if (fanqieChapterText(html, true, text)) return FanqieTextResult::Ok;
    text.clear();
    return FanqieTextResult::UnsupportedFormat;
}

FanqieTextResult parseFanqieReader(const char* html, const char* bookId, const char* chapterId,
                                  std::string& text, ArduinoJson::Allocator* memory) {
    text.clear();
    constexpr char marker[] = "window.__INITIAL_STATE__=";
    const char* state = strstr(html, marker);
    if (!state) return FanqieTextResult::Unavailable;
    JsonDocument json;
    if (memory) json = JsonDocument(memory);
    JsonDocument filter;
    auto fields = filter["reader"]["chapterData"].to<JsonObject>();
    fields["itemId"] = true;
    fields["bookId"] = true;
    fields["content"] = true;
    fields["isChapterLock"] = true;
    fields["needPay"] = true;
    if (deserializeJson(json, state + sizeof(marker) - 1,
            DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(30)))
        return FanqieTextResult::Unavailable;
    const auto data = json["reader"]["chapterData"].as<JsonObjectConst>();
    if (data.isNull()) return FanqieTextResult::Unavailable;
    if (data["bookId"] != bookId || data["itemId"] != chapterId) return FanqieTextResult::WrongChapter;
    const bool knownReaderFont = strstr(html, "dc027189e0ba4cd.");
    if (data["isChapterLock"] == true || (data["needPay"] | 0) != 0 || strstr(html, "class=\"muye-to-vip\"")) {
        // A locked page may show an excerpt. Only use the paragraphs rendered on that page.
        constexpr char start[] = "<div class=\"muye-reader-content noselect\">";
        const char* body = strstr(html, start);
        if (!body) return FanqieTextResult::PreviewUnavailable;
        body += sizeof(start) - 1;
        const char* end = strstr(body, "</div>");
        const char* nested = strstr(body, "<div");
        if (nested && end && nested < end) end = nested;
        if (end && fanqieChapterText(std::string(body, end).c_str(), knownReaderFont, text))
            return FanqieTextResult::Preview;
        text.clear();
        return FanqieTextResult::PreviewUnavailable;
    }
    if (data["isChapterLock"] != false) return FanqieTextResult::Unavailable;
    if (fanqieChapterText(data["content"] | "", knownReaderFont, text)) return FanqieTextResult::Ok;
    text.clear();
    return FanqieTextResult::UnsupportedFormat;
}
