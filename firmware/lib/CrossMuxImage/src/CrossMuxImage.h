#pragma once
#include <FS.h>

class Screen;
const char* crossMuxImageExtension(File& file);
bool drawCrossMuxImage(fs::FS& storage, Screen& screen, const String& path, int x, int y, int w, int h,
                       int mode, const String& cachePath, bool enlarge = false, const char* entryName = nullptr, bool paint = true);
bool drawCrossMuxImageCache(fs::FS& storage, Screen& screen, const String& path, int x, int y, int w, int h,
                            int mode);
