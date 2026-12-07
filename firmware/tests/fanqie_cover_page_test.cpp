#include "fanqie_cover_page.h"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>

std::string parse(const std::string& html, const char* id) {
    size_t offset = 0;
    return fqcover::fromPage(id, [&](uint8_t* out, size_t size) {
        const size_t n = std::min({html.size() - offset, size, size_t(31)});
        std::memcpy(out, html.data() + offset, n); offset += n; return n;
    });
}
int main(int argc, char** argv) {
    const std::string html = R"(<img src="placeholder">window.__INITIAL_STATE__={"page":{"bookId":"71","thumbUri":"uri","thumbUrl":"cover"}};</script>)";
    assert(parse(html,"71") == "cover"); assert(parse(html,"72").empty());
    assert(parse(R"(window.__INITIAL_STATE__={"page":{"bookId":71,"thumbUri":"uri"}})","71") == "uri");
    if (argc == 4) {
        std::ifstream f(argv[1], std::ios::binary); assert(f);
        const std::string sample{std::istreambuf_iterator<char>(f), {}};
        const auto url = parse(sample,argv[2]); assert(url.find(argv[3]) != std::string::npos);
    }
    std::cout << "Cover page parser passed\n";
}
