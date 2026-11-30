#pragma once

#include <FS.h>
#include <atomic>

class Recorder {
public:
    explicit Recorder(fs::FS& storage) : storage_(storage) {}
    enum class Channel { Left, Right };
    enum class Mode : uint8_t { Idle, Standard, PreRoll, Event };
    enum class Result : uint8_t { None, Saved, Partial, NoAudio, MicError, StorageError };

    bool start(bool micEnabled, Channel channel);
    bool startPreRoll(bool micEnabled, Channel channel, unsigned minutes);
    bool triggerPreRoll();
    Result stop();
    bool recording() const { return task_ != nullptr; }
    bool preRolling() const { return mode_ == Mode::PreRoll; }
    bool eventRecording() const { return mode_ == Mode::Event; }
    Mode mode() const { return mode_; }
    bool finished() const;

private:
    static void capture(void* context);
    void writeAudio();
    void writePreRoll();
    bool writeRing(const uint8_t* data, size_t length);
    bool beginOutput();
    bool appendOutput(const uint8_t* data, size_t length);
    bool copyRingToOutput();
    bool copyPostToOutput();
    void finishOutput(Result captureResult);
    bool chooseDestination();

    fs::FS& storage_;
    File file_;
    File ringFile_;
    File postFile_;
    String destination_;
    TaskHandle_t task_ = nullptr;
    SemaphoreHandle_t complete_ = nullptr;
    std::atomic<bool> stopping_{false};
    std::atomic<Mode> mode_{Mode::Idle};
    Result result_ = Result::None;
    uint32_t ringCapacity_ = 0;
    uint32_t ringPosition_ = 0;
    uint32_t ringBytes_ = 0;
    uint32_t outputBytes_ = 0;
    uint32_t postBytes_ = 0;
};
