#include <memory>
#include <Arduino.h>
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <SD.h>
#include <driver/rtc_io.h>
#include <driver/sdspi_host.h>
#include <sdmmc_cmd.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <qrcode.h>
#include "firmware_update.h"
#include "miniz_tinfl.h"
#include <atomic>
#include <vector>

#include "reader.h"
#include "chapter_navigation.h"
#include <BookImport.h>
#include "library.h"
#include "transfer.h"
#include "phone.h"
#include "wifi_station.h"
#include "power_status.h"
#include "recorder.h"
#include "wallpaper.h"
#include "lock_screen.h"
#include "power_clicks.h"
#include "version.h"
#include "weread.h"
#include "fanqie.h"
#include "fanqie_serial.h"
#include "fanqie_pagination.h"

extern const uint8_t defaultOffImage[] asm("_binary_assets_default_off_z_start");
extern const uint8_t defaultOffImageEnd[] asm("_binary_assets_default_off_z_end");
extern const uint8_t defaultOffDither[] asm("_binary_assets_default_off_dither_z_start");
extern const uint8_t defaultOffDitherEnd[] asm("_binary_assets_default_off_dither_z_end");
extern const uint8_t defaultLockImage[] asm("_binary_assets_default_lock_z_start");
extern const uint8_t defaultLockImageEnd[] asm("_binary_assets_default_lock_z_end");
extern const uint8_t defaultLockDither[] asm("_binary_assets_default_lock_dither_z_start");
extern const uint8_t defaultLockDitherEnd[] asm("_binary_assets_default_lock_dither_z_end");
extern const uint8_t feedbackQr[] asm("_binary_assets_feedback_qr_z_start");
extern const uint8_t feedbackQrEnd[] asm("_binary_assets_feedback_qr_z_end");

// PNG decoding needs more stack than Arduino's default 8 KiB UI task provides.
SET_LOOP_TASK_STACK_SIZE(16 * 1024)

