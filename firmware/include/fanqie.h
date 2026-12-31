#pragma once
#include "online_catalog_memory.h"

#include <Arduino.h>
#include <FS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <atomic>
#include <mutex>
#include <vector>
#include "fanqie_progress.h"

struct FanqieBook {
    String id;
    String title;
    String cover;
    bool containsPreview = false;
};

struct FanqieChapter {
    OnlineCatalogText id;
    OnlineCatalogText title;
    bool locked = false;
    bool newArrival = false;
    unsigned order = 0;
    unsigned ordinal = 0; // One-based position before filtering downloaded rows, not realChapterOrder.
};

using FanqieCatalog = OnlineCatalogRows<FanqieChapter>;

class FanqieClient {
public:
    enum class Poll { Waiting, Scanned, Ready, Expired, Failed };
    enum class Cache { Missing, Body, Preview };
    enum class Download { Body, Preview, PreviewUnavailable, Failed, Cancelled };
    struct Batch {
        unsigned bodies = 0, previews = 0, previewUnavailable = 0, failed = 0;
        bool disconnected = false;
        unsigned completed() const { return bodies + previews + previewUnavailable + failed; }
    };

    void begin(Preferences& preferences, fs::FS& storage);
    bool startLogin();
    Poll pollLogin();
    bool syncShelf();
    bool fetchCover(const FanqieBook& book);
    bool hasCover(const FanqieBook& book) const;
    static String coverPath(const FanqieBook& book);
    bool adjacent(const FanqieBook& book, const String& current, int direction, bool offline, FanqieChapter& target);
    bool readCatalog(const FanqieBook& book, bool offline = false);
    bool ensureCatalog(const FanqieBook& book, bool offline = false);
    unsigned releaseCatalog();
    bool downloadedCatalog(const FanqieBook& book, FanqieCatalog& rows, unsigned* total = nullptr);
    unsigned catalogSize() const { return chaptersOffline_ ? offlineTotal_ : chapters_.size(); }
    bool storedCatalog(const FanqieBook& book, FanqieCatalog& rows) const;
    bool fetchCatalog(const FanqieBook& book, FanqieCatalog* lookup = nullptr);
    unsigned bookRevision() const { return bookRevision_.load(); }
    Cache cached(const FanqieBook& book, const FanqieChapter& chapter) const;
    Download download(const FanqieBook& book, const FanqieChapter& chapter);
    Batch downloadRange(const FanqieBook& book, unsigned first, unsigned last);
    bool downloadUpdates(const FanqieBook& book, Batch& batch);
    unsigned pendingUpdates() const { return pendingUpdates_.load(); }
    bool readProgress(const String& book, fqprogress::Position& result);
    bool uploadProgress(const String& book, const fqprogress::Position& local, const fqprogress::Position& expected);
    bool locateProgress(const FanqieBook& book, const fqprogress::Position& local, const fqprogress::Position& cloud,
                        FanqieChapter& localChapter, FanqieChapter& remoteChapter);
    std::optional<fqprogress::Cursor> localCursor(const String& path, uint32_t offset) const;
    std::optional<uint32_t> localOffset(const String& path, fqprogress::Cursor cursor) const;
    bool loginRequired() const { return loginRequired_; }
    void resetDownload() { cancelled_.store(false); completed_.store(0); }
    void cancelDownload() { cancelled_.store(true); }
    bool cancelled() const { return cancelled_.load(); }
    unsigned completed() const { return completed_.load(); }

    bool hasSession() const { return !session_.isEmpty(); }
    const String& qrUrl() const { return qrUrl_; }
    const String& error() const { return error_; }
    const std::vector<FanqieBook>& shelf() const { return shelf_; }
    std::vector<FanqieBook> cachedBooks(bool checkPreviews = false) const;
    bool deleteDownload(const FanqieBook& book);
    FanqieBook bookById(const String& id) const;
    const FanqieCatalog& chapters() const { return chapters_; }
    static String chapterPath(const FanqieBook& book, const FanqieChapter& chapter);

private:
    Preferences* preferences_ = nullptr;
    fs::FS* storage_ = nullptr;
    CookieJar loginCookies_;
    String session_, token_, qrUrl_, error_;
    std::vector<FanqieBook> shelf_;
    FanqieCatalog chapters_;
    String chaptersBookId_;
    std::atomic<unsigned> bookRevision_{0};
    bool chaptersOffline_ = false;
    unsigned catalogRevision_ = 0, offlineTotal_ = 0;
    std::mutex coverMutex_;
    std::mutex chapterIndexMutex_;
    std::atomic<bool> cancelled_{false};
    std::atomic<unsigned> completed_{0}, pendingUpdates_{0};
    bool loginRequired_ = false;
    bool progressRequest(const String& book, fqprogress::Position& result, const char* endpoint, const String& args);

    bool finishLogin();
    bool commitPart(const String& path, bool written);
    bool saveFile(const String& path, const char* data, size_t length);
    bool loadChapterIndex(const FanqieBook& book, OnlineCatalogRows<OnlineCatalogText>& ids);
    bool saveChapterIndex(const FanqieBook& book, const OnlineCatalogRows<OnlineCatalogText>& ids);
    void appendChapterIndex(const FanqieBook& book, const String& id);
};
