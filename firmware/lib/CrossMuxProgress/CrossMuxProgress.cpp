// CrossMux 86ef6dc, MIT. See LICENSE in this directory.
#include "CrossMuxProgress.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace WeReadProtocol {
namespace {

bool append(char* out, size_t outSize, size_t& pos, const char* value, size_t len) {
  if (pos + len >= outSize) return false;
  memcpy(out + pos, value, len);
  pos += len;
  out[pos] = '\0';
  return true;
}

bool appendChar(char* out, size_t outSize, size_t& pos, char value) { return append(out, outSize, pos, &value, 1); }

int hexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool appendUtf8(uint32_t cp, char* out, size_t outSize, size_t& pos) {
  char bytes[4];
  size_t count = 0;
  if (cp <= 0x7F) {
    bytes[count++] = static_cast<char>(cp);
  } else if (cp <= 0x7FF) {
    bytes[count++] = static_cast<char>(0xC0 | (cp >> 6));
    bytes[count++] = static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp <= 0xFFFF) {
    bytes[count++] = static_cast<char>(0xE0 | (cp >> 12));
    bytes[count++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp <= 0x10FFFF) {
    bytes[count++] = static_cast<char>(0xF0 | (cp >> 18));
    bytes[count++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    bytes[count++] = static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    return false;
  }
  return append(out, outSize, pos, bytes, count);
}

bool parseHex4(const char* value, uint32_t& cp) {
  cp = 0;
  for (int i = 0; i < 4; ++i) {
    const int digit = hexValue(value[i]);
    if (digit < 0) return false;
    cp = (cp << 4) | static_cast<uint32_t>(digit);
  }
  return true;
}

size_t decodeJsonString(const char* value, size_t len, char* out, size_t outSize) {
  if (!out || outSize == 0) return 0;
  out[0] = '\0';
  if (!value) return 0;

  size_t pos = 0;
  for (size_t i = 0; i < len;) {
    if (i + 5 < len && value[i] == '\\' && value[i + 1] == 'u') {
      uint32_t cp = 0;
      if (parseHex4(value + i + 2, cp)) {
        i += 6;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 5 < len && value[i] == '\\' && value[i + 1] == 'u') {
          uint32_t low = 0;
          if (parseHex4(value + i + 2, low) && low >= 0xDC00 && low <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            i += 6;
          } else {
            cp = 0xFFFD;
          }
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
          cp = 0xFFFD;
        }
        if (!appendUtf8(cp, out, outSize, pos)) break;
        continue;
      }
    }
    if (!appendChar(out, outSize, pos, value[i])) break;
    ++i;
  }
  return pos;
}

}

uint32_t parseUint32OrZero(const char* value, const size_t len) {
  if (!value || len == 0) return 0;
  uint32_t result = 0;
  for (size_t i = 0; i < len; ++i) {
    if (value[i] < '0' || value[i] > '9') return 0;
    const uint32_t digit = static_cast<uint32_t>(value[i] - '0');
    if (result > (UINT32_MAX - digit) / 10) return 0;
    result = result * 10 + digit;
  }
  return result;
}

uint32_t hashAppId(const char* value, const size_t len) {
  if (!value && len != 0) return 0;
  uint32_t hash = 2166136261U;
  for (size_t i = 0; i < len; ++i) {
    hash ^= static_cast<uint8_t>(value[i]);
    hash *= 16777619U;
  }
  return hash;
}

RemoteProgressParser::RemoteProgressParser(const char* requestedBookId)
    : requestedBookId_(requestedBookId), parser_(callbacks(this)) {
  reset();
}

JsonCallbacks RemoteProgressParser::callbacks(RemoteProgressParser* parser) {
  JsonCallbacks result{};
  result.ctx = parser;
  result.onKey = onKey;
  result.onNumber = result.onString = onValue;
  result.onObjectStart = onObjectStart;
  result.onObjectEnd = onObjectEnd;
  result.onArrayStart = onArrayStart;
  result.onArrayEnd = onArrayEnd;
  return result;
}

bool RemoteProgressParser::reset() {
  std::fill(std::begin(candidates_), std::end(candidates_), Candidate{});
  progress_ = {};
  field_ = Field::None;
  objectDepth_ = 0;
  containerDepth_ = 0;
  bestDepth_ = UINT8_MAX;
  bestScore_ = -1;
  errorCode_ = 0;
  rootClosed_ = false;
  parser_.reset();
  return true;
}

bool RemoteProgressParser::feed(const uint8_t* data, const size_t len) {
  if (!data && len != 0) return false;
  parser_.feed(reinterpret_cast<const char*>(data), len);
  return !parser_.hasError();
}

bool RemoteProgressParser::complete() const { return rootClosed_ && !parser_.hasError() && bestScore_ >= 0; }

RemoteProgressParser::Candidate* RemoteProgressParser::currentCandidate() {
  return objectDepth_ > 0 && objectDepth_ <= kMaxObjectDepth ? &candidates_[objectDepth_ - 1] : nullptr;
}

void RemoteProgressParser::acceptCandidate(const Candidate& candidate) {
  const bool bookMatches =
      !candidate.hasBookId || (requestedBookId_ && strcmp(candidate.bookId, requestedBookId_) == 0);
  if (!candidate.hasProgress || !bookMatches) return;

  const int score = static_cast<int>(candidate.hasBookId) + static_cast<int>(candidate.chapterUid[0] != '\0') +
                    static_cast<int>(candidate.hasChapterOffset) + static_cast<int>(candidate.hasUpdateTime) +
                    static_cast<int>(candidate.hasAppId);
  if (score < bestScore_ || (score == bestScore_ && objectDepth_ >= bestDepth_)) return;

  memcpy(progress_.chapterUid, candidate.chapterUid, sizeof(progress_.chapterUid));
  progress_.percent = candidate.progress;
  progress_.appIdHash = candidate.appIdHash;
  progress_.chapterOffset = candidate.chapterOffset;
  progress_.updateTime = candidate.updateTime;
  progress_.hasChapterOffset = candidate.hasChapterOffset && candidate.chapterUid[0] != '\0';
  progress_.hasUpdateTime = candidate.hasUpdateTime;
  progress_.hasAppId = candidate.hasAppId;
  bestDepth_ = objectDepth_;
  bestScore_ = score;
}

void RemoteProgressParser::onKey(void* raw, const char* key, size_t) {
  auto& parser = *static_cast<RemoteProgressParser*>(raw);
  if (strcmp(key, "bookId") == 0 || strcmp(key, "book_id") == 0) {
    parser.field_ = Field::BookId;
  } else if (strcmp(key, "progress") == 0 || strcmp(key, "readingProgress") == 0 || strcmp(key, "bookProgress") == 0) {
    parser.field_ = Field::Progress;
  } else if (strcmp(key, "chapterUid") == 0 || strcmp(key, "chapterId") == 0 || strcmp(key, "chapter_uid") == 0) {
    parser.field_ = Field::ChapterUid;
  } else if (strcmp(key, "chapterOffset") == 0 || strcmp(key, "chapterPos") == 0 || strcmp(key, "offset") == 0 ||
             strcmp(key, "chapter_offset") == 0) {
    parser.field_ = Field::ChapterOffset;
  } else if (strcmp(key, "updateTime") == 0 || strcmp(key, "update_time") == 0) {
    parser.field_ = Field::UpdateTime;
  } else if (strcmp(key, "appId") == 0 || strcmp(key, "app_id") == 0) {
    parser.field_ = Field::AppId;
  } else if (strcmp(key, "errcode") == 0 || strcmp(key, "errCode") == 0) {
    parser.field_ = Field::ErrorCode;
  } else {
    parser.field_ = Field::None;
  }
}

void RemoteProgressParser::onValue(void* raw, const char* value, const size_t len) {
  auto& parser = *static_cast<RemoteProgressParser*>(raw);
  Candidate* candidate = parser.currentCandidate();
  if (parser.field_ == Field::ErrorCode) {
    parser.errorCode_ = atoi(value);
  } else if (candidate) {
    switch (parser.field_) {
      case Field::BookId:
        decodeJsonString(value, len, candidate->bookId, sizeof(candidate->bookId));
        candidate->hasBookId = candidate->bookId[0] != '\0';
        break;
      case Field::Progress: {
        char number[32] = {};
        if (len < sizeof(number)) {
          memcpy(number, value, len);
          char* end = nullptr;
          const float parsed = strtof(number, &end);
          if (end && *end == '\0' && std::isfinite(parsed) && parsed >= 0.0f && parsed <= 100.0f) {
            candidate->progress = parsed;
            candidate->hasProgress = true;
          }
        }
        break;
      }
      case Field::ChapterUid:
        decodeJsonString(value, len, candidate->chapterUid, sizeof(candidate->chapterUid));
        break;
      case Field::ChapterOffset:
        candidate->chapterOffset = parseUint32OrZero(value, len);
        candidate->hasChapterOffset = candidate->chapterOffset != 0 || (len == 1 && value && value[0] == '0');
        break;
      case Field::UpdateTime:
        candidate->updateTime = parseUint32OrZero(value, len);
        candidate->hasUpdateTime = candidate->updateTime != 0 || (len == 1 && value && value[0] == '0');
        break;
      case Field::AppId:
        if (len > 0 && len < 64) {
          char appId[64];
          const size_t decoded = decodeJsonString(value, len, appId, sizeof(appId));
          if (decoded > 0) {
            candidate->appIdHash = hashAppId(appId, decoded);
            candidate->hasAppId = true;
          }
        }
        break;
      case Field::None:
      case Field::ErrorCode:
        break;
    }
  }
  parser.field_ = Field::None;
}

void RemoteProgressParser::onObjectStart(void* raw) {
  auto& parser = *static_cast<RemoteProgressParser*>(raw);
  ++parser.containerDepth_;
  ++parser.objectDepth_;
  if (Candidate* candidate = parser.currentCandidate()) *candidate = {};
  parser.field_ = Field::None;
}

void RemoteProgressParser::onObjectEnd(void* raw) {
  auto& parser = *static_cast<RemoteProgressParser*>(raw);
  if (const Candidate* candidate = parser.currentCandidate()) parser.acceptCandidate(*candidate);
  if (parser.containerDepth_ == 1) parser.rootClosed_ = true;
  if (parser.objectDepth_ > 0) --parser.objectDepth_;
  if (parser.containerDepth_ > 0) --parser.containerDepth_;
  parser.field_ = Field::None;
}

void RemoteProgressParser::onArrayStart(void* raw) {
  auto& parser = *static_cast<RemoteProgressParser*>(raw);
  ++parser.containerDepth_;
  parser.field_ = Field::None;
}

void RemoteProgressParser::onArrayEnd(void* raw) {
  auto& parser = *static_cast<RemoteProgressParser*>(raw);
  if (parser.containerDepth_ == 1) parser.rootClosed_ = true;
  if (parser.containerDepth_ > 0) --parser.containerDepth_;
  parser.field_ = Field::None;
}

}
