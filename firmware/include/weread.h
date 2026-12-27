#pragma once
#include "online_catalog_memory.h"

#include <Arduino.h>
#include <FS.h>
#include <Preferences.h>
#include <atomic>
#include <vector>

struct WeReadBook {
    String bookId;
    String title;
    String author;
    String cover;
    uint32_t readUpdateTime = 0;
    bool trialOnly = false;
};

enum class WeReadCatalogIssue : uint8_t { None, Network, TooLarge, NoMemory, Storage, Invalid };

// Leave internal RAM available for Wi-Fi even when a directory fills PSRAM.
template<class T> using WeReadCatalogRows = std::vector<T, OnlineCatalogAllocator<T, false>>;
using WeReadCatalogText = std::basic_string<char, std::char_traits<char>, OnlineCatalogAllocator<char, false>>;

struct WeReadDetails {
    String introduction;
    bool sessionExpired = false;
    bool trialOnly = false;
    bool catalogFromCache = false;
    WeReadCatalogIssue catalogIssue = WeReadCatalogIssue::None;
    WeReadCatalogRows<WeReadCatalogText> chapterIds;
    WeReadCatalogRows<WeReadCatalogText> chapterTitles;
    WeReadCatalogRows<bool> chapterPaid;
};

struct WeReadPosition {
    String chapterId;
    uint32_t offset = 0;
    uint32_t index = 0;
    uint32_t spineIndex = 0;
    uint32_t updateTime = 0;
    unsigned percent = 0;
    uint32_t appIdHash = 0;
    bool hasAppId = false;
    bool hasChapterOffset = false;
    bool hasBookFraction = false;
    float bookPercent = 0;
    String title;
};

class WeReadClient {
public:
    enum class State : uint8_t { Idle, Login, Ready, Failed };

    void begin(Preferences& preferences, fs::FS& storage);
    bool startLogin();
    void cancelLogin();
    void expireLogin(const char* reason = "二维码已过期，请重试");
    bool syncShelf();
    bool logout();
    bool busyLogin() const { return !pollDone_.load(); }
    String pendingPath(const String& bookPath) const;
    void pendingFiles(std::vector<String>& paths) const;
    void tick();
    bool hasSession() const { return vid_.length() && skey_.length(); }
    bool sessionExpired() const { return sessionExpired_; }
    bool progressLoginSuggested() const { return progressLoginSuggested_; }
    State state() const { return state_; }
    const String& qrUrl() const { return qrUrl_; }
    const String& statusText() const { return status_; }
    const std::vector<WeReadBook>& books() const { return books_; }
    bool hasCache(const WeReadBook& book) const;
    bool hasPreview(const WeReadBook& book) const;
    bool hasPreview(const String& path) const;
    String cachedBook(const WeReadBook& book) const;
    std::vector<WeReadBook> cachedBooks() const;
    bool deleteDownload(const WeReadBook& book);
    String serialPath(const WeReadBook& book, const String& cid) const;
    bool cachedCatalog(const WeReadBook& book, WeReadDetails& details) const;
    void rememberSerial(const String& path) const;
    bool loadDetails(const WeReadBook& book, WeReadDetails& details);
    bool fetchCover(const WeReadBook& book);
    bool downloadBook(const WeReadBook& book, const WeReadDetails& details, unsigned first, unsigned last,
                      bool images, String& path);
    bool pullProgress(const String& path, WeReadPosition& position);
    String chapterIdAt(const String& path, uint32_t offset) const;
    void cachedRange(const String& path, unsigned& first, unsigned& total) const;
    bool localPosition(const String& path, uint32_t offset, WeReadPosition& position, unsigned percent = 0) const;
    bool locateProgress(const String& path, const WeReadPosition& position, uint32_t& offset) const;
    void resetOperation() {
        cancelled_.store(false);
        completed_.store(0);
        previewCount_.store(0);
        sessionExpired_ = false;
        progressLoginSuggested_ = false;
    }
    void cancelOperation() { cancelled_.store(true); }
    bool cancelled() const { return cancelled_.load(); }
    unsigned completedChapters() const { return completed_.load(); }
    unsigned previewChapters() const { return previewCount_.load(); }
    static String coverPath(const WeReadBook& book);
    static String cacheFile(fs::FS& storage, const String& path, const char* name);
    static String textPath(fs::FS& storage, const String& path);
    static String archivePath(fs::FS& storage, const String& path);
    static String prepareEpubText(fs::FS& storage, const String& path);
    static void indexEpub(fs::FS& storage, const String& path, const std::vector<struct Chapter>& chapters,
                          const struct EpubProgressChapters& progressChapters);
    bool pushProgress(const String& path, uint32_t offset, unsigned percent);
    bool pushProgress(const String& path, const WeReadPosition& local);

private:
    WeReadCatalogIssue refreshCatalog(const String&, WeReadDetails*, bool& expired);
    bool downloadUnit(const WeReadBook&, const WeReadDetails&, unsigned, bool, bool, String&);
    Preferences* preferences_ = nullptr;
    fs::FS* storage_ = nullptr;
    std::vector<WeReadBook> books_;
    String uid_;
    String vid_;
    String shelfOwner_;
    String skey_;
    String refreshToken_;
    String qrUrl_;
    String status_;
    State state_ = State::Idle;
    uint32_t pollAt_ = 0;
    uint32_t loginStarted_ = 0;
    String pollUid_;
    String pollResponse_;
    String pollRefreshToken_;
    int pollHttpCode_ = 0;
    bool sessionExpired_ = false;
    bool progressLoginSuggested_ = false;
    std::atomic<bool> pollDone_{true};
    std::atomic<bool> cancelled_{false};
    std::atomic<unsigned> completed_{0};
    std::atomic<unsigned> previewCount_{0};

    static void pollLogin(void* context);
    void invalidateSession();
    bool clearShelf();
    bool renewProgressSession();
    bool pushProgressOnce(const String& path, const WeReadPosition& local, bool& expired, bool& acknowledged);
    String fetchBookInfo(const WeReadBook& book);
    void markLegacyPreview(const WeReadBook& book);
    bool readShelf(const String& json);
    bool saveShelf(const String& json);
};
