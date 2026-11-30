#pragma once
#include <string>

namespace FsHelpers {
inline bool hasJpgExtension(const std::string& ext) { return ext == ".jpg" || ext == ".jpeg"; }
inline bool hasPngExtension(const std::string& ext) { return ext == ".png"; }
inline bool hasGifExtension(const std::string& ext) { return ext == ".gif"; }
}