namespace {
enum class Key : uint8_t { Two, One, Three, Four, Up, Down, Power, RecorderShortcut };
enum class Page { Home, Books, Reader, Menu, Chapters, Settings, Fonts, Transfer, Wifi, Stats,
                  Gallery, Image, ImageMenu, Recordings, PreRecorder, Recent, Favorites, Authors, AuthorBooks, Covers,
                  Wallpapers, WallpaperPreview, About, Feedback, WeReadLogin, WeReadShelf, WeReadCache, WeReadLoading, WeReadDetail, WeReadIntro, WeReadRange, WeReadProgress, WeReadShelfMenu,
                  FanqieShelf, FanqieCatalog, FanqieLogin, FanqieLoading, FanqieDownload, FanqieRange,
                  ReadingModes, FanqieCache, FanqieCachedCatalog, FanqieProgress, FanqieShelfMenu, SavedWifi };
enum class Dialog {
    None, PowerOff, Setting, Font, PageNumber, Percent, RecorderMenu, RecordingInfo,
    DeleteRecording, DeleteWeReadCache, Wallpaper, Favorite, Remote, DeleteImage, WeReadLogout,
    LocalBookMenu, DeleteLocalBook, WeReadLocalMenu, WifiMethod, WifiPassword, FanqieNumber,
    FanqieLocalMenu, DeleteFanqieCache, SavedWifiMenu, ForgetWifi, ChapterNumber
};
enum class WeReadJob { Details, Download, Compare, Upload, Shelf, DownloadCatalog, OpenShelf, Covers, Pending, Apply, Chapter, Neighbor };
enum class WeReadShelfAction { OpenOrDownload, Details, Refresh, Cache, Login, Delete };
enum class FanqieJob { Login, Poll, Shelf, Catalog, Chapter, DownloadRange, Updates, Compare, Upload, Apply, Neighbor };
enum class Standby { Lock, Temporary, Off };
struct Event { Key key; bool held; bool down; uint32_t sampledAt; };

constexpr uint32_t LockMinutes[] = {1, 3, 5, 10, 0};
constexpr uint32_t PowerHoldMs = 850;
constexpr uint32_t PowerRestartMs = 5000;
constexpr uint32_t UnlockWindowMs = 3000;
constexpr uint32_t BootSdRetryDelayMs = 1500;
constexpr uint8_t BootSdRetryCount = 8;
constexpr auto WallpaperGroup = "休眠与电源";
const char* const WallpaperSettings[] = {"锁屏图片", "关机图片"};
const char* const Tabs[] = {"阅读", "附加功能", "设置"};
constexpr char SwitchReadingMode[] = "切换阅读模式";
const char* const LocalBookActions[] = {"继续阅读", "书架", "传书", "阅读统计", "最近阅读", "收藏夹", SwitchReadingMode};
constexpr char WeReadLocalShelfTitle[] = "微信读书本地书架";
constexpr char WeReadOnlineShelfTitle[] = "微信读书在线书架";
const char* const WeReadBookActions[] = {"继续阅读", WeReadLocalShelfTitle, WeReadOnlineShelfTitle,
                                        "同步阅读进度", SwitchReadingMode};
constexpr unsigned WeReadHomeLocalAction = 1;
constexpr unsigned WeReadHomeOnlineAction = 2;
constexpr unsigned WeReadHomeProgressAction = 3;
constexpr char FanqieLocalShelfTitle[] = "番茄小说本地书架";
constexpr char FanqieOnlineShelfTitle[] = "番茄小说在线书架";
const char* const FanqieBookActions[] = {"继续阅读", FanqieLocalShelfTitle, FanqieOnlineShelfTitle,
                                        "最近阅读", "收藏夹", "同步阅读进度", SwitchReadingMode};
constexpr unsigned FanqieHomeLocalAction = 1;
constexpr unsigned FanqieHomeOnlineAction = 2;
constexpr unsigned FanqieHomeRecentAction = 3;
constexpr unsigned FanqieHomeFavoritesAction = 4;
constexpr unsigned FanqieHomeProgressAction = 5;
const struct { const char* const* items; unsigned count; } ReadingMenus[] = {
    {LocalBookActions, std::size(LocalBookActions)},
    {WeReadBookActions, std::size(WeReadBookActions)},
    {FanqieBookActions, std::size(FanqieBookActions)},
};
const char* const AppActions[] = {"录音机", "图库", "预录制录音机"};
constexpr unsigned FanqieCatalogActions = 3;
const char* const PreRollDurations[] = {"1 分钟", "3 分钟", "5 分钟"};
constexpr unsigned PreRollMinutes[] = {1, 3, 5};
const char* const ImageActions[] = {"设为锁屏画面", "设为关机画面", "删除图片"};
const char* const ShelfActions[] = {"最近阅读", "收藏夹", "按作者", "封面书架"};
constexpr unsigned ShelfActionCount = sizeof(ShelfActions) / sizeof(*ShelfActions);
constexpr int CoverColumns = 3;
constexpr int CoversPerPage = CoverColumns * 2;

Y1Epd epd;
Screen screen(epd);
Settings settings;
Reader reader(screen, settings, SD);
Library library(SD);
Transfer transfer(settings, SD);
WifiStation wifiStation;
WeReadClient weread;
FanqieClient fanqie;
FanqiePagination fqPages(screen, settings, SD, fanqie);
Phone phone(settings, SD, wifiStation, transfer);
PowerStatus powerStatus;
Recorder recorder(SD);
SPIClass sdBus(HSPI);
QueueHandle_t keys;
Page page = Page::Home;
Dialog dialog = Dialog::None;
Page returnFromSettings = Page::Settings;
std::vector<String> entries;
std::vector<ShelfBook> shelves;
std::vector<const SettingSpec*> options;
String location;
String currentImage;
String message;
bool firmwareWaitingForWifi = false, firmwareCheckActive = false;
std::atomic<bool> firmwareCheckDone{false};
String firmwareCheckResult, firmwareUpdateUrl;
int firmwareQrSize = 0;
bool firmwareQrModules[57 * 57];
ReadingMode readingMode = ReadingMode::Local;
Page readingModesReturn = Page::Home;
unsigned readingModesReturnFocus = 0;
bool waitingForWeRead = false;
unsigned wifiMethod = 0;
std::vector<String> savedWifiNames;
String savedWifiTarget;
String wifiPassword;
unsigned wifiKey = 0;
unsigned wifiKeyLayout = 0;
bool wifiPasswordVisible = false;
bool wereadLocalFromOnlineMenu = false;
unsigned wereadOnlineFocus = 0;
bool wereadQrReady = false;
int wereadQrSize = 0;
uint8_t wereadQrModules[57 * 57]{};
String recordingTarget;
WeReadBook wereadCacheTarget;
String localBookTarget;
unsigned localBookAction = 0;
std::vector<WeReadBook> wereadCachedBooks;
unsigned recorderAction = 0;
bool recordingsChanged = false;
unsigned selection = 0;
unsigned tab = 0;
unsigned homeSelection = 0;
unsigned countdown = 180;
String jumpInput;
unsigned jumpKey = 0;
bool jumpFresh = false;
unsigned chapterJumpTotal = 0;
uint32_t pendingChapterOffset = UINT32_MAX; // Preserve numeric jump intent across Wi-Fi/login.
// Older WeRead range downloads stored consecutive chapters in one EPUB/TXT.
unsigned localFirstChapter = 1, localTotalChapters = 0;
std::atomic<bool> locking{false};
std::atomic<bool> wereadJobDone{false};
bool wereadJobActive = false;
bool wereadJobSucceeded = false;
WeReadJob wereadJob = WeReadJob::Details;
WeReadBook wereadSelectedBook;
std::shared_ptr<WeReadDetails> wrCatalog = std::make_shared<WeReadDetails>();
std::shared_ptr<WeReadDetails> wrReadingCatalog;
String wrCatalogBook, wrBound, wrChecked, wrSource, wrNeighborResult;
WeReadBook wrReadingBook;
int wrIndex=-1, wrDirection=1;
unsigned wrChapter=0, wrTarget=0;
bool wrAdvance=false, wrFailed=false, wrImages=true;

String wereadJobPath, wrCloudChapterPath;
unsigned wereadShelfFocus = 0;
unsigned wereadFirst = 0, wereadLast = 0;
bool wrDetailFromCatalog = false;
unsigned wereadCompleted = 0;
unsigned wereadPreviews = 0;
bool wereadImages = true;
bool wereadPickingLast = false;
std::vector<String> wereadIntroLines;
WeReadPosition wereadLocalPosition, wereadCloudPosition;
uint32_t wereadDeviceOffset = 0, wereadCloudOffset = 0;
unsigned wereadDevicePercent = 0;
bool wereadCloudMapped = false;
bool wereadExplicitSync = false;
bool wereadProgressFromHome = false;
bool wereadRetriedLogin = false;
unsigned wereadCoverPage = UINT_MAX;
std::vector<WeReadBook> wereadCoverBatch;
WeReadPosition wereadPending;
String wereadPendingRecord;
String wereadPendingFile;
String wereadPendingBook;
std::vector<String> wereadPendingBatch;
bool wereadSyncRequested = false;
bool wereadSyncConnecting = false;
uint32_t wereadSavedOffset = 0;
uint32_t wereadWifiUsedAt = 0;
bool wereadWifiConnected = false;
uint32_t wereadLockSyncUntil = 0;
bool wereadForegroundWaiting = false;
WeReadJob wereadForegroundJob = WeReadJob::Shelf;
FanqieJob fanqieJob = FanqieJob::Login;
FanqieBook fanqieBook, fanqieCacheTarget;
std::vector<FanqieBook> fanqieCachedBooks;
unsigned fanqieCacheFocus = 0;
FanqieChapter fanqieChapter;
int fanqieNeighborDirection = 0;
FanqieBook fanqieSyncBook;
FanqieChapter fanqieLocal, fanqieRemote;
fqprogress::Position fanqieDevice, fanqieCloud;
bool fanqieShelfLoaded = false;
bool fanqieSyncFromMenu = false, fanqieSyncLogin = false, fanqieChapterOnly = false;
unsigned fanqieSyncFocus = 0;
FanqieClient::Download fanqieChapterResult = FanqieClient::Download::Failed;
FanqieClient::Batch fanqieBatch;
FanqieClient::Poll fanqiePoll = FanqieClient::Poll::Waiting;
std::atomic<bool> fanqieJobDone{false}, fanqieCoverDraw{false};
bool fanqieJobActive = false, fanqieSucceeded = false, waitingForFanqieWifi = false;
bool fanqieNeighborPrefetchPending = false, fanqieNeighborBackground = false, fanqieNeighborAdvanceRequested = false;
String fanqieNeighborSourcePath, fanqieNeighborCheckedPath;
bool fanqieNeighborFailed = false;
constexpr char FanqieDownloadedEnd[] = "已到已下载章节末尾";
Page fanqieReturn = Page::FanqieShelf;
unsigned fanqieReturnFocus = 0, fanqieShelfFocus = 0;
unsigned fanqieFirst = 0, fanqieLast = 0, fanqieCompleted = 0;
bool fanqiePickingLast = false, fanqieBatchShown = false;
uint32_t fanqieLoginStarted = 0, fanqiePollAt = 0;
String fanqieLoginStatus;
constexpr int FanqieQrVersion = 18;
constexpr int FanqieQrMax = 17 + 4 * FanqieQrVersion;
int fanqieQrSize = 0;
uint8_t fanqieQrModules[(FanqieQrMax * FanqieQrMax + 7) / 8]{};
unsigned readerLayoutChanges = 0;
bool readerNeedsFullRefresh = false;
Page readerReturnPage = Page::Home;
unsigned readerReturnFocus = 0;
String readerReturnLocation;
const SettingSpec* editing = nullptr;
int settingDraft = 0;
bool panelOk = false;
bool cardOk = false;
bool cardInitialized = false;
unsigned bootSdRetries = 0;
uint32_t bootSdAttemptAt = 0;
char bootSdProbe[176] = "not run";
bool flashOk = false;
bool dirty = true;
uint32_t lastInput = 0;
PowerClicks powerClicks;
uint32_t lockPollStarted = 0;
uint32_t remotePairStarted = 0;
String serialCommand;
constexpr uint32_t LockMarker = 0x59314c4b;
RTC_DATA_ATTR uint32_t retainedLock = 0;
struct LockPage {
    Page page;
    Page settingsReturn;
    unsigned selection;
    unsigned tab;
    unsigned homeSelection;
    Page readerReturn;
    unsigned readerFocus;
    char location[512];
    char image[512];
    char readerLocation[512];
    ReadingMode mode;
    bool wereadLocalFromOnlineMenu;
    unsigned wereadOnlineFocus;
    unsigned wereadShelfFocus;
    unsigned fanqieCacheFocus;
    bool openingWeReadShelf;
    bool waitingForWeRead;
    char wereadLoginBookId[64];
};
RTC_DATA_ATTR LockPage lockedPage{};
RTC_DATA_ATTR uint8_t lockedMode = 0;
RTC_DATA_ATTR bool lockedWithTemporaryImage = false;
RTC_DATA_ATTR Recorder::Result lockedRecordingResult = Recorder::Result::None;
RTC_DATA_ATTR char visibleMessages[4600]{};
RTC_DATA_ATTR bool visibleTodo = false;
uint32_t timerPowerPressedAt = 0;
constexpr auto TodoFile = "/.y1-todo.txt";
constexpr auto TodoStage = "/.y1-todo.tmp";
constexpr auto TodoPrevious = "/.y1-todo.tmp.previous";
constexpr auto LegacyTodoFile = "/y1-todo.txt";
constexpr size_t TodoSnapshotLimit = 4600;

bool pressed(unsigned index) {
    return digitalRead(y1hw::Keys[index]) == (index == y1hw::PowerKeyIndex ? HIGH : LOW);
}

unsigned cycle(int index, int count) {
    return (index % count + count) % count;
}

void readKeys(void*) {
    bool raw[y1hw::KeyCount]{};
    bool stable[y1hw::KeyCount]{};
    bool held[y1hw::KeyCount]{};
    uint32_t changed[y1hw::KeyCount]{};
    uint32_t onset[y1hw::KeyCount]{};
    uint32_t recorderChordStarted = 0;
    bool recorderChordSent = false;
    const bool wakingLocked = retainedLock == LockMarker;
    for (unsigned i = 0; i < y1hw::KeyCount; ++i) {
        raw[i] = stable[i] = held[i] = !wakingLocked && pressed(i);
        onset[i] = millis();
    }
    for (;;) {
        const auto now = millis();
        for (unsigned i = 0; i < y1hw::KeyCount; ++i) {
            const bool down = pressed(i);
            const auto key = static_cast<Key>(i);
            const bool supportsHold = key == Key::One || key == Key::Power;
            if (down != raw[i]) { raw[i] = down; changed[i] = now; }
            if (down != stable[i] && now - changed[i] >= 22) {
                stable[i] = down;
                if (down) {
                    onset[i] = now;
                    held[i] = false;
                }
                if (key == Key::Power && down) {
                    const Event event{key, false, true, now};
                    if (!locking) xQueueSend(keys, &event, 0);
                } else if ((!supportsHold && down) || (supportsHold && !down && !held[i])) {
                    const Event event{key, false, false, now};
                    if (!locking) xQueueSend(keys, &event, 0);
                }
            }
        }

        const unsigned one = static_cast<unsigned>(Key::One);
        const unsigned four = static_cast<unsigned>(Key::Four);
        if (!stable[one] || !stable[four]) {
            recorderChordStarted = 0;
            recorderChordSent = false;
        } else if (!recorderChordStarted) {
            recorderChordStarted = now;
        }
        if (recorderChordStarted && !recorderChordSent && now - recorderChordStarted >= PowerHoldMs) {
            held[one] = true;
            recorderChordSent = true;
            const Event event{Key::RecorderShortcut, true, false, now};
            if (!locking) xQueueSend(keys, &event, 0);
        }

        for (unsigned i = 0; i < y1hw::KeyCount; ++i) {
            const auto key = static_cast<Key>(i);
            const bool supportsHold = key == Key::One || key == Key::Power;
            if (supportsHold && stable[i] && !held[i] && now - onset[i] >= PowerHoldMs) {
                held[i] = true;
                const Event event{key, true, false, now};
                if (!locking) xQueueSend(keys, &event, 0);
            }
            if (key == Key::Power && stable[i] && now - onset[i] >= PowerRestartMs) {
                retainedLock = 0;
                esp_restart();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(12));
    }
}

void startKeyReader() {
    keys = xQueueCreate(24, sizeof(Event));
    xTaskCreatePinnedToCore(readKeys, "keys", 3000, nullptr, 3, nullptr, 0);
}

bool timerWakeRequested() {
    if (timerPowerPressedAt) return true;
    Event event;
    while (xQueueReceive(keys, &event, 0) == pdTRUE) {
        if (event.key == Key::Power && event.down) {
            timerPowerPressedAt = event.sampledAt;
            return true;
        }
    }
    return false;
}

bool isWeReadOnlineShelf(Page target) {
    return target == Page::WeReadShelf || target == Page::WeReadShelfMenu;
}

ReadingMode homeReadingMode() { return static_cast<ReadingMode>(settings.get(Setting::HomeSpace)); }

void setActiveReadingMode(ReadingMode mode) {
    if (readingMode == ReadingMode::Fanqie && readingMode != mode) fqPages.invalidate();
    readingMode = mode;
    reader.setMode(mode);
}

void enter(Page target, unsigned focus = 0) {
    if(page==Page::Reader && target!=Page::Reader) {
        wrSource.clear(); wrChecked.clear(); wrAdvance = false;
        if (target != Page::Menu && target != Page::Chapters) wrBound.clear();
        if(wereadJobActive && wereadJob==WeReadJob::Neighbor) weread.cancelOperation();
    }
    const bool offlineShelf = isWeReadOnlineShelf(target) && !wifiStation.connected();
    if (offlineShelf) {
        target = Page::Home;
        focus = WeReadHomeOnlineAction;
    }
    if (target == Page::Home) {
        setActiveReadingMode(homeReadingMode());
        const unsigned count = tab == 0 ? ReadingMenus[unsigned(readingMode)].count :
            tab == 1 ? std::size(AppActions) : settingsGroupCount;
        focus = min(focus, count - 1);
    }
    if (target == Page::WeReadCache) {
        wereadCachedBooks = weread.cachedBooks();
        focus = wereadCachedBooks.empty() ? 0 : min(focus, unsigned(wereadCachedBooks.size() - 1));
    }
    if (target == Page::WeReadRange) focus = min(focus, unsigned(wrCatalog->chapterIds.size()));
    if (target == Page::WeReadShelf)
        focus = weread.books().empty() ? 0 : min(focus, unsigned(weread.books().size() - 1));
    if (target == Page::FanqieShelf)
        focus = fanqie.shelf().empty() ? 0 : min(focus, unsigned(fanqie.shelf().size()-1));
    if (target == Page::FanqieCatalog) focus = min(focus, FanqieCatalogActions - 1 + unsigned(fanqie.chapters().size()));
    if (target == Page::FanqieCachedCatalog)
        focus = min(focus, unsigned(fanqie.chapters().size()));
    if (target == Page::Reader && readingMode == ReadingMode::Fanqie && fqPages.done() &&
        (!fqPages.chapters() || fqPages.measured() != fqPages.chapters())) fqPages.invalidate();
    reader.setReading(target == Page::Reader);
    page = target;
    wifiPassword.clear();
    dialog = Dialog::None;
    selection = focus;
    message = offlineShelf ? "在线书架需要 Wi-Fi" : "";
    dirty = true;
}

// Catalogs can also be used by the download workers. Retire them only on the
// UI thread, after completed jobs have been handled and navigation has settled.
void releaseUnusedOnlineCatalogs() {
    const bool readerContext = page == Page::Reader || page == Page::Menu || page == Page::Chapters ||
        ((page == Page::Settings || page == Page::Fonts) && returnFromSettings == Page::Menu);
    const bool fanqieReading = readerContext && readingMode == ReadingMode::Fanqie;
    const bool fanqieCatalog = page == Page::FanqieCatalog || page == Page::FanqieCachedCatalog ||
        page == Page::FanqieRange || page == Page::FanqieDownload || page == Page::FanqieLoading ||
        page == Page::FanqieLogin || page == Page::FanqieProgress || (page == Page::Wifi && waitingForFanqieWifi);
    const bool wrCatalogInUse = (readerContext && readingMode == ReadingMode::WeRead) ||
        page == Page::WeReadDetail || page == Page::WeReadIntro || page == Page::WeReadRange ||
        page == Page::WeReadLoading || page == Page::WeReadProgress || page == Page::WeReadLogin ||
        (page == Page::Wifi && waitingForWeRead);
    unsigned fqRows = 0, wrRows = 0;
    if (!fanqieJobActive && !fanqieReading && !fanqieCatalog) {
        fqRows = fanqie.releaseCatalog();
        fqPages.release();
    }
    if (!wereadJobActive && !wrCatalogInUse && (!wrCatalogBook.isEmpty() || wrReadingCatalog)) {
        wrRows = wrCatalog->chapterIds.size();
        if (wrReadingCatalog && wrReadingCatalog != wrCatalog) wrRows += wrReadingCatalog->chapterIds.size();
        wrReadingCatalog.reset();
        *wrCatalog = {};
        wrCatalogBook.clear();
        wrBound.clear();
    }
    if (fqRows || wrRows) {
        constexpr auto caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        Serial.printf("Y1 catalogs released fq=%u wr=%u internal=%u largest=%u\n", fqRows, wrRows,
            unsigned(heap_caps_get_free_size(caps)), unsigned(heap_caps_get_largest_free_block(caps)));
    }
}

void enterReaderWithFullRefresh() {
    readerNeedsFullRefresh = true;
    enter(Page::Reader);
}

void queueWeReadProgress() {
    if (!cardOk || !reader.ready() || !reader.path().startsWith("/WeRead/")) return;
    const auto offset = reader.textOffset();
    if (offset == wereadSavedOffset) return;
    const String path = weread.pendingPath(reader.path());
    if (path.isEmpty()) return;
    WeReadPosition progress;
    if (!weread.localPosition(reader.path(), offset, progress, reader.percent())) return;
    String title = progress.title;
    title.replace('\n', ' ');
    title.replace('\r', ' ');
    title.replace('\t', ' ');
    const String record = '\n' + progress.chapterId + '\t' + String(progress.index) + '\t' +
        String(progress.offset) + '\t' + String(progress.percent) + '\t' + title + "\t\n";
    const String directory = path.substring(0, path.lastIndexOf('/'));
    if (!SD.exists(directory) && !SD.mkdir(directory)) return;
    File file = SD.open(path, FILE_APPEND);
    if (!file || file.print(record) != record.length()) return;
    file.close();
    wereadSavedOffset = offset;
}

String readPendingWeRead(const String& path, WeReadPosition& progress) {
    File file = SD.open(path);
    String latest;
    while (file && file.available()) {
        const String line = file.readStringUntil('\n');
        const int id = line.indexOf('\t');
        const int index = line.indexOf('\t', id + 1);
        const int offset = line.indexOf('\t', index + 1);
        const int percent = line.indexOf('\t', offset + 1);
        if (id <= 0 || index <= id || offset <= index || percent <= offset ||
            line.indexOf('\t', percent + 1) != int(line.length()) - 1) continue;
        progress.chapterId = line.substring(0, id);
        progress.index = line.substring(id + 1, index).toInt();
        progress.offset = line.substring(index + 1, offset).toInt();
        progress.percent = line.substring(offset + 1, percent).toInt();
        progress.title = line.substring(percent + 1, line.length() - 1);
        latest = line;
    }
    return latest;
}

bool startWeReadJob(WeReadJob job) {
    if (wereadJobActive) return false;
    if (job == WeReadJob::DownloadCatalog || job == WeReadJob::Details) {
        wrReadingCatalog.reset(); wrBound.clear();
        wrCatalog = std::make_shared<WeReadDetails>(); wrCatalogBook=wereadSelectedBook.bookId;
    }
    weread.resetOperation();
    wereadJob = job;
    wereadCompleted = 0;
    wereadPreviews = 0;
    wereadJobDone.store(false);
    if (xTaskCreatePinnedToCore([](void*) {
            switch (wereadJob) {
                case WeReadJob::Details:
                case WeReadJob::DownloadCatalog:
                    wereadJobSucceeded = weread.loadDetails(wereadSelectedBook, *wrCatalog);
                    break;
                case WeReadJob::Neighbor:
                    wereadJobSucceeded=weread.downloadBook(wrReadingBook,*wrReadingCatalog,wrTarget,wrTarget,wrImages,wrNeighborResult);
                    break;
                case WeReadJob::Chapter:
                    wereadJobSucceeded=weread.downloadBook(wereadSelectedBook,*wrCatalog,wrChapter,wrChapter,wereadImages,wereadJobPath);
                    break;
                case WeReadJob::Download:
                    wereadJobSucceeded = weread.downloadBook(wereadSelectedBook, *wrCatalog, wereadFirst,
                        wereadLast, wereadImages, wereadJobPath);
                    break;
                case WeReadJob::Apply:
                case WeReadJob::Compare:
                    wereadLocalPosition = {};
                    if (!weread.localPosition(wereadJobPath, wereadDeviceOffset, wereadLocalPosition, wereadDevicePercent))
                        wereadLocalPosition = {};
                    wereadJobSucceeded = weread.pullProgress(wereadJobPath, wereadCloudPosition);
                    wereadCloudMapped = wereadJobSucceeded &&
                        weread.locateProgress(wereadJobPath, wereadCloudPosition, wereadCloudOffset);
                    wrCloudChapterPath.clear();
                    if (!wereadCloudMapped && wereadJobSucceeded && wereadJobPath.indexOf(".serial/")>=0 && wereadCloudPosition.hasChapterOffset) {
                        WeReadBook b; b.bookId=wereadJobPath.substring(wereadJobPath.lastIndexOf('/')+1,wereadJobPath.length()-5);
                        const String dest=weread.serialPath(b,wereadCloudPosition.chapterId);
                        if(dest.length() && dest!=wereadJobPath && SD.exists(WeReadClient::archivePath(SD,dest))) {
                            wrCloudChapterPath=dest; wereadCloudMapped=true;
                        }
                    }
                    break;
                case WeReadJob::Upload:
                    wereadJobSucceeded = weread.pushProgress(wereadJobPath, wereadDeviceOffset, wereadDevicePercent);
                    break;
                case WeReadJob::OpenShelf:
                case WeReadJob::Shelf:
                    wereadJobSucceeded = weread.syncShelf();
                    break;
                case WeReadJob::Covers:
                    for (const auto& book : wereadCoverBatch) {
                        if (weread.cancelled()) break;
                        weread.fetchCover(book);
                    }
                    break;
                case WeReadJob::Pending:
                    wereadJobSucceeded = weread.pushProgress(wereadPendingBook, wereadPending);
                    break;
            }
            wereadJobDone.store(true);
            vTaskDelete(nullptr);
        }, "weread-job", 16384, nullptr, 1, nullptr, 0) != pdPASS) {
        message = "无法开始微信读书任务";
        dirty = true;
        return false;
    }
    wereadJobActive = true;
    if (job != WeReadJob::Covers && job != WeReadJob::Pending && job != WeReadJob::Neighbor) enter(Page::WeReadLoading);
    return true;
}

void serviceWeReadBackground() {
    if (wereadJobActive || wereadForegroundWaiting || transfer.active() ||
        page == Page::Wifi || page == Page::WeReadLogin || page == Page::WeReadProgress ||
        dialog != Dialog::None || weread.busyLogin()) return;
    if (locking || page != Page::WeReadShelf || !cardOk || !wifiStation.connected() || !weread.hasSession()) return;
    const unsigned current = selection / CoversPerPage;
    if (wereadCoverPage == current) return;
    wereadCoverPage = current;
    wereadCoverBatch.clear();
    const auto& books = weread.books();
    const unsigned first = current * CoversPerPage;
    for (unsigned i = first; i < books.size() && i < first + CoversPerPage; ++i) {
        if (books[i].cover.length() && !SD.exists(WeReadClient::coverPath(books[i]))) wereadCoverBatch.push_back(books[i]);
    }
    if (!wereadCoverBatch.empty()) startWeReadJob(WeReadJob::Covers);
}

bool drawWeReadCover(const WeReadBook& book, int x, int y) {
    return drawImageFile(SD, screen, WeReadClient::coverPath(book), x, y,
        Library::CoverWidth, Library::CoverHeight, settings.get(Setting::Picture));
}

void requestWeReadJob(WeReadJob job);
void openBook(String book, bool rememberOrigin = true, bool compare = true, uint32_t position = UINT32_MAX);

void showWeReadDetails(const WeReadBook& book) {
    wereadSelectedBook = book; wrDetailFromCatalog=false;
    requestWeReadJob(WeReadJob::Details);
}

const WeReadBook* selectedWeReadShelfBook() {
    const auto& books = weread.books();
    return wereadShelfFocus < books.size() ? &books[wereadShelfFocus] : nullptr;
}

unsigned weReadShelfMenuOffset() {
    return selectedWeReadShelfBook() ? 0 : unsigned(WeReadShelfAction::Refresh);
}

void requestWeReadDownload() {
    // A batch may replace a preview or upgrade a text-only copy to include images.
    if (reader.ready() && reader.path().startsWith("/WeRead/") && reader.path().endsWith("/"+wereadSelectedBook.bookId+".epub")) {
        queueWeReadProgress(); reader.close();
    }
    requestWeReadJob(WeReadJob::Download);
}

const char* weReadCatalogMessage(WeReadCatalogIssue issue) {
    switch (issue) {
        case WeReadCatalogIssue::TooLarge: return "目录过大，无法加载";
        case WeReadCatalogIssue::NoMemory: return "内存不足，无法加载目录";
        case WeReadCatalogIssue::Storage: return "目录保存失败，请检查 SD 卡";
        case WeReadCatalogIssue::Invalid: return "微信目录数据不完整，请重试";
        default: return "获取微信读书章节目录失败";
    }
}

bool canCancelWeReadDownload() {
    return wereadJob == WeReadJob::Chapter || wereadJob == WeReadJob::Download || wereadJob == WeReadJob::DownloadCatalog;
}

void returnFromWeReadDownload() {
    if (wereadJob == WeReadJob::Chapter) enter(Page::WeReadRange,wrChapter+1);
    else if (wereadJob == WeReadJob::DownloadCatalog) enter(Page::WeReadShelfMenu);
    else enter(Page::WeReadDetail, 6);
}

void captureWeReadQr(esp_qrcode_handle_t qr) {
    wereadQrSize = esp_qrcode_get_size(qr);
    wereadQrReady = wereadQrSize > 0 && wereadQrSize <= 57;
    if (!wereadQrReady) return;
    for (int y = 0; y < wereadQrSize; ++y) {
        for (int x = 0; x < wereadQrSize; ++x) {
            wereadQrModules[y * wereadQrSize + x] = esp_qrcode_get_module(qr, x, y);
        }
    }
}

bool prepareWeReadQr() {
    wereadQrReady = false;
    esp_qrcode_config_t config = ESP_QRCODE_CONFIG_DEFAULT();
    config.display_func = captureWeReadQr;
    config.max_qrcode_version = 10;
    config.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
    return esp_qrcode_generate(&config, weread.qrUrl().c_str()) == ESP_OK && wereadQrReady;
}

void showBusyPopup(const char* heading, Y1Epd::Refresh mode = Y1Epd::Refresh::Frame);

void scanWifiChoices() {
    selection = 0;
    message.clear();
    // Scan before advertising phone provisioning over BLE to reserve internal RAM for Wi-Fi.
    if (phone.linked()) {
        message = "请先断开手机连接再扫描";
        dirty = true;
        return;
    }
    if (phone.on()) phone.stop();
    if (!wifiStation.startScan()) {
        message = "正在连接 Wi-Fi";
    }
    dirty = true;
}

void openSavedWifi(unsigned focus = 0) {
    savedWifiNames.clear();
    wifiStation.savedNetworks(savedWifiNames);
    enter(Page::SavedWifi, savedWifiNames.empty() ? 0 : min(focus, unsigned(savedWifiNames.size() - 1)));
}

const char* wifiScanMessage(bool afterConnect) {
    if (wifiStation.scanFailed()) return "扫描失败，请重新扫描";
    if (!wifiStation.networkCount()) return "未找到可用的 Wi-Fi";
    return afterConnect ? "Wi-Fi 连接失败，请选择网络" : "请选择 Wi-Fi";
}

void showWifiChoicesAfterFailure() {
    if (!wifiStation.hasScanResults() && !wifiStation.scanFailed()) {
        scanWifiChoices();
        return;
    }
    message = wifiScanMessage(true);
    dirty = true;
}

void startWeReadWifi() {
    waitingForWeRead = true;
    enter(Page::Wifi);
    if (!wifiStation.connectKnown()) showWifiChoicesAfterFailure();
}

void captureFanqieQr(esp_qrcode_handle_t qr) {
    fanqieQrSize = esp_qrcode_get_size(qr);
    if (fanqieQrSize < 1 || fanqieQrSize > FanqieQrMax) { fanqieQrSize = 0; return; }
    memset(fanqieQrModules, 0, sizeof(fanqieQrModules));
    for (int y = 0; y < fanqieQrSize; ++y) for (int x = 0; x < fanqieQrSize; ++x) {
        const int i = y * fanqieQrSize + x;
        if (esp_qrcode_get_module(qr, x, y)) fanqieQrModules[i / 8] |= 1 << (i % 8);
    }
}

bool isFanqieDownload(FanqieJob job) {
    return job == FanqieJob::Chapter || job == FanqieJob::DownloadRange || job == FanqieJob::Updates || job == FanqieJob::Neighbor || job == FanqieJob::Apply;
}

bool startFanqieJob(FanqieJob job) {
    if (fanqieJobActive) return false;
    if (isFanqieDownload(job)) {
        fanqie.resetDownload();
        fanqieCompleted = 0;
        if (job == FanqieJob::DownloadRange && reader.ready() && reader.path().startsWith("/Fanqie/")) {
            reader.save();
            reader.close();
        }
    }
    fanqieJob = job;
    fanqieJobDone.store(false);
    if (xTaskCreatePinnedToCore([](void*) {
            switch (fanqieJob) {
                case FanqieJob::Login: fanqieSucceeded = fanqie.startLogin(); break;
                case FanqieJob::Poll: fanqiePoll = fanqie.pollLogin(); break;
                case FanqieJob::Shelf: fanqieSucceeded = fanqie.syncShelf(); break;
                case FanqieJob::Catalog: fanqieSucceeded = fanqie.fetchCatalog(fanqieBook); break;
                case FanqieJob::Neighbor:
                case FanqieJob::Chapter: fanqieChapterResult = fanqie.download(fanqieBook, fanqieChapter); break;
                case FanqieJob::DownloadRange: fanqieBatch = fanqie.downloadRange(fanqieBook, fanqieFirst, fanqieLast); break;
                case FanqieJob::Updates: fanqieSucceeded = fanqie.downloadUpdates(fanqieBook, fanqieBatch); break;
                case FanqieJob::Compare:
                    fanqieSucceeded = fanqie.readProgress(fanqieSyncBook.id, fanqieCloud) &&
                        fanqie.locateProgress(fanqieSyncBook, fanqieDevice, fanqieCloud, fanqieLocal, fanqieRemote);
                    break;
                case FanqieJob::Upload:
                    fanqieSucceeded = fanqie.uploadProgress(fanqieSyncBook.id, fanqieDevice, fanqieCloud);
                    break;
                case FanqieJob::Apply:
                    fanqieChapterResult = fanqie.download(fanqieSyncBook, fanqieRemote);
                    break;
            }
            // Include the cover in the download, even if the user never stays on the shelf.
            if (((fanqieJob == FanqieJob::Chapter && (fanqieChapterResult == FanqieClient::Download::Body ||
                  fanqieChapterResult == FanqieClient::Download::Preview)) ||
                 ((fanqieJob == FanqieJob::DownloadRange || fanqieJob == FanqieJob::Updates) &&
                  (fanqieBatch.bodies || fanqieBatch.previews) && !fanqie.cancelled() && !fanqieBatch.disconnected)) &&
                fanqie.fetchCover(fanqieBook)) fanqieCoverDraw = true;
            fanqieJobDone.store(true);
            vTaskDelete(nullptr);
        }, "fanqie-job", 12288, nullptr, 1, nullptr, 0) != pdPASS) return false;
    fanqieJobActive = true;
    if (job != FanqieJob::Poll && !(job == FanqieJob::Neighbor && fanqieNeighborBackground)) enter(Page::FanqieLoading);
    return true;
}

void requestFanqieJob(FanqieJob job) {
    if (wereadJobActive || weread.busyLogin() || fanqieJobActive) {
        message = "正在处理其他下载，请稍后";
        dirty = true;
        return;
    }
    fanqieJob = job;
    if (job == FanqieJob::Neighbor) fanqieReturn = Page::Reader;
    else if (fanqieSyncLogin || job == FanqieJob::Compare) fanqieReturn = fanqieSyncFromMenu ? Page::Menu : Page::Home;
    else if (page == Page::FanqieProgress || page == Page::FanqieCatalog || page == Page::FanqieCachedCatalog || page == Page::FanqieDownload) fanqieReturn = page;
    else fanqieReturn = Page::FanqieShelf;
    fanqieReturnFocus = page == Page::FanqieLogin ? 0 : selection;
    if (fanqieReturn == Page::Menu || fanqieReturn == Page::Home) fanqieReturnFocus = fanqieSyncFocus;
    if (!wifiStation.connected()) {
        waitingForFanqieWifi = true;
        enter(Page::Wifi);
        if (!wifiStation.connectKnown()) showWifiChoicesAfterFailure();
    } else if (!startFanqieJob(job)) {
        fanqieSyncLogin = false;
        enter(fanqieReturn, fanqieReturnFocus);
        message = "无法开始番茄任务";
        dirty = true;
    }
}

void finishFanqieProgress() {
    fanqieSyncLogin = false;
    enter(fanqieSyncFromMenu ? Page::Menu : Page::Home, fanqieSyncFocus);
}

void openFanqieProgressChapter() {
    const String path = FanqieClient::chapterPath(fanqieSyncBook, fanqieRemote);
    const auto offset = fanqieCloud.cursor ? fanqie.localOffset(path, *fanqieCloud.cursor) : std::nullopt;
    if (fanqieCloud.cursor && !offset && !fanqieChapterOnly) {
        // A newly downloaded chapter can reveal the mismatch only after the user selected Apply.
        fanqieChapterOnly = true;
        enter(Page::FanqieProgress);
        message = "段落无法对应，可选择打开章首";
        return;
    }
    finishFanqieProgress();
    openBook(path, !fanqieSyncFromMenu, false, offset.value_or(0));
    if (offset && page == Page::Reader) reader.alignSyncedParagraphEnd();
    if (!offset && page == Page::Reader) message = "已打开章首，未精确同步";
}

bool canApplyFanqieProgress() {
    return fanqieRemote.id.length() && !fanqieDevice.samePlace(fanqieCloud) &&
        (fanqieCloud.cursor || fanqieDevice.chapter != fanqieCloud.chapter);
}

void compareFanqieProgress(const String& path) {
    if (fanqieJobActive || wereadJobActive || weread.busyLogin()) { message = "其他任务进行中，请稍后"; dirty = true; return; }
    const int slash = path.lastIndexOf('/');
    if (!path.startsWith("/Fanqie/") || slash < 9 || !path.endsWith(".txt")) {
        message = "请先打开一本番茄小说"; dirty = true; return;
    }
    reader.save();
    uint32_t offset = 0;
    if (reader.ready() && reader.path() == path) offset = reader.textOffset();
    else {
        const auto& history = reader.history();
        const auto last = std::find_if(history.begin(), history.end(), [&](const auto& entry) { return entry.path == path; });
        if (last != history.end()) offset = last->offset;
    }
    const auto cursor = fanqie.localCursor(path, offset);
    if (!cursor) { message = "无法读取本机章内位置"; dirty = true; return; }
    fanqieSyncBook = fanqie.bookById(path.substring(8, slash));
    fanqieDevice = {path.substring(slash + 1, path.length() - 4).c_str(), 0, cursor};
    fanqieSyncFromMenu = page == Page::Menu;
    fanqieSyncFocus = selection;
    fanqieSyncLogin = !fanqie.hasSession();
    requestFanqieJob(fanqieSyncLogin ? FanqieJob::Login : FanqieJob::Compare);
}

bool prepareBook(const String& book, uint32_t position = UINT32_MAX);

bool openNeighbor() {
    if (!prepareBook(FanqieClient::chapterPath(fanqieBook, fanqieChapter))) return false;
    fanqieNeighborCheckedPath.clear();
    fanqieNeighborFailed = false;
    reader.goToTextEdge(fanqieNeighborDirection < 0);
    reader.save();
    enterReaderWithFullRefresh();
    return true;
}

void failFanqieNeighborPrefetch(const String& reason);
void beginFanqieNeighborPrefetch(const FanqieChapter& chapter, const String& sourcePath, bool advance);
void maybePrefetchFanqieNeighbor();
void finishFanqieNeighborPrefetch(bool downloaded);

// The worker owns its catalog/book/target until completion. Only the UI thread
// opens a chapter, and only after an explicit turn on the same reader page.
bool wrSerialReading() {
    return page==Page::Reader && !locking && dialog==Dialog::None && reader.ready() && readingMode==ReadingMode::WeRead && reader.path().indexOf(".serial/")>=0;
}
int wrChapterIndex(const WeReadBook& book, const WeReadDetails& catalog, const String& path) {
    const int slash = path.lastIndexOf('/');
    const int sep = path.lastIndexOf('-', slash);
    if (sep < 0) return -1;
    const String cid = path.substring(sep + 1, slash);
    if (weread.serialPath(book, cid) != path) return -1;
    return chapternav::byId(catalog.chapterIds, cid.c_str(), [](const auto& id) -> const auto& { return id; });
}

unsigned wrCatalogFocus() {
    const auto& book = wereadSelectedBook;
    const bool current = reader.ready() && readingMode == ReadingMode::WeRead &&
                         (reader.path().endsWith("/" + book.bookId + ".epub") ||
                          reader.path() == "/WeRead/" + book.bookId + ".txt");
    const String path = current ? reader.path() : weread.cachedBook(book);
    if (path.isEmpty()) return 1;
    if (current && wrBound == path && wrReadingCatalog == wrCatalog && wrIndex >= 0) return wrIndex + 1;
    if (path.indexOf(".serial/") >= 0) {
        const int row = wrChapterIndex(book, *wrCatalog, path);
        return row < 0 ? 1 : row + 1;
    }
    uint32_t offset = current ? reader.textOffset() : 0;
    if (!current) for (const auto& record : reader.history()) {
        if (record.path == path) { offset = record.offset; break; }
    }
    const String id = weread.chapterIdAt(path, offset);
    const int row = chapternav::byId(wrCatalog->chapterIds, id.c_str(), [](const auto& uid) -> const auto& { return uid; });
    return row < 0 ? 1 : row + 1;
}

void bindWrChapter() {
    if (wrBound==reader.path() || (wereadJobActive && wereadJob==WeReadJob::Neighbor)) return;
    wrBound=reader.path(); wrChecked.clear(); wrSource.clear(); wrFailed=false; wrIndex=-1;
    const int slash=wrBound.lastIndexOf('/');
    const String id=wrBound.substring(slash+1,wrBound.length()-5);
    if (!wrReadingCatalog || wrReadingBook.bookId!=id || (id==wrCatalogBook && wrCatalog!=wrReadingCatalog)) {
        wrReadingBook={}; wrReadingBook.bookId=id; wrReadingBook.title=id;
        for(const auto& b:weread.books()) if(b.bookId==id){wrReadingBook=b;break;}
        if(id==wrCatalogBook && !wrCatalog->chapterIds.empty()) wrReadingCatalog=wrCatalog;
        else { wrReadingCatalog=std::make_shared<WeReadDetails>(); weread.cachedCatalog(wrReadingBook,*wrReadingCatalog); }
    }
    wrIndex = wrChapterIndex(wrReadingBook, *wrReadingCatalog, wrBound);
    if (wrIndex >= 0) weread.rememberSerial(wrBound);
}
void wrBoundaryFailure() {
    if(readerReturnPage==Page::WeReadRange) {
        reader.save(); queueWeReadProgress(); enter(Page::WeReadRange,wrCatalogFocus());
        message="未能获取相邻章节，已返回目录";
    } else message="已到已下载章节末尾";
    dirty=true;
}
bool wrOpenNeighbor(const String& path,int direction,unsigned target) {
    queueWeReadProgress();
    if(!prepareBook(path)) { wrBoundaryFailure(); return false; }
    reader.goToTextEdge(direction<0); reader.save(); wereadSavedOffset=UINT32_MAX;
    if(readerReturnPage==Page::WeReadRange) readerReturnFocus=target+1;
    enterReaderWithFullRefresh(); return true;
}
void wrNeighbor(int direction,bool turn) {
    bindWrChapter();
    if(wrBound!=reader.path() || wrIndex<0 || !wrReadingCatalog) {if(turn) wrBoundaryFailure();return;}
    if(!turn && wrChecked==wrBound) return;
    const int next=wrIndex+direction;
    if(next<0 || next>=int(wrReadingCatalog->chapterIds.size())) {
        if(!turn) wrChecked=wrBound;
        else {message=direction>0?"已到全书末尾":"已到全书开头"; dirty=true;} return;
    }
    if(wrSource.length()) {
        if(turn && wrSource==wrBound && wrDirection==direction) wrAdvance=true;
        else if(turn && direction!=wrDirection) {
            wrAdvance=false;
            const String other=weread.serialPath(wrReadingBook,wrReadingCatalog->chapterIds[next].c_str());
            if(other.length() && SD.exists(WeReadClient::archivePath(SD,other))) wrOpenNeighbor(other,direction,next);
        }
        return;
    }
    const String dest=weread.serialPath(wrReadingBook,wrReadingCatalog->chapterIds[next].c_str());
    if(dest.length() && SD.exists(WeReadClient::archivePath(SD,dest))) {
        if(turn) wrOpenNeighbor(dest,direction,next); else wrChecked=wrBound;
        return;
    }
    if(wrChecked==wrBound && wrFailed && wrDirection==direction) {if(turn) wrBoundaryFailure();return;}
    if(wereadJobActive || fanqieJobActive || weread.busyLogin()) return;
    wrTarget=next; wrDirection=direction; wrImages=wereadImages; wrFailed=false;
    wrSource=wrBound; wrChecked=wrBound; wrAdvance=turn;
    if(!wifiStation.connected() && !wifiStation.connecting()) wifiStation.connectKnown();
}
void serviceWrNeighbor() {
    if(!wrSource.length() || (wereadJobActive && wereadJob==WeReadJob::Neighbor)) return;
    if(!wrSerialReading() || reader.path()!=wrSource) {wrSource.clear();wrChecked.clear();return;}
    if(wifiStation.connecting() || wereadJobActive || fanqieJobActive || weread.busyLogin()) return;
    if(wifiStation.connected() && weread.hasSession() && startWeReadJob(WeReadJob::Neighbor)) return;
    wrSource.clear(); wrFailed=true; if(wrAdvance) wrBoundaryFailure();
}
void finishWrNeighbor() {
    const bool same=wrSerialReading() && wrSource==reader.path();
    wrSource.clear(); wrFailed=!wereadJobSucceeded;
    if(same && wrAdvance) {
        if(wereadJobSucceeded) wrOpenNeighbor(wrNeighborResult,wrDirection,wrTarget);
        else wrBoundaryFailure();
    }
    wrAdvance=false;
}
bool wrNearChapterEnd(size_t page, size_t total) { return page && page<=total && total-page<5; }
bool turnReadingPage(int direction) {
    if (page != Page::Reader || !reader.ready()) return false;
    if(wrSerialReading()) {
        if(reader.move(direction,false)) {wrAdvance=false; message.clear();return true;}
        wrNeighbor(direction,true);return false;
    }
    if (readingMode != ReadingMode::Fanqie) return reader.move(direction);
    if (reader.move(direction, false)) {
        fanqieNeighborAdvanceRequested = false;
        if (message == FanqieDownloadedEnd) message.clear();
        return true;
    }
    const String path = reader.path();
    const int slash = path.lastIndexOf('/');
    if (!path.startsWith("/Fanqie/") || slash < 9) return false;
    if (fanqieNeighborPrefetchPending) {
        if (direction > 0 && fanqieNeighborSourcePath == path) fanqieNeighborAdvanceRequested = true;
        return false;
    }
    if (fanqieJobActive) return false;

    const bool onlineCatalog = readerReturnPage == Page::FanqieCatalog;
    if (!onlineCatalog && direction > 0 && fanqieNeighborCheckedPath == path && fanqieNeighborFailed) {
        message = FanqieDownloadedEnd;
        dirty = true;
        return false;
    }
    const String id = path.substring(8, slash);
    const String chapterId = path.substring(slash + 1, path.length() - 4);
    if (fanqieBook.id != id) fanqieBook = fanqie.bookById(id);
    const bool downloadedOrder = !onlineCatalog && direction < 0;
    bool found = fanqie.adjacent(fanqieBook, chapterId, direction, downloadedOrder, fanqieChapter);
    if (!found && !onlineCatalog && !downloadedOrder)
        found = fanqie.adjacent(fanqieBook, chapterId, direction, true, fanqieChapter);
    if (!found) {
        message = fanqie.error();
        dirty = true;
        return false;
    }
    fanqieNeighborDirection = direction;
    if (fanqie.cached(fanqieBook, fanqieChapter) == FanqieClient::Cache::Missing) {
        if (direction > 0) beginFanqieNeighborPrefetch(fanqieChapter, path, true);
        else requestFanqieJob(FanqieJob::Neighbor);
        return false;
    }
    return openNeighbor();
}

void openFanqieCache(unsigned focus = 0) {
    fanqieCachedBooks = cardOk ? fanqie.cachedBooks() : std::vector<FanqieBook>{};
    enter(Page::FanqieCache, fanqieCachedBooks.empty() ? 0 : min(focus, unsigned(fanqieCachedBooks.size() - 1)));
}

String lastFanqiePath(const FanqieBook& book) {
    const String prefix = "/Fanqie/" + book.id + '/';
    if (reader.ready() && reader.path().startsWith(prefix)) return reader.path();
    String path = settings.storage().getString(modeRecentKey(ReadingMode::Fanqie), "");
    if (!path.startsWith(prefix) || !SD.exists(path)) {
        path.clear();
        for (const auto& record : reader.history()) {
            if (record.path.startsWith(prefix) && SD.exists(record.path)) { path = record.path; break; }
        }
    }
    return path;
}

unsigned fanqieCurrentRow() {
    const String path = lastFanqiePath(fanqieBook);
    if (path.isEmpty()) return 0;
    const String id = path.substring(path.lastIndexOf('/') + 1, path.length() - 4);
    const int row = chapternav::byId(fanqie.chapters(), id.c_str(), [](const auto& ch) -> const auto& { return ch.id; });
    return row < 0 ? 0 : row;
}

void resumeFanqieBook(const FanqieBook& book) {
    fanqieBook = book;
    String path = lastFanqiePath(book);
    if (path.isEmpty()) {
        if (!fanqie.readCatalog(book, true)) { message = "暂无可打开的章节"; dirty = true; return; }
        path = FanqieClient::chapterPath(book, fanqie.chapters().front());
    }
    openBook(path, true, false);
}

void restoreFanqieCatalog(const String& bookId, unsigned focus = UINT_MAX, bool offline = false) {
    const auto& books = fanqie.shelf();
    const auto found = std::find_if(books.begin(), books.end(), [&](const auto& book) { return book.id == bookId; });
    fanqieBook = fanqie.bookById(bookId);
    if (found != books.end()) fanqieShelfFocus = (found - books.begin());
    if (!fanqie.ensureCatalog(fanqieBook, offline)) {
        if (offline) openFanqieCache(fanqieCacheFocus);
        else enter(Page::FanqieShelf, fanqieShelfFocus);
        message = "暂无可打开的章节";
        return;
    }
    location = fanqieBook.id;
    if (focus == UINT_MAX) focus = (offline ? 1 : FanqieCatalogActions) + fanqieCurrentRow();
    enter(offline ? Page::FanqieCachedCatalog : Page::FanqieCatalog, focus);
}

bool readingFanqieNeighborSource() {
    return page == Page::Reader && readingMode == ReadingMode::Fanqie && reader.ready() &&
        reader.path() == fanqieNeighborSourcePath;
}

void clearFanqieNeighborPrefetch() {
    fanqieNeighborPrefetchPending = false;
    fanqieNeighborBackground = false;
    fanqieNeighborAdvanceRequested = false;
    fanqieNeighborSourcePath.clear();
}

void reportFanqieNeighborFailure(const String& reason) {
    if (readerReturnPage == Page::FanqieCatalog) {
        reader.save();
        restoreFanqieCatalog(readerReturnLocation);
        message = reason;
    } else {
        fanqieNeighborFailed = true;
        message = FanqieDownloadedEnd;
    }
    dirty = true;
}

void failFanqieNeighborPrefetch(const String& reason) {
    const bool sameReader = readingFanqieNeighborSource();
    clearFanqieNeighborPrefetch();
    if (sameReader) reportFanqieNeighborFailure(reason);
}

void beginFanqieNeighborPrefetch(const FanqieChapter& chapter, const String& sourcePath, bool advance) {
    fanqieChapter = chapter;
    fanqieNeighborDirection = 1;
    fanqieNeighborSourcePath = sourcePath;
    fanqieNeighborCheckedPath = sourcePath;
    fanqieNeighborFailed = false;
    fanqieNeighborPrefetchPending = true;
    fanqieNeighborAdvanceRequested = advance;
    if (!wifiStation.connected() && !wifiStation.connecting() && !wifiStation.connectKnown())
        failFanqieNeighborPrefetch("Wi-Fi 连接失败，已返回书籍目录");
}

void maybePrefetchFanqieNeighbor() {
    if (page != Page::Reader || !reader.ready() || readingMode != ReadingMode::Fanqie ||
        !reader.path().startsWith("/Fanqie/") || reader.path() == fanqieNeighborCheckedPath ||
        !reader.indexComplete() || !reader.pageCount() || fanqieNeighborPrefetchPending || fanqieJobActive) return;
    const size_t pageNumber = reader.pageNumber();
    const size_t totalPages = reader.pageCount();
    if (!pageNumber || pageNumber > totalPages || totalPages - pageNumber >= 5) return;

    const String path = reader.path();
    const int slash = path.lastIndexOf('/');
    if (slash < 9) return;
    fanqieNeighborCheckedPath = path;
    fanqieNeighborFailed = false;
    const String bookId = path.substring(8, slash);
    if (fanqieBook.id != bookId) fanqieBook = fanqie.bookById(bookId);
    FanqieChapter next;
    if (!fanqie.adjacent(fanqieBook, path.substring(slash + 1, path.length() - 4), 1, false, next) ||
        fanqie.cached(fanqieBook, next) != FanqieClient::Cache::Missing) return;
    beginFanqieNeighborPrefetch(next, path, false);
}

void finishFanqieNeighborPrefetch(bool downloaded) {
    if (!downloaded) {
        failFanqieNeighborPrefetch(fanqie.error().isEmpty() ?
            String("下一章下载失败，已返回书籍目录") : fanqie.error());
        return;
    }
    const bool advance = readingFanqieNeighborSource() && fanqieNeighborAdvanceRequested;
    const String sourcePath = fanqieNeighborSourcePath;
    const auto sourceOffset = reader.textOffset();
    clearFanqieNeighborPrefetch();
    if (advance && !openNeighbor()) {
        if (readerReturnPage != Page::FanqieCatalog) prepareBook(sourcePath, sourceOffset);
        reportFanqieNeighborFailure("无法打开下一章，已返回书籍目录");
    }
}

String recentBook(ReadingMode mode);

FanqieBook fanqieBookForPath(const String& path) {
    const int slash = path.lastIndexOf('/');
    return slash > 8 ? fanqie.bookById(path.substring(8, slash)) : FanqieBook{};
}

bool wrSerialCatalog() {
    return readingMode == ReadingMode::WeRead && reader.path().indexOf(".serial/") >= 0 &&
           wrReadingCatalog && wrBound == reader.path() && wrIndex >= 0;
}

// Only probe visible WeRead rows, and keep them across cursor/keypad redraws.
struct WrCachedRow { unsigned number = 0; bool downloaded = false; };
std::array<WrCachedRow, 16> wrCachedRows;

String wrLocalChapterPath(unsigned index) {
    const String path = weread.serialPath(wrReadingBook, wrReadingCatalog->chapterIds[index].c_str());
    return path.length() && SD.exists(WeReadClient::archivePath(SD, path)) ? path : String();
}

void openReaderChapters() {
    if (readingMode == ReadingMode::Fanqie) {
        fanqieBook = fanqieBookForPath(reader.path());
        if (readerReturnPage == Page::FanqieCatalog && fanqie.ensureCatalog(fanqieBook, false)) {
            location = fanqieBook.id;
            enter(Page::FanqieCatalog, FanqieCatalogActions + fanqieCurrentRow());
            return;
        }
        if (!fanqie.ensureCatalog(fanqieBook, true)) { message = "暂无已下载章节"; dirty = true; return; }
        location = "已下载章节";
        enter(Page::Chapters, fanqieCurrentRow());
        return;
    }
    if (readingMode == ReadingMode::WeRead && readerReturnPage == Page::WeReadRange && !wrCatalog->chapterIds.empty()) {
        enter(Page::WeReadRange, wrCatalogFocus());
        return;
    }
    if (readingMode == ReadingMode::WeRead && reader.path().indexOf(".serial/") >= 0) {
        if (!wrSerialCatalog() && wereadJobActive && wereadJob == WeReadJob::Neighbor) {
            message = "正在结束预加载，请稍后再试"; dirty = true; return;
        }
        bindWrChapter();
        if (!wrSerialCatalog()) {
            message = wrReadingCatalog && wrReadingCatalog->catalogIssue == WeReadCatalogIssue::NoMemory ?
                "内存不足，无法加载目录" : "请在在线书架更新本书目录";
            dirty = true;
            return;
        }
        wrCachedRows.fill({});
        location = "章节目录";
        enter(Page::Chapters, unsigned(wrIndex));
        return;
    }
    // Finish any pending local TOC expansion before resolving the saved offset.
    localFirstChapter = 1;
    localTotalChapters = reader.chapters().size();
    if (readingMode == ReadingMode::WeRead)
        weread.cachedRange(reader.path(), localFirstChapter, localTotalChapters);
    location = "章节目录";
    enter(Page::Chapters, reader.currentChapterIndex());
}

void drawFanqieCover(const FanqieBook& book, int x, int y) {
    library.drawCover(screen, book.id.isEmpty() ? String() : FanqieClient::coverPath(book),
        x, y, settings.get(Setting::Picture));
}

std::atomic<bool> fanqieCoverBusy{false};
Page fanqieCoverView = Page::Reader;
unsigned fanqieCoverPage = UINT_MAX, fanqieCoverNext = 0;
FanqieBook fanqieCoverBook;
String fanqieHomeCoverPath;
String fanqieCoverId;

bool requestFanqieCover(const FanqieBook& book) {
    if (book.id.isEmpty() || fanqie.hasCover(book)) return false;
    fanqieCoverBook = book;
    fanqieCoverBusy = true;
    if (xTaskCreatePinnedToCore([](void*) {
        if (fanqie.fetchCover(fanqieCoverBook)) fanqieCoverDraw = true;
        fanqieCoverBusy = false;
        vTaskDelete(nullptr);
    }, "fq-cover", 8192, nullptr, 1, nullptr, 0) == pdPASS) return true;
    fanqieCoverBusy = false;
    return false;
}

void serviceFanqieCovers() {
    const bool online = page == Page::FanqieShelf;
    const bool home = page == Page::Home && !tab && readingMode == ReadingMode::Fanqie;
    const bool bookPage = page == Page::FanqieCatalog || page == Page::FanqieDownload || page == Page::FanqieCachedCatalog;
    const bool visible = online || page == Page::FanqieCache || home || bookPage;
    if (fanqieCoverDraw.exchange(false)) {
        library.clearCovers();
        if (visible) dirty = true;
    }
    if (!visible) { fanqieCoverView = Page::Reader; return; }
    if (!wifiStation.connected()) { fanqieCoverView = Page::Reader; return; }
    if (dialog != Dialog::None || fanqieCoverBusy || fanqieJobActive || wereadJobActive || locking || !cardOk) return;
    if (bookPage) {
        if (page != fanqieCoverView || fanqieBook.id != fanqieCoverId) {
            fanqieCoverView = page;
            fanqieCoverId = fanqieBook.id;
            requestFanqieCover(fanqieBook);
        }
        return;
    }
    if (home) {
        if (!dirty && fanqieCoverView == Page::Home) return;
        const String path = recentBook(ReadingMode::Fanqie);
        if (fanqieCoverView != Page::Home || path != fanqieHomeCoverPath) {
            fanqieCoverView = Page::Home;
            fanqieHomeCoverPath = path;
            if (path.length()) requestFanqieCover(fanqieBookForPath(path));
        }
        return;
    }
    const unsigned current = selection / CoversPerPage;
    if (page != fanqieCoverView || current != fanqieCoverPage) {
        fanqieCoverPage = current;
        fanqieCoverView = page;
        fanqieCoverNext = current * CoversPerPage;
    }
    const auto& books = online ? fanqie.shelf() : fanqieCachedBooks;
    while (fanqieCoverNext < books.size() && fanqieCoverNext < (current + 1) * CoversPerPage) {
        if (requestFanqieCover(books[fanqieCoverNext++])) break;
    }
}

void serviceFanqie() {
    if (page == Page::Wifi && waitingForFanqieWifi && !wifiStation.connecting() && wifiStation.connected()) {
        waitingForFanqieWifi = false;
        if (!startFanqieJob(fanqieJob)) {
            fanqieSyncLogin = false;
            enter(fanqieReturn, fanqieReturnFocus);
            message = "无法开始番茄任务";
        }
    }
    if (fanqieJobActive && fanqieJobDone.exchange(false)) {
        fanqieJobActive = false;
        lastInput = millis();
        switch (fanqieJob) {
            case FanqieJob::Login: {
                esp_qrcode_config_t config = ESP_QRCODE_CONFIG_DEFAULT();
                config.display_func = captureFanqieQr;
                config.max_qrcode_version = FanqieQrVersion;
                config.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
                fanqieQrSize = 0;
                if (fanqieSucceeded && esp_qrcode_generate(&config, fanqie.qrUrl().c_str()) != ESP_OK)
                    fanqieQrSize = 0;
                enter(Page::FanqieLogin);
                fanqieLoginStatus = fanqieQrSize ? "请用番茄小说 App 扫码" : fanqieSucceeded ?
                    String("无法显示番茄二维码") : fanqie.error();
                fanqieLoginStarted = millis();
                fanqiePollAt = millis() + 2200;
                break;
            }
            case FanqieJob::Poll:
                // Back may have closed the QR screen while this request was in flight.
                if (page != Page::FanqieLogin) break;
                if (fanqiePoll == FanqieClient::Poll::Ready) {
                    fanqieQrSize = 0;
                    if (fanqieSyncLogin) {
                        fanqieSyncLogin = false;
                        requestFanqieJob(FanqieJob::Compare);
                    } else requestFanqieJob(FanqieJob::Shelf);
                } else if (fanqiePoll == FanqieClient::Poll::Scanned) {
                    if (fanqieLoginStatus != "请在手机上确认登录") {
                        fanqieLoginStatus = "请在手机上确认登录";
                        dirty = true;
                    }
                } else if (fanqiePoll == FanqieClient::Poll::Expired || fanqiePoll == FanqieClient::Poll::Failed) {
                    fanqieQrSize = 0;
                    fanqieLoginStatus = fanqiePoll == FanqieClient::Poll::Expired ?
                        String("二维码已过期") : fanqie.error();
                    dirty = true;
                }
                fanqiePollAt = millis() + 2200;
                break;
            case FanqieJob::Shelf:
                if (fanqieSucceeded) fanqieShelfLoaded = true;
                enter(Page::FanqieShelf);
                message = fanqieSucceeded ? (fanqie.shelf().empty() ? "手机书架暂无书籍" : "书架已同步") : fanqie.error();
                break;
            case FanqieJob::Catalog:
                if (fanqieSucceeded || (fanqieReturn == Page::FanqieShelf && fanqie.readCatalog(fanqieBook))) {
                    location = fanqieBook.id;
                    enter(Page::FanqieCatalog, FanqieCatalogActions + fanqieCurrentRow());
                    if (!fanqieSucceeded) message = "已打开缓存目录";
                    else {
                        unsigned arrivals = 0;
                        for (const auto& ch : fanqie.chapters()) if (ch.newArrival) ++arrivals;
                        if (arrivals) message = "有 " + String(arrivals) + " 章可追更";
                    }
                } else {
                    enter(fanqieReturn, fanqieReturnFocus);
                    message = fanqie.error();
                }
                break;
            case FanqieJob::Neighbor:
                if (fanqieNeighborBackground) {
                    finishFanqieNeighborPrefetch(fanqieChapterResult == FanqieClient::Download::Body ||
                        fanqieChapterResult == FanqieClient::Download::Preview);
                } else {
                    enterReaderWithFullRefresh();
                    if (fanqieChapterResult == FanqieClient::Download::Body || fanqieChapterResult == FanqieClient::Download::Preview) openNeighbor();
                    else message = fanqieChapterResult == FanqieClient::Download::Cancelled ? String("已取消下载") : fanqie.error();
                }
                break;
            case FanqieJob::Chapter:
                enter(Page::FanqieCatalog, fanqieReturnFocus);
                if (fanqieChapterResult == FanqieClient::Download::Body || fanqieChapterResult == FanqieClient::Download::Preview)
                    openBook(FanqieClient::chapterPath(fanqieBook, fanqieChapter), true, false, pendingChapterOffset);
                else message = fanqieChapterResult == FanqieClient::Download::Cancelled ? String("已取消下载") : fanqie.error();
                break;
            case FanqieJob::Compare:
            case FanqieJob::Upload:
                if (!fanqieSucceeded && fanqie.loginRequired()) {
                    fanqieSyncLogin = true;
                    requestFanqieJob(FanqieJob::Login);
                } else if (fanqieSucceeded && fanqieJob == FanqieJob::Compare) {
                    fanqieChapterOnly = fanqieCloud.cursor && fanqieRemote.id.length() && !fanqieDevice.samePlace(fanqieCloud) &&
                        fanqie.cached(fanqieSyncBook, fanqieRemote) != FanqieClient::Cache::Missing &&
                        !fanqie.localOffset(FanqieClient::chapterPath(fanqieSyncBook, fanqieRemote), *fanqieCloud.cursor);
                    enter(Page::FanqieProgress);
                } else {
                    finishFanqieProgress();
                    message = fanqieSucceeded ? String("已上传到番茄云端") : fanqie.error();
                }
                break;
            case FanqieJob::Apply:
                if (fanqieChapterResult == FanqieClient::Download::Body || fanqieChapterResult == FanqieClient::Download::Preview) {
                    openFanqieProgressChapter();
                } else {
                    enter(Page::FanqieProgress);
                    message = fanqieChapterResult == FanqieClient::Download::Cancelled ? String("已取消") : fanqie.error();
                }
                break;
            case FanqieJob::Updates: {
                const bool offline = fanqieReturn == Page::FanqieCachedCatalog;
                if (offline) restoreFanqieCatalog(fanqieBook.id, 0, true);
                else enter(Page::FanqieCatalog, fanqieReturnFocus);
                if (!fanqieSucceeded) message = fanqie.error();
                else if (fanqie.cancelled()) message = "已取消，稍后可继续追更";
                else if (fanqieBatch.disconnected) message = "Wi-Fi 已断开，可继续追更";
                else if (!fanqie.pendingUpdates()) message = "已检查，暂无新章";
                else {
                    message = "新章 " + String(fanqie.pendingUpdates()) + " · 已存 " + String(fanqieBatch.bodies + fanqieBatch.previews);
                    if (fanqieBatch.previews) message += " · 试读 " + String(fanqieBatch.previews);
                    if (fanqieBatch.previewUnavailable) message += " · 无片段 " + String(fanqieBatch.previewUnavailable);
                    if (fanqieBatch.failed) message += " · 失败 " + String(fanqieBatch.failed);
                }
                break;
            }
            case FanqieJob::DownloadRange:
                fanqieBatchShown = true;
                enter(Page::FanqieDownload, 3);
                if (fanqieBatch.completed() < fanqieLast - fanqieFirst + 1) {
                    message = fanqieBatch.disconnected ? "Wi-Fi 已断开" : "已取消下载";
                } else if (fanqieBatch.bodies || fanqieBatch.previews) message = "批量下载结束";
                else message = fanqie.error().isEmpty() ? String("没有章节下载成功") : fanqie.error();
                break;
        }
    }
    if (fanqieNeighborPrefetchPending && !fanqieNeighborBackground) {
        if (!readingFanqieNeighborSource()) {
            fanqieNeighborCheckedPath.clear();
            clearFanqieNeighborPrefetch();
        } else if (!wifiStation.connecting() && wifiStation.connected()) {
            if (!fanqieJobActive && !wereadJobActive && !weread.busyLogin() && !fanqieCoverBusy) {
                fanqieNeighborBackground = true;
                if (!startFanqieJob(FanqieJob::Neighbor))
                    failFanqieNeighborPrefetch("无法开始下载下一章，已返回书籍目录");
            }
        } else if (!wifiStation.connecting()) {
            failFanqieNeighborPrefetch("Wi-Fi 连接失败，已返回书籍目录");
        }
    }
    if (fanqieJobActive && (fanqieJob == FanqieJob::DownloadRange || fanqieJob == FanqieJob::Updates)) {
        const auto completed = fanqie.completed();
        if (completed != fanqieCompleted) { fanqieCompleted = completed; dirty = true; }
    }
    if (page != Page::FanqieLogin || !fanqieQrSize || fanqieJobActive) return;
    if (millis() - fanqieLoginStarted >= 300000 || !wifiStation.connected()) {
        fanqieQrSize = 0;
        fanqieLoginStatus = wifiStation.connected() ? "二维码已过期" : "Wi-Fi 已断开";
        dirty = true;
    } else if (int32_t(millis() - fanqiePollAt) >= 0 && !startFanqieJob(FanqieJob::Poll)) {
        fanqieQrSize = 0;
        fanqieLoginStatus = "无法确认扫码状态，请重试";
        dirty = true;
    }
}

void showWeReadLogin() {
    if (!wifiStation.connected()) {
        startWeReadWifi();
        return;
    }
    showBusyPopup("正在获取登录二维码");
    wereadQrReady = false;
    if (weread.startLogin() && !prepareWeReadQr()) weread.expireLogin("获取二维码失败，请重试");
    enter(Page::WeReadLogin);
    lastInput = millis();
}

void requestWeReadJob(WeReadJob job) {
    if (wereadJobActive) {
        if (wereadJob == WeReadJob::Pending || wereadJob == WeReadJob::Covers || wereadJob == WeReadJob::Neighbor) {
            wereadForegroundJob = job;
            wereadForegroundWaiting = true;
            enter(Page::WeReadLoading);
            weread.cancelOperation();
        }
        return;
    }
    wereadJob = job;
    wereadRetriedLogin = false;
    if (!wifiStation.connected()) startWeReadWifi();
    else if (!weread.hasSession()) showWeReadLogin();
    else startWeReadJob(job);
}

void showReadingModes() {
    readingModesReturn = page;
    readingModesReturnFocus = selection;
    enter(Page::ReadingModes, unsigned(readingMode));
}

void openWeReadOnline(unsigned focus = 0) {
    wereadOnlineFocus = focus;
    requestWeReadJob(WeReadJob::OpenShelf);
}

void openWeReadLocal(bool fromOnlineMenu = false) {
    wereadLocalFromOnlineMenu = fromOnlineMenu;
    enter(Page::WeReadCache);
}

void showDialog(Dialog next) {
    reader.setReading(page == Page::Reader && next == Dialog::None);
    if (dialog == Dialog::WifiPassword && next != dialog) wifiPassword.clear();
    dialog = next;
    message.clear();
    dirty = true;
}

bool confirmWeReadCacheDeletion(const std::vector<WeReadBook>& books, unsigned focus) {
    if (focus >= books.size()) return false;
    wereadCacheTarget = books[focus];
    showDialog(Dialog::DeleteWeReadCache);
    return true;
}

void status() {
    const int bars = powerStatus.batteryBars();
    screen.box(22, 10, 42, 16);
    screen.box(24, 12, 38, 12, 1);
    screen.box(64, 14, 3, 8);
    if (bars < 0) screen.box(39, 17, 8, 2);
    for (int bar = 0; bar < bars; ++bar) screen.box(26 + 9 * bar, 14, 7, 8);
    const auto supply = powerStatus.supply();
    if (supply == PowerStatus::Supply::Charging) screen.label(75, 9, "充电中", 17);
    if (supply == PowerStatus::Supply::FullEstimate) screen.label(75, 9, "估计充满", 17);
    const String radios = String("蓝牙 ") + (phone.on() ? "开" : "关") +
        ((wifiStation.connected() || wifiStation.connecting() || page == Page::Wifi || transfer.active()) ?
            "   Wi-Fi 开" : "   Wi-Fi 关");
    screen.label(screen.width() - 22 - screen.measure(radios, 17), 9, radios, 17);
    screen.box(0, 34, screen.width(), 1, 3);
}

void hints(const char* a, const char* b, const char* c, const char* d) {
    const char* names[] = {a, b, c, d};
    screen.box(0, screen.height() - 51, screen.width(), 51, 1);
    screen.box(0, screen.height() - 51, screen.width(), 1, 3);
    for (int i = 0; i < 4; ++i) {
        constexpr int offsets[] = {0, -13, 13, 0};
        screen.centered((2 * i + 1) * screen.width() / 8 + offsets[i], screen.height() - 36, names[i], 19);
    }
}

void title(const String& text) {
    screen.label(32, 54, text, 32, 0, 0, true);
    screen.box(32, 104, screen.width() - 64, 1, 3);
}

String filename(const String& path) { return path.substring(path.lastIndexOf('/') + 1); }

void drawAbout() {
    title("关于");
    constexpr int left = 38;
    constexpr int width = 492;
    screen.label(left, 126, String("固件版本  ") + Y1_FIRMWARE_VERSION, 23, width, 0, true);
    if (!firmwareWaitingForWifi && !firmwareCheckActive && firmwareQrSize) {
        screen.label(left, 178, firmwareCheckResult, 24, width, 0, true);
        screen.label(left, 228, "用手机扫码打开下载页面", 21, width);
        const int module = 280 / firmwareQrSize;
        const int x = (screen.width() - firmwareQrSize * module) / 2;
        for (int y = 0; y < firmwareQrSize; ++y)
            for (int col = 0; col < firmwareQrSize; ++col)
                if (firmwareQrModules[y * firmwareQrSize + col]) screen.box(x + col * module, 290 + y * module, module, module, 3);
        hints("返回", "重新检查", "", "");
        return;
    }
    screen.label(left, 163, "作者  Jinpeng Tang", 22, width);
    screen.label(left, 200, "许可证  GNU Affero General Public License", 19, width);
    screen.label(left, 230, "AGPL-3.0", 19, width);
    screen.box(left, 265, width, 1, 3);
    screen.label(left, 284, "Copyright (C) 2026 Jinpeng Tang", 17, width);
    screen.label(left, 318, "This program is free software: you can", 17, width);
    screen.label(left, 344, "redistribute it and/or modify it under the", 17, width);
    screen.label(left, 370, "terms of the GNU Affero General Public", 17, width);
    screen.label(left, 396, "License as published by the Free Software", 17, width);
    screen.label(left, 422, "Foundation, either version 3 of the License,", 17, width);
    screen.label(left, 448, "or (at your option) any later version.", 17, width);
    screen.label(left, 490, "This program is distributed in the hope that", 17, width);
    screen.label(left, 516, "it will be useful, but WITHOUT ANY WARRANTY.", 17, width);
    screen.label(left, 542, "See the GNU Affero General Public License", 17, width);
    screen.label(left, 568, "for more details.", 17, width);
    screen.label(left, 594, "https://www.gnu.org/licenses/agpl-3.0.html", 16, width);
    screen.label(left, 632, "github.com/" Y1_SOURCE_OWNER "/", 19, width);
    screen.label(left, 657, Y1_SOURCE_REPOSITORY, 19, width);
    const String status = firmwareWaitingForWifi ? String("正在连接 Wi-Fi…") :
        firmwareCheckActive ? String("正在检查固件更新…") : firmwareCheckResult;
    if (status.length()) screen.label(left, 688, status, 19, width);
    hints("返回", "检查固件更新", "", "");
}

void drawFeedback() {
    static uint8_t* frame = static_cast<uint8_t*>(ps_malloc(y1hw::GrayFrameBytes));
    static bool loaded = false;
    if (frame && !loaded) {
        const size_t size = tinfl_decompress_mem_to_mem(
            frame, y1hw::GrayFrameBytes, feedbackQr, feedbackQrEnd - feedbackQr,
            TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        loaded = size == y1hw::GrayFrameBytes;
    }
    if (loaded) screen.image(frame, y1hw::GrayFrameBytes);

    constexpr int left = 38;
    constexpr int width = 492;
    screen.label(left, 126, "欢迎反馈与交流", 24, width, 0, true);
    screen.label(left, 164, "想法、意见、问题或建议，都欢迎告诉我。", 18, width);
    screen.label(left, 202, "QQ  2513883144", 20, width);
    screen.label(left, 234, "邮箱  tjp2513883144@outlook.com", 18, width);
    screen.box(left, 269, width, 1, 3);
    screen.label(left, 286, "如果这个项目对你有帮助，也欢迎扫码支持。", 18, width);
    screen.centered(147, 600, "支付宝", 20);
    screen.centered(421, 600, "微信支付", 20);
    hints("返回", "", "", "");
}

void row(const String& text, unsigned index, int y, int left = 48) {
    if (selection == index) screen.box(32, y - 5, 4, 39);
    const bool bookName = page == Page::Recent || page == Page::Favorites || page == Page::AuthorBooks ||
        (page == Page::Books && (location != "/Books" || index >= ShelfActionCount));
    if (bookName) screen.bookLabel(left, y, text, 26, screen.width() - left - 43);
    else screen.label(left, y, text, 26, screen.width() - left - 43);
    screen.box(32, y + 45, screen.width() - 74, 1, 3);
}

bool powerSettings() { return location == WallpaperGroup; }

void openLocalBookMenu(const String& path) {
    localBookTarget = path;
    localBookAction = 0;
    showDialog(Dialog::LocalBookMenu);
}

const char* wallpaperDestination() {
    return location == WallpaperSettings[1] ? OffImage : LockImage;
}

bool isActiveWallpaper(unsigned index) {
    return index && entries[index - 1] == wallpaperDestination();
}

unsigned listCount() {
    switch (page) {
        case Page::Home: return tab == 0 ? ReadingMenus[unsigned(readingMode)].count :
            (tab == 1 ? std::size(AppActions) : settingsGroupCount);
        case Page::ReadingModes: return std::size(ReadingModeNames);
        case Page::Wifi: return wifiStation.networkCount() + 1;
        case Page::SavedWifi: return savedWifiNames.size();
        case Page::Books: return entries.size() + (location == "/Books" ? ShelfActionCount + 1 :
            (location == "/WeRead" ? 1 : 0));
        case Page::WeReadShelf: return weread.books().size();
        case Page::WeReadShelfMenu: {
            const auto* book = selectedWeReadShelfBook();
            return unsigned(WeReadShelfAction::Delete) - weReadShelfMenuOffset() + unsigned(book && weread.hasCache(*book));
        }
        case Page::WeReadDetail: return 7;
        case Page::WeReadRange: return 1 + wrCatalog->chapterTitles.size();
        case Page::WeReadIntro: return (wereadIntroLines.size() + 8) / 9;
        case Page::WeReadProgress: return wereadCloudMapped ? 3 : 2;
        case Page::WeReadCache: return wereadCachedBooks.size();
        case Page::FanqieShelf: return fanqie.shelf().size();
        case Page::FanqieShelfMenu: return unsigned(!fanqie.shelf().empty()) + 1 + unsigned(fanqie.hasSession());
        case Page::FanqieCache: return fanqieCachedBooks.size();
        case Page::FanqieCachedCatalog: return 1 + fanqie.chapters().size();
        case Page::FanqieRange: return fanqie.chapters().size();
        case Page::FanqieCatalog: return FanqieCatalogActions + fanqie.chapters().size();
        case Page::FanqieDownload: return 4;
        case Page::FanqieProgress: return canApplyFanqieProgress() ? 3 : 2;
        case Page::Favorites:
        case Page::Authors: return entries.size();
        case Page::AuthorBooks:
        case Page::Covers: return shelves.size();
        case Page::Gallery: return entries.size();
        case Page::Recent: return entries.size();
        case Page::Recordings: return entries.size() + 1;
        case Page::PreRecorder: return sizeof(PreRollDurations) / sizeof(*PreRollDurations);
        case Page::Settings: return options.size() + (powerSettings() || location == "连接" ? 2 : (location == "阅读"));
        case Page::Wallpapers: return entries.size() + 1;
        case Page::Fonts: return entries.size() + 1;
        case Page::Menu: return 8 + unsigned(reader.canReturnFromJump()) + unsigned(readingMode != ReadingMode::Local);
        case Page::Chapters:
            if (readingMode == ReadingMode::Fanqie) return fanqie.chapters().size();
            if (wrSerialCatalog()) return wrReadingCatalog->chapterTitles.size();
            return reader.chapters().size();
        case Page::Stats: return reader.history().size();
        case Page::ImageMenu: return sizeof(ImageActions) / sizeof(*ImageActions);
        default: return 0;
    }
}

bool chapterList() {
    return page == Page::Chapters || page == Page::WeReadRange ||
           page == Page::FanqieCatalog || page == Page::FanqieCachedCatalog;
}

unsigned chapterActions() {
    if (page == Page::FanqieCatalog) return FanqieCatalogActions;
    return page == Page::Chapters ? 0 : 1;
}

unsigned chapterNumber(unsigned row) {
    if (page == Page::FanqieCachedCatalog || (page == Page::Chapters && readingMode == ReadingMode::Fanqie))
        return fanqie.chapters()[row].ordinal;
    if (page == Page::Chapters && !wrSerialCatalog()) return localFirstChapter + row;
    return row + 1;
}

String chapterPrefix(unsigned row) {
    const unsigned n = chapterNumber(row);
    return n ? String(n) + ". " : String();
}

void showChapterNumber() {
    const unsigned count = listCount() - chapterActions();
    unsigned current;
    if (page == Page::WeReadRange) {
        current = wrCatalogFocus();
        chapterJumpTotal = count;
    } else if (page == Page::FanqieCatalog || page == Page::FanqieCachedCatalog || readingMode == ReadingMode::Fanqie) {
        current = chapterNumber(fanqieCurrentRow());
        chapterJumpTotal = fanqie.catalogSize();
    } else if (wrSerialCatalog()) {
        current = wrIndex + 1;
        chapterJumpTotal = count;
    } else {
        current = chapterNumber(reader.currentChapterIndex());
        chapterJumpTotal = localTotalChapters;
    }
    if (!chapterJumpTotal) { message = "缺少原书目录，请先刷新目录"; dirty = true; return; }
    jumpInput = current ? String(current) : String();
    jumpFresh = true;
    jumpKey = 0;
    showDialog(Dialog::ChapterNumber);
}

String fanqieChapterTitle(const String& path);

FanqieClient::Cache fanqieCatalogCache(unsigned index) {
    struct Row {
        String chapter;
        FanqieClient::Cache state = FanqieClient::Cache::Missing;
    };
    // Retain the visible rows and adjacent rows as the catalog scrolls.
    static std::array<Row, 16> rows;
    static String book;
    static unsigned revision = 0;
    const unsigned currentRevision = fanqie.bookRevision();
    if (book != fanqieBook.id || revision != currentRevision) {
        book = fanqieBook.id;
        revision = currentRevision;
        for (auto& row : rows) row.chapter.clear();
    }
    auto& row = rows[index % rows.size()];
    const auto& chapter = fanqie.chapters()[index];
    if (row.chapter != chapter.id.c_str()) {
        row.state = fanqie.cached(fanqieBook, chapter);
        row.chapter = chapter.id.c_str();
    }
    return row.state;
}

String entry(unsigned index) {
    switch (page) {
        case Page::Home:
            return tab == 0 ? ReadingMenus[unsigned(readingMode)].items[index] :
                (tab == 1 ? AppActions[index] : settingsGroups[index]);
        case Page::ReadingModes:
            return String(ReadingModeNames[index]) + (index == unsigned(homeReadingMode()) ? "  当前" : "");
        case Page::Wifi:
            if (index == wifiStation.networkCount()) return "重新扫描 Wi-Fi";
            return String(wifiStation.networkSaved(index) ? "已保存  " : "新网络  ") +
                wifiStation.networkSsid(index) + "  " + String(wifiStation.networkRssi(index)) + " dBm";
        case Page::SavedWifi:
            return savedWifiNames[index] == wifiStation.preferredNetwork() ?
                String("优先  ") + savedWifiNames[index] : savedWifiNames[index];
        case Page::FanqieShelf: return fanqie.shelf()[index].title;
        case Page::FanqieShelfMenu:
            if (!fanqie.shelf().empty()) {
                if (!index) return "打开书籍";
                --index;
            }
            if (!index) return fanqie.hasSession() ? "同步手机书架" : "扫码登录";
            return "重新扫码登录";
        case Page::FanqieCache: return fanqieCachedBooks[index].title;
        case Page::FanqieProgress:
            if (index + 1 == listCount()) return "返回";
            if (!index && canApplyFanqieProgress()) return fanqieCloud.cursor && !fanqieChapterOnly ? "使用手机进度" : "打开手机所在章（章首）";
            return "上传本机进度";
        case Page::FanqieCatalog:
        case Page::FanqieCachedCatalog: {
            if (page == Page::FanqieCatalog) {
                if (!index) return "批量下载";
                if (index == 1) return "刷新目录";
                if (index == 2) return "追更 · 下载新章";
                index -= FanqieCatalogActions;
            } else {
                if (!index) return "追更 · 下载新章";
                --index;
            }
            const auto& chapter = fanqie.chapters()[index];
            const auto cache = fanqieCatalogCache(index);
            String label = chapterPrefix(index);
            if (page == Page::FanqieCachedCatalog) {
                if (cache == FanqieClient::Cache::Preview) label += "试读已存  ";
            } else if (cache == FanqieClient::Cache::Body) label += "已下载  ";
            else if (chapter.newArrival) label += "新章  ";
            return label + chapter.title.c_str();
        }
        case Page::FanqieDownload:
            if (index == 0 || index == 1) {
                const unsigned chapter = index ? fanqieLast : fanqieFirst;
                return String(index ? "结束 " : "开始 ") + String(chapter + 1) + "  " + fanqie.chapters()[chapter].title.c_str();
            }
            if (index == 2) return "选择全书";
            return "下载 " + String(fanqieLast - fanqieFirst + 1) + " 章";
        case Page::FanqieRange:
            return String(index + 1) + "  " + fanqie.chapters()[index].title.c_str();
        case Page::Settings:
            if (index >= options.size()) {
                if (powerSettings()) return WallpaperSettings[index - options.size()];
                if (location == "连接") return index == options.size() ? "配对翻页器" : "已保存的 Wi-Fi";
                return "选择字体";
            }
            return String(options[index]->label) + "  " +
            options[index]->options[settings.get(options[index]->key)];
        case Page::Fonts: return index ? filename(entries[index - 1]) : "内置字体";
        case Page::Wallpapers:
            if (!index) return "恢复默认图片";
            if (isActiveWallpaper(index)) return String("当前") + location;
            return entries[index - 1].startsWith("/Pictures/") ? entries[index - 1].substring(10) : entries[index - 1];
        case Page::Menu: {
            const char* const menu[] = {"章节目录", "按页码跳转", "按进度跳转", "阅读设置",
                                        "回到书架", "收藏状态", "全刷当前页", "跳回出发位置"};
            if (index + 1 == listCount()) return SwitchReadingMode;
            if (readingMode != ReadingMode::Local && index + 2 == listCount()) return "同步阅读进度";
            return menu[index];
        }
        case Page::Chapters: {
            String label = chapterPrefix(index);
            if (readingMode == ReadingMode::Fanqie) return label + fanqie.chapters()[index].title.c_str();
            if (wrSerialCatalog()) {
                auto& cached = wrCachedRows[index % wrCachedRows.size()];
                if (cached.number != index + 1) cached = {index + 1, !wrLocalChapterPath(index).isEmpty()};
                if (!cached.downloaded) label += "未下载  ";
                return label + wrReadingCatalog->chapterTitles[index].c_str();
            }
            return label + reader.chapters()[index].name;
        }
        case Page::Books:
            if (location == "/Books") {
                if (index < ShelfActionCount) return ShelfActions[index];
                if (index == ShelfActionCount) return SwitchReadingMode;
                return filename(entries[index - ShelfActionCount - 1]);
            }
            if (location == "/WeRead" && index == entries.size()) return SwitchReadingMode;
            return filename(entries[index]);
        case Page::WeReadShelfMenu:
            switch (WeReadShelfAction(index + weReadShelfMenuOffset())) {
                case WeReadShelfAction::OpenOrDownload:
                    return "章节目录 · 在线阅读";
                case WeReadShelfAction::Details: return "下载与书籍详情";
                case WeReadShelfAction::Refresh: return "刷新微信读书书架";
                case WeReadShelfAction::Cache: return "管理已缓存书籍";
                case WeReadShelfAction::Login: return weread.hasSession() ? "退出微信读书登录" : "登录微信读书";
                case WeReadShelfAction::Delete: return "删除已下载图书";
            }
            return {};
        case Page::WeReadDetail:
            switch (index) {
                case 0: return "打开已缓存正文";
                case 1: return "查看简介";
                case 2: return String("开始章节 ") + (wrCatalog->chapterIds.empty() ? "—" : String(wereadFirst + 1));
                case 3: return String("结束章节 ") + (wrCatalog->chapterIds.empty() ? "—" : String(wereadLast + 1));
                case 4: return "恢复全书范围";
                case 5: return wereadImages ? "插图：一并下载" : "插图：仅下载文字";
                case 6:
                    return wrCatalog->sessionExpired ? "重新登录微信读书" : "开始下载";
                default: return "下载所选章节";
            }
        case Page::WeReadRange:
            return index ? String(index) + ". " + wrCatalog->chapterTitles[index-1].c_str() : String("批量下载");
        case Page::WeReadProgress:
            if (wereadCloudMapped && index == 0) return "使用微信进度";
            return index + 1 == listCount() ? "暂不同步" : "上传本机进度";
        case Page::Authors: return entries[index];
        case Page::AuthorBooks: return shelves[index].title;
        case Page::Favorites:
            return readingMode == ReadingMode::Fanqie ? fanqieChapterTitle(entries[index]) : filename(entries[index]);
        case Page::Recent: {
            const auto& progress = reader.history();
            const auto book = std::find_if(progress.begin(), progress.end(), [&](const ReadingProgress& item) {
                return item.path == entries[index];
            });
            const String title = readingMode == ReadingMode::Fanqie ? fanqieChapterTitle(entries[index]) : filename(entries[index]);
            return title + "   " + String(book == progress.end() ? 0 : book->percent) + "%";
        }
        case Page::ImageMenu: return ImageActions[index];
        case Page::Recordings: return index ? filename(entries[index - 1]) : "开始录音";
        case Page::PreRecorder: return PreRollDurations[index];
        default: return filename(entries[index]);
    }
}

void list(int y, unsigned skip = 0) {
    constexpr int rowHeight = 60;
    const unsigned count = listCount();
    const unsigned visible = (screen.height() - 54 - y) / rowHeight;
    unsigned first = selection >= skip + visible ? selection - visible + 1 : skip;
    if (chapterList() && count > visible)
        first = min(selection > visible / 2 ? selection - visible / 2 : 0U, count - visible);
    for (unsigned i = first; i < count && i < first + visible; ++i) {
        row(entry(i), i, y + (i - first) * rowHeight);
    }
    if (count > skip + visible && visible) {
        const int h = visible * rowHeight;
        const int thumb = max(5U, h * visible / (count - skip));
        const int top = y + (h - thumb) * (first - skip) / (count - skip - visible);
        screen.box(screen.width() - 24, y, 2, h, 3);
        screen.box(screen.width() - 26, top, 6, thumb);
    }
}

String recentWeReadBook() {
    const String path = settings.storage().getString("wrRecent", "");
    if (!cardOk || !path.startsWith("/WeRead/")) return {};
    const String cached = path.endsWith(".epub") ? WeReadClient::archivePath(SD, path) : WeReadClient::textPath(SD, path);
    return SD.exists(cached) ? path : String();
}

String recentBook(ReadingMode mode) {
    if (mode == ReadingMode::WeRead) return recentWeReadBook();
    if (!cardOk) return {};
    const String path = settings.storage().getString(modeRecentKey(mode), "");
    if (path.length() && modeForBookPath(path.c_str()) == mode && SD.exists(path)) return path;
    // The experimental Fanqie entry recorded chapters in the original local log.
    for (const auto& entry : reader.history()) {
        if (SD.exists(entry.path)) return entry.path;
    }
    return {};
}

String fanqieChapterTitle(const String& path) {
    auto file = SD.open(path);
    String title = file ? file.readStringUntil('\n') : String();
    title.trim();
    return title.length() ? title : filename(path);
}

String fanqieMeter() {
    const auto p = fqPages.place(reader);
    if (!p.total) return fqPages.done() ? "分页不可用" : "计算中";
    return String(p.percent) + "%   " + String(p.page) + " / " + String(p.total);
}

String fitTextLine(const char*& cursor, int width, bool lastLine, int size) {
    const char* first = cursor;
    const char* next = cursor;
    int used = 0;
    const int ellipsis = screen.measure("…", size);
    while (*next) {
        const int advance = screen.advance(utf8Next(next), size);
        const int reserve = lastLine && *next ? ellipsis : 0;
        if (used + advance + reserve > width) break;
        used += advance;
        cursor = next;
    }
    String line(first, cursor - first);
    if (lastLine && *cursor) line += "…";
    return line;
}

void drawHome() {
    for (unsigned i = 0; i < 3; ++i) {
        const char* label = !tab && !i ? ReadingModeNames[unsigned(readingMode)] : Tabs[i];
        screen.centered((2 * i + 1) * screen.width() / 6, 53, label, i == tab ? 34 : 24,
                        i == tab ? 0 : 2, i == tab);
    }
    screen.box(32, 104, screen.width() - 64, 1, 3);
    if (tab == 0) {
        if (!selection) screen.box(32, 133, 4, 130);
        if (readingMode == ReadingMode::WeRead) {
            const String recent = recentWeReadBook();
            String bookTitle;
            bool drawnCover = false;
            const bool available = recent.length();
            if (available) {
                String bookId = recent.substring(recent.lastIndexOf('/')+1);
                const int dot = bookId.lastIndexOf('.');
                if (dot > 0) bookId.remove(dot);
                for (const auto& book : weread.books()) {
                    if (book.bookId != bookId) continue;
                    bookTitle = book.title;
                    drawnCover = drawWeReadCover(book, 49, 129);
                    break;
                }
            }
            if (available && bookTitle.isEmpty() && reader.ready() && reader.path() == recent)
                bookTitle = reader.title();
            if (available && !drawnCover) {
                const String title = library.drawCover(screen, recent, 49, 129, settings.get(Setting::Picture));
                if (bookTitle.isEmpty()) bookTitle = title;
            }
            if (bookTitle.isEmpty()) {
                screen.label(176, 155, "微信读书", 29, 326, 0, true);
                screen.label(176, 205, "从书架选择一本书", 21, 326, 2);
            } else {
                screen.bookLabel(176, 145, bookTitle, 25, 326, true);
                screen.label(176, 220, weread.hasPreview(recent) ? "试读 · 按二续读" : "按二续读", 19, 326, 2);
            }
        } else {
            const bool fanqieMode = readingMode == ReadingMode::Fanqie;
            const String recent = recentBook(readingMode);
            String name;
            if (fanqieMode) {
                static String lastPath, lastTitle;
                static FanqieBook lastBook;
                static unsigned revision = 0;
                const unsigned currentRevision = fanqie.bookRevision();
                if (recent != lastPath || currentRevision != revision) {
                    lastPath = recent;
                    revision = currentRevision;
                    lastBook = fanqieBookForPath(recent);
                    lastTitle = recent.isEmpty() ? String() :
                        (lastBook.title == lastBook.id ? fanqieChapterTitle(recent) : lastBook.title);
                }
                drawFanqieCover(lastBook, 49, 129);
                name = lastTitle;
            } else name = library.drawCover(screen, recent, 49, 129, settings.get(Setting::Picture));
            if (name.isEmpty()) screen.label(176, 155, "继续阅读", 29, 326, 0, true);
            else screen.bookLabel(176, 155, name, 29, 326, true);
            const auto& history = reader.history();
            const auto last = std::find_if(history.begin(), history.end(), [&](const ReadingProgress& book) {
                return book.path == recent;
            });
            String progress = recent.length() ? "按二续读" : "从书架选择一本书";
            if (fanqieMode) {
                const auto p = reader.ready() && reader.path()==recent ? fqPages.place(reader) : fqpages::Place{};
                if (p.total) progress = String("已读 ") + p.percent + "%";
            } else if (reader.ready() && reader.path() == recent) progress = String("已读 ") + reader.percent() + "%";
            else if (last != history.end()) progress = String("已读 ") + last->percent + "%";
            screen.label(176, 205, progress, 21, 0, 2);
        }
        screen.box(32, 294, screen.width() - 64, 1, 3);
        list(314, 1);
    } else if (tab == 1) {
        row("录音机", 0, 141, 106);
        row("图库", 1, 220, 106);
        row("预录制录音机", 2, 299, 106);
        screen.box(75, 143, 10, 19);
        screen.box(77, 145, 6, 15, 1);
        screen.box(71, 153, 2, 15);
        screen.box(87, 153, 2, 15);
        screen.box(71, 167, 18, 2);
        screen.box(79, 169, 2, 7);
        screen.box(69, 226, 24, 22);
        screen.box(71, 228, 20, 18, 1);
        screen.box(75, 232, 3, 3);
        for (int i = 0; i < 9; ++i) screen.box(74 + i, 243 - i, 2, 1);
        for (int i = 0; i < 6; ++i) screen.box(83 + i, 235 + i, 2, 1);
        screen.box(72, 306, 3, 16);
        screen.box(78, 300, 3, 28);
        screen.box(84, 309, 3, 13);
        screen.box(90, 303, 3, 19);
    } else {
        list(130);
    }
    hints("蓝牙（长按）", "确认", "上一功能页", "下一功能页");
}

constexpr const char* NumberKeys[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9",
                                      "删除", "0", "跳转"};

bool numberDialog() {
    return dialog == Dialog::PageNumber || dialog == Dialog::Percent ||
           dialog == Dialog::FanqieNumber || dialog == Dialog::ChapterNumber;
}

void drawNumberPad() {
    const int width = 326, height = 344;
    const int left = (screen.width() - width) / 2;
    const int top = (screen.height() - height) / 2;
    const bool pageNumber = dialog == Dialog::PageNumber;
    const bool range = dialog == Dialog::FanqieNumber;
    screen.box(left, top, width, height);
    screen.box(left + 2, top + 2, width - 4, height - 4, 1);
    const char* caption = pageNumber ? "跳到页码" : "跳到百分比";
    String suffix = pageNumber ? " 页" : " %";
    if (range) {
        caption = (page == Page::WeReadDetail ? wereadPickingLast : fanqiePickingLast) ? "结束章节" : "起始章节";
        suffix = " / " + String(page == Page::WeReadDetail ? wrCatalog->chapterIds.size() : fanqie.chapters().size());
    } else if (dialog == Dialog::ChapterNumber) {
        caption = "跳到目录序号";
        suffix = " / " + String(chapterJumpTotal);
    }
    screen.centered(screen.width() / 2, top + 17, caption, 26);
    screen.centered(screen.width() / 2, top + 56, jumpInput + suffix, 30, 0, true);
    for (unsigned i = 0; i < 12; ++i) {
        const int x = left + 19 + (i % 3) * 98;
        const int y = top + 105 + (i / 3) * 55;
        screen.box(x, y, 92, 48);
        if (i != jumpKey) screen.box(x + 1, y + 1, 90, 46, 1);
        screen.centered(x + 46, y + 10, range && i == 11 ? "确定" : NumberKeys[i], 22, i == jumpKey ? 1 : 0);
    }
    hints("取消", "选择", "左移", "右移");
}

constexpr unsigned WifiKeyColumns = 8;
constexpr unsigned WifiKeyRows = 5;
constexpr unsigned WifiCharacterCount = 36;
constexpr char WifiCharacters[][WifiCharacterCount + 1] = {
    "abcdefghijklmnopqrstuvwxyz0123456789",
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
    "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~ 012"
};
constexpr const char* WifiLayouts[] = {"小写", "大写", "符号"};

void drawWifiPassword() {
    constexpr int width = 528, height = 462, keyWidth = 62, keyHeight = 48;
    const int left = (screen.width() - width) / 2;
    const int top = (screen.height() - height) / 2 - 20;
    screen.box(left, top, width, height);
    screen.box(left + 2, top + 2, width - 4, height - 4, 1);
    screen.centered(screen.width() / 2, top + 14, "输入 Wi-Fi 密码", 26, 0, true);
    screen.bookLabel(left + 19, top + 52, wifiStation.networkSsid(selection), 21, width - 38);
    screen.box(left + 19, top + 84, width - 38, 1, 3);
    String visible = wifiPassword;
    if (!wifiPasswordVisible) {
        for (unsigned i = 0; i < visible.length(); ++i) visible.setCharAt(i, '*');
    }
    for (unsigned i = 0; i < visible.length(); i += 22) {
        screen.bookLabel(left + 19, top + 97 + 24 * (i / 22), visible.substring(i, i + 22), 21, width - 38);
    }
    screen.label(left + 19, top + 173, WifiLayouts[wifiKeyLayout], 19);
    screen.label(left + width - 138, top + 173, "侧键上下移动", 19);
    const char* actions[] = {"切换", "退格", wifiPasswordVisible ? "隐藏" : "显示", "连接"};
    for (unsigned i = 0; i < WifiKeyColumns * WifiKeyRows; ++i) {
        const int x = left + 14 + (i % WifiKeyColumns) * keyWidth;
        const int y = top + 200 + (i / WifiKeyColumns) * 50;
        const bool active = i == wifiKey;
        screen.box(x, y, keyWidth - 4, keyHeight - 4);
        if (!active) screen.box(x + 1, y + 1, keyWidth - 6, keyHeight - 6, 1);
        const int center = x + (keyWidth - 4) / 2;
        if (i < WifiCharacterCount && WifiCharacters[wifiKeyLayout][i] != ' ') {
            const unsigned char ch = WifiCharacters[wifiKeyLayout][i];
            screen.glyph(center - screen.advance(ch, 22) / 2, y + 10, ch, 22, active ? 1 : 0);
        } else {
            const char* label = i < WifiCharacterCount ? "空格" : actions[i - WifiCharacterCount];
            screen.centered(center, y + 11, label, 19, active ? 1 : 0);
        }
    }
    hints("取消", "选择", "左移", "右移");
}

void drawDialog() {
    if (dialog == Dialog::WifiPassword) {
        drawWifiPassword();
        return;
    }
    if (numberDialog()) {
        drawNumberPad();
        return;
    }
    const bool sunlightDialog = dialog == Dialog::Setting && editing->key == Setting::Sunlight;
    const int width = min(424, screen.width() - 72);
    const int height = sunlightDialog ? 228 : 184;
    const int x = (screen.width() - width) / 2;
    const int y = (screen.height() - height) / 2 - 18;
    const int center = screen.width() / 2;
    const char* heading = "";
    const char* apply = "确认";
    String value;
    bool adjustable = false;
    switch (dialog) {
        case Dialog::WifiMethod:
        case Dialog::SavedWifiMenu: {
            const bool saved = dialog == Dialog::SavedWifiMenu;
            const char* actions[] = {
                saved ? (savedWifiTarget == wifiStation.preferredNetwork() ? "取消优先连接" : "设为优先连接") :
                    (wifiStation.networkOpen(selection) ? "设备直接连接" : "设备输入密码"),
                saved ? "删除此网络" : "手机 App 配网"
            };
            screen.box(x, y, width, height);
            screen.box(x + 2, y + 2, width - 4, height - 4, 1);
            screen.bookLabel(x + 25, y + 23, saved ? savedWifiTarget : wifiStation.networkSsid(selection), 26, width - 50, true);
            for (unsigned i = 0; i < 2; ++i) {
                const int rowY = y + 77 + 43 * i;
                if (i == wifiMethod) screen.box(x + 25, rowY, 4, 28);
                screen.label(x + 44, rowY, actions[i], 23);
            }
            hints("取消", "确认", "上一项", "下一项");
            return;
        }
        case Dialog::WifiPassword: return;
        case Dialog::PowerOff:
            heading = "关闭阅读器";
            value = "保存当前状态并关机？";
            apply = "关机";
            break;
        case Dialog::Setting:
            heading = editing->label;
            value = editing->options[settingDraft];
            apply = "保存";
            adjustable = true;
            break;
        case Dialog::Font:
            heading = "应用字体？";
            value = entry(selection);
            break;
        case Dialog::PageNumber:
        case Dialog::Percent:
            break;
        case Dialog::RecorderMenu: {
            const char* actions[2];
            if (recorder.recording()) {
                actions[0] = "停止并保存";
                actions[1] = "继续录音";
            } else if (recordingTarget.length()) {
                actions[0] = "录音信息";
                actions[1] = "删除录音";
            } else {
                actions[0] = "开始录音";
                actions[1] = "返回列表";
            }
            screen.box(x, y, width, height);
            screen.box(x + 2, y + 2, width - 4, height - 4, 1);
            screen.centered(x + width / 2, y + 24, "录音机菜单", 26, 0, true);
            for (unsigned i = 0; i < 2; ++i) {
                const int rowY = y + 77 + 43 * i;
                if (i == recorderAction) screen.box(x + 25, rowY, 4, 28);
                screen.label(x + 44, rowY, actions[i], 23);
            }
            hints("取消", "确认", "上一项", "下一项");
            return;
        }
        case Dialog::RecordingInfo: {
            heading = "录音信息";
            File file = SD.open(recordingTarget);
            value = file ? filename(recordingTarget) + " · " + String(file.size() / 1024) + " KB" : "文件已移除";
            break;
        }
        case Dialog::DeleteRecording:
            heading = "删除录音？";
            value = filename(recordingTarget);
            apply = "删除";
            break;
        case Dialog::DeleteImage:
            heading = "删除图片？";
            value = filename(currentImage);
            apply = "删除";
            break;
        case Dialog::LocalBookMenu:
        case Dialog::WeReadLocalMenu:
        case Dialog::FanqieLocalMenu: {
            const bool local = dialog == Dialog::LocalBookMenu;
            const bool tomato = dialog == Dialog::FanqieLocalMenu;
            const char* actions[] = {tomato ? "已下载章节" : local ? "打开所选图书" : "打开",
                                     tomato ? "删除本地下载" : local ? "删除所选图书" : "删除"};
            screen.box(x, y, width, height);
            screen.box(x + 2, y + 2, width - 4, height - 4, 1);
            screen.centered(x + width / 2, y + 24, "书架菜单", 26, 0, true);
            for (unsigned i = 0; i < std::size(actions); ++i) {
                const int rowY = y + 77 + 43 * i;
                if (i == localBookAction) screen.box(x + 25, rowY, 4, 28);
                screen.label(x + 44, rowY, actions[i], 23);
            }
            hints("取消", "确认", "上一项", "下一项");
            return;
        }
        case Dialog::DeleteLocalBook:
            heading = "删除图书？";
            value = filename(localBookTarget);
            apply = "删除";
            break;
        case Dialog::ForgetWifi:
            heading = "删除已保存的 Wi-Fi？";
            value = savedWifiTarget;
            apply = "删除";
            break;
        case Dialog::DeleteWeReadCache:
            heading = "删除已下载图书？";
            value = wereadCacheTarget.title;
            apply = "删除";
            break;
        case Dialog::DeleteFanqieCache:
            heading = "删除本地下载？";
            value = fanqieCacheTarget.title;
            apply = "删除";
            break;
        case Dialog::WeReadLogout:
            heading = "退出微信读书登录？";
            break;
        case Dialog::Wallpaper:
            heading = selection ? "设置关机画面？" : "设置锁屏画面？";
            value = filename(currentImage);
            break;
        case Dialog::Favorite: {
            const auto saved = library.favorites(readingMode);
            const bool favorite = std::find(saved.begin(), saved.end(), reader.path()) != saved.end();
            heading = favorite ? "移出收藏夹？" : "添加到收藏夹？";
            value = reader.title();
            break;
        }
        case Dialog::Remote:
            heading = "搜索附近的翻页器？";
            value = "请先让翻页器进入配对模式";
            apply = "搜索";
            break;
        case Dialog::None: return;
    }
    screen.box(x, y, width, height);
    screen.box(x + 2, y + 2, width - 4, height - 4, 1);
    screen.centered(center, y + 27, heading, 26, 0, true);
    screen.box(x + 25, y + 71, width - 50, 1, 3);
    const int inset = adjustable ? 48 : 26;
    const int valueWidth = width - 2 * inset;
    const int textWidth = min(screen.measure(value, 24), valueWidth);
    screen.label(center - textWidth / 2, y + 104, value, 24, valueWidth);
    if (adjustable) {
        screen.label(x + 25, y + 104, "‹", 24);
        screen.label(x + width - 37, y + 104, "›", 24);
    }
    if (sunlightDialog) {
        screen.centered(center, y + 154, "关闭时使用分场景刷新", 20);
        screen.centered(center, y + 184, "开启后，屏幕可能发灰或出现残影", 20);
    }
    hints("取消", apply, adjustable ? "减少" : "", adjustable ? "增加" : "");
}

void stopTransfer() {
    if (!transfer.active()) return;
    if (phone.on()) {
        phone.notifyHotspot(false);
        phone.stop();
        // Give the radio time to finish Bluetooth teardown before stopping the AP.
        delay(250);
    }
    transfer.stop();
}

void standbyHints(Standby state);
void paintStandby(File& image, const char* fallback, Standby state, bool normalShutdown);
bool mountCardStorage();
bool mountCard(Screen::FontLoad fontLoad);

void drawBusyPopup(const char* heading, const String& detail = "请稍候") {
    const int width = min(424, screen.width() - 48);
    const int x = (screen.width() - width) / 2;
    const int y = (screen.height() - 148) / 2;
    screen.box(x, y, width, 148);
    screen.box(x + 2, y + 2, width - 4, 144, 1);
    screen.centered(screen.width() / 2, y + 27, heading, 25, 0, true);
    const int detailWidth = min(screen.measure(detail, 21), width - 30);
    screen.label((screen.width() - detailWidth) / 2, y + 84, detail, 21, detailWidth);
}

void showBusyPopup(const char* heading, Y1Epd::Refresh mode) {
    if (!panelOk) return;
    drawBusyPopup(heading);
    screen.refresh(mode);
    dirty = true;
}

void render(bool fullRefresh = false) {
    if (!panelOk) return;
    using Refresh = Y1Epd::Refresh;
    static Page displayedPage = Page::Home;
    static unsigned displayedSystemSubview = 0;
    static uint32_t displayedReadingPageKey = 0;
    static bool displayedInverse = false;
    static bool displayedReadingPageHasImage = false;
    const bool reading = page == Page::Reader;
    const bool inverse = reading && settings.get(Setting::Invert);
    const uint32_t readingPageKey = reading ? reader.pageRefreshKey() : 0;
    const bool turnedPage = reading && readingPageKey != displayedReadingPageKey;
    bool readingPageHasImage = false;
    const bool coverGrid = page == Page::Covers || page == Page::WeReadShelf ||
        page == Page::WeReadCache || page == Page::FanqieShelf || page == Page::FanqieCache;
    const unsigned systemSubview = page == Page::Home ? tab :
        page == Page::Image ? selection : coverGrid ? selection / CoversPerPage : 0;
    const bool changedSystemView = !reading &&
        (page != displayedPage || systemSubview != displayedSystemSubview);
    screen.useCustomFont(reading || settings.get(Setting::FontScope));
    screen.layout(reading ? settings.get(Setting::Orientation) : 0, inverse);
    screen.clear();
    if (page == Page::Image) {
        File image = SD.open(currentImage);
        screen.image(image, settings.get(Setting::SystemPicture));
    }
    const bool fullPageImage = reading && reader.fullPageImage();
    if (page != Page::WallpaperPreview && !fullPageImage) status();
    switch (page) {
        case Page::Home: drawHome(); break;
        case Page::About: drawAbout(); break;
        case Page::Feedback: drawFeedback(); break;
        case Page::PreRecorder:
            title("预录制录音机");
            if (!recorder.recording()) {
                screen.label(40, 119, "选择预录制时长", 21, 470);
                list(153);
                hints("返回", "开始", "上一项", "下一项");
            } else if (recorder.preRolling()) {
                screen.centered(screen.width() / 2, 155, "循环预录制中", 26, 0, true);
                screen.centered(screen.width() / 2, 218,
                    String("保留最近 ") + PreRollDurations[selection], 21);
                screen.centered(screen.width() / 2, 270, "按确认键固定并继续录音", 21);
                screen.centered(screen.width() / 2, 309, "按返回键保存最近预录音频", 19);
                hints("退出并保存", "固定片段", "", "");
            } else {
                screen.centered(screen.width() / 2, 155, "预录音已固定", 26, 0, true);
                screen.centered(screen.width() / 2, 218, "正在继续录音", 21);
                screen.centered(screen.width() / 2, 270, "按确认键停止并保存", 21);
                hints("停止并返回", "停止并保存", "", "");
            }
            break;
        case Page::Recordings:
            title(location);
            screen.label(38, 113, "任意界面长按按键 1+4 开始录音", 16, 492);
            if (recorder.recording()) {
                screen.box(48, 159, 16, 16);
                screen.label(80, 148, "正在录音", 30);
                screen.label(48, 214, "短按电源键可保存并锁屏", 22);
                hints("保存并返回", "菜单", "", "");
            } else {
                list(151);
                hints("返回", "菜单", "上一项", "下一项");
            }
            break;
        case Page::Wifi:
            if (wifiStation.connecting() || wifiStation.scanning()) {
                title("Wi-Fi");
                if (wifiStation.scanning()) drawBusyPopup("正在扫描 Wi-Fi");
                else drawBusyPopup("正在连接 Wi-Fi", wifiStation.ssid());
                hints("返回", "", "", "");
                break;
            }
            title("选择 Wi-Fi");
            screen.label(38, 119, wifiStation.statusText(), 21, 492);
            screen.label(38, 151, "选择新网络后，可在设备上或用手机配网。", 17, 492);
            list(190);
            hints("返回", "连接", "上一项", "下一项");
            break;
        case Page::SavedWifi:
            title("已保存的 Wi-Fi");
            if (savedWifiNames.empty()) screen.label(38, 132, "暂无已保存的 Wi-Fi", 25);
            else {
                screen.label(38, 119, wifiStation.preferredNetwork().isEmpty() ?
                    "自动连接：上次成功连接的网络优先" : "自动连接：标记为「优先」的网络优先", 20, 492);
                list(159);
            }
            hints("返回", savedWifiNames.empty() ? "" : "管理", "上一项", "下一项");
            break;
        case Page::FanqieShelfMenu:
            title("番茄书架菜单");
            if (fanqieShelfFocus < fanqie.shelf().size()) screen.bookLabel(38, 118, fanqie.shelf()[fanqieShelfFocus].title, 22, 492);
            list(159);
            hints("返回", "确认", "上一项", "下一项");
            break;
        case Page::ReadingModes:
            title(SwitchReadingMode);
            list(130);
            hints("返回", "切换", "上一项", "下一项");
            break;
        case Page::FanqieCatalog:
        case Page::FanqieCachedCatalog:
            title(page == Page::FanqieCachedCatalog ? "已下载章节" : "番茄目录");
            screen.bookLabel(38, 118, fanqieBook.title, 22, 492);
            list(159);
            hints("书架", "确认", "上一项", "下一项");
            break;
        case Page::FanqieDownload:
            title("批量下载");
            screen.bookLabel(38, 116, fanqieBook.title, 22, screen.width() - 76);
            if (fanqieBatchShown) {
                String summary = "正文 " + String(fanqieBatch.bodies) + " · 试读 " + String(fanqieBatch.previews);
                if (fanqieBatch.previewUnavailable) summary += " · 无片段 " + String(fanqieBatch.previewUnavailable);
                summary += " · 失败 " + String(fanqieBatch.failed);
                screen.label(38, 151, summary, 18, screen.width() - 76);
            }
            list(fanqieBatchShown ? 190 : 159);
            hints("目录", "确认", "上一项", "下一项");
            break;
        case Page::FanqieRange:
            title(fanqiePickingLast ? "选择结束章节" : "选择开始章节");
            list(128);
            hints("返回", "选择", "上一项", "下一项");
            break;
        case Page::FanqieLogin: {
            title("番茄小说登录");
            if (fanqieQrSize) {
                constexpr int scale = 4;
                const int size = fanqieQrSize * scale;
                const int x = (screen.width() - size) / 2;
                constexpr int y = 153;
                screen.box(x - 16, y - 16, size + 32, size + 32, 1);
                for (int row = 0; row < fanqieQrSize; ++row) for (int col = 0; col < fanqieQrSize; ++col) {
                    const int i = row * fanqieQrSize + col;
                    if (fanqieQrModules[i / 8] & (1 << (i % 8)))
                        screen.box(x + col * scale, y + row * scale, scale, scale);
                }
            }
            screen.centered(screen.width() / 2, 552, fanqieLoginStatus, 22);
            hints("返回", fanqieQrSize ? "" : "重试", "", "");
            break;
        }
        case Page::FanqieProgress: {
            title("同步阅读进度");
            screen.bookLabel(38, 116, fanqieSyncBook.title, 24, screen.width() - 76, true);
            screen.bookLabel(38, 164, String("本机：") + fanqieLocal.title.c_str(), 21, screen.width() - 76);
            screen.bookLabel(38, 203, "云端：" + (fanqieRemote.id.length() ? String(fanqieRemote.title.c_str()) :
                String(fanqieCloud.chapter.empty() ? "暂无记录" : "章节不在本机目录")), 21, screen.width() - 76);
            if (fanqieDevice.samePlace(fanqieCloud)) screen.label(38, 245, "本机与云端位置一致", 21);
            else if (fanqieChapterOnly) screen.label(38, 245, "手机段落与本地正文无法对应", 19);
            else if (fanqieCloud.cursor) {
                const auto describe = [](fqprogress::Cursor c) {
                    return String(c.paragraph + 1) + "段·" + String(c.offset) + "字";
                };
                screen.label(38, 245, "本机 " + describe(*fanqieDevice.cursor) + " / 云端 " + describe(*fanqieCloud.cursor), 19);
            } else if (!fanqieCloud.chapter.empty()) screen.label(38, 245, "云端未返回章内位置", 21);
            list(290);
            hints("返回", "确认", "上一项", "下一项");
            break;
        }
        case Page::FanqieLoading:
            title("番茄小说");
            if (isFanqieDownload(fanqieJob)) {
                const bool cancelling = fanqie.cancelled();
                const bool batch = fanqieJob == FanqieJob::DownloadRange;
                const bool updates = fanqieJob == FanqieJob::Updates;
                const unsigned total = updates ? fanqie.pendingUpdates() : batch ? fanqieLast - fanqieFirst + 1 : 0;
                drawBusyPopup(cancelling ? "正在取消下载" : updates ? "正在追更" : "正在下载章节", total ?
                    String(fanqieCompleted) + " / " + String(total) : String("请稍候"));
                if (!cancelling) hints("取消", "", "", "");
            } else {
                drawBusyPopup(fanqieJob == FanqieJob::Compare ? "正在比较阅读进度" :
                    fanqieJob == FanqieJob::Upload ? "正在上传阅读进度" : fanqieJob == FanqieJob::Login ? "正在获取登录二维码" :
                    fanqieJob == FanqieJob::Shelf ? "正在同步手机书架" : "正在读取章节目录");
            }
            break;
        case Page::WeReadLogin: {
            title("微信读书登录");
            if (wereadQrReady && weread.state() == WeReadClient::State::Login) {
                const int scale = min(4, 260 / wereadQrSize);
                const int size = wereadQrSize * scale;
                const int left = (screen.width() - size) / 2;
                const int top = 126;
                screen.box(left - 8, top - 8, size + 16, size + 16);
                screen.box(left - 6, top - 6, size + 12, size + 12, 1);
                for (int y = 0; y < wereadQrSize; ++y) {
                    for (int x = 0; x < wereadQrSize; ++x) {
                        if (wereadQrModules[y * wereadQrSize + x])
                            screen.box(left + x * scale, top + y * scale, scale, scale);
                    }
                }
            }
            screen.centered(screen.width() / 2, 412, weread.statusText(), 19);
            hints("返回", weread.state() == WeReadClient::State::Failed ? "重试" : "", "", "");
            break;
        }
        case Page::WeReadShelfMenu:
            title("书架菜单");
            list(132);
            hints("返回", "确认", "上一项", "下一项");
            break;
        case Page::WeReadLoading: {
            title("微信读书");
            const char* const labels[] = {"正在读取书籍详情", "正在下载微信读书正文", "正在比较阅读进度",
                                         "正在上传阅读进度", "正在同步微信读书书架", "正在获取章节目录",
                                         "正在同步微信读书书架", "", "", "正在获取阅读进度", "正在下载本章", "正在准备相邻章节"};
            static_assert(std::size(labels)==unsigned(WeReadJob::Neighbor)+1);
            const auto job = wereadForegroundWaiting ? wereadForegroundJob : wereadJob;
            const bool cancelling = !wereadForegroundWaiting && weread.cancelled();
            String detail = "请稍候";
            if (!wereadForegroundWaiting && job == WeReadJob::Download) {
                detail = String(wereadCompleted) + " / " + String(wereadLast - wereadFirst + 1);
                if (wrCatalog->trialOnly || wereadPreviews) detail += " · 部分章节仅提供试读";
            }
            drawBusyPopup(cancelling ? "正在取消下载" : labels[unsigned(job)], detail);
            if (!wereadForegroundWaiting && canCancelWeReadDownload() && !cancelling)
                hints("取消", "", "", "");
            break;
        }
        case Page::WeReadDetail:
            title("书籍详情");
            if (!drawWeReadCover(wereadSelectedBook, 40, 96))
                library.drawCover(screen, "", 40, 96, settings.get(Setting::Picture));
            screen.bookLabel(164, 108, wereadSelectedBook.title, 25, screen.width() - 199, true);
            screen.bookLabel(164, 149, wereadSelectedBook.author, 19, screen.width() - 199);
            {
                String summary;
                if (!wrCatalog->chapterIds.empty()) {
                    summary = String(wrCatalog->chapterIds.size()) + " 章";
                    if (wrCatalog->catalogFromCache) summary += " · 缓存";
                }
                const char* trial = weread.hasPreview(wereadSelectedBook) ? "试读版" :
                    (wrCatalog->trialOnly ? "仅可试读" : "");
                if (*trial) {
                    if (summary.length()) summary += " · ";
                    summary += trial;
                }
                if (summary.length()) screen.label(164, 184, summary, 21);
            }
            list(247);
            hints("返回", "确认", "上一项", "下一项");
            break;
        case Page::WeReadRange:
            title(wrCatalog->catalogFromCache ? "微信读书 · 缓存目录" : "微信读书 · 章节目录");
            list(128);
            hints("返回", "选择", "上一项", "下一项");
            break;
        case Page::WeReadIntro:
            title("书籍简介");
            if (wereadIntroLines.empty()) screen.label(38, 138, "暂无简介", 24);
            for (unsigned i = selection * 9; i < (selection + 1) * 9 && i < wereadIntroLines.size(); ++i)
                screen.bookLabel(38, 138 + (i % 9) * 36, wereadIntroLines[i], 22, screen.width() - 76);
            hints("返回", "", "上一页", "下一页");
            break;
        case Page::WeReadProgress: {
            title("同步阅读进度");
            String local = wereadLocalPosition.title;
            if (local.isEmpty()) local = String(wereadDevicePercent) + "%";
            String cloud = wereadCloudPosition.title;
            if (cloud.isEmpty() && !wereadCloudPosition.chapterId.isEmpty())
                cloud = "章节 " + wereadCloudPosition.chapterId;
            if (cloud.isEmpty()) cloud = wereadCloudPosition.percent ? String(wereadCloudPosition.percent) + "%" : "暂无进度";
            if (wereadCloudMapped && wereadCloudPosition.chapterId == wereadLocalPosition.chapterId) {
                if (wereadCloudPosition.title.isEmpty()) cloud = local;
                local += " · " + String(wereadLocalPosition.offset);
                cloud += " · " + String(wereadCloudPosition.offset);
            }
            screen.bookLabel(38, 116, "本机：" + local, 23, screen.width() - 76);
            screen.bookLabel(38, 155, "微信：" + cloud, 23, screen.width() - 76);
            if (!wereadCloudMapped && (!wereadCloudPosition.chapterId.isEmpty() || wereadCloudPosition.percent))
                screen.label(38, 190, "微信进度对应的章节未下载", 20);
            list(235);
            hints("返回", "确认", "上一项", "下一项");
            break;
        }
        case Page::Books:
        case Page::Recent:
        case Page::Favorites:
        case Page::Authors:
        case Page::AuthorBooks:
        case Page::Gallery:
        case Page::Settings:
        case Page::Fonts:
        case Page::ImageMenu:
        case Page::Chapters:
        case Page::Menu:
            title(location);
            if (listCount()) list(132);
            else screen.label(35, 138, "暂无内容", 25);
            hints("返回", "确认", "上一项", "下一项");
            break;
        case Page::FanqieShelf:
        case Page::FanqieCache:
        case Page::WeReadShelf:
        case Page::WeReadCache:
        case Page::Covers: {
            const bool tomato = page == Page::FanqieShelf || page == Page::FanqieCache;
            const bool online = page == Page::WeReadShelf;
            const bool local = page == Page::WeReadCache;
            const auto& books = online ? weread.books() : wereadCachedBooks;
            const unsigned count = listCount();
            if (tomato) title(page == Page::FanqieShelf ? FanqieOnlineShelfTitle : FanqieLocalShelfTitle);
            else title(online ? String(WeReadOnlineShelfTitle) : (local ? String(WeReadLocalShelfTitle) : location));
            const unsigned current = selection / CoversPerPage;
            const unsigned total = (count + CoversPerPage - 1) / CoversPerPage;
            const unsigned first = current * CoversPerPage;
            for (unsigned i = first; i < count && i < first + CoversPerPage; ++i) {
                const unsigned index = i - first;
                const int x = 64 + 172 * (index % CoverColumns);
                const int y = 170 + 250 * (index / CoverColumns);
                if (i == selection) {
                    screen.box(x - 8, y - 8, Library::CoverWidth + 16, Library::CoverHeight + 16);
                    screen.box(x - 5, y - 5, Library::CoverWidth + 10, Library::CoverHeight + 10, 1);
                }
                String name;
                if (tomato) {
                    const auto& book = (page == Page::FanqieShelf ? fanqie.shelf() : fanqieCachedBooks)[i];
                    drawFanqieCover(book, x, y);
                    name = book.title;
                } else if (online || local) {
                    const auto& book = books[i];
                    const String cached = weread.cachedBook(book);
                    if (!drawWeReadCover(book, x, y))
                        library.drawCover(screen, cached, x, y, settings.get(Setting::Picture));
                    name = book.title;
                    if (online) {
                        screen.box(x + 4, y + 4, 61, 23, 1);
                        screen.label(x + 8, y + 5, cached.length() ? "已下载" : "未下载", 17);
                    }
                    if (cached.length() ? weread.hasPreview(cached) : (online && book.trialOnly)) {
                        const int badgeY = y + Library::CoverHeight - 26;
                        screen.box(x + 4, badgeY, 46, 23, 1);
                        screen.label(x + 8, badgeY + 1, "试读", 17);
                    }
                } else name = library.drawCover(screen, shelves[i].path, x, y, settings.get(Setting::Picture));
                screen.bookLabel(x - 24, y + Library::CoverHeight + 9, name, 17, 152);
            }
            const bool downloadShelf = local || page == Page::FanqieCache;
            if (!count) {
                screen.label(35, 138, downloadShelf ? "暂无已下载书籍" : "暂无内容", 25);
                if (page == Page::FanqieShelf) screen.label(35, 179, "按二打开书架菜单", 21);
                if (online) screen.label(35, 179, "按二打开菜单，刷新微信读书书架", 21);
            }
            if (total > 1) {
                const int y = screen.height() - 88;
                screen.centered(screen.width() / 2, y, String(current + 1) + " / " + total, 19);
                if (current > 0) screen.label(32, y, "↑ 上一页", 19);
                if (current + 1 < total) {
                    const char* next = "下一页 ↓";
                    screen.label(screen.width() - 32 - screen.measure(next, 19), y, next, 19);
                }
            }
            if (page == Page::FanqieCache && count) hints("返回/长按菜单", "续读", "左移", "右移");
            else hints("返回", downloadShelf && !count ? "" : "菜单", "左移", "右移");
            break;
        }
        case Page::Reader: {
            if (fullPageImage) {
                readingPageHasImage = reader.draw(0, screen.height());
                break;
            }
            const bool showHints = settings.get(Setting::Hints);
            const bool progress = settings.get(Setting::Progress);
            const int footer = screen.height() - (showHints ? 51 : 0);
            const bool tomato = readingMode == ReadingMode::Fanqie;
            readingPageHasImage = reader.draw(47, footer - (progress ? 36 : 15));
            if (progress) {
                const String meter = tomato ? fanqieMeter() : reader.meter();
                const int mw = screen.measure(meter, 19);
                const int left = 23, right = screen.width() - 23;
                const int space = right - left - mw - 24;
                // Same baseline, margins and number format as local reading. Keep the
                // chapter on the right in Fanqie, as requested, without moving other modes.
                screen.label(tomato ? left : right - mw, footer - 28, meter, 19, mw + 2);
                if (space > 0) {
                    String chapter = tomato ? reader.title() : reader.chapter();
                    if (tomato && screen.measure(chapter, 19) > space) {
                        const char* cursor = chapter.c_str();
                        chapter = fitTextLine(cursor, space, true, 19);
                    }
                    const int x = tomato ? right - screen.measure(chapter, 19) : left;
                    screen.label(x, footer - 28, chapter, 19, space);
                }
            }
            if (showHints) {
                const bool flip = settings.get(Setting::FrontFlip);
                hints("返回", "菜单", flip ? "下一页" : "上一页", flip ? "上一页" : "下一页");
            }
            break;
        }
        case Page::Transfer:
            title("传书");
            screen.label(36, 170, String("热点  ") + Transfer::Ssid, 27);
            screen.label(36, 230, "地址  192.168.4.1", 27);
            screen.label(36, 290, "验证码  " + transfer.code(), 32, 0, 0, true);
            screen.label(36, 360, transfer.hasStation() ? "手机已接入" :
                         String("等待手机接入  ") + ((countdown + 59) / 60) + " 分钟", 23);
            hints("退出", "", "", "");
            break;
        case Page::Stats: {
            title("阅读统计");
            const auto& history = reader.history();
            if (history.empty()) screen.label(35, 138, "暂无阅读记录", 25);
            constexpr unsigned visible = 6;
            const unsigned first = selection >= visible ? selection - visible + 1 : 0;
            for (unsigned i = first; i < history.size() && i < first + visible; ++i) {
                const auto& book = history[i];
                const int y = 127 + 90 * (i - first);
                if (selection == i) screen.box(32, y + 3, 4, 53);
                screen.bookLabel(48, y, filename(book.path), 24, screen.width() - 90);
                const String duration = book.seconds < 60 ? String(book.seconds) + " 秒" :
                    String(book.seconds / 60) + " 分钟";
                screen.label(48, y + 36, duration + "   " + String(book.pages) + " 次翻页", 19, 0, 2);
                screen.box(32, y + 74, screen.width() - 74, 1, 3);
            }
            hints("返回", "", history.size() > 1 ? "上一项" : "", history.size() > 1 ? "下一项" : "");
            break;
        }
        case Page::Wallpapers:
            title(location);
            list(132);
            if (entries.empty()) screen.label(48, 206, cardOk ? "请用手机或网页上传图片" : "请插入可用的 TF 卡", 21);
            hints("返回", "预览", "上一项", "下一项");
            break;
        case Page::WallpaperPreview: {
            const bool off = location == WallpaperSettings[1];
            const auto state = off ? Standby::Off : Standby::Lock;
            if (currentImage.isEmpty()) {
                File empty;
                paintStandby(empty, off ? "已关机" : "已锁屏", state, off);
                hints("取消", "恢复默认", "", "");
            } else {
                const bool active = isActiveWallpaper(selection);
                File image = SD.open(currentImage);
                if (screen.image(image, settings.get(Setting::SystemPicture))) {
                    standbyHints(state);
                    if (active) hints("返回", "", "", "");
                    else hints("取消", "确认使用", "", "");
                } else {
                    screen.centered(screen.width() / 2, 340, "无法读取图片", 26);
                    hints("取消", "", "", "");
                }
            }
            break;
        }
        case Page::Image:
            hints("返回", "菜单", "上一张", "下一张");
            break;
    }
    if (chapterList() && listCount() > chapterActions())
        screen.label(screen.width() - 194, 65, "长按 1 键跳章", 21);
    if (message.length()) {
        screen.box(26, screen.height() - 102, screen.width() - 52, 42);
        screen.box(27, screen.height() - 101, screen.width() - 54, 40, 1);
        screen.label(39, screen.height() - 94, message, 21);
    }
    if (dialog != Dialog::None) drawDialog();
    const bool needsFull = fullRefresh || changedSystemView || (reading &&
        (readerNeedsFullRefresh || inverse != displayedInverse));
    const bool grayImagePage = reading && readingPageHasImage && settings.get(Setting::Picture) == 0;
    // Image-to-text clears to white and draws monochrome without shifting
    // the reader's scheduled full-refresh interval.
    const y1refresh::ReadingPage readingPage{
        readingPageHasImage, grayImagePage, displayedReadingPageHasImage};
    Refresh mode = needsFull ? Refresh::Full : Refresh::Frame;
    if (reading) mode = needsFull ? Refresh::ReaderFull :
        (turnedPage ? Refresh::ReaderTurn : Refresh::ReaderRedraw);
    if (screen.refresh(mode, reading ? settings.fullRefreshPages() : 0, readingPage)) {
        displayedPage = page;
        displayedSystemSubview = systemSubview;
        displayedReadingPageHasImage = reading && readingPageHasImage;
        if (reading) {
            displayedReadingPageKey = readingPageKey;
            displayedInverse = inverse;
            readerNeedsFullRefresh = false;
        }
    }
    dirty = false;
}

unsigned galleryPosition() {
    const auto position = std::find(entries.begin(), entries.end(), currentImage);
    return position == entries.end() ? 0 : position - entries.begin();
}

void scan(String folder, Page target, unsigned focus = 0) {
    entries.clear();
    File directory = SD.open(folder);
    if (directory && directory.isDirectory()) {
        for (File file = directory.openNextFile(); file; file = directory.openNextFile()) {
            const String name = file.name();
            if (!name.length() || name.startsWith(".")) continue;
            String lower = name;
            lower.toLowerCase();
            if (target == Page::Books && (file.isDirectory() || Library::isBook(lower))) entries.emplace_back(file.path());
            if (target == Page::Gallery && lower.endsWith(".gray") && isPreparedImage(file)) entries.emplace_back(file.path());
            if (target == Page::Recordings && !file.isDirectory() && lower.endsWith(".wav"))
                entries.emplace_back(file.path());
            if (target == Page::Fonts && (lower.endsWith(".ttf") || lower.endsWith(".otf") || lower.endsWith(".y1font")))
                entries.emplace_back(file.path());
        }
    }
    std::sort(entries.begin(), entries.end(), [](const String& a, const String& b) { return a.compareTo(b) < 0; });
    location = target == Page::Recordings ? "录音机" : folder;
    if (target == Page::Books && (folder == "/Books" || folder == "/WeRead"))
        setActiveReadingMode(folder == "/WeRead" ? ReadingMode::WeRead : ReadingMode::Local);
    const unsigned extra = target == Page::Books ?
        (folder == "/Books" ? ShelfActionCount + 1 : folder == "/WeRead" ? 1 : 0) :
        unsigned(target == Page::Recordings);
    const unsigned count = entries.size() + extra;
    enter(target, count ? min(focus, count - 1) : 0);
}

const char* recordingFeedback(Recorder::Result result) {
    switch (result) {
        case Recorder::Result::Saved: return "录音已保存";
        case Recorder::Result::Partial: return "录音提前结束，已保存已录部分";
        case Recorder::Result::NoAudio: return "未收到录音数据";
        case Recorder::Result::MicError: return "麦克风读取失败";
        case Recorder::Result::StorageError: return "录音保存失败，请检查 TF 卡";
        case Recorder::Result::None: return "";
    }
    return "";
}

void finishWeReadProgress() {
    if (wereadProgressFromHome) enter(Page::Home, WeReadHomeProgressAction);
    else enterReaderWithFullRefresh();
}

bool compareWeReadProgress(bool explicitRequest) {
    if ((wereadJobActive && (!explicitRequest || (wereadJob != WeReadJob::Pending && wereadJob != WeReadJob::Covers))) ||
        !reader.ready() || !reader.path().startsWith("/WeRead/")) return false;
    if (!explicitRequest && (!weread.hasSession() || !wifiStation.connected())) return false;
    reader.save();
    wereadJobPath = reader.path();
    wereadDeviceOffset = reader.textOffset();
    wereadDevicePercent = reader.percent();
    wereadExplicitSync = explicitRequest;
    wereadProgressFromHome = explicitRequest && page == Page::Home;
    if (explicitRequest) {
        requestWeReadJob(WeReadJob::Compare);
        return true;
    }
    return startWeReadJob(WeReadJob::Compare);
}

void showWeReadIntro() {
    wereadIntroLines.clear();
    const char* next = wrCatalog->introduction.c_str();
    const char* start = next;
    int width = 0;
    while (*next) {
        const char* before = next;
        const uint32_t code = utf8Next(next);
        const int advance = screen.advance(code, 22);
        if (code == '\n' || width + advance > screen.width() - 76) {
            if (before > start) wereadIntroLines.emplace_back(start, before - start);
            start = code == '\n' ? next : before;
            width = code == '\n' ? 0 : advance;
        } else if (code != '\r') width += advance;
    }
    if (next > start) wereadIntroLines.emplace_back(start, next - start);
    enter(Page::WeReadIntro);
}

void finishRecording() {
    const auto result = recorder.stop();
    scan("/Recordings", Page::Recordings);
    message = recordingFeedback(result);
}

bool prepareBook(const String& book, uint32_t position) {
    if (book.isEmpty()) return false;
    setActiveReadingMode(modeForBookPath(book.c_str()));
    if (reader.ready() && reader.path() == book) {
        screen.layout(settings.get(Setting::Orientation), settings.get(Setting::Invert));
        screen.useCustomFont(true);
        if (position != UINT32_MAX) { reader.setOffset(position); reader.save(); }
        return true;
    }
    // The synchronous import can outlast the idle timer. A full refresh puts
    // the panel to sleep before SD work starts, including when resuming a book.
    if (BookImport::accepts(book)) showBusyPopup("正在解析书籍", Y1Epd::Refresh::Full);
    screen.layout(settings.get(Setting::Orientation), settings.get(Setting::Invert));
    screen.useCustomFont(true);
    if (!reader.open(book, [](unsigned done, unsigned total) {
        if (!panelOk) return;
        drawBusyPopup("正在解析 PDF", String(done) + " / " + String(total) + " 页");
        screen.refresh(Y1Epd::Refresh::Frame);
    })) {
        message = reader.openError().length() ? reader.openError() : String("无法打开书籍");
        dirty = true;
        return false;
    }
    readerLayoutChanges = settings.layoutChanges();
    if (position != UINT32_MAX) { reader.setOffset(position); reader.save(); }
    wereadSavedOffset = reader.textOffset();
    reader.indexMore(2);
    lastInput = millis();
    return true;
}

void openBook(String book, bool rememberOrigin, bool compare, uint32_t position) {
    if (rememberOrigin && page != Page::Reader) {
        readerReturnPage = page;
        readerReturnFocus = selection;
        readerReturnLocation = page==Page::WeReadRange ? wrCatalogBook : location;
        fanqieNeighborCheckedPath.clear();
        fanqieNeighborFailed = false;
    }
    if (rememberOrigin && (!reader.ready() || reader.path() != book) && book.endsWith(".epub"))
        showBusyPopup("正在打开书籍");
    if (prepareBook(book, position))
        enterReaderWithFullRefresh();
}

void standbyBrand(int x, int y) {
    screen.label(x, y, "简书 Y1", 30, 0, 0, true);
    screen.label(x, y + 38, "Firmware by PengSlideLab", 16, 0, 2);
}

void standbyHints(Standby state) {
    if (state == Standby::Off) {
        screen.box(0, screen.height() - 51, screen.width(), 51, 1);
        screen.centered(screen.width() / 2, screen.height() - 36, "长按电源键开机", 19);
        return;
    }
    lockui::hints(screen, state == Standby::Temporary, settings.get(Setting::ImmersiveLock));
}

void drawOffGuide() {
    standbyBrand(46, 51);
    screen.label(44, 129, "已关机", 48, 0, 0, true);
    screen.box(46, 222, 476, 2);
    screen.label(46, 250, "电源键", 26, 0, 0, true);
    screen.label(46, 292, "长按开机或确认关机 · 短按锁屏", 23);
    screen.label(46, 354, "正面按键", 26, 0, 0, true);
    screen.label(46, 396, "一  返回       二  确认或菜单", 23);
    screen.label(46, 433, "三  上一页    四  下一页", 23);
    screen.label(46, 496, "右侧按键", 26, 0, 0, true);
    screen.label(46, 538, "上／下  移动选项或翻页", 23);
    screen.box(418, 581, 104, 104, 3);
    screen.box(420, 583, 100, 100, 1);
}

void openingBookNotice() {
    const int width = min(428, screen.width() - 72);
    const int height = 112;
    const int x = (screen.width() - width) / 2;
    const int y = (screen.height() - height) / 2;
    screen.box(x, y, width, height, 0);
    screen.box(x + 2, y + 2, width - 4, height - 4, 1);
    screen.centered(screen.width() / 2, y + 22, "正在打开书籍", 27, 0, true);
    screen.centered(screen.width() / 2, y + 65, "请稍候", 18, 2);
}

void paintStandby(File& image, const char* fallback, Standby state, bool normalShutdown) {
    const int mode = settings.get(Setting::SystemPicture);
    bool drawn = screen.image(image, mode);
    if (!drawn && state == Standby::Lock) {
        auto* pixels = static_cast<uint8_t*>(ps_malloc(y1hw::GrayFrameBytes));
        if (pixels) {
            const auto* compressed = mode ? defaultLockDither : defaultLockImage;
            const auto* end = mode ? defaultLockDitherEnd : defaultLockImageEnd;
            const size_t size = tinfl_decompress_mem_to_mem(
                pixels, y1hw::GrayFrameBytes, compressed, end - compressed,
                TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            drawn = size == y1hw::GrayFrameBytes && screen.image(pixels, size, mode == 0);
            free(pixels);
        }
    }
    bool usingBuiltinOffImage = false;
    if (!drawn && normalShutdown) {
        auto* pixels = static_cast<uint8_t*>(ps_malloc(y1hw::GrayFrameBytes));
        if (pixels) {
            const auto* compressed = mode ? defaultOffDither : defaultOffImage;
            const auto* end = mode ? defaultOffDitherEnd : defaultOffImageEnd;
            const size_t size = tinfl_decompress_mem_to_mem(
                pixels, y1hw::GrayFrameBytes, compressed, end - compressed,
                TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            drawn = size == y1hw::GrayFrameBytes && screen.image(pixels, size, mode == 0);
            free(pixels);
        }
        usingBuiltinOffImage = drawn;
    }
    if (!drawn) {
        if (normalShutdown) drawOffGuide();
        else if (state != Standby::Off) lockui::defaultImage(screen);
        else screen.centered(screen.width() / 2, 340, fallback, 38, 0, true);
    }
    if (!usingBuiltinOffImage) standbyHints(state);
}

void drawStandby(const char* path, const char* fallback, Standby state = Standby::Lock,
                 bool showOpeningBook = false, bool clean = false) {
    if (!panelOk) return;
    screen.layout(0);
    screen.useCustomFont(settings.get(Setting::FontScope));
    screen.clear();
    File image;
    if (path && cardOk) image = SD.open(path);
    paintStandby(image, fallback, state, state == Standby::Off && path);
    if (showOpeningBook) openingBookNotice();
    const auto refresh = clean ? Y1Epd::Refresh::StandbyFull : Y1Epd::Refresh::Full;
    screen.refresh(refresh);
}

void waitForPowerRelease() {
    const auto started = millis();
    while (digitalRead(y1hw::Keys[y1hw::PowerKeyIndex]) && millis() - started < 2000) delay(10);
}

void deepSleep(bool waitForRelease = true) {
    if (waitForRelease) waitForPowerRelease();
#ifndef Y1_LOCK_TRACE
    powerStatus.stopLight();
#endif
    if (panelOk) epd.powerDown();
    const auto power = static_cast<gpio_num_t>(y1hw::Keys[y1hw::PowerKeyIndex]);
    rtc_gpio_pullup_dis(power);
    rtc_gpio_pulldown_en(power);
    esp_sleep_enable_ext0_wakeup(power, 1);
    if (retainedLock == LockMarker && lockedMode >= 2) {
        const uint32_t elapsed = min<uint32_t>(millis() - lockPollStarted, 59000);
        esp_sleep_enable_timer_wakeup(uint64_t(60000 - elapsed) * 1000);
    }
    else esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    gpio_hold_en(static_cast<gpio_num_t>(y1hw::PowerHold));
    gpio_deep_sleep_hold_en();
    Serial.println("Y1 deep sleep");
#ifdef Y1_LOCK_TRACE
    epd.logLockSleep();
#endif
    Serial.flush();
#ifdef Y1_LOCK_TRACE
    powerStatus.stopLight(); // Lights out marks MCU sleep in a battery-only recording.
#endif
    esp_deep_sleep_start();
}

File openTodoSnapshot() {
    if (!cardOk) return File();
    File file = SD.open(TodoFile);
    return file ? file : SD.open(TodoPrevious);
}

File openLegacyTodoSnapshot() {
    static bool attempted = false;
    if (!attempted) {
        attempted = true;
        flashOk = LittleFS.begin(false, "/littlefs", 8, "littlefs");
    }
    return flashOk ? LittleFS.open(LegacyTodoFile) : File();
}

bool readTodoSnapshot(File& file, String& text) {
    if (!file || file.isDirectory() || file.size() > TodoSnapshotLimit) return false;
    const size_t length = file.size();
    text = file.readString();
    return text.length() == length;
}

String todoSnapshot() {
    File file = openTodoSnapshot();
    if (!file) file = openLegacyTodoSnapshot();
    String text;
    return readTodoSnapshot(file, text) ? text : String();
}

bool saveTodoSnapshot(const String& text) {
    if (!cardOk) return false;
    File file = SD.open(TodoStage, FILE_WRITE);
    const bool written = file && file.print(text) == text.length();
    file.close();
    File staged = written ? SD.open(TodoStage) : File();
    const bool complete = staged && staged.size() == text.length();
    staged.close();
    if (complete && replaceStagedFile(SD, TodoStage, TodoFile)) return true;
    SD.remove(TodoStage);
    return false;
}

void migrateTodoSnapshot() {
    if (!cardOk) return;
    File legacy = openLegacyTodoSnapshot();
    if (!legacy) return;
    String oldTodo;
    const bool readable = readTodoSnapshot(legacy, oldTodo);
    legacy.close();
    String currentTodo;
    File current = openTodoSnapshot();
    const bool hasSnapshot = readTodoSnapshot(current, currentTodo);
    current.close();
    if (hasSnapshot || (readable && saveTodoSnapshot(oldTodo))) LittleFS.remove(LegacyTodoFile);
}

void drawLines(const char* headline, const String& content, int top, int bottom, int rightInset) {
    screen.label(32, top, headline, 29, 0, 0, true);
    int y = top + 49;
    size_t start = 0;
    while (start < content.length() && y + 22 < bottom) {
        int end = content.indexOf('\n', start);
        if (end < 0) end = content.length();
        screen.label(35, y, content.substring(start, end), 22, screen.width() - 35 - rightInset);
        y += 37;
        start = end + 1;
    }
    if (start < content.length()) screen.label(35, min(y, bottom - 24), "还有更多", 20, screen.width() - 35 - rightInset);
}

void drawTodo(const String& content, int top, int bottom, int rightInset) {
    screen.label(32, top, "待办", 29, 0, 0, true);
    std::vector<String> items;
    int total = 0;
    int start = 0;
    if (content.startsWith("@todo ")) {
        const int separator = content.indexOf(' ', 6);
        const int newline = content.indexOf('\n', 6);
        if (separator > 6 && newline > separator) {
            total = content.substring(6, separator).toInt();
            const String date = content.substring(separator + 1, newline);
            screen.label(screen.width() - 32 - rightInset - screen.measure(date, 19), top + 5, date, 19, 0, 2);
            start = newline + 1;
        }
    }
    while (start < int(content.length())) {
        int end = content.indexOf('\n', start);
        if (end < 0) end = content.length();
        if (end > start) items.emplace_back(content.substring(start, end));
        start = end + 1;
    }
    total = max(total, int(items.size()));
    const int firstY = top + 53;
    if (!total) {
        screen.label(32, firstY, "暂无待办", 21, 0, 2);
        return;
    }
    constexpr int RowHeight = 52;
    const int rows = max(1, (bottom - firstY) / RowHeight);
    const int columns = total > rows ? 2 : 1;
    const int visibleRows = rows - (total > rows * columns ? 1 : 0);
    const int visible = min(int(items.size()), visibleRows * columns);
    const int columnWidth = (screen.width() - 48 - rightInset) / columns;
    for (int index = 0; index < visible; ++index) {
        const int x = 32 + index / visibleRows * columnWidth;
        const int y = firstY + index % visibleRows * RowHeight;
        const char* cursor = items[index].c_str();
        screen.box(x, y + 9, 4, 4);
        screen.label(x + 15, y, fitTextLine(cursor, columnWidth - 35, false, 21), 21);
        if (*cursor) screen.label(x + 15, y + 23, fitTextLine(cursor, columnWidth - 35, true, 21), 21);
    }
    if (visible < total) screen.label(32, bottom - 23, "还有 " + String(total - visible) + " 条", 19, 0, 2);
}

void paintLock(const String& todo, const String& messages, bool showOpeningBook = false,
               bool clean = false) {
    if (!panelOk) return;
    if (!todo.length() && !messages.length()) {
        // A timer wake only needs the card for the lock screen assets.
        mountCardStorage();
        if (cardOk && settings.get(Setting::FontScope)) mountCard(Screen::FontLoad::Wake);
        drawStandby(LockImage, "已锁屏", Standby::Lock, showOpeningBook, clean);
        return;
    }
    screen.layout(0);
    screen.useCustomFont(settings.get(Setting::FontScope));
    screen.clear();
    const bool immersive = settings.get(Setting::ImmersiveLock);
    const int rightInset = immersive ? 0 : lockui::HintWidth;
    const int top = 25;
    const int bottom = screen.height() - 24;
    if (lockedMode == 1) drawTodo(todo, top, bottom, rightInset);
    if (lockedMode == 2) drawLines("消息", messages, top, bottom, rightInset);
    if (lockedMode == 3) {
        const int divider = (top + bottom) / 2;
        drawTodo(todo, top, divider - 16, rightInset);
        screen.box(32, divider, y1hw::Width - 64 - rightInset, 1, 3);
        drawLines("消息", messages, divider + 18, bottom, rightInset);
    }
    standbyHints(Standby::Lock);
    if (showOpeningBook) openingBookNotice();
    screen.refresh(clean ? Y1Epd::Refresh::StandbyFull : Y1Epd::Refresh::Full);
}

void refreshLock() {
    const bool wantsTodo = lockedMode == 1 || lockedMode == 3;
    const bool wantsMessages = lockedMode >= 2;
    const uint32_t started = millis();
    phone.fetch(wantsTodo, wantsMessages, 15000);
    Serial.printf("Y1 lock sync todo=%d messages=%d connected=%d elapsed=%lu ms\n",
                  phone.gotTodo, phone.gotMessages, phone.connected(), static_cast<unsigned long>(millis() - started));
    phone.stop();
    String todo = wantsTodo ? todoSnapshot() : String();
    if (wantsTodo && phone.gotTodo) {
        if (todo != phone.todo) saveTodoSnapshot(phone.todo);
        todo = phone.todo;
    }
    const String currentMessages = phone.gotMessages ? phone.messages : String();
    currentMessages.toCharArray(visibleMessages, sizeof(visibleMessages));
    visibleTodo = lockedMode == 1 || lockedMode == 3;
    paintLock(todo, currentMessages, false, true);
}

void lock(const char* trigger) {
    Serial.printf("Y1 lock start trigger=%s page=%d sunlight=%u dirty=%u\n",
                  trigger, int(page), unsigned(settings.get(Setting::Sunlight)), unsigned(dirty));
    wrSource.clear(); wrChecked.clear(); wrAdvance=false;
    if(wereadJobActive && wereadJob==WeReadJob::Neighbor) weread.cancelOperation();
    locking = true;
    xQueueReset(keys);
    lockPollStarted = millis();
    File note = cardOk ? SD.open(TempImage) : File();
    const bool temporary = isPreparedImage(note);
    note.close();
    lockedWithTemporaryImage = temporary;
    lockedMode = temporary ? 0 : settings.get(Setting::Lock);
    if (lockedMode && panelOk) {
        const int x = (screen.width() - 258) / 2;
        const int y = screen.height() / 2 - 42;
        screen.box(x, y, 258, 84);
        screen.box(x + 2, y + 2, 254, 80, 1);
        screen.centered(screen.width() / 2, y + 23, "正在锁屏", 29);
        screen.refresh(Y1Epd::Refresh::LockNotice);
    }
    lockedPage.page = page == Page::Transfer ? Page::Home : page;
    lockedPage.settingsReturn = returnFromSettings;
    lockedPage.selection = page == Page::Transfer ? 2 : selection;
    if (page == Page::ReadingModes) {
        lockedPage.page = readingModesReturn;
        lockedPage.selection = readingModesReturnFocus;
    }
    if (page == Page::FanqieLogin || (page == Page::Wifi && waitingForFanqieWifi)) {
        lockedPage.page = waitingForFanqieWifi && fanqieReturn != Page::FanqieShelf ? Page::FanqieCatalog : Page::FanqieShelf;
        lockedPage.selection = lockedPage.page == Page::FanqieCatalog ? FanqieCatalogActions : 0;
    }
    if (page == Page::Wifi && waitingForFanqieWifi && fanqieReturn == Page::FanqieCachedCatalog) {
        lockedPage.page = fanqieReturn;
        lockedPage.selection = fanqieReturnFocus;
    }
    if (page == Page::FanqieDownload || page == Page::FanqieRange) {
        lockedPage.page = Page::FanqieCatalog;
        lockedPage.selection = 0;
    }
    if (page == Page::FanqieProgress || (fanqieSyncLogin && (page == Page::FanqieLogin || page == Page::Wifi)) ||
        (page == Page::Wifi && waitingForFanqieWifi && (fanqieJob == FanqieJob::Compare ||
        fanqieJob == FanqieJob::Apply || fanqieJob == FanqieJob::Upload))) {
        lockedPage.page = fanqieSyncFromMenu ? Page::Menu : Page::Home;
        lockedPage.selection = fanqieSyncFocus;
    }
    if (page == Page::WeReadShelfMenu) {
        lockedPage.page = Page::WeReadShelf;
        lockedPage.selection = wereadShelfFocus;
    }
    lockedPage.tab = tab;
    lockedPage.homeSelection = homeSelection;
    lockedPage.readerReturn = readerReturnPage;
    lockedPage.readerFocus = readerReturnFocus;
    lockedPage.mode = readingMode;
    lockedPage.wereadLocalFromOnlineMenu = wereadLocalFromOnlineMenu;
    lockedPage.wereadOnlineFocus = wereadOnlineFocus;
    lockedPage.wereadShelfFocus = wereadShelfFocus;
    lockedPage.fanqieCacheFocus = fanqieCacheFocus;
    lockedPage.openingWeReadShelf = wereadJob == WeReadJob::OpenShelf;
    lockedPage.waitingForWeRead = waitingForWeRead;
    if (wereadProgressFromHome && (page == Page::WeReadProgress ||
        ((page == Page::WeReadLoading || page == Page::WeReadLogin || (page == Page::Wifi && waitingForWeRead)) &&
         (wereadJob == WeReadJob::Compare || wereadJob == WeReadJob::Apply || wereadJob == WeReadJob::Upload)))) {
        lockedPage.page = Page::Home;
        lockedPage.selection = WeReadHomeProgressAction;
        lockedPage.waitingForWeRead = false;
    }
    lockedPage.wereadLoginBookId[0] = '\0';
    if ((page == Page::WeReadLogin || (page == Page::Wifi && waitingForWeRead)) &&
        (wereadJob == WeReadJob::Details || canCancelWeReadDownload()))
        wereadSelectedBook.bookId.toCharArray(lockedPage.wereadLoginBookId, sizeof(lockedPage.wereadLoginBookId));
    if(page==Page::WeReadRange || page==Page::WeReadDetail || page==Page::WeReadIntro)
        wrCatalogBook.toCharArray(lockedPage.wereadLoginBookId,sizeof(lockedPage.wereadLoginBookId));
    location.toCharArray(lockedPage.location, sizeof(lockedPage.location));
    currentImage.toCharArray(lockedPage.image, sizeof(lockedPage.image));
    readerReturnLocation.toCharArray(lockedPage.readerLocation, sizeof(lockedPage.readerLocation));
    retainedLock = LockMarker;
    lockedRecordingResult = recorder.stop();
    reader.setReading(false);
    reader.save();
    queueWeReadProgress();
    stopTransfer();
    visibleMessages[0] = '\0';
#ifdef Y1_LOCK_TRACE
    wifiStation.stop(); // Keep Wi-Fi teardown outside the observation windows.
    powerStatus.stopLight();
    if (panelOk) epd.armLockTrace();
#endif
    if (lockedMode) {
        refreshLock();
    } else {
        phone.stop();
        drawStandby(temporary ? TempImage : LockImage, "已锁屏",
                    temporary ? Standby::Temporary : Standby::Lock, false, true);
    }
#ifndef Y1_LOCK_TRACE
    wifiStation.stop();
#endif
    deepSleep();
}

bool powerKeyHeld() {
    const auto started = millis();
    while (pressed(y1hw::PowerKeyIndex)) {
        if (millis() - started >= PowerHoldMs) return true;
        delay(8);
    }
    return false;
}

[[noreturn]] void releasePower() {
    waitForPowerRelease();
    powerStatus.stopLight();
    retainedLock = 0;
    if (panelOk) epd.powerDown();
    gpio_hold_dis(static_cast<gpio_num_t>(y1hw::PowerHold));
    digitalWrite(y1hw::PowerHold, LOW);
    // On battery, GPIO 3 releases the latch and cuts the board's supply.
    // If USB still powers the board, keep the latch released while waiting.
    for (;;) {
        powerStatus.update();
        if (!pressed(y1hw::PowerKeyIndex) || !powerKeyHeld()) { delay(20); continue; }
        digitalWrite(y1hw::PowerHold, HIGH);
        esp_restart();
    }
}

void powerOff(bool depleted = false) {
    if (recorder.recording()) recorder.stop();
    reader.setReading(false);
    reader.save();
    queueWeReadProgress();
    stopTransfer();
    phone.stop();
    drawStandby(depleted ? nullptr : OffImage, depleted ? "电量已耗尽" : "已关机",
                Standby::Off, false, true);
    releasePower();
}

bool copyWallpaper(const char* destination) {
    if (!cardOk) return false;
    File source = SD.open(currentImage);
    return saveWallpaper(SD, source, destination);
}

void chooseGroup(const char* group, Page returnPage) {
    options.clear();
    for (const auto& spec : settingsSpec) if (!strcmp(spec.group, group)) options.emplace_back(&spec);
    returnFromSettings = returnPage;
    location = group;
    enter(Page::Settings);
}

void fetchFirmwareManifest() {
    firmwareCheckActive = true;
    firmwareCheckDone.store(false);
    if (xTaskCreatePinnedToCore([](void*) {
            readFirmwareManifest(firmwareCheckResult, firmwareUpdateUrl);
            firmwareCheckDone.store(true);
            vTaskDelete(nullptr);
        }, "fw-check", 12288, nullptr, 1, nullptr, 0) != pdPASS) {
        firmwareCheckActive = false;
        firmwareCheckResult = "无法启动更新检查";
    }
}

void startFirmwareUpdateCheck() {
    if (firmwareCheckActive || firmwareWaitingForWifi) return;
    firmwareQrSize = 0;
    firmwareCheckResult.clear();
    firmwareUpdateUrl.clear();
    if (wifiStation.connected()) fetchFirmwareManifest();
    else {
        firmwareWaitingForWifi = true;
        if (!wifiStation.connectKnown()) {
            enter(Page::Wifi);
            showWifiChoicesAfterFailure();
        }
    }
    dirty = true;
}

void captureFirmwareQr(esp_qrcode_handle_t qr) {
    const int size = esp_qrcode_get_size(qr);
    if (size <= 0 || size > 57) return;
    firmwareQrSize = size;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            firmwareQrModules[y * size + x] = esp_qrcode_get_module(qr, x, y);
}

void serviceFirmwareCheck() {
    if (firmwareWaitingForWifi && !wifiStation.connecting()) {
        if (wifiStation.connected()) {
            firmwareWaitingForWifi = false;
            if (page == Page::Wifi) enter(Page::About);
            fetchFirmwareManifest();
            dirty = true;
        } else if (page == Page::About) {
            enter(Page::Wifi);
            showWifiChoicesAfterFailure();
        }
    }
    if (!firmwareCheckDone.exchange(false)) return;
    firmwareCheckActive = false;
    if (firmwareUpdateUrl.length()) {
        esp_qrcode_config_t config = ESP_QRCODE_CONFIG_DEFAULT();
        config.display_func = captureFirmwareQr;
        config.max_qrcode_version = 10;
        config.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
        esp_qrcode_generate(&config, firmwareUpdateUrl.c_str());
    }
    Serial.printf("Y1 firmware check: %s\n", firmwareCheckResult.c_str());
    if (page == Page::About) dirty = true;
}

void openWallpapers(unsigned focus = 0) {
    entries.clear();
    if (cardOk) collectWallpaperImages(SD, "/", entries);
    std::sort(entries.begin(), entries.end(), [](const String& left, const String& right) {
        return left.compareTo(right) < 0;
    });
    if (cardOk) {
        const auto* path = wallpaperDestination();
        File active = SD.open(path);
        if (isPreparedImage(active)) entries.emplace(entries.begin(), path);
    }
    enter(Page::Wallpapers, min(focus, unsigned(entries.size())));
}

void openShelf(Page target, unsigned focus = 0, String author = "") {
    entries.clear();
    const bool weread = readingMode == ReadingMode::WeRead;
    switch (target) {
        case Page::Recent:
            for (const auto& book : reader.history()) {
                if (SD.exists(WeReadClient::archivePath(SD, book.path)) ||
                    SD.exists(WeReadClient::textPath(SD, book.path))) entries.push_back(book.path);
            }
            location = ShelfActions[0];
            break;
        case Page::Favorites:
            entries = library.favorites(readingMode);
            location = ShelfActions[1];
            break;
        case Page::Authors:
        case Page::AuthorBooks:
            shelves = library.catalog(true, weread ? "/WeRead" : "/Books");
            if (target == Page::Authors) {
                for (const auto& book : shelves) {
                    const String name = book.author.isEmpty() ? String("作者未知") : book.author;
                    entries.push_back(name);
                }
                std::sort(entries.begin(), entries.end(), [](const String& a, const String& b) {
                    return a.compareTo(b) < 0;
                });
                entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
                location = ShelfActions[2];
            } else {
                shelves.erase(std::remove_if(shelves.begin(), shelves.end(), [&](const ShelfBook& book) {
                    return (book.author.isEmpty() ? String("作者未知") : book.author) != author;
                }), shelves.end());
                location = author;
            }
            break;
        case Page::Covers:
            shelves = library.catalog(false, weread ? "/WeRead" : "/Books");
            location = "书架";
            break;
        default: return;
    }
    enter(target);
    if (listCount()) selection = min(focus, listCount() - 1);
}

void restoreLockedPage() {
    tab = lockedPage.tab;
    homeSelection = lockedPage.homeSelection;
    readerReturnPage = lockedPage.readerReturn;
    readerReturnFocus = lockedPage.readerFocus;
    readerReturnLocation = lockedPage.readerLocation;
    wereadLocalFromOnlineMenu = lockedPage.wereadLocalFromOnlineMenu;
    wereadOnlineFocus = lockedPage.wereadOnlineFocus;
    wereadShelfFocus = lockedPage.wereadShelfFocus;
    fanqieCacheFocus = lockedPage.fanqieCacheFocus;
    waitingForWeRead = lockedPage.waitingForWeRead;
    location = lockedPage.location;
    setActiveReadingMode(lockedPage.mode);
    const Page target = lockedPage.page;
    const unsigned focus = lockedPage.selection;
    if (target == Page::WeReadLogin || (target == Page::Wifi && waitingForWeRead)) {
        wereadJob = lockedPage.openingWeReadShelf ? WeReadJob::OpenShelf : WeReadJob::Shelf;
        for (unsigned i = 0; lockedPage.wereadLoginBookId[0] && i < weread.books().size(); ++i) {
            if (weread.books()[i].bookId != lockedPage.wereadLoginBookId) continue;
            wereadSelectedBook = weread.books()[i];
            wereadShelfFocus = i;
            wrCatalog->sessionExpired = !weread.hasSession();
            wereadJob = WeReadJob::Details;
            break;
        }
    }
    if(target==Page::WeReadRange || target==Page::WeReadDetail || target==Page::WeReadIntro || readerReturnPage==Page::WeReadRange) {
        const String id=(target==Page::WeReadRange || target==Page::WeReadDetail || target==Page::WeReadIntro) ? String(lockedPage.wereadLoginBookId) : readerReturnLocation;
        wereadSelectedBook={}; wereadSelectedBook.bookId=id; wereadSelectedBook.title=id;
        for(const auto& b:weread.books()) if(b.bookId==id) {wereadSelectedBook=b;break;}
        wrCatalogBook=id; wrCatalog=std::make_shared<WeReadDetails>();
        if(!id.isEmpty() && weread.cachedCatalog(wereadSelectedBook,*wrCatalog)) wereadLast=wrCatalog->chapterIds.size()-1;
        if(target==Page::WeReadRange || target==Page::WeReadDetail || target==Page::WeReadIntro) {
            enter(Page::WeReadRange,min(target==Page::WeReadRange?focus:0U,unsigned(wrCatalog->chapterIds.size()))); return;
        }
    }
    switch (target) {
        case Page::Reader:
        case Page::Menu:
        case Page::Chapters: {
            const String book = recentBook(readingMode);
            if (cardOk && book.length()) openBook(book, false);
            if (reader.ready() && target != Page::Reader) {
                if (target == Page::Chapters) openReaderChapters();
                else {
                    enter(target);
                    if (listCount()) selection = min(focus, listCount() - 1);
                }
                returnFromSettings = lockedPage.settingsReturn;
            }
            break;
        }
        case Page::Books: scan(location, target, focus); break;
        case Page::Wifi:
            enter(target, focus);
            scanWifiChoices();
            break;
        case Page::WeReadLoading:
            enter(Page::WeReadShelf, focus);
            break;
        case Page::WeReadLogin:
            weread.expireLogin();
            wereadQrReady = false;
            enter(Page::WeReadLogin);
            break;
        case Page::WeReadShelf:
            openWeReadOnline(focus);
            break;
        case Page::WeReadCache:
            enter(target, focus);
            break;
        case Page::FanqieCatalog:
        case Page::FanqieCachedCatalog:
            if (cardOk) restoreFanqieCatalog(location, focus, target == Page::FanqieCachedCatalog);
            else enter(Page::Home);
            break;
        case Page::FanqieCache: openFanqieCache(focus); break;
        case Page::Recent:
        case Page::Favorites:
        case Page::Authors:
        case Page::AuthorBooks:
        case Page::Covers: openShelf(target, focus, location); break;
        case Page::Gallery: scan("/Pictures", target, focus); break;
        case Page::Wallpapers:
        case Page::WallpaperPreview:
            openWallpapers(focus);
            if (target == Page::WallpaperPreview && (!focus ||
                (selection == focus && entries[focus - 1] == lockedPage.image))) {
                currentImage = lockedPage.image;
                enter(target, selection);
            }
            break;
        case Page::Recordings: scan("/Recordings", target, focus); break;
        case Page::Image:
        case Page::ImageMenu: {
            scan("/Pictures", Page::Gallery);
            currentImage = lockedPage.image;
            const auto image = std::find(entries.begin(), entries.end(), currentImage);
            if (image != entries.end()) {
                if (target == Page::ImageMenu) location = "图片菜单";
                enter(target, target == Page::Image ? image - entries.begin() : focus);
            }
            break;
        }
        case Page::SavedWifi:
            chooseGroup("连接", Page::Home);
            openSavedWifi(focus);
            break;
        case Page::Settings:
        case Page::Fonts: {
            const auto returnPage = lockedPage.settingsReturn;
            if (returnPage == Page::Menu) {
                const String book = recentBook(readingMode);
                if (cardOk && book.length()) openBook(book, false);
            }
            const String group = target == Page::Fonts ? String("阅读") : location;
            chooseGroup(group.c_str(), reader.ready() ? returnPage : Page::Home);
            if (target == Page::Fonts) {
                scan("/Fonts", Page::Fonts);
                location = "选择字体";
            }
            if (listCount()) selection = min(focus, listCount() - 1);
            break;
        }
        default: enter(target, focus); break;
    }
}

void previous() {
    switch (page) {
        case Page::Home: break;
        case Page::ReadingModes: enter(readingModesReturn, readingModesReturnFocus); break;
        case Page::About:
            if (firmwareWaitingForWifi) {
                firmwareWaitingForWifi = false;
                wifiStation.stop();
            }
            if (firmwareQrSize) { firmwareQrSize = 0; dirty = true; }
            else enter(Page::Home, settingsGroupCount - 2);
            break;
        case Page::Feedback: enter(Page::Home, settingsGroupCount - 1); break;
        case Page::Transfer: stopTransfer(); enter(Page::Home, 2); break;
        case Page::Wifi:
            if (waitingForFanqieWifi) {
                waitingForFanqieWifi = false;
                fanqieSyncLogin = false;
                phone.stop();
                if (wifiStation.connecting() || wifiStation.scanning()) wifiStation.stop();
                enter(fanqieReturn, fanqieReturnFocus);
            } else if (waitingForWeRead) {
                waitingForWeRead = false;
                phone.stop();
                if (wifiStation.connecting() || wifiStation.scanning()) wifiStation.stop();
                if (wereadJob == WeReadJob::Compare || wereadJob == WeReadJob::Apply) finishWeReadProgress();
                else if (wereadJob == WeReadJob::Upload) enter(Page::WeReadProgress, wereadCloudMapped ? 1 : 0);
                else if (canCancelWeReadDownload()) returnFromWeReadDownload();
                else if (wereadJob == WeReadJob::OpenShelf) enter(Page::Home, WeReadHomeOnlineAction);
                else enter(Page::WeReadShelf, wereadJob == WeReadJob::Details ? wereadShelfFocus : 0);
            } else if (firmwareWaitingForWifi) {
                firmwareWaitingForWifi = false;
                phone.stop();
                if (wifiStation.connecting() || wifiStation.scanning()) wifiStation.stop();
                enter(Page::About);
            } else {
                if (wifiStation.connecting() || wifiStation.scanning()) wifiStation.stop();
                enter(Page::Home, 3);
            }
            break;
        case Page::FanqieLogin:
            fanqieQrSize = 0;
            if (fanqieSyncLogin) finishFanqieProgress();
            else enter(Page::FanqieShelf);
            break;
        case Page::FanqieProgress: finishFanqieProgress(); break;
        case Page::FanqieShelfMenu: enter(Page::FanqieShelf, fanqieShelfFocus); break;
        case Page::FanqieShelf: enter(Page::Home, FanqieHomeOnlineAction); break;
        case Page::FanqieCache: enter(Page::Home, FanqieHomeLocalAction); break;
        case Page::FanqieCatalog: enter(Page::FanqieShelf, fanqieShelfFocus); break;
        case Page::FanqieCachedCatalog: openFanqieCache(fanqieCacheFocus); break;
        case Page::FanqieDownload: enter(Page::FanqieCatalog); break;
        case Page::FanqieRange: enter(Page::FanqieDownload, unsigned(fanqiePickingLast)); break;
        case Page::WeReadLogin:
            weread.cancelLogin();
            wereadQrReady = false;
            if (wereadJob == WeReadJob::Compare || wereadJob == WeReadJob::Apply) finishWeReadProgress();
            else if (canCancelWeReadDownload()) returnFromWeReadDownload();
            else if (wereadJob == WeReadJob::Upload) enter(Page::WeReadProgress, wereadCloudMapped ? 1 : 0);
            else if (wereadJob == WeReadJob::OpenShelf) enter(Page::Home, WeReadHomeOnlineAction);
            else enter(Page::WeReadShelf, wereadJob == WeReadJob::Details ? wereadShelfFocus : 0);
            break;
        case Page::WeReadShelf:
            enter(Page::Home, WeReadHomeOnlineAction);
            break;
        case Page::WeReadShelfMenu: enter(Page::WeReadShelf, wereadShelfFocus); break;
        case Page::WeReadLoading:
            if (canCancelWeReadDownload() && !weread.cancelled()) { weread.cancelOperation(); dirty = true; }
            break;
        case Page::WeReadDetail:
            if(wrDetailFromCatalog) enter(Page::WeReadRange,0); else enter(Page::WeReadShelf, wereadShelfFocus);
            break;
        case Page::WeReadIntro: enter(Page::WeReadDetail, 1); break;
        case Page::WeReadRange: enter(Page::WeReadShelfMenu); break;
        case Page::WeReadProgress: finishWeReadProgress(); break;
        case Page::WeReadCache:
            if (wereadLocalFromOnlineMenu && wifiStation.connected())
                enter(Page::WeReadShelfMenu, unsigned(WeReadShelfAction::Cache) - weReadShelfMenuOffset());
            else enter(Page::Home, WeReadHomeLocalAction);
            break;
        case Page::Reader:
            reader.save();
            queueWeReadProgress();
            if (readerReturnPage == Page::Home) enter(Page::Home, 0);
            else if (readerReturnPage == Page::Books) scan(readerReturnLocation, Page::Books, readerReturnFocus);
            else if (readerReturnPage == Page::WeReadRange) enter(Page::WeReadRange, wrCatalogFocus());
            else if (readerReturnPage == Page::WeReadShelf) openWeReadOnline(readerReturnFocus);
            else if (readerReturnPage == Page::WeReadCache) enter(Page::WeReadCache, readerReturnFocus);
            else if (readerReturnPage == Page::FanqieCache) openFanqieCache(readerReturnFocus);
            else if (readerReturnPage == Page::FanqieCatalog) restoreFanqieCatalog(readerReturnLocation);
            else if (readerReturnPage == Page::FanqieCachedCatalog)
                restoreFanqieCatalog(readerReturnLocation, UINT_MAX, true);
            else openShelf(readerReturnPage, readerReturnFocus, readerReturnLocation);
            break;
        case Page::Menu: enter(Page::Reader); break;
        case Page::Chapters: location = "阅读菜单"; enter(Page::Menu); break;
        case Page::Settings:
            if (returnFromSettings == Page::Menu) location = "阅读菜单";
            enter(returnFromSettings, returnFromSettings == Page::Home ? homeSelection : 0);
            break;
        case Page::SavedWifi:
            enter(Page::Settings, options.size() + 1);
            break;
        case Page::Fonts:
            location = "阅读";
            enter(Page::Settings, options.size());
            break;
        case Page::Wallpapers: {
            const bool off = location == WallpaperSettings[1];
            chooseGroup(WallpaperGroup, Page::Home);
            selection = options.size() + unsigned(off);
            break;
        }
        case Page::WallpaperPreview: enter(Page::Wallpapers, selection); break;
        case Page::ImageMenu: enter(Page::Image, galleryPosition()); break;
        case Page::Image: scan("/Pictures", Page::Gallery, selection); break;
        case Page::Books:
            if (location != "/Books") scan(location.substring(0, location.lastIndexOf('/')), Page::Books);
            else enter(Page::Home, 1);
            break;
        case Page::Recent: enter(Page::Home, readingMode == ReadingMode::Fanqie ? FanqieHomeRecentAction : 4); break;
        case Page::Favorites: enter(Page::Home, readingMode == ReadingMode::Fanqie ? FanqieHomeFavoritesAction : 5); break;
        case Page::Authors: scan("/Books", Page::Books, 2); break;
        case Page::Covers: enter(Page::Home, 1); break;
        case Page::AuthorBooks: openShelf(Page::Authors); break;
        default: enter(Page::Home, homeSelection); break;
    }
}

void setSdBusIdle() {
    digitalWrite(y1hw::SdCs, HIGH);
    pinMode(y1hw::SdCs, OUTPUT);
    digitalWrite(y1hw::SdSck, LOW);
    pinMode(y1hw::SdSck, OUTPUT);
    pinMode(y1hw::SdMosi, INPUT_PULLUP);
}

// Put a possibly half-powered card back into SPI idle before FatFs mounts it.
uint8_t resetSdSpiCard() {
    sdBus.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));
    digitalWrite(y1hw::SdCs, HIGH);
    for (unsigned i = 0; i < 12; ++i) sdBus.transfer(0xFF);

    digitalWrite(y1hw::SdCs, LOW);
    const uint8_t cmd0[] = {0x40, 0x00, 0x00, 0x00, 0x00, 0x95};
    for (uint8_t value : cmd0) sdBus.transfer(value);
    uint8_t response = 0xFF;
    for (unsigned i = 0; i < 10; ++i) {
        response = sdBus.transfer(0xFF);
        if (!(response & 0x80)) break;
    }
    digitalWrite(y1hw::SdCs, HIGH);
    sdBus.transfer(0xFF);
    sdBus.endTransaction();
    return response;
}

// Read without FAT or the Arduino SD driver, and release SPI3 for the normal mount path.
void probeSdSectors(char* result, size_t size) {
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.max_freq_khz = 400;
    spi_bus_config_t bus{};
    bus.mosi_io_num = y1hw::SdMosi;
    bus.miso_io_num = y1hw::SdMiso;
    bus.sclk_io_num = y1hw::SdSck;
    bus.quadwp_io_num = bus.quadhd_io_num = -1;
    bus.data4_io_num = bus.data5_io_num = bus.data6_io_num = bus.data7_io_num = -1;
    sdspi_device_config_t device = SDSPI_DEVICE_CONFIG_DEFAULT();
    device.host_id = SPI3_HOST;
    device.gpio_cs = static_cast<gpio_num_t>(y1hw::SdCs);
    auto err = spi_bus_initialize(device.host_id, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        snprintf(result, size, "bus=%s", esp_err_to_name(err));
        return;
    }
    sdspi_dev_handle_t handle;
    const bool hostInitialized = sdspi_host_init() == ESP_OK;
    err = hostInitialized ? sdspi_host_init_device(&device, &handle) : ESP_FAIL;
    const bool deviceInitialized = err == ESP_OK;
    if (!deviceInitialized) {
        snprintf(result, size, "device=%s", esp_err_to_name(err));
    } else {
        host.slot = handle;
        sdmmc_card_t card{};
        err = sdmmc_card_init(&host, &card);
        if (err != ESP_OK) {
            snprintf(result, size, "card_init=%s", esp_err_to_name(err));
        } else {
            alignas(4) uint8_t block[512];
            err = sdmmc_read_sectors(&card, block, 0, 1);
            if (err != ESP_OK) {
                snprintf(result, size, "lba0=%s", esp_err_to_name(err));
            } else {
                const unsigned type = block[450];
                const unsigned lba = uint32_t(block[454]) | (uint32_t(block[455]) << 8) |
                    (uint32_t(block[456]) << 16) | (uint32_t(block[457]) << 24);
                const bool sectorSig = block[510] == 0x55 && block[511] == 0xaa;
                const unsigned pageBytes = block[11] | (unsigned(block[12]) << 8);
                const int added = snprintf(result, size,
                    "lba0_sig=%d bpb_bytes=%u head=%02x%02x%02x type=%02x start=%u",
                    sectorSig, pageBytes, unsigned(block[0]), unsigned(block[1]), unsigned(block[2]), type, lba);
                if (sectorSig && type && lba && lba < card.csd.capacity && added > 0 && size_t(added) < size) {
                    err = sdmmc_read_sectors(&card, block, lba, 1);
                    if (err == ESP_OK) {
                        snprintf(result + added, size - added, " part_sig=%d part_bpb_bytes=%u",
                            block[510] == 0x55 && block[511] == 0xaa, block[11] | (unsigned(block[12]) << 8));
                    } else {
                        snprintf(result + added, size - added, " part_read=%s", esp_err_to_name(err));
                    }
                }
            }
        }
    }
    if (deviceInitialized) sdspi_host_remove_device(handle);
    if (hostInitialized) sdspi_host_deinit();
    spi_bus_free(device.host_id);
    setSdBusIdle();
}

bool mountCardStorage() {
    if (cardOk) return true;
    setSdBusIdle();
    delay(25);
    sdBus.begin(y1hw::SdSck, y1hw::SdMiso, y1hw::SdMosi, y1hw::SdCs);
    constexpr uint32_t frequencies[] = {y1hw::SdHz, 10000000, 4000000};
    for (uint32_t hz : frequencies) {
        const uint8_t resetR1 = resetSdSpiCard();
        Serial.printf("Y1 SD SPI reset hz=%lu r1=%02x\n",
                      static_cast<unsigned long>(hz), resetR1);
        if (hz != y1hw::SdHz) delay(80);
        cardOk = SD.begin(y1hw::SdCs, sdBus, hz, y1hw::SdMountPath, 12, false);
        Serial.printf("Y1 SD mount hz=%lu ok=%d\n", static_cast<unsigned long>(hz), cardOk);
        if (cardOk) return true;
    }
    sdBus.end();
    setSdBusIdle();
    return false;
}

bool mountCard(Screen::FontLoad fontLoad = Screen::FontLoad::Boot) {
    if (cardInitialized) return true;
    if (!mountCardStorage()) return false;

    SD.mkdir("/Books");
    SD.mkdir("/Pictures");
    SD.mkdir("/Recordings");
    SD.mkdir("/Fonts");
    SD.mkdir("/WeRead");
    weread.begin(settings.storage(), SD);
    fanqie.begin(settings.storage(), SD);
    screen.loadFont(SD, settings.storage().getString("fontPath", ""),
        20 + 4 * settings.get(Setting::Size), fontLoad);
    reader.storageMounted();
    cardInitialized = true;
    migrateTodoSnapshot();
    return true;
}

void confirm(bool jumpToStart = false) {
    const uint32_t chapterOffset = jumpToStart ? 0 : UINT32_MAX;
    switch (page) {
        case Page::Home:
            homeSelection = selection;
            if (tab == 0 && selection + 1 == listCount()) { showReadingModes(); break; }
            if (tab != 2 && !mountCard()) {
                message = "无法读取 TF 卡";
                dirty = true;
                break;
            }
            if (tab == 0) {
                if (readingMode == ReadingMode::WeRead) {
                    if (selection == 0) {
                        const String recent = recentWeReadBook();
                        if (recent.length()) openBook(recent);
                        else openWeReadLocal();
                    } else if (selection == WeReadHomeLocalAction) openWeReadLocal();
                    else if (selection == WeReadHomeOnlineAction) openWeReadOnline();
                    else if (selection == WeReadHomeProgressAction) {
                        const String recent = recentWeReadBook();
                        if (recent.isEmpty()) {
                            message = "请先打开一本微信读书书籍";
                            dirty = true;
                        } else {
                            if (!reader.ready() || reader.path() != recent) showBusyPopup("正在打开书籍");
                            if (prepareBook(recent)) compareWeReadProgress(true);
                        }
                    }
                } else if (readingMode == ReadingMode::Fanqie) {
                    if (selection == 0) {
                        const String recent = recentBook(readingMode);
                        if (recent.length()) openBook(recent, true, false);
                        else openFanqieCache();
                    } else if (selection == FanqieHomeLocalAction) openFanqieCache();
                    else if (selection == FanqieHomeOnlineAction) {
                        enter(Page::FanqieShelf);
                        if (!fanqieShelfLoaded && fanqie.hasSession()) requestFanqieJob(FanqieJob::Shelf);
                    }
                    else if (selection == FanqieHomeRecentAction) openShelf(Page::Recent);
                    else if (selection == FanqieHomeFavoritesAction) openShelf(Page::Favorites);
                    else if (selection == FanqieHomeProgressAction) compareFanqieProgress(recentBook(readingMode));
                } else if (selection == 0) {
                    const String recent = recentBook(readingMode);
                    if (recent.length()) openBook(recent);
                    else openShelf(Page::Covers);
                } else if (selection == 1) openShelf(Page::Covers);
                else if (selection == 2) {
                    if (transfer.start()) {
                        // The transfer page may replace or rename the open book.
                        reader.close();
                        library.clearCovers();
                        countdown = 180;
                        enter(Page::Transfer);
                        phone.notifyHotspot(true);
                        Serial.printf("Y1 transfer %s http://192.168.4.1\n", Transfer::Ssid);
                    } else { message = "无法开启 Wi-Fi 热点"; dirty = true; }
                } else if (selection == 3) enter(Page::Stats);
                else if (selection == 4) openShelf(Page::Recent);
                else if (selection == 5) openShelf(Page::Favorites);
            } else if (tab == 1) {
                if (selection == 0) scan("/Recordings", Page::Recordings);
                else if (selection == 1) scan("/Pictures", Page::Gallery);
                else enter(Page::PreRecorder);
            } else if (strcmp(settingsGroups[selection], "关于") == 0) enter(Page::About);
            else if (strcmp(settingsGroups[selection], "反馈与支持") == 0) enter(Page::Feedback);
            else chooseGroup(settingsGroups[selection], Page::Home);
            break;
        case Page::About: startFirmwareUpdateCheck(); break;
        case Page::ReadingModes:
            if (settings.set(settingsSpec[unsigned(Setting::HomeSpace)], selection)) {
                tab = 0;
                homeSelection = 0;
                enter(Page::Home);
            } else { message = "保存失败"; dirty = true; }
            break;
        case Page::Books: {
            const bool root = location == "/Books";
            const Page actions[] = {Page::Recent, Page::Favorites, Page::Authors, Page::Covers};
            if (root && selection < ShelfActionCount) {
                openShelf(actions[selection]);
                break;
            }
            if (root && selection == ShelfActionCount) {
                showReadingModes();
                break;
            }
            if (location == "/WeRead" && selection == entries.size()) {
                showReadingModes();
                break;
            }
            const unsigned index = selection - (root ? ShelfActionCount + 1 : 0);
            if (index < entries.size()) {
                const String path = entries[index];
                File file = SD.open(path);
                const bool folder = file.isDirectory();
                file.close();
                if (folder) scan(path, Page::Books);
                else if (path.startsWith("/Books/")) openLocalBookMenu(path);
                else openBook(path);
            }
            break;
        }
        case Page::FanqieLogin:
            if (!fanqieQrSize) requestFanqieJob(FanqieJob::Login);
            break;
        case Page::FanqieShelf:
            fanqieShelfFocus = selection;
            enter(Page::FanqieShelfMenu);
            break;
        case Page::FanqieShelfMenu: {
            const bool hasBook = fanqieShelfFocus < fanqie.shelf().size();
            if (hasBook && !selection) {
                fanqieBook = fanqie.shelf()[fanqieShelfFocus];
                if (!wifiStation.connected() && fanqie.readCatalog(fanqieBook)) {
                    location = fanqieBook.id;
                    enter(Page::FanqieCatalog, FanqieCatalogActions + fanqieCurrentRow());
                } else requestFanqieJob(FanqieJob::Catalog);
            } else {
                fanqieSyncLogin = false;
                requestFanqieJob(selection == unsigned(hasBook) && fanqie.hasSession() ? FanqieJob::Shelf : FanqieJob::Login);
            }
            break;
        }
        case Page::FanqieCache:
            if (selection < fanqieCachedBooks.size()) {
                fanqieCacheFocus = selection;
                resumeFanqieBook(fanqieCachedBooks[selection]);
            }
            break;
        case Page::FanqieCachedCatalog:
            if (!selection) requestFanqieJob(FanqieJob::Updates);
            else if (selection <= fanqie.chapters().size())
                openBook(FanqieClient::chapterPath(fanqieBook, fanqie.chapters()[selection - 1]), true, false, chapterOffset);
            break;
        case Page::FanqieProgress:
            if (selection + 1 == listCount()) finishFanqieProgress();
            else if (!selection && canApplyFanqieProgress()) {
                if (fanqie.cached(fanqieSyncBook, fanqieRemote) != FanqieClient::Cache::Missing) openFanqieProgressChapter();
                else requestFanqieJob(FanqieJob::Apply);
            } else requestFanqieJob(FanqieJob::Upload);
            break;
        case Page::FanqieCatalog:
            if (!selection) {
                if (fanqie.chapters().empty()) break;
                fanqieFirst = 0;
                fanqieLast = fanqie.chapters().size() - 1;
                fanqieBatchShown = false;
                enter(Page::FanqieDownload, 3);
            } else if (selection == 1) requestFanqieJob(FanqieJob::Catalog);
            else if (selection == 2) requestFanqieJob(FanqieJob::Updates);
            else {
                fanqieChapter = fanqie.chapters()[selection - FanqieCatalogActions];
                if (fanqie.cached(fanqieBook, fanqieChapter) != FanqieClient::Cache::Missing)
                    openBook(FanqieClient::chapterPath(fanqieBook, fanqieChapter), true, false, chapterOffset);
                else {
                    pendingChapterOffset = chapterOffset;
                    requestFanqieJob(FanqieJob::Chapter);
                }
            }
            break;
        case Page::FanqieDownload:
            if (selection < 2) {
                fanqiePickingLast = selection == 1;
                jumpInput = String(1 + (fanqiePickingLast ? fanqieLast : fanqieFirst));
                jumpFresh = true; jumpKey = 0;
                showDialog(Dialog::FanqieNumber);
            } else if (selection == 2) {
                fanqieFirst = 0;
                fanqieLast = fanqie.chapters().size() - 1;
                fanqieBatchShown = false;
                enter(Page::FanqieDownload, 3);
            } else requestFanqieJob(FanqieJob::DownloadRange);
            break;
        case Page::FanqieRange:
            if (fanqiePickingLast) {
                fanqieLast = selection;
                fanqieFirst = min(fanqieFirst, fanqieLast);
            } else {
                fanqieFirst = selection;
                fanqieLast = max(fanqieFirst, fanqieLast);
            }
            fanqieBatchShown = false;
            enter(Page::FanqieDownload, unsigned(fanqiePickingLast));
            break;
        case Page::WeReadLogin:
            if (weread.state() == WeReadClient::State::Failed || weread.state() == WeReadClient::State::Idle) {
                showWeReadLogin();
            }
            break;
        case Page::WeReadShelf:
            wereadShelfFocus = selection;
            enter(Page::WeReadShelfMenu);
            break;
        case Page::WeReadShelfMenu:
            switch (WeReadShelfAction(selection + weReadShelfMenuOffset())) {
                case WeReadShelfAction::OpenOrDownload: {
                    const auto& book = *selectedWeReadShelfBook();
                    wereadSelectedBook = book;
                    requestWeReadJob(WeReadJob::DownloadCatalog);
                    break;
                }
                case WeReadShelfAction::Details: showWeReadDetails(*selectedWeReadShelfBook()); break;
                case WeReadShelfAction::Refresh: requestWeReadJob(WeReadJob::Shelf); break;
                case WeReadShelfAction::Cache: openWeReadLocal(true); break;
                case WeReadShelfAction::Login:
                    if (weread.hasSession()) showDialog(Dialog::WeReadLogout);
                    else requestWeReadJob(WeReadJob::Shelf);
                    break;
                case WeReadShelfAction::Delete: confirmWeReadCacheDeletion(weread.books(), wereadShelfFocus); break;
            }
            break;
        case Page::WeReadDetail:
            if (selection == 0) {
                const String legacy="/WeRead/"+wereadSelectedBook.bookId+".epub";
                const String book = SD.exists(WeReadClient::archivePath(SD,legacy)) ? legacy : weread.cachedBook(wereadSelectedBook);
                if (book.length()) {
                    enter(Page::WeReadShelf, wereadShelfFocus);
                    openBook(book);
                } else { message = "暂无缓存"; dirty = true; }
            } else if (selection == 1) showWeReadIntro();
            else if (selection == 5) { wereadImages = !wereadImages; dirty = true; }
            else if (selection >= 6 && (!weread.hasSession() || wrCatalog->sessionExpired || wrCatalog->chapterIds.empty())) {
                requestWeReadJob(WeReadJob::Details);
            } else if (wrCatalog->chapterIds.empty()) {
                message = weReadCatalogMessage(wrCatalog->catalogIssue);
                dirty = true;
            } else if (selection == 2 || selection == 3) {
                wereadPickingLast = selection == 3;
                jumpInput=String(1+(wereadPickingLast ? wereadLast : wereadFirst)); jumpFresh=true; jumpKey=0;
                showDialog(Dialog::FanqieNumber);
            } else if (selection == 4) {
                wereadFirst = 0;
                wereadLast = wrCatalog->chapterIds.size() - 1;
                dirty = true;
            } else if (selection >= 6) {
                requestWeReadDownload();
            }
            break;
        case Page::WeReadRange:
            if (!selection) { wrDetailFromCatalog=true; enter(Page::WeReadDetail,6); break; }
            wrChapter=selection-1;
            if (wrChapter<wrCatalog->chapterIds.size()) {
                const String cached=weread.serialPath(wereadSelectedBook,wrCatalog->chapterIds[wrChapter].c_str());
                if (cached.length() && SD.exists(WeReadClient::archivePath(SD,cached))) openBook(cached, true, false, chapterOffset);
                else {
                    pendingChapterOffset = chapterOffset;
                    requestWeReadJob(WeReadJob::Chapter);
                }
            }
            break;
        case Page::WeReadProgress:
            if (selection + 1 == listCount()) finishWeReadProgress();
            else if (wereadCloudMapped && selection == 0) {
                requestWeReadJob(WeReadJob::Apply);
            } else requestWeReadJob(WeReadJob::Upload);
            break;
        case Page::WeReadCache:
            if (selection < wereadCachedBooks.size()) {
                wereadCacheTarget = wereadCachedBooks[selection];
                localBookAction = 0;
                showDialog(Dialog::WeReadLocalMenu);
            }
            break;
        case Page::Recent:
            if (selection < entries.size()) openBook(entries[selection]);
            break;
        case Page::Favorites:
            if (selection < entries.size()) openBook(entries[selection]);
            break;
        case Page::Authors:
            if (selection < entries.size()) openShelf(Page::AuthorBooks, 0, entries[selection]);
            break;
        case Page::AuthorBooks:
        case Page::Covers:
            if (selection < shelves.size()) {
                const String& path = shelves[selection].path;
                if (path.startsWith("/Books/")) openLocalBookMenu(path);
                else openBook(path);
            }
            break;
        case Page::Gallery:
            if (selection < entries.size()) { currentImage = entries[selection]; enter(Page::Image, selection); }
            break;
        case Page::Image:
            location = "图片菜单";
            enter(Page::ImageMenu);
            break;
        case Page::ImageMenu:
            showDialog(selection == 2 ? Dialog::DeleteImage : Dialog::Wallpaper);
            break;
        case Page::PreRecorder: {
            const bool micEnabled = settings.get(Setting::Microphone);
            const auto channel = settings.get(Setting::MicChannel) ?
                Recorder::Channel::Right : Recorder::Channel::Left;
            const unsigned minutes = PreRollMinutes[selection];
            if (!micEnabled) message = "请在录音机设置启用 PDM 麦克风";
            else if (!cardOk) message = "请插入可用的 TF 卡";
            else if (recorder.startPreRoll(micEnabled, channel, minutes)) {
                location = "预录制录音机";
                dirty = true;
            } else message = "无法开始录音";
            break;
        }
        case Page::Recordings:
            recorderAction = 0;
            recordingTarget = !recorder.recording() && selection ? entries[selection - 1] : String();
            showDialog(Dialog::RecorderMenu);
            break;
        case Page::SavedWifi:
            if (selection < savedWifiNames.size()) {
                savedWifiTarget = savedWifiNames[selection];
                wifiMethod = 0;
                showDialog(Dialog::SavedWifiMenu);
            }
            break;
        case Page::Wifi:
            if (selection == wifiStation.networkCount()) {
                scanWifiChoices();
            } else if (wifiStation.networkSaved(selection)) {
                message = wifiStation.connectSaved(wifiStation.networkSsid(selection)) ? "正在连接 Wi-Fi" : "连接失败";
            } else {
                wifiMethod = 0;
                showDialog(Dialog::WifiMethod);
            }
            dirty = true;
            break;
        case Page::Reader:
            reader.save();
            location = "阅读菜单";
            enter(Page::Menu);
            break;
        case Page::Menu:
            if (readingMode == ReadingMode::WeRead && selection + 2 == listCount()) compareWeReadProgress(true);
            else if (readingMode == ReadingMode::Fanqie && selection + 2 == listCount()) compareFanqieProgress(reader.path());
            else if (selection + 1 == listCount()) {
                reader.save();
                queueWeReadProgress();
                showReadingModes();
            } else if (selection == 0) {
                openReaderChapters();
            }
            else if (selection == 1 || selection == 2) {
                if (readingMode == ReadingMode::Fanqie) {
                    const auto p=fqPages.place(reader);
                    if (!p.total) { message=fanqieMeter(); dirty=true; break; }
                    jumpInput=String(selection==1 ? p.page : p.percent);
                } else jumpInput = String(selection == 1 ? reader.pageNumber() : reader.percent());
                jumpFresh = true;
                jumpKey = 0;
                showDialog(selection == 1 ? Dialog::PageNumber : Dialog::Percent);
            }
            else if (selection == 3) chooseGroup(settingsGroups[0], Page::Menu);
            else if (selection == 4) {
                if (readingMode == ReadingMode::Fanqie) {
                    if (readerReturnPage == Page::FanqieCatalog)
                        restoreFanqieCatalog(readerReturnLocation);
                    else openFanqieCache(fanqieCacheFocus);
                } else if (readingMode == ReadingMode::Local) openShelf(Page::Covers);
                else if (readerReturnPage == Page::WeReadRange) enter(Page::WeReadRange, wrCatalogFocus());
                else if (readerReturnPage == Page::WeReadShelf) openWeReadOnline(readerReturnFocus);
                else if (readerReturnPage == Page::WeReadCache) enter(Page::WeReadCache, readerReturnFocus);
                else openWeReadLocal();
            }
            else if (selection == 5) showDialog(Dialog::Favorite);
            else if (selection == 6) enterReaderWithFullRefresh();
            else if (selection == 7 && reader.canReturnFromJump()) {
                if (reader.returnFromJump()) enterReaderWithFullRefresh();
            }
            break;
        case Page::Chapters:
            if (readingMode == ReadingMode::Fanqie) {
                if (selection < fanqie.chapters().size()) {
                    const String path = FanqieClient::chapterPath(fanqieBook, fanqie.chapters()[selection]);
                    openBook(path, false, false, path == reader.path() ? chapterOffset : 0);
                }
            } else if (wrSerialCatalog()) {
                const String path = wrLocalChapterPath(selection);
                if (path.isEmpty()) { message = "该章尚未下载"; dirty = true; break; }
                if (path != reader.path()) queueWeReadProgress();
                const String source = reader.path();
                openBook(path, false, false, path == source ? chapterOffset : 0);
                if (!reader.ready() && !prepareBook(source)) {
                    enter(Page::WeReadCache, readerReturnFocus);
                    message = "无法打开章节，请检查 SD 卡";
                }
            } else if (reader.jumpChapter(selection)) enterReaderWithFullRefresh();
            break;
        case Page::Settings:
            if (selection >= options.size()) {
                if (powerSettings()) {
                    mountCard();
                    location = WallpaperSettings[selection - options.size()];
                    openWallpapers();
                } else if (location == "连接") {
                    if (selection == options.size()) showDialog(Dialog::Remote);
                    else openSavedWifi();
                } else {
                    mountCard();
                    scan("/Fonts", Page::Fonts);
                    location = "选择字体";
                }
                break;
            }
            editing = options[selection];
            settingDraft = settings.get(editing->key);
            showDialog(Dialog::Setting);
            break;
        case Page::Wallpapers:
            currentImage = selection ? entries[selection - 1] : String();
            enter(Page::WallpaperPreview, selection);
            break;
        case Page::WallpaperPreview: {
            if (isActiveWallpaper(selection)) {
                enter(Page::Wallpapers, selection);
                break;
            }
            const auto* destination = wallpaperDestination();
            const bool usingImage = !currentImage.isEmpty();
            const bool saved = usingImage ? copyWallpaper(destination) :
                cardOk && restoreDefaultWallpaper(SD, destination);
            if (saved) openWallpapers(usingImage ? 1 : 0);
            else enter(Page::Wallpapers, selection);
            message = saved ? (usingImage ? "已保存" : "已恢复默认图片") : "保存失败";
            break;
        }
        case Page::Fonts: showDialog(Dialog::Font); break;
        default: break;
    }
}

bool applyReaderFont(const String& path) {
    auto& storage = settings.storage();
    const String previous = storage.getString("fontPath", "");
    const int size = 20 + 4 * settings.get(Setting::Size);
    if (!screen.loadFont(SD, path, size)) return false;
    const bool saved = path == previous || (path.length() ?
        storage.putString("fontPath", path) == path.length() : storage.remove("fontPath"));
    if (!saved && (!previous.length() || !screen.loadFont(SD, previous, size))) screen.resetFont();
    fqPages.invalidate();
    Serial.printf("Y1 font applied=%d path=%s\n", saved, path.c_str());
    if (reader.ready()) {
        screen.layout(settings.get(Setting::Orientation), settings.get(Setting::Invert));
        screen.useCustomFont(true);
        reader.reflow();
        if (saved) readerNeedsFullRefresh = true;
    }
    dirty = true;
    return saved;
}

bool deleteReaderFont(const String& path) {
    if (!SD.exists(path)) return false;
    const String active = settings.storage().getString("fontPath", "");
    if (!active.equalsIgnoreCase(path)) return SD.remove(path);
    if (!applyReaderFont(String())) return false;
    if (SD.remove(path)) return true;
    applyReaderFont(active);
    return false;
}

bool removeWeReadBook(const WeReadBook& book) {
    if (!cardOk || (wereadJobActive && wereadJob != WeReadJob::Covers && wereadJob != WeReadJob::Pending)) return false;
    const String path = "/WeRead/" + book.bookId;
    const String text = path + ".txt";
    const String epub = path + ".epub";
    const bool reading = reader.ready() && (reader.path() == text || reader.path() == epub || reader.path().startsWith("/WeRead/."+book.bookId+".serial/"));
    if (reading) reader.close();
    if (!weread.deleteDownload(book)) return false;
    const String recent = settings.storage().getString("wrRecent", "");
    if (recent == text || recent == epub || recent.startsWith("/WeRead/."+book.bookId+".serial/")) settings.storage().remove("wrRecent");
    library.clearCovers();
    if (page == Page::WeReadShelfMenu) enter(Page::WeReadShelf, wereadShelfFocus);
    else if (page == Page::WeReadCache || page == Page::WeReadShelf) enter(page, selection);
    else if (reading && (page == Page::Reader || page == Page::Menu || page == Page::Chapters ||
                         page == Page::WeReadProgress)) openWeReadLocal();
    else if (wereadSelectedBook.bookId == book.bookId &&
             (page == Page::WeReadDetail || page == Page::WeReadIntro || page == Page::WeReadRange)) {
        enter(Page::WeReadShelf, wereadShelfFocus);
    }
    if (page == Page::Recent && readingMode == ReadingMode::WeRead) openShelf(Page::Recent, selection);
    dirty = true;
    return true;
}

bool syncingWeReadShelf() {
    return wereadJobActive && (wereadJob == WeReadJob::Shelf || wereadJob == WeReadJob::OpenShelf);
}

String weReadDownloads() {
    if (!cardOk || syncingWeReadShelf()) return {};
    String result = "[";
    for (const auto& book : weread.cachedBooks()) {
        if (result.length() > 1) result += ',';
        result += "{\"id\":" + jsonString(book.bookId) + ",\"title\":" + jsonString(book.title) +
            ",\"preview\":" + (weread.hasPreview(book) ? "true" : "false") + '}';
    }
    return result + ']';
}

bool deleteWeReadDownload(const String& id) {
    if (!cardOk || syncingWeReadShelf() || (wereadJobActive && wereadJob == WeReadJob::Download)) return false;
    for (const auto& book : weread.cachedBooks()) {
        if (book.bookId == id) return removeWeReadBook(book);
    }
    return false;
}

String fanqiePhoneDownloads() {
    if (!cardOk || fanqieJobActive || fanqieCoverBusy) return {};
    String rows = "[";
    for (const auto& book : fanqie.cachedBooks(true)) {
        if (rows.length() > 1) rows += ',';
        rows += "{\"id\":" + jsonString(book.id) + ",\"title\":" + jsonString(book.title) +
            ",\"preview\":" + (book.containsPreview ? "true" : "false") + '}';
    }
    return rows + ']';
}

bool removeFanqieBook(const FanqieBook& book) {
    if (!cardOk || fanqieJobActive || (fanqieCoverBusy && fanqieCoverBook.id == book.id)) return false;
    const String prefix = "/Fanqie/" + book.id + '/';
    const bool reading = reader.ready() && reader.path().startsWith(prefix);
    if (reading) reader.close();
    fqPages.invalidate();
    if (!fanqie.deleteDownload(book)) return false;
    library.clearCovers();
    const char* key = modeRecentKey(ReadingMode::Fanqie);
    if (settings.storage().getString(key, "").startsWith(prefix)) settings.storage().remove(key);
    if (page == Page::FanqieCache || (page == Page::FanqieCachedCatalog && fanqieBook.id == book.id) ||
        (page == Page::FanqieProgress && fanqieSyncBook.id == book.id) ||
        (reading && (page == Page::Reader || page == Page::Menu || page == Page::Chapters))) {
        openFanqieCache(fanqieCacheFocus);
        fanqieCacheFocus = selection;
    } else if (page == Page::Recent && readingMode == ReadingMode::Fanqie) openShelf(Page::Recent, selection);
    fanqieCoverView = Page::Reader;
    dirty = true;
    return true;
}

bool deleteFanqiePhoneDownload(const String& id) {
    if (!cardOk || fanqieJobActive || fanqieCoverBusy) return false;
    for (const auto& book : fanqie.cachedBooks()) {
        if (book.id == id) return removeFanqieBook(book);
    }
    return false;
}

void connectSelectedWifi(const String& password) {
    const bool started = wifiStation.connectNew(wifiStation.networkSsid(selection), password);
    showDialog(Dialog::None);
    if (!started) message = "连接失败";
}

void applyDialog() {
    const Dialog applied = dialog;
    showDialog(Dialog::None);
    switch (applied) {
        case Dialog::WifiMethod:
            if (wifiMethod == 1) {
                phone.start(180000);
                message = "请连接手机 App 并选择此 Wi-Fi 配网";
            } else if (wifiStation.networkOpen(selection)) {
                connectSelectedWifi(String());
            } else {
                wifiKey = 0;
                wifiKeyLayout = 0;
                wifiPasswordVisible = false;
                showDialog(Dialog::WifiPassword);
            }
            break;
        case Dialog::WifiPassword: break;
        case Dialog::SavedWifiMenu:
            if (wifiMethod == 1) showDialog(Dialog::ForgetWifi);
            else {
                const bool clear = savedWifiTarget == wifiStation.preferredNetwork();
                const bool saved = wifiStation.setPreferredNetwork(clear ? String() : savedWifiTarget);
                message = saved ? (clear ? "已恢复按最近连接优先" : "已设为优先连接") : "保存失败";
            }
            break;
        case Dialog::ForgetWifi: {
            const bool deleted = wifiStation.forget(savedWifiTarget);
            openSavedWifi(selection);
            message = deleted ? "已删除此网络" : "删除失败";
            break;
        }
        case Dialog::PowerOff: powerOff(); break;
        case Dialog::Setting: {
            if (!settings.set(*editing, settingDraft)) {
                message = "保存失败";
            }
            break;
        }
        case Dialog::Font: {
            const String path = selection ? entries[selection - 1] : String();
            message = applyReaderFont(path) ? "字体已应用" : "无法应用字体";
            break;
        }
        case Dialog::ChapterNumber: {
            const unsigned number = jumpInput.toInt();
            if (!number || number > chapterJumpTotal) { message = "章号超出范围"; break; }
            const unsigned actions = chapterActions(), count = listCount() - actions;
            const unsigned row = chapternav::findRow(number, count, chapterNumber);
            if (row == count) { message = "该章尚未下载"; break; }
            selection = actions + row;
            confirm(true);
            break;
        }
        case Dialog::FanqieNumber: {
            const long n = jumpInput.toInt();
            if (page==Page::WeReadDetail) {
                if (!fqserial::setRangeChapter(n,wrCatalog->chapterIds.size(),wereadPickingLast,wereadFirst,wereadLast)) message="章号超出范围";
                break;
            }
            if (!fqserial::setRangeChapter(n, fanqie.chapters().size(), fanqiePickingLast, fanqieFirst, fanqieLast)) {
                message = "章号超出范围";
                break;
            }
            fanqieBatchShown = false;
            enter(Page::FanqieDownload, fanqiePickingLast ? 3 : 1);
            break;
        }
        case Dialog::PageNumber:
        case Dialog::Percent:
            if (readingMode == ReadingMode::Fanqie) {
                if (jumpFresh) { enterReaderWithFullRefresh(); break; }
                const auto p=fqPages.place(reader);
                const unsigned n=jumpInput.toInt();
                if (!p.total || jumpInput.isEmpty() || (applied==Dialog::Percent ? n>100 : (!n || n>p.total))) {
                    message="超出已下载范围"; break;
                }
                const unsigned wanted=applied==Dialog::PageNumber ? n : 1+(uint64_t(p.total-1)*n+50)/100;
                String dest; unsigned local;
                if (!fqPages.target(wanted,dest,local)) { message="无法打开目标页"; break; }
                if (!prepareBook(dest)) break;
                if (!reader.jumpPage(local)) { fqPages.invalidate(); enterReaderWithFullRefresh(); message="无法打开目标页"; break; }
                reader.save(); enterReaderWithFullRefresh(); break;
            }
            if (applied==Dialog::Percent) {
                if (jumpInput.length() && reader.jump(jumpInput.toInt())) enterReaderWithFullRefresh();
                else message = "请输入 0 至 100";
                break;
            }
            if (reader.jumpPage(jumpInput.toInt())) enterReaderWithFullRefresh();
            else message = "超出页数范围";
            break;
        case Dialog::RecorderMenu:
            if (recorder.recording()) {
                if (!recorderAction) finishRecording();
            } else if (recordingTarget.length()) {
                showDialog(recorderAction ? Dialog::DeleteRecording : Dialog::RecordingInfo);
            } else if (!recorderAction) {
                const bool micEnabled = settings.get(Setting::Microphone);
                const auto channel = settings.get(Setting::MicChannel) ?
                    Recorder::Channel::Right : Recorder::Channel::Left;
                if (!micEnabled) message = "请在录音机设置启用 PDM 麦克风";
                else if (!cardOk) message = "请插入可用的 TF 卡";
                else if (!recorder.start(micEnabled, channel)) message = "无法开始录音";
            }
            break;
        case Dialog::RecordingInfo: break;
        case Dialog::DeleteRecording: {
            const bool deleted = SD.remove(recordingTarget);
            scan("/Recordings", Page::Recordings, selection);
            message = deleted ? "已删除" : "删除失败";
            break;
        }
        case Dialog::DeleteImage: {
            const unsigned focus = galleryPosition();
            const bool deleted = SD.remove(currentImage);
            scan("/Pictures", Page::Gallery, focus);
            message = deleted ? "已删除" : "删除失败";
            break;
        }
        case Dialog::LocalBookMenu:
            if (localBookAction == 0) openBook(localBookTarget);
            else showDialog(Dialog::DeleteLocalBook);
            break;
        case Dialog::WeReadLocalMenu:
            if (localBookAction == 0) {
                const String book = weread.cachedBook(wereadCacheTarget);
                if (book.length()) openBook(book, true, false);
                else message = "暂无缓存";
            } else showDialog(Dialog::DeleteWeReadCache);
            break;
        case Dialog::FanqieLocalMenu:
            if (localBookAction == 0) restoreFanqieCatalog(fanqieCacheTarget.id, UINT_MAX, true);
            else showDialog(Dialog::DeleteFanqieCache);
            break;
        case Dialog::DeleteFanqieCache: {
            if (fanqieCoverBusy && fanqieCoverBook.id == fanqieCacheTarget.id) {
                message = "封面下载中，请稍后再试";
                break;
            }
            const bool deleted = removeFanqieBook(fanqieCacheTarget);
            message = deleted ? "已删除" : "删除失败";
            break;
        }
        case Dialog::DeleteLocalBook: {
            if (reader.ready() && reader.path() == localBookTarget) reader.close();
            const bool deleted = SD.remove(localBookTarget);
            if (deleted) {
                BookImport::invalidate(SD, localBookTarget);
                removeLocalImageCaches(SD, localBookTarget);
                if (settings.storage().getString("recent", "") == localBookTarget) settings.storage().remove("recent");
                library.clearCovers();
                if (page == Page::Books) scan(location, page, selection);
                else openShelf(page, selection, location);
            }
            message = deleted ? "已删除" : "删除失败";
            break;
        }
        case Dialog::DeleteWeReadCache:
            message = removeWeReadBook(wereadCacheTarget) ? "已删除" : "删除失败";
            wereadCacheTarget = WeReadBook{};
            break;
        case Dialog::WeReadLogout: {
            if (wereadJobActive) { message = "请稍候"; dirty = true; break; }
            const bool loggedOut = weread.logout();
            wereadCoverPage = UINT_MAX;
            enter(Page::Home, WeReadHomeOnlineAction);
            message = loggedOut ? "已退出微信读书" : "旧书架清理失败";
            break;
        }
        case Dialog::Wallpaper: {
            const bool saved = copyWallpaper(selection ? OffImage : LockImage);
            enter(Page::Image, galleryPosition());
            message = saved ? "已保存" : "保存失败";
            break;
        }
        case Dialog::Favorite:
            message = library.toggleFavorite(reader.path()) ? "收藏夹已更新" : "保存失败";
            break;
        case Dialog::Remote:
            phone.stop();
            phone.start(180000);
            phone.connectRemote(true);
            remotePairStarted = millis();
            message = "正在搜索蓝牙翻页器";
            break;
        case Dialog::None: break;
    }
}

void handleWifiPassword(Key key, bool front, int direction) {
    if (key == Key::Two) {
        if (wifiKey < WifiCharacterCount) {
            if (wifiPassword.length() < WifiStation::PasswordLimit) wifiPassword += WifiCharacters[wifiKeyLayout][wifiKey];
        } else {
            switch (wifiKey - WifiCharacterCount) {
                case 0: wifiKeyLayout = cycle(wifiKeyLayout + 1, 3); break;
                case 1:
                    if (!wifiPassword.isEmpty()) wifiPassword.remove(wifiPassword.length() - 1);
                    break;
                case 2: wifiPasswordVisible = !wifiPasswordVisible; break;
                case 3:
                    if (wifiPassword.length() >= 8) connectSelectedWifi(wifiPassword);
                    else message = "密码至少 8 个字符";
                    dirty = true;
                    return;
            }
        }
        message.clear();
    } else if (front) {
        wifiKey = wifiKey / WifiKeyColumns * WifiKeyColumns + cycle(int(wifiKey % WifiKeyColumns) + direction, WifiKeyColumns);
    } else {
        wifiKey = cycle(int(wifiKey / WifiKeyColumns) + direction, WifiKeyRows) * WifiKeyColumns + wifiKey % WifiKeyColumns;
    }
    dirty = true;
}

void handle(const Event& event) {
    lastInput = millis();
    const bool readerFlip = page == Page::Reader && dialog == Dialog::None &&
        (event.key == Key::Three || event.key == Key::Four || event.key == Key::Up || event.key == Key::Down);
    if (fanqieJobActive && !(fanqieNeighborBackground && readerFlip)) {
        if (fanqieJob == FanqieJob::Poll && page == Page::FanqieLogin && event.key == Key::One) {
            previous();
            return;
        }
        if (isFanqieDownload(fanqieJob) && event.key == Key::One && !fanqie.cancelled()) {
            fanqie.cancelDownload();
            dirty = true;
        }
        return;
    }
    if (event.key == Key::RecorderShortcut) {
        if (locking || retainedLock == LockMarker) return;
        if (wereadJobActive) weread.cancelOperation();
        if (page == Page::WeReadLogin) {
            weread.cancelLogin();
            wereadQrReady = false;
        }
        if (page == Page::Wifi || firmwareWaitingForWifi) {
            waitingForWeRead = waitingForFanqieWifi = firmwareWaitingForWifi = false;
            if (wifiStation.connecting() || wifiStation.scanning()) wifiStation.stop();
        }
        fanqieSyncLogin = false;
        wereadForegroundWaiting = false;
        if (page == Page::Transfer) stopTransfer();
        if (page == Page::Reader || page == Page::Menu) { reader.save(); queueWeReadProgress(); }
        const bool cardReady = mountCard();
        scan("/Recordings", Page::Recordings);
        if (recorder.recording()) return;
        const bool micEnabled = settings.get(Setting::Microphone);
        const auto channel = settings.get(Setting::MicChannel) ?
            Recorder::Channel::Right : Recorder::Channel::Left;
        if (!micEnabled) message = "请在录音机设置启用 PDM 麦克风";
        else if (!cardReady) message = "请插入可用的 TF 卡";
        else if (!recorder.start(micEnabled, channel)) message = "无法开始录音";
        dirty = true;
        return;
    }
    if (page == Page::WeReadLoading || (page == Page::Wifi && (wifiStation.connecting() || wifiStation.scanning()))) {
        if (event.key == Key::One && !wereadForegroundWaiting) previous();
        return;
    }
    if (event.key == Key::Power) {
        const auto action = event.held ? powerClicks.hold() : event.down ?
            powerClicks.press(event.sampledAt) : powerClicks.release(event.sampledAt);
        switch (action) {
            case PowerClicks::Action::Lock: lock("manual"); break;
            case PowerClicks::Action::Confirm: handle({Key::Two, false, false, 0}); break;
            case PowerClicks::Action::PowerOff: showDialog(Dialog::PowerOff); break;
            case PowerClicks::Action::None: break;
        }
        return;
    }
    if (powerClicks.flush() == PowerClicks::Action::Lock) lock("manual");
    const bool front = event.key == Key::Three || event.key == Key::Four;
    int direction = event.key == Key::Three || event.key == Key::Up ? -1 : 1;
    if (dialog != Dialog::None) {
        if (event.key == Key::One) showDialog(Dialog::None);
        else if (dialog == Dialog::WifiPassword) handleWifiPassword(event.key, front, direction);
        else if (numberDialog()) {
            if (event.key == Key::Two) {
                if (jumpKey == 11) { applyDialog(); return; }
                if (jumpKey == 9) {
                    if (jumpInput.length()) jumpInput.remove(jumpInput.length() - 1);
                } else {
                    if (jumpFresh || jumpInput == "0") jumpInput.clear();
                    if (jumpInput.length() < (dialog == Dialog::Percent ? 3 : 6))
                        jumpInput += NumberKeys[jumpKey];
                }
                jumpFresh = false;
            } else if (front) jumpKey = jumpKey / 3 * 3 + cycle(int(jumpKey % 3) + direction, 3);
            else jumpKey = cycle(int(jumpKey / 3) + direction, 4) * 3 + jumpKey % 3;
            dirty = true;
        }
        else if (event.key == Key::Two) applyDialog();
        else if (dialog == Dialog::WifiMethod || dialog == Dialog::SavedWifiMenu) {
            wifiMethod = 1 - wifiMethod;
            dirty = true;
        }
        else if (dialog == Dialog::LocalBookMenu || dialog == Dialog::WeReadLocalMenu || dialog == Dialog::FanqieLocalMenu) {
            localBookAction = cycle(int(localBookAction) + direction, 2);
            dirty = true;
        }
        else if (dialog == Dialog::RecorderMenu) {
            const unsigned next = cycle(int(recorderAction) + direction, 2);
            dirty = dirty || next != recorderAction;
            recorderAction = next;
        }
        else if (dialog == Dialog::Setting) {
            const int next = cycle(settingDraft + direction, editing->count);
            dirty = dirty || next != settingDraft;
            settingDraft = next;
        }
        return;
    }
    if (recorder.recording()) {
        if (event.key == Key::Two) {
            if (recorder.preRolling()) recorder.triggerPreRoll();
            else if (recorder.eventRecording()) finishRecording();
            else confirm();
            dirty = true;
        }
        else if (event.key == Key::One) {
            const auto result = recorder.stop();
            previous();
            message = recordingFeedback(result);
        }
        return;
    }
    if (event.key == Key::One && event.held && chapterList() && listCount() > chapterActions()) {
        showChapterNumber();
        return;
    }
    if (event.key == Key::One && event.held && page == Page::FanqieCache && selection < fanqieCachedBooks.size()) {
        fanqieCacheFocus = selection;
        fanqieCacheTarget = fanqieCachedBooks[selection];
        localBookAction = 0;
        showDialog(Dialog::FanqieLocalMenu);
        return;
    }
    if (event.key == Key::One && event.held && page == Page::WeReadShelf) {
        confirm();
        return;
    }
    if (event.key == Key::One) {
        if (event.held && page == Page::Home) {
            if (phone.on()) phone.stop();
            else {
                const uint32_t minutes[] = {1, 3, 5};
                phone.start(minutes[settings.get(Setting::BleWindow)] * 60000);
            }
            dirty = true;
        } else if (event.held) {
            reader.save();
            if (page == Page::Reader || page == Page::Menu) queueWeReadProgress();
            stopTransfer();
            enter(Page::Home, homeSelection);
        } else if (!event.held) previous();
        return;
    }
    if (event.key == Key::Two) { confirm(); return; }
    if (page == Page::Home && front) {
        const unsigned next = cycle(int(tab) + direction, 3);
        if (static_cast<unsigned>(next) != tab) { tab = next; enter(Page::Home); }
        return;
    }
    if (page == Page::Reader) {
        if (settings.get(front ? Setting::FrontFlip : Setting::SideFlip)) direction = -direction;
        dirty = turnReadingPage(direction) || dirty;
    } else if ((page == Page::Covers || page == Page::WeReadShelf || page == Page::WeReadCache || page == Page::FanqieShelf || page == Page::FanqieCache) && listCount()) {
        const int count = listCount();
        const int rowIndex = selection / CoverColumns;
        const int column = selection % CoverColumns;
        const int rows = (count + CoverColumns - 1) / CoverColumns;
        const int rowStart = rowIndex * CoverColumns;
        const int rowWidth = min(CoverColumns, count - rowStart);
        const int targetStart = cycle(rowIndex + direction, rows) * CoverColumns;
        const unsigned next = front ? rowStart + cycle(column + direction, rowWidth) :
            min(targetStart + column, count - 1);
        if (next != selection) { selection = next; dirty = true; }
    } else if (page == Page::Image && !entries.empty()) {
        const unsigned next = cycle(int(selection) + direction, entries.size());
        if (next != selection) { selection = next; currentImage = entries[selection]; dirty = true; }
    } else if (listCount()) {
        const unsigned next = cycle(int(selection) + direction, listCount());
        if (next != selection) {
            if (chapterList()) message.clear();
            selection = next;
            dirty = true;
        }
    }
}

bool startRemoteWifiScan() {
    if ((page != Page::Home && page != Page::Wifi) || dialog != Dialog::None ||
        wifiStation.connecting() || wifiStation.scanning() || transfer.active() || phone.transferring() ||
        wereadJobActive || fanqieJobActive || firmwareCheckActive || fanqieCoverBusy) return false;
    // A connected phone must remain linked while the Wi-Fi driver allocates its buffers.
    constexpr auto internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (phone.on() && (heap_caps_get_free_size(internal) < 48 * 1024 ||
        heap_caps_get_largest_free_block(internal) < 16 * 1024)) return false;
    if (!wifiStation.startScan()) return false;
    if (page == Page::Wifi) { selection = 0; message.clear(); dirty = true; }
    return true;
}

void debug() {
    while (Serial.available()) {
        const char c = Serial.read();
        if (c == '\r') continue;
        if (c != '\n') { if (serialCommand.length() < 500) serialCommand += c; continue; }
#ifdef Y1_WIFI_DIAG
        if (serialCommand == "wifi-cancel" && page == Page::Home && wifiStation.scanning() && !wifiStation.connecting())
            wifiStation.stop();
#endif
        if (serialCommand == "wifi-scan" && !startRemoteWifiScan()) Serial.println("Y1WD busy");
        if (serialCommand == "state")
            Serial.printf("Y1WD v=1 scanning=%u connecting=%u\n", unsigned(wifiStation.scanning()), unsigned(wifiStation.connecting()));
        if (serialCommand == "state") {
            Serial.printf("Y1 version=%s page=%d selected=%u sd=%d flash=%d panel=%d transfer=%d ble=%d wifi=%d\n",
                          Y1_FIRMWARE_VERSION, int(page), selection, cardOk, flashOk,
                          panelOk, transfer.active(), phone.on(), wifiStation.connected());
            Serial.printf("Y1 SD boot reset=%d uptime_ms=%lu probe=%s\n", int(esp_reset_reason()),
                          static_cast<unsigned long>(millis()), bootSdProbe);
            if (!message.isEmpty()) Serial.printf("Y1 message=%s\n", message.c_str());
            if (page == Page::WeReadDetail || page == Page::WeReadRange || page == Page::WeReadIntro)
                Serial.printf("Y1 WeRead chapters=%u first=%u last=%u images=%d cover=%d\n",
                    unsigned(wrCatalog->chapterIds.size()), wereadFirst + 1, wereadLast + 1,
                    wereadImages, SD.exists(WeReadClient::coverPath(wereadSelectedBook)));
            if (page == Page::WeReadDetail)
                Serial.printf("Y1 WeRead preview=%d id=%s access=%d\n", weread.hasPreview(wereadSelectedBook),
                              wereadSelectedBook.bookId.c_str(), wrCatalog->trialOnly);
            if (page == Page::WeReadCache || page == Page::WeReadShelf) {
                const auto& books = page == Page::WeReadCache ? wereadCachedBooks : weread.books();
                if (selection < books.size())
                    Serial.printf("Y1 WeRead shelf book=%s preview=%d access=%d\n", books[selection].bookId.c_str(),
                                  weread.hasPreview(books[selection]), books[selection].trialOnly);
            }
            if (screen.hasFont()) {
                const int size = 20 + 4 * settings.get(Setting::Size);
                Serial.printf("Y1 font path=%s size=%d ready=%d\n",
                    settings.storage().getString("fontPath", "").c_str(), size, screen.prepareFontSize(size));
            }
            if (reader.ready()) Serial.printf("Y1 book page=%u picture=%d type=%s\n",
                unsigned(reader.pageNumber()), settings.get(Setting::Picture), reader.isComic() ? "CBZ" : "text");
            if (page == Page::WeReadLogin || page == Page::WeReadShelf)
                Serial.printf("Y1 WeRead state=%d session=%d books=%u status=%s\n", int(weread.state()),
                              weread.hasSession(), weread.books().size(), weread.statusText().c_str());
            if (readingMode==ReadingMode::Fanqie && reader.ready())
                Serial.printf("Y1 FQ book=%s offset=%u local=%u/%u whole=%s measured=%u/%u settled=%d chapter=%s\n",
                    reader.path().c_str(),reader.textOffset(),unsigned(reader.pageNumber()),unsigned(reader.pageCount()),fanqieMeter().c_str(),
                    fqPages.measured(),unsigned(fqPages.chapters()),fqPages.done(),reader.title().c_str());
            if (page == Page::FanqieCatalog || page == Page::FanqieDownload) {
                Serial.printf("Y1 FQ directory book=%s chapters=%u\n", fanqieBook.id.c_str(), unsigned(fanqie.chapters().size()));
                if (page == Page::FanqieDownload && fanqieBatchShown)
                    Serial.printf("Y1 FQ download first=%u last=%u body=%u preview=%u unavailable=%u failed=%u\n",
                                  fanqieFirst + 1, fanqieLast + 1, fanqieBatch.bodies, fanqieBatch.previews,
                                  fanqieBatch.previewUnavailable, fanqieBatch.failed);
            }
            if (page==Page::FanqieProgress) Serial.printf("Y1 FQ compare local=%s remote=%s localCursor=%d remoteCursor=%d\n",
                fanqieLocal.id.c_str(),fanqieRemote.id.c_str(),bool(fanqieDevice.cursor),bool(fanqieCloud.cursor));
        } else if (serialCommand == "reader-footer" && page==Page::Reader && panelOk) {
            const int width=screen.width();
            const int bottom=screen.height()-(settings.get(Setting::Hints)?51:0);
            Serial.printf("Y1 FOOTER %d 36\n",width);
            uint8_t row[y1hw::Height];
            for (int y=bottom-36;y<bottom;++y) {
                for (int x=0;x<width;++x) {
                    switch (settings.get(Setting::Orientation)) {
                        case 1: row[x]=epd.readPixel(y,y1hw::Height-1-x); break;
                        case 2: row[x]=epd.readPixel(y1hw::Width-1-x,y1hw::Height-1-y); break;
                        case 3: row[x]=epd.readPixel(y1hw::Width-1-y,x); break;
                        default: row[x]=epd.readPixel(x,y);
                    }
                }
                Serial.write(row,width);
            }
        } else if (serialCommand == "fq-info" && cardOk && !fanqieJobActive) {
            const auto p=recentBook(ReadingMode::Fanqie); const auto book=fanqieBookForPath(p);
            if (book.id.length()) {
                FanqieCatalog rows; fanqie.storedCatalog(book,rows);
                Serial.printf("Y1 FQ recent=%s directory=%u\n",p.c_str(),unsigned(rows.size()));
            }
        } else if (serialCommand == "weread-qr") {
            if (page == Page::WeReadLogin && wereadQrReady && weread.state() == WeReadClient::State::Login) {
                Serial.printf("Y1 WeRead QR %d\n", wereadQrSize);
                for (int y = 0; y < wereadQrSize; ++y) {
                    char row[58];
                    for (int x = 0; x < wereadQrSize; ++x)
                        row[x] = wereadQrModules[y * wereadQrSize + x] ? '1' : '0';
                    row[wereadQrSize] = '\0';
                    Serial.println(row);
                }
            } else {
                Serial.println("Y1 WeRead QR unavailable");
            }
        } else if (serialCommand == "recordings") {
            File directory = SD.open("/Recordings");
            if (!directory) {
                Serial.println("Y1 recordings unavailable");
            } else {
                File item = directory.openNextFile();
                while (item) {
                    Serial.printf("Y1 file name=%s size=%u\n", item.name(),
                                  unsigned(item.size()));
                    item.close();
                    item = directory.openNextFile();
                }
                directory.close();
                Serial.println("Y1 recordings end");
            }
        } else if (serialCommand == "memory") {
            const auto printHeap = [](const char* region, uint32_t caps) {
                Serial.printf("Y1 memory %s free=%u largest=%u minimum=%u\n", region,
                    unsigned(heap_caps_get_free_size(caps)),
                    unsigned(heap_caps_get_largest_free_block(caps)),
                    unsigned(heap_caps_get_minimum_free_size(caps)));
            };
            printHeap("internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            printHeap("psram", MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        } else if (serialCommand == "sd-probe" && !cardOk) {
            char result[sizeof(bootSdProbe)];
            probeSdSectors(result, sizeof(result));
            Serial.printf("Y1 SD probe now %s\n", result);
        } else if (serialCommand == "power") {
            Serial.printf("Y1 battery=%d battery_mv=%u usb_adc_mv=%u supply=%u\n",
                          powerStatus.percent(), powerStatus.batteryMillivolts(),
                          powerStatus.usbSenseMillivolts(), unsigned(powerStatus.supply()));
            powerStatus.showBattery();
        } else if (serialCommand == "key-status") {
            for (unsigned i = 0; i < 7; ++i) Serial.printf("Y1 gpio %d=%d\n", y1hw::Keys[i], pressed(i));
        } else if (serialCommand.startsWith("set ")) {
            const int split = serialCommand.indexOf(' ', 4);
            if (split >= 0) {
                const String id = serialCommand.substring(4, split);
                for (const auto& spec : settingsSpec) {
                    if (id != spec.id) continue;
                    const String value = serialCommand.substring(split + 1);
                    const bool saved = value.length() == 1 && value[0] >= '0' &&
                        settings.set(spec, value[0] - '0');
                    Serial.printf("Y1 setting %s=%d saved=%d\n", spec.id, settings.get(spec.key), saved);
                    dirty = dirty || saved;
                    break;
                }
            }
        } else if (serialCommand.startsWith("key ")) {
            const int key = serialCommand.substring(4).toInt();
            if (key >= 1 && key <= 7) {
                const Key mapping[] = {Key::One, Key::Two, Key::Three, Key::Four, Key::Up, Key::Down, Key::Power};
                handle({mapping[key - 1], false, false, 0});
            }
        } else if (serialCommand == "transfer") {
            tab = 0;
            enter(Page::Home, 2);
            confirm();
        } else if (serialCommand == "ble") {
            phone.start(180000);
            dirty = true;
        } else if (serialCommand.startsWith("font ")) {
            const bool applied = applyReaderFont(serialCommand.substring(5));
            Serial.printf("Y1 font selection=%d\n", applied);
        } else if (serialCommand.startsWith("open ")) {
            openBook(serialCommand.substring(5), false);
        }
        serialCommand.clear();
    }
}

void initPowerAndPins(esp_sleep_wakeup_cause_t cause, bool coldStart) {
    const int holdLevel = coldStart ? LOW : HIGH;
    digitalWrite(y1hw::PowerHold, holdLevel);
    pinMode(y1hw::PowerHold, OUTPUT);
    powerStatus.stopLight();
    gpio_deep_sleep_hold_dis();
    gpio_hold_dis(static_cast<gpio_num_t>(y1hw::PowerHold));
    digitalWrite(y1hw::PowerHold, holdLevel);
    // EXT0 switches the key to RTC IO before sleep, even if the timer wakes first.
    if (cause == ESP_SLEEP_WAKEUP_EXT0 || cause == ESP_SLEEP_WAKEUP_TIMER) {
        rtc_gpio_deinit(static_cast<gpio_num_t>(y1hw::Keys[y1hw::PowerKeyIndex]));
    }
    for (int pin : y1hw::StatusLeds) { digitalWrite(pin, HIGH); pinMode(pin, OUTPUT); }
    for (unsigned i = 0; i < y1hw::KeyCount; ++i) {
        pinMode(y1hw::Keys[i], i == y1hw::PowerKeyIndex ? INPUT_PULLDOWN : INPUT_PULLUP);
    }
}

bool unlocked(uint32_t started) {
    const bool temporary = lockedWithTemporaryImage;
    const bool needsBook = lockedPage.page == Page::Reader || lockedPage.page == Page::Menu ||
        lockedPage.page == Page::Chapters ||
        ((lockedPage.page == Page::Settings || lockedPage.page == Page::Fonts) &&
         lockedPage.settingsReturn == Page::Menu);
    for (;;) {
        Event event;
        // A valid press may have arrived during BLE or screen work.
        if (xQueueReceive(keys, &event, 0) != pdTRUE) {
            if (millis() - started >= UnlockWindowMs) return false;
            delay(8);
            continue;
        }
        if (event.sampledAt - started >= UnlockWindowMs) continue;
        const bool erase = temporary && event.key == Key::Down;
        if (event.key != Key::Up && !erase) continue;
        if (erase || (needsBook && !lockedMode)) mountCard(Screen::FontLoad::Wake);
        if (needsBook) {
            if (!panelOk) panelOk = epd.begin();
            // Draw the notice before reopening the book.
            if (lockedMode) {
                if (visibleTodo) mountCardStorage();
                paintLock(visibleTodo ? todoSnapshot() : String(), String(visibleMessages), true);
            } else drawStandby(temporary ? TempImage : LockImage, "已锁屏",
                             temporary ? Standby::Temporary : Standby::Lock, true);
        }
        if (erase && (!cardOk || !SD.remove(TempImage))) message = "未能删除便签";
        return true;
    }
}

}

void setup() {
    const auto cause = esp_sleep_get_wakeup_cause();
    const auto resetReason = esp_reset_reason();
    const bool coldStart = resetReason == ESP_RST_POWERON;
    initPowerAndPins(cause, coldStart);
    const bool timerPoll = cause == ESP_SLEEP_WAKEUP_TIMER && retainedLock == LockMarker && lockedMode >= 2;
    const bool lockedWake = timerPoll || (cause == ESP_SLEEP_WAKEUP_EXT0 && retainedLock == LockMarker);
    // Keep the card deselected throughout the cold-start power-button hold.
    if (!lockedWake) setSdBusIdle();
    if (coldStart) {
        if (!powerKeyHeld()) releasePower();
        digitalWrite(y1hw::PowerHold, HIGH);
    }
    const uint32_t wakeStarted = millis();
    if (lockedWake) startKeyReader();
    Serial.begin(115200);
    phone.onFontSelection(applyReaderFont);
    phone.onFontDeletion(deleteReaderFont);
    phone.onWeReadDownloads(weReadDownloads, deleteWeReadDownload);
    phone.onFanqieDownloads(fanqiePhoneDownloads, deleteFanqiePhoneDownload);
    transfer.onFontDeletion(deleteReaderFont);
    settings.begin();
    epd.setSunlightMode(settings.get(Setting::Sunlight));
    if (timerPoll) {
        lockPollStarted = wakeStarted;
        if (!timerWakeRequested()) phone.fetch(false, true, 7500, timerWakeRequested);
        phone.stop();
        if (!timerWakeRequested() && phone.gotMessages && phone.messages != visibleMessages) {
            powerStatus.sample(millis());
            panelOk = epd.begin();
            phone.messages.toCharArray(visibleMessages, sizeof(visibleMessages));
            if (visibleTodo) mountCardStorage();
            paintLock(visibleTodo ? todoSnapshot() : String(), phone.messages, false, true);
        }
        // A press arriving at sleep entry can wake EXT0 immediately.
        if (!timerWakeRequested()) deepSleep(false);
    }
    if (lockedWake && !unlocked(timerPoll ? timerPowerPressedAt : wakeStarted)) {
        while (pressed(y1hw::PowerKeyIndex)) delay(10);
        deepSleep();
    }
    setActiveReadingMode(homeReadingMode());
    wifiStation.begin();
    phone.onWifiScan(startRemoteWifiScan);
    powerStatus.update();
    const bool restorePage = retainedLock == LockMarker;
    retainedLock = 0;
    if (lockedWake) xQueueReset(keys);
    else startKeyReader();
    const auto fontLoad = resetReason == ESP_RST_DEEPSLEEP ? Screen::FontLoad::Wake : Screen::FontLoad::Boot;
    if (!mountCard(fontLoad)) {
        if (resetReason != ESP_RST_DEEPSLEEP) {
            probeSdSectors(bootSdProbe, sizeof(bootSdProbe));
            Serial.printf("Y1 SD boot probe %s\n", bootSdProbe);
            if (mountCard(fontLoad)) {
                Serial.println("Y1 SD recovered after sector probe");
            }
        }
        if (!cardInitialized) {
            bootSdRetries = BootSdRetryCount;
            bootSdAttemptAt = millis();
        }
    }
    if (!panelOk) panelOk = epd.begin();
    if (restorePage) {
        restoreLockedPage();
        if (lockedRecordingResult != Recorder::Result::None) message = recordingFeedback(lockedRecordingResult);
        lockedRecordingResult = Recorder::Result::None;
    }
    if (!cardOk && message.isEmpty()) message = "无法读取 TF 卡";
    Serial.printf("Y1 system started reset=%d wake=%d SD=%d flash=%d EPD=%d\n",
                  int(resetReason), int(cause), cardOk, flashOk, panelOk);
    render(restorePage);
    powerStatus.showBattery();
    lastInput = millis();
}

void loop() {
    const auto previousSupply = powerStatus.supply();
    const int previousBars = powerStatus.batteryBars();
    powerStatus.update();
    if (page != Page::WallpaperPreview &&
        (previousSupply != powerStatus.supply() || previousBars != powerStatus.batteryBars())) dirty = true;
    debug();
    const bool bluetooth = phone.on();
    const unsigned settingsBefore = settings.revision();
    const bool wifiWasConnecting = wifiStation.connecting();
    const bool wifiWasScanning = wifiStation.scanning();
    const String wifiPreviousSsid = page == Page::Wifi && wifiWasConnecting ? wifiStation.ssid() : String();
    wifiStation.tick();
    if (page == Page::Wifi) {
        dirty = dirty || wifiWasScanning != wifiStation.scanning() ||
            (wifiWasConnecting && wifiPreviousSsid != wifiStation.ssid());
        if (wifiWasConnecting && !wifiStation.connecting() && !wifiStation.connected()) {
            showWifiChoicesAfterFailure();
        } else if (wifiWasScanning && !wifiStation.scanning() && !wifiStation.connecting()) {
            message = wifiScanMessage(false);
        }
    }
    if (wereadWifiConnected != wifiStation.connected()) {
        wereadWifiConnected = wifiStation.connected();
        dirty = true;
        if (page == Page::Wifi && wereadWifiConnected) message.clear();
    }
    serviceFirmwareCheck();
    serviceFanqie();
    serviceFanqieCovers();
    serviceWrNeighbor();
    if (wereadJobActive && wereadJobDone.exchange(false)) {
        wereadJobActive = false;
        const bool progressJob = wereadJob == WeReadJob::Compare || wereadJob == WeReadJob::Apply || wereadJob == WeReadJob::Upload;
        const bool promptLogin = progressJob
            ? (wereadExplicitSync && !wereadJobSucceeded && !wereadRetriedLogin &&
               (weread.sessionExpired() || weread.progressLoginSuggested()))
            : weread.sessionExpired();
        if(wereadJob==WeReadJob::Neighbor) {
            finishWrNeighbor();
        } else if (wereadJob == WeReadJob::Pending) {
            WeReadPosition latest;
            if (wereadJobSucceeded && readPendingWeRead(wereadPendingFile, latest) == wereadPendingRecord)
                SD.remove(wereadPendingFile);
            if (!weread.hasSession()) wereadPendingBatch.clear();
        } else if (wereadJob == WeReadJob::Covers) {
            if (page == Page::WeReadShelf) dirty = true;
        } else if (page == Page::WeReadLoading && !weread.cancelled() && promptLogin) {
            wereadRetriedLogin = true;
            showWeReadLogin();
        } else if (page == Page::WeReadLoading) {
            switch (wereadJob) {
                case WeReadJob::OpenShelf:
                    if (wereadJobSucceeded) enter(Page::WeReadShelf, wereadOnlineFocus);
                    else {
                        enter(Page::Home, WeReadHomeOnlineAction);
                        message = weread.statusText();
                    }
                    wereadCoverPage = UINT_MAX;
                    break;
                case WeReadJob::Shelf:
                    enter(Page::WeReadShelf);
                    message = weread.statusText();
                    wereadCoverPage = UINT_MAX;
                    break;
                case WeReadJob::Details:
                case WeReadJob::DownloadCatalog:
                    wereadFirst = 0;
                    wereadLast = wrCatalog->chapterIds.empty() ? 0 : wrCatalog->chapterIds.size() - 1;
                    wereadImages = true;
                    if (wereadJob == WeReadJob::Details) {
                        enter(Page::WeReadDetail, weread.hasCache(wereadSelectedBook) ? 0 : 6);
                        if (weread.sessionExpired()) message = weread.statusText();
                        else if (wrCatalog->catalogFromCache) message = "未能刷新，正在使用缓存目录";
                        else if (wrCatalog->chapterIds.empty()) message = weReadCatalogMessage(wrCatalog->catalogIssue);
                    } else if (wereadJobSucceeded && !wrCatalog->sessionExpired && !wrCatalog->chapterIds.empty()) {
                        enter(Page::WeReadRange, wrCatalogFocus());
                        if (wrCatalog->catalogFromCache) message = "未能刷新，正在使用缓存目录";
                    } else {
                        returnFromWeReadDownload();
                        if (weread.cancelled()) message = "已取消下载";
                        else if (wrCatalog->sessionExpired) message = weread.statusText();
                        else message = weReadCatalogMessage(wrCatalog->catalogIssue);
                    }
                    break;
                case WeReadJob::Chapter:
                    enter(Page::WeReadRange,wrChapter+1);
                    if (wereadJobSucceeded) openBook(wereadJobPath, true, false, pendingChapterOffset);
                    else message=weread.cancelled()?String("已取消下载"):weread.statusText();
                    break;
                case WeReadJob::Download:
                    enter(Page::WeReadDetail,6);
                    message=weread.cancelled()?String("已取消下载"):weread.statusText();
                    break;
                case WeReadJob::Neighbor: break;
                case WeReadJob::Apply: {
                    if (!wereadJobSucceeded || !wereadCloudMapped) {
                        finishWeReadProgress();
                        message = wereadJobSucceeded ? String("微信进度对应的章节未下载") : weread.statusText();
                        if (message.isEmpty()) message = "无法获取微信阅读进度";
                        break;
                    }
                    if (wrCloudChapterPath.length()) {
                        if (!prepareBook(wrCloudChapterPath) || !weread.locateProgress(wrCloudChapterPath,wereadCloudPosition,wereadCloudOffset)) {
                            prepareBook(wereadJobPath,wereadDeviceOffset); finishWeReadProgress(); message="无法定位微信章节进度"; break;
                        }
                        if(readerReturnPage==Page::WeReadRange) {
                            const auto& ids=wrCatalog->chapterIds;
                            auto it=std::find(ids.begin(),ids.end(),wereadCloudPosition.chapterId.c_str());
                            if(it!=ids.end()) readerReturnFocus=1+(it-ids.begin());
                        }
                        weread.rememberSerial(wrCloudChapterPath);
                    }
                    screen.layout(settings.get(Setting::Orientation), settings.get(Setting::Invert));
                    screen.useCustomFont(true);
                    reader.setOffset(wereadCloudOffset);
                    reader.save();
                    wereadSavedOffset = reader.textOffset();
                    const String pending = weread.pendingPath(reader.path());
                    if (pending.length()) SD.remove(pending);
                    finishWeReadProgress();
                    message = "已使用微信阅读进度";
                    break;
                }
                case WeReadJob::Compare: {
                    const bool hasCloud = !wereadCloudPosition.chapterId.isEmpty() || wereadCloudPosition.percent;
                    const auto a = wereadLocalPosition.offset, b = wereadCloudPosition.offset;
                    const bool same = wereadCloudPosition.hasChapterOffset && !wereadLocalPosition.chapterId.isEmpty() &&
                        wereadLocalPosition.chapterId == wereadCloudPosition.chapterId &&
                        a == b;
                    if (wereadJobSucceeded && wereadLocalPosition.chapterId.isEmpty()) {
                        finishWeReadProgress();
                        if (wereadExplicitSync) message = "本机章节无法对应微信读书目录";
                    } else if (!wereadJobSucceeded || same || (!hasCloud && !wereadExplicitSync)) {
                        finishWeReadProgress();
                        if (wereadExplicitSync) {
                            if (weread.sessionExpired()) message = "请在微信读书中重新登录";
                            else if (wereadJobSucceeded) message = "阅读进度已一致";
                            else message = weread.statusText().isEmpty() ? String("无法获取微信阅读进度") : weread.statusText();
                        }
                    } else if (!wereadDeviceOffset && wereadCloudMapped && wrCloudChapterPath.isEmpty() && !wereadExplicitSync) {
                        reader.setOffset(wereadCloudOffset);
                        reader.save();
                        wereadSavedOffset = reader.textOffset();
                        enterReaderWithFullRefresh();
                    } else enter(Page::WeReadProgress, wereadCloudMapped ? 0 : 1);
                    break;
                }
                case WeReadJob::Upload:
                    if (wereadJobSucceeded) {
                        wereadSavedOffset = reader.textOffset();
                        const String pending = weread.pendingPath(wereadJobPath);
                        if (pending.length()) SD.remove(pending);
                        finishWeReadProgress();
                        message = weread.statusText().isEmpty() ? String("阅读进度已上传") : weread.statusText();
                    } else {
                        enter(Page::WeReadProgress, wereadCloudMapped ? 1 : 0);
                        message = weread.sessionExpired() ? "请在微信读书中重新登录" : weread.statusText();
                        if (message.isEmpty()) message = "阅读进度上传失败";
                    }
                    break;
                case WeReadJob::Covers:
                case WeReadJob::Pending:
                    break;
            }
        }
    }
    if (wereadForegroundWaiting && !wereadJobActive) {
        wereadForegroundWaiting = false;
        requestWeReadJob(wereadForegroundJob);
    }
    if (page == Page::WeReadLoading && wereadJob == WeReadJob::Download) {
        const auto completed = weread.completedChapters();
        const unsigned previews = weread.previewChapters();
        if (completed != wereadCompleted || previews != wereadPreviews) {
            wereadCompleted = completed;
            wereadPreviews = previews;
            dirty = true;
        }
    }
    if (page == Page::Wifi && selection > unsigned(wifiStation.networkCount())) selection = 0;
    if (page == Page::Wifi && waitingForWeRead && !wifiStation.connecting() && wifiStation.connected()) {
        waitingForWeRead = false;
        if (!wereadRetriedLogin && weread.hasSession()) startWeReadJob(wereadJob);
        else showWeReadLogin();
    }
    if (page == Page::WeReadLogin) {
        const String previousStatus = weread.statusText();
        const bool scanning = weread.state() == WeReadClient::State::Login;
        weread.tick();
        if (scanning && weread.state() == WeReadClient::State::Failed) {
            wereadQrReady = false;
            lastInput = millis();
        }
        if (scanning && weread.state() == WeReadClient::State::Ready) {
            wereadQrReady = false;
            wereadRetriedLogin = true;
            if (!startWeReadJob(wereadJob)) weread.expireLogin("无法开始微信读书任务，请重试");
        }
        dirty = dirty || previousStatus != weread.statusText();
    }
    if (page == Page::Reader) phone.connectRemote(false);
    phone.tick();
    if (phone.takeGalleryChanged() && (page == Page::Gallery || page == Page::Image || page == Page::ImageMenu)) {
        const Page previousPage = page;
        const Dialog previousDialog = dialog;
        const unsigned focus = selection;
        scan("/Pictures", Page::Gallery, page == Page::ImageMenu ? galleryPosition() : focus);
        if (previousPage != Page::Gallery && std::find(entries.begin(), entries.end(), currentImage) != entries.end()) {
            if (previousPage == Page::ImageMenu) location = "图片菜单";
            enter(previousPage, previousPage == Page::Image ? galleryPosition() : focus);
            showDialog(previousDialog);
        }
    }
    if (phone.takeRecordingsChanged() && page == Page::Recordings) recordingsChanged = true;
    if (recordingsChanged && page == Page::Recordings && dialog == Dialog::None && !recorder.recording()) {
        recordingsChanged = false;
        scan("/Recordings", Page::Recordings, selection);
    }
    if (remotePairStarted) {
        const int result = phone.remoteResult();
        if (result || millis() - remotePairStarted >= 15000) {
            remotePairStarted = 0;
            if (page == Page::Settings && location == "连接" && dialog == Dialog::None) {
                message = result > 0 ? "翻页器已连接" : "未连接到翻页器";
                dirty = true;
            }
        }
    }
    dirty = dirty || bluetooth != phone.on();
    if (settingsBefore != settings.revision()) {
        if (page == Page::Home && readingMode != homeReadingMode()) enter(Page::Home, tab ? selection : 0);
        dirty = true;
    }
    int pageTurns = phone.takePageTurns();
    if (page == Page::Reader && dialog == Dialog::None && pageTurns) {
        lastInput = millis();
        const int direction = pageTurns > 0 ? 1 : -1;
        while (pageTurns && turnReadingPage(direction)) { dirty = true; pageTurns -= direction; }
    }
    if (page == Page::Transfer) {
        const bool wasJoined = transfer.hasStation();
        if (!transfer.tick()) {
            stopTransfer();
            enter(Page::Home, 2);
        }
        else {
            const auto now = transfer.remaining();
            dirty = dirty || wasJoined != transfer.hasStation();
            if (!transfer.hasStation() && ((countdown + 59) / 60 != (now + 59) / 60)) {
                countdown = now;
                dirty = true;
            }
        }
    }
    if (powerStatus.depleted()) {
        if (wereadJobActive) weread.cancelOperation();
        else if (!fanqieJobActive) powerOff(true);
    }
    if (recorder.finished() && (dialog == Dialog::None || dialog == Dialog::RecorderMenu)) finishRecording();
    if (isWeReadOnlineShelf(page) && !wifiStation.connected()) enter(Page::WeReadShelf);
    Event event;
    while (!locking && xQueueReceive(keys, &event, 0) == pdTRUE) handle(event);
    if (powerClicks.expire(millis()) == PowerClicks::Action::Lock) lock("manual");
    if (locking) return;
    const auto idle = LockMinutes[settings.get(Setting::Sleep)] * 60000;
    const bool waitingForQr = (page == Page::WeReadLogin && weread.state() == WeReadClient::State::Login) ||
        (page == Page::FanqieLogin && fanqieQrSize);
    const bool automaticLockDue = idle && page != Page::Transfer && !firmwareCheckActive && !firmwareWaitingForWifi &&
        !waitingForQr && !wereadJobActive && !fanqieJobActive && !fanqieCoverBusy && !recorder.recording() &&
        !phone.transferring() && millis() - lastInput >= idle;
    if (automaticLockDue) {
        lock("idle");
        return;
    }
    releaseUnusedOnlineCatalogs();
    if (!cardInitialized && bootSdRetries && millis() - bootSdAttemptAt >= BootSdRetryDelayMs) {
        --bootSdRetries;
        Serial.printf("Y1 SD startup retry, remaining=%u\n", bootSdRetries);
        const auto fontLoad = esp_reset_reason() == ESP_RST_DEEPSLEEP ? Screen::FontLoad::Wake : Screen::FontLoad::Boot;
        if (mountCard(fontLoad)) {
            bootSdRetries = 0;
            if (message == "无法读取 TF 卡") message.clear();
            dirty = true;
        }
        bootSdAttemptAt = millis();
    }
    serviceWeReadBackground();
    if (transfer.active() || firmwareCheckActive || firmwareWaitingForWifi || page == Page::Wifi || isWeReadOnlineShelf(page) ||
        ((page == Page::FanqieShelf || page == Page::FanqieCatalog || page == Page::FanqieDownload ||
          page == Page::FanqieRange || page == Page::FanqieProgress) && wifiStation.connected()) ||
        (page == Page::WeReadCache && wereadLocalFromOnlineMenu) ||
        (page == Page::WeReadLogin && weread.state() == WeReadClient::State::Login) ||
        page == Page::WeReadDetail || page == Page::WeReadIntro || page == Page::WeReadRange ||
         page == Page::WeReadProgress || page == Page::FanqieLogin || fanqieJobActive || fanqieCoverBusy ||
        wereadJobActive || weread.busyLogin() || wifiStation.connecting() || wifiStation.scanning() ||
        fanqieNeighborPrefetchPending || wrSource.length()) {
        wereadWifiUsedAt = millis();
    } else if (millis() - wereadWifiUsedAt > 3000) {
        wifiStation.stop();
    }
    if (reader.ready() && readerLayoutChanges != settings.layoutChanges()) {
        screen.layout(settings.get(Setting::Orientation), settings.get(Setting::Invert));
        screen.useCustomFont(true);
        reader.reflow();
        readerLayoutChanges = settings.layoutChanges();
        readerNeedsFullRefresh = true;
        dirty = true;
    }
    const bool fqLayout = (page == Page::Reader || page == Page::Menu) && readingMode == ReadingMode::Fanqie && reader.ready();
    if (fqLayout) fqPages.bind(reader.path());
    // Apply changes from keys, the hotspot page and the phone before the next frame.
    epd.setSunlightMode(settings.get(Setting::Sunlight));
    if (dirty) render();
    epd.idle();
    if (page == Page::Reader && dialog == Dialog::None) {
        const bool hadTotal = reader.indexComplete();
        reader.indexMore(3);
        if (readingMode==ReadingMode::Fanqie && fqPages.tick(reader)) dirty = true;
        if (!hadTotal && reader.indexComplete() && readingMode == ReadingMode::Local) reader.save();
        if (hadTotal != reader.indexComplete() && settings.get(Setting::Progress)) dirty = true;
        reader.checkpoint();
        if(wrSerialReading()) {
            bindWrChapter();
            if(reader.indexComplete() && wrNearChapterEnd(reader.pageNumber(),reader.pageCount())) wrNeighbor(1,false);
        }
        maybePrefetchFanqieNeighbor();
    }
    // A reader who opened the jump menu during the first pagination should not have
    // to back out to finish it. Measure with the reader's orientation/font, not the menu's.
    if (fqLayout && page == Page::Menu && dialog == Dialog::None && !fqPages.done()) {
        screen.layout(settings.get(Setting::Orientation), settings.get(Setting::Invert));
        screen.useCustomFont(true);
        const bool finished = fqPages.tick(reader);
        screen.layout(0); screen.useCustomFont(settings.get(Setting::FontScope));
        if (finished && message == "计算中") { message.clear(); dirty = true; }
    }
    if (reader.cacheReadFailed()) {
        String reason = reader.openError();
        reader.close();
        enter(Page::Home, 0);
        message = reason;
        dirty = true;
    }
    // Give queued keys priority over the next decode slice.
    if (!locking && page == Page::Reader && dialog == Dialog::None && uxQueueMessagesWaiting(keys) == 0)
        reader.prepareMoreText();
    delay(phone.transferring() ? 2 : 20);
}
