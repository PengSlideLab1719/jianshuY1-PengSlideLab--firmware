#pragma once

#include <ArduinoJson.h>
#include <string>

namespace fqcover {
// Read TLS records in blocks; looking for the script or parsing JSON byte by byte
// directly on WiFiClientSecure is unnecessarily slow for large book pages.
template<class ReadChunk> struct PageReader {
    ReadChunk refill;
    uint8_t block[1024];
    size_t pos = 0, size = 0;
    int read() {
        if (pos == size) { size = refill(block, sizeof(block)); pos = 0; }
        return pos < size ? block[pos++] : -1;
    }
    size_t readBytes(char* out, size_t count) {
        size_t n = 0;
        while (n < count) { int c = read(); if (c < 0) break; out[n++] = char(c); }
        return n;
    }
};

template<class ReadChunk> std::string fromPage(const char* book, ReadChunk refill) {
    PageReader<ReadChunk> input{refill};
    constexpr char marker[] = "window.__INITIAL_STATE__=";
    size_t matched = 0;
    while (matched != sizeof(marker) - 1) {
        const int c = input.read();
        if (c < 0) return {};
        matched = c == marker[matched] ? matched + 1 : size_t(c == marker[0]);
    }
    JsonDocument json, filter;
    for (const char* key : {"bookId", "thumbUrl", "thumbUri"}) filter["page"][key] = true;
    if (deserializeJson(json, input, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(32))) return {};
    const auto page = json["page"].as<JsonObjectConst>();
    if (page["bookId"].as<std::string>() != book) return {};
    const char* url = page["thumbUrl"] | "";
    return *url ? url : (page["thumbUri"] | "");
}
}
