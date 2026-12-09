#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <string>

namespace fqapp {
bool fetchChapter(Preferences& preferences, const String& bookId, const String& chapterId,
                  std::string& html, String& error);
}
