#pragma once
#include <FS.h>
#include <string>

class HalFile {
public:
    File file;
    size_t size() const { return file.size(); }
    int read(uint8_t* data, size_t count) { return file.read(data, count); }
    size_t write(const void* data, size_t count) { return file.write(static_cast<const uint8_t*>(data), count); }
    bool seek(uint32_t offset) { return file.seek(offset); }
    bool seekCur(uint32_t distance) { return file.seek(distance, fs::SeekCur); }
    bool isOpen() const { return bool(file); }
    bool close() { file.close(); return true; }
};

// The reader invokes these converters synchronously on its UI task.
class ImageStorage {
public:
    fs::FS* fs = nullptr;
    bool openFileForRead(const char*, const std::string& path, HalFile& target) {
        target.file = fs->open(path.c_str(), FILE_READ);
        return target.isOpen();
    }
    bool openFileForWrite(const char*, const std::string& path, HalFile& target) {
        target.file = fs->open(path.c_str(), FILE_WRITE);
        return target.isOpen();
    }
    bool remove(const char* path) { return fs->remove(path); }
};
extern ImageStorage Storage;
