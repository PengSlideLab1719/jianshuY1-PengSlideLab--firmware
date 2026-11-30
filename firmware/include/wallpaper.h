#pragma once

#include <FS.h>
#include <vector>
#include "y1_board.h"

constexpr char LockImage[] = "/y1-lock.gray";
constexpr char TempImage[] = "/y1-temporary.gray";
constexpr char OffImage[] = "/y1-off.gray";

inline const char* wallpaperPath(const String& role) {
    if (role == "lock") return LockImage;
    if (role == "temporary") return TempImage;
    if (role == "off") return OffImage;
    return nullptr;
}

inline bool isPreparedImage(File& file) {
    return file && !file.isDirectory() && file.size() == y1hw::SystemImageBytes;
}

inline void collectWallpaperImages(fs::FS& storage, const String& folder, std::vector<String>& images) {
    File directory = storage.open(folder);
    if (!directory || !directory.isDirectory()) return;
    std::vector<String> subfolders;
    for (File file = directory.openNextFile(); file; file = directory.openNextFile()) {
        String name = file.name();
        if (name.startsWith(".")) continue;
        const String path = (folder == "/" ? folder : folder + "/") + name;
        if (file.isDirectory()) {
            subfolders.push_back(path);
            continue;
        }
        if (path == LockImage || path == TempImage || path == OffImage ||
            !isPreparedImage(file)) continue;
        name.toLowerCase();
        if (name.endsWith(".gray")) images.push_back(path);
    }
    directory.close();
    for (const auto& subfolder : subfolders) collectWallpaperImages(storage, subfolder, images);
}

inline bool restoreDefaultWallpaper(fs::FS& storage, const char* path) {
    return !storage.exists(path) || storage.remove(path);
}

// FAT cannot rename a staged file over an existing destination.
inline bool replaceStagedFile(fs::FS& storage, const char* stage, const String& destination) {
    if (!storage.exists(destination)) return storage.rename(stage, destination);
    const String previous = String(stage) + ".previous";
    if (storage.exists(previous)) storage.remove(previous);
    if (!storage.rename(destination, previous)) return false;
    if (!storage.rename(stage, destination)) {
        storage.rename(previous, destination);
        return false;
    }
    storage.remove(previous);
    return true;
}

inline bool saveWallpaper(fs::FS& storage, File& source, const char* destination) {
    if (!destination || !isPreparedImage(source)) return false;
    constexpr auto stage = "/y1-wallpaper.tmp";
    File target = storage.open(stage, FILE_WRITE);
    if (!target) return false;
    uint8_t buffer[1024];
    size_t total = 0;
    while (total < y1hw::SystemImageBytes) {
        const auto count = source.read(buffer, sizeof(buffer));
        if (!count || target.write(buffer, count) != count) break;
        total += count;
    }
    source.close();
    target.close();
    if (total == y1hw::SystemImageBytes && replaceStagedFile(storage, stage, destination)) return true;
    storage.remove(stage);
    return false;
}
