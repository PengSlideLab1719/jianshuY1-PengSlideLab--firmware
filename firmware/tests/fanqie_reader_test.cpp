#include "fanqie_text.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>

int main(int argc, char** argv) {
    std::string text;
    const char html[] = R"(<style>url(dc027189e0ba4cd.otf)</style><script>window.__INITIAL_STATE__={"reader":{"chapterData":{"bookId":"71","itemId":"72","isChapterLock":false,"needPay":0,"content":"<p>\ue425 &amp; &#x1f600;</p><p>End.</p>"}}};</script>)";
    assert(parseFanqieReader(html, "71", "72", text) == FanqieTextResult::Ok);
    assert(text == u8"\u4e24 & \U0001F600\n\nEnd.\n\n");
    assert(parseFanqieReader(html, "71", "73", text) == FanqieTextResult::WrongChapter);
    const std::string preview = std::string(html) +
        R"(<div class="muye-reader-content noselect"><p>Public excerpt.</p><div class="muye-to-vip"><p>Join now.</p></div></div>)";
    assert(parseFanqieReader(preview.c_str(), "71", "72", text) == FanqieTextResult::Preview);
    assert(text == "Public excerpt.\n\n");
    const char missingPreview[] = R"(<script>window.__INITIAL_STATE__={"reader":{"chapterData":{"bookId":"71","itemId":"72","isChapterLock":true,"content":"<p>Not rendered.</p>"}}};</script>)";
    assert(parseFanqieReader(missingPreview, "71", "72", text) == FanqieTextResult::PreviewUnavailable);
    assert(text.empty());

    const auto publication = [&](const char* content) {
        const auto page = std::string(R"(window.__INITIAL_STATE__={"reader":{"chapterData":{"bookId":"71","itemId":"72","isChapterLock":false,"content":")") + content + R"("}}})";
        return parseFanqieReader(page.c_str(), "71", "72", text);
    };
    assert(publication("<body><p>Body.</p><section><p><aside>Footnote.</aside></section></body>") == FanqieTextResult::Ok);
    assert(text == "Body.\n\nFootnote.\n\n");
    assert(publication("<body><p><img /></body>") == FanqieTextResult::UnsupportedFormat && text.empty());

    if (argc == 3) {
        const auto read = [](const char* path) {
            std::ifstream input(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(input), {});
        };
        const auto full = read(argv[1]);
        const auto locked = read(argv[2]);
        constexpr char book[] = "7069948840148732967";
        assert(parseFanqieReader(full.c_str(), book, "7069952706521236001", text) == FanqieTextResult::Ok);
        assert(text.find(u8"\u5927\u4e7e\u7687\u671d") == 0);
        assert(text.size() > 11000);
        std::cout << "Live full chapter: " << text.size() << " UTF-8 bytes\n";
        assert(parseFanqieReader(locked.c_str(), book, "7141275795896402469", text) == FanqieTextResult::Preview);
        assert(text.size() > 200 && text.size() < 1000);
        std::cout << "Live preview: " << text.size() << " UTF-8 bytes\n";
    }
    std::cout << "Fanqie reader tests passed\n";
}
