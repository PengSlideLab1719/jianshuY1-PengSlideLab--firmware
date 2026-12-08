#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// A frequent EPUB cover is an SVG canvas filled by one centered raster image.
// Leave compositions (text, cropping, transforms, etc.) to the SVG renderer.
struct SvgRasterCover {
    float width = 0, height = 0;
    std::string href;
    bool valid = true, root = false;

    static float pixels(const char* value, float reference) {
        if (!*value || !strcmp(value, "100%")) return reference;
        char* end;
        float result = std::strtof(value, &end);
        return end != value && (!*end || !strcmp(end, "px")) ? result : -1;
    }
    static void start(void* data, const char* tag, const char** attrs) {
        auto& cover = *static_cast<SvgRasterCover*>(data);
        if (!cover.valid) return;
        const char* local = strrchr(tag, ':');
        tag = local ? local + 1 : tag;
        const bool canvas = !cover.root && !strcmp(tag, "svg");
        if (!canvas && (!cover.root || strcmp(tag, "image") || !cover.href.empty())) {
            if (cover.root && (!strcmp(tag, "title") || !strcmp(tag, "desc"))) return;
            cover.valid = false;
            return;
        }
        const char* w = "", *h = "";
        for (; *attrs; attrs += 2) {
            const char* key = attrs[0], *v = attrs[1];
            if (!strcmp(key, "width")) w = v;
            else if (!strcmp(key, "height")) h = v;
            else if (canvas && !strcmp(key, "viewBox")) {
                std::string box(v);
                std::replace(box.begin(), box.end(), ',', ' ');
                float x, y;
                if (std::sscanf(box.c_str(), "%f %f %f %f", &x, &y, &cover.width, &cover.height) != 4 || x || y) cover.valid = false;
            } else if (!canvas && (!strcmp(key, "href") || !strcmp(key, "xlink:href"))) cover.href = v;
            else if (!canvas && (!strcmp(key, "x") || !strcmp(key, "y"))) cover.valid &= pixels(v, -1) == 0;
            else if (!strcmp(key, "preserveAspectRatio")) cover.valid &= !strcmp(v, "xMidYMid") || !strcmp(v, "xMidYMid meet");
            else if (strcmp(key, "id") && strcmp(key, "version") && strcmp(key, "xmlns") && strncmp(key, "xmlns:", 6)) cover.valid = false;
        }
        if (canvas && !cover.width && !cover.height) {
            cover.width = pixels(w, 0);
            cover.height = pixels(h, 0);
        }
        // Only unwrap a full-canvas image; explicit margins or a different viewport need composition.
        cover.valid &= cover.width > 0 && cover.width <= 32767 && cover.height > 0 && cover.height <= 32767 &&
            pixels(w, cover.width) == cover.width && pixels(h, cover.height) == cover.height;
        if (!canvas) cover.valid &= *w && *h && !cover.href.empty() && cover.href.find_first_of(":#") == std::string::npos;
        cover.root = true;
    }
};
