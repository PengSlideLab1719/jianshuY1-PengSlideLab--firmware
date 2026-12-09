#pragma once

#include <ArduinoJson.h>
#include <string>

enum class FanqieTextResult { Ok, Preview, PreviewUnavailable, Unavailable, WrongChapter, UnsupportedFormat };

FanqieTextResult parseFanqieReader(const char* html, const char* bookId, const char* chapterId,
                                  std::string& text, ArduinoJson::Allocator* memory = nullptr);
FanqieTextResult parseFanqieAppContent(const char* html, std::string& text);
