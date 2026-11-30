// CrossMux 86ef6dc, MIT. See LICENSE in this directory.
#pragma once

#include <StreamingJsonParser.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace WeReadProtocol {

uint32_t hashAppId(const char* value, size_t len);
struct RemoteProgress {
  char chapterUid[64] = {};
  float percent = 0.0f;
  uint32_t appIdHash = 0;
  uint32_t chapterOffset = 0;
  uint32_t updateTime = 0;
  bool hasChapterOffset = false;
  bool hasUpdateTime = false;
  bool hasAppId = false;
};

class RemoteProgressParser {
 public:
  explicit RemoteProgressParser(const char* requestedBookId);

  bool reset();
  bool feed(const uint8_t* data, size_t len);
  bool complete() const;
  int errorCode() const { return errorCode_; }
  const RemoteProgress& progress() const { return progress_; }

 private:
  static constexpr size_t kMaxObjectDepth = 8;

  enum class Field : uint8_t {
    None,
    BookId,
    Progress,
    ChapterUid,
    ChapterOffset,
    UpdateTime,
    AppId,
    ErrorCode,
  };

  struct Candidate {
    char bookId[64] = {};
    char chapterUid[64] = {};
    float progress = 0.0f;
    uint32_t appIdHash = 0;
    uint32_t chapterOffset = 0;
    uint32_t updateTime = 0;
    bool hasBookId = false;
    bool hasProgress = false;
    bool hasChapterOffset = false;
    bool hasUpdateTime = false;
    bool hasAppId = false;
  };

  static JsonCallbacks callbacks(RemoteProgressParser* parser);
  static void onKey(void* raw, const char* key, size_t len);
  static void onValue(void* raw, const char* value, size_t len);
  static void onObjectStart(void* raw);
  static void onObjectEnd(void* raw);
  static void onArrayStart(void* raw);
  static void onArrayEnd(void* raw);

  Candidate* currentCandidate();
  void acceptCandidate(const Candidate& candidate);

  const char* requestedBookId_;
  StreamingJsonParser parser_;
  Candidate candidates_[kMaxObjectDepth] = {};
  RemoteProgress progress_;
  Field field_ = Field::None;
  uint8_t objectDepth_ = 0;
  uint8_t containerDepth_ = 0;
  uint8_t bestDepth_ = UINT8_MAX;
  int bestScore_ = -1;
  int errorCode_ = 0;
  bool rootClosed_ = false;
};

enum class ProgressSyncOutcome { Pending, AlreadySynced, LocalUploaded, SelectionRequired };
inline ProgressSyncOutcome progressVerification(const bool samePosition, const bool remoteHasAppId,
                                                            const bool sameAppId, const bool remoteHasUpdateTime,
                                                            const uint32_t remoteUpdateTime,
                                                            const uint32_t uploadStartedAt) {
    const bool fresh = remoteHasUpdateTime && remoteUpdateTime >= uploadStartedAt;
    if (samePosition && fresh && remoteHasAppId) {
      return sameAppId ? ProgressSyncOutcome::LocalUploaded : ProgressSyncOutcome::AlreadySynced;
    }
    if (!samePosition && fresh && remoteHasAppId && !sameAppId) {
      return ProgressSyncOutcome::SelectionRequired;
    }
    return ProgressSyncOutcome::Pending;
  }

}
