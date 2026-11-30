#include "recorder.h"
#include "y1_board.h"

#include <Arduino.h>

#include <algorithm>
#include <driver/gpio.h>
#include <driver/i2s.h>
#include <freertos/semphr.h>

namespace {
constexpr i2s_port_t MicPort = I2S_NUM_0;
constexpr uint32_t SampleRate = 16000;
constexpr uint32_t AudioTimeoutMs = 1500;
constexpr size_t WavHeaderBytes = 44;
constexpr size_t AudioBlockBytes = 1024;
constexpr auto StagingFile = "/Recordings/.recording.tmp";
constexpr auto PreRollFile = "/Recordings/.preroll.tmp";
constexpr auto PostRollFile = "/Recordings/.postroll.tmp";

void stopMicrophone() {
    i2s_driver_uninstall(MicPort);
    for (int pin : {y1hw::MicClock, y1hw::MicData}) {
        const auto gpio = static_cast<gpio_num_t>(pin);
        gpio_set_direction(gpio, GPIO_MODE_DISABLE);
        gpio_set_pull_mode(gpio, GPIO_FLOATING);
    }
}

bool startMicrophone(Recorder::Channel channel) {
    i2s_config_t config{};
    config.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_RX | I2S_MODE_PDM);
    config.sample_rate = SampleRate;
    config.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
    config.channel_format = channel == Recorder::Channel::Left ?
        I2S_CHANNEL_FMT_ONLY_LEFT : I2S_CHANNEL_FMT_ONLY_RIGHT;
    config.communication_format = I2S_COMM_FORMAT_STAND_I2S;
    config.dma_buf_count = 8;
    config.dma_buf_len = 512;
    if (i2s_driver_install(MicPort, &config, 0, nullptr) != ESP_OK) return false;
    const i2s_pin_config_t pins{I2S_PIN_NO_CHANGE, I2S_PIN_NO_CHANGE,
        y1hw::MicClock, I2S_PIN_NO_CHANGE, y1hw::MicData};
    if (i2s_set_pdm_rx_down_sample(MicPort, I2S_PDM_DSR_16S) == ESP_OK &&
        i2s_set_pin(MicPort, &pins) == ESP_OK) return true;
    stopMicrophone();
    return false;
}

bool writeHeader(File& file, uint32_t length) {
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "WAV header is little endian");
    const uint32_t header[] = {
        0x46464952, 36 + length, 0x45564157, 0x20746D66, 16,
        0x00010001, SampleRate, SampleRate * 2, 0x00100002, 0x61746164, length
    };
    static_assert(sizeof(header) == WavHeaderBytes, "PCM WAV header size");
    return file.seek(0) &&
        file.write(reinterpret_cast<const uint8_t*>(header), sizeof(header)) == sizeof(header);
}
}

bool Recorder::chooseDestination() {
    unsigned number = 1;
    do {
        destination_ = "/Recordings/录音-" + String(number++) + ".wav";
    } while (storage_.exists(destination_));
    return true;
}

bool Recorder::start(bool micEnabled, Channel channel) {
    if (!micEnabled || recording()) return false;
    if (!complete_) complete_ = xSemaphoreCreateBinary();
    if (!complete_) return false;
    stopping_ = false;
    result_ = Result::None;
    outputBytes_ = 0;
    postBytes_ = 0;
    ringCapacity_ = ringPosition_ = ringBytes_ = 0;
    mode_ = Mode::Standard;
    chooseDestination();
    storage_.remove(StagingFile);
    storage_.remove(PreRollFile);
    storage_.remove(PostRollFile);
    file_ = storage_.open(StagingFile, FILE_WRITE);
    if (file_ && writeHeader(file_, 0) && startMicrophone(channel)) {
        if (xTaskCreate(capture, "record", 4096, this, 2, &task_) == pdPASS) return true;
        stopMicrophone();
    }
    file_.close();
    storage_.remove(StagingFile);
    mode_ = Mode::Idle;
    return false;
}

bool Recorder::startPreRoll(bool micEnabled, Channel channel, unsigned minutes) {
    if (!micEnabled || recording() || (minutes != 1 && minutes != 3 && minutes != 5)) return false;
    if (!complete_) complete_ = xSemaphoreCreateBinary();
    if (!complete_) return false;
    stopping_ = false;
    result_ = Result::None;
    outputBytes_ = 0;
    postBytes_ = 0;
    ringCapacity_ = SampleRate * sizeof(int16_t) * 60 * minutes;
    ringPosition_ = ringBytes_ = 0;
    mode_ = Mode::PreRoll;
    chooseDestination();
    storage_.remove(StagingFile);
    storage_.remove(PreRollFile);
    storage_.remove(PostRollFile);
    ringFile_ = storage_.open(PreRollFile, FILE_WRITE);
    if (ringFile_ && startMicrophone(channel)) {
        if (xTaskCreate(capture, "preroll", 8192, this, 2, &task_) == pdPASS) return true;
        stopMicrophone();
    }
    ringFile_.close();
    storage_.remove(PreRollFile);
    mode_ = Mode::Idle;
    return false;
}

bool Recorder::triggerPreRoll() {
    Mode expected = Mode::PreRoll;
    return mode_.compare_exchange_strong(expected, Mode::Event);
}

void Recorder::capture(void* context) {
    auto& recorder = *static_cast<Recorder*>(context);
    recorder.writeAudio();
    xSemaphoreGive(recorder.complete_);
    vTaskDelete(nullptr);
}

void Recorder::writeAudio() {
    if (mode_ == Mode::PreRoll || mode_ == Mode::Event) {
        writePreRoll();
        return;
    }

    int16_t pcm[AudioBlockBytes / sizeof(int16_t)];
    uint32_t outputBytes = 0;
    auto result = Result::Saved;
    uint32_t lastAudioAt = millis();
    while (!stopping_ && outputBytes < 0x7ffff000) {
        size_t bytes = 0;
        const auto status = i2s_read(MicPort, pcm, sizeof(pcm), &bytes, pdMS_TO_TICKS(80));
        if (status != ESP_OK && status != ESP_ERR_TIMEOUT) {
            result = Result::MicError;
            break;
        }
        if (!bytes) {
            if (millis() - lastAudioAt >= AudioTimeoutMs) {
                result = Result::NoAudio;
                break;
            }
            continue;
        }
        lastAudioAt = millis();
        const size_t written = file_.write(reinterpret_cast<const uint8_t*>(pcm), bytes);
        outputBytes += written & ~size_t(1);
        if (written != bytes) {
            result = Result::StorageError;
            break;
        }
    }
    stopMicrophone();
    const bool wroteHeader = outputBytes && writeHeader(file_, outputBytes);
    file_.close();
    if (!outputBytes) {
        result_ = result == Result::Saved ? Result::NoAudio : result;
    } else {
        File saved = wroteHeader ? storage_.open(StagingFile) : File();
        const bool complete = saved && saved.size() == WavHeaderBytes + outputBytes;
        saved.close();
        if (complete && storage_.rename(StagingFile, destination_)) {
            result_ = result == Result::Saved ? Result::Saved : Result::Partial;
            return;
        }
        result_ = Result::StorageError;
    }
    storage_.remove(StagingFile);
}

bool Recorder::writeRing(const uint8_t* data, size_t length) {
    while (length) {
        const size_t count = min(length, size_t(ringCapacity_ - ringPosition_));
        if (!ringFile_.seek(ringPosition_)) return false;
        const size_t written = ringFile_.write(data, count);
        ringPosition_ = (ringPosition_ + written) % ringCapacity_;
        ringBytes_ = min(ringCapacity_, ringBytes_ + uint32_t(written));
        data += written;
        length -= written;
        if (written != count) return false;
    }
    return true;
}

bool Recorder::beginOutput() {
    if (file_) return true;
    storage_.remove(StagingFile);
    file_ = storage_.open(StagingFile, FILE_WRITE);
    if (!file_ || !writeHeader(file_, 0)) return false;
    outputBytes_ = 0;
    return true;
}

bool Recorder::appendOutput(const uint8_t* data, size_t length) {
    if (!beginOutput()) return false;
    const size_t written = file_.write(data, length);
    outputBytes_ += written & ~size_t(1);
    return written == length;
}

bool Recorder::copyRingToOutput() {
    ringFile_.flush();
    ringFile_.close();
    if (!ringBytes_) return true;
    File source = storage_.open(PreRollFile, FILE_READ);
    if (!source || !beginOutput()) {
        source.close();
        return false;
    }

    uint32_t offset = (ringPosition_ + ringCapacity_ - ringBytes_) % ringCapacity_;
    uint32_t remaining = ringBytes_;
    uint8_t buffer[AudioBlockBytes];
    while (remaining) {
        const size_t count = min(size_t(remaining), min(sizeof(buffer), size_t(ringCapacity_ - offset)));
        if (!source.seek(offset) || source.read(buffer, count) != count || !appendOutput(buffer, count)) {
            source.close();
            return false;
        }
        remaining -= count;
        offset = (offset + count) % ringCapacity_;
    }
    source.close();
    return true;
}

bool Recorder::copyPostToOutput() {
    postFile_.flush();
    postFile_.close();
    if (!postBytes_) return true;
    File source = storage_.open(PostRollFile, FILE_READ);
    if (!source || !beginOutput()) {
        source.close();
        return false;
    }
    uint8_t buffer[AudioBlockBytes];
    uint32_t remaining = postBytes_;
    while (remaining) {
        const size_t count = min(sizeof(buffer), size_t(remaining));
        if (source.read(buffer, count) != count || !appendOutput(buffer, count)) {
            source.close();
            return false;
        }
        remaining -= count;
    }
    source.close();
    return true;
}

void Recorder::finishOutput(Result captureResult) {
    ringFile_.close();
    if (!outputBytes_) {
        file_.close();
        storage_.remove(StagingFile);
        storage_.remove(PreRollFile);
        storage_.remove(PostRollFile);
        result_ = captureResult == Result::Saved ? Result::NoAudio : captureResult;
        return;
    }
    const bool wroteHeader = writeHeader(file_, outputBytes_);
    file_.flush();
    file_.close();
    File saved = wroteHeader ? storage_.open(StagingFile) : File();
    const bool complete = saved && saved.size() == WavHeaderBytes + outputBytes_;
    saved.close();
    if (complete && storage_.rename(StagingFile, destination_)) {
        storage_.remove(PreRollFile);
        storage_.remove(PostRollFile);
        result_ = captureResult == Result::Saved ? Result::Saved : Result::Partial;
        return;
    }
    storage_.remove(StagingFile);
    storage_.remove(PreRollFile);
    storage_.remove(PostRollFile);
    result_ = Result::StorageError;
}

void Recorder::writePreRoll() {
    int16_t pcm[AudioBlockBytes / sizeof(int16_t)];
    auto result = Result::Saved;
    uint32_t lastAudioAt = millis();
    while (!stopping_ && (mode_ == Mode::PreRoll ||
           uint64_t(ringBytes_) + postBytes_ < 0x7ffff000)) {
        size_t bytes = 0;
        const auto status = i2s_read(MicPort, pcm, sizeof(pcm), &bytes, pdMS_TO_TICKS(80));
        if (status != ESP_OK && status != ESP_ERR_TIMEOUT) {
            result = Result::MicError;
            break;
        }
        if (!bytes) {
            if (millis() - lastAudioAt >= AudioTimeoutMs) {
                result = Result::NoAudio;
                break;
            }
            continue;
        }
        lastAudioAt = millis();
        if (mode_ == Mode::PreRoll) {
            if (!writeRing(reinterpret_cast<const uint8_t*>(pcm), bytes)) {
                result = Result::StorageError;
                break;
            }
        } else {
            if (ringFile_) {
                ringFile_.flush();
                ringFile_.close();
            }
            if (!postFile_) postFile_ = storage_.open(PostRollFile, FILE_WRITE);
            if (!postFile_) {
                result = Result::StorageError;
                break;
            }
            const size_t written = postFile_.write(
                reinterpret_cast<const uint8_t*>(pcm), bytes);
            postBytes_ += written & ~size_t(1);
            if (written != bytes) {
                result = Result::StorageError;
                break;
            }
        }
    }
    stopMicrophone();
    ringFile_.flush();
    ringFile_.close();
    postFile_.flush();
    postFile_.close();
    if (!copyRingToOutput() || !copyPostToOutput()) result = Result::StorageError;
    finishOutput(result);
}

bool Recorder::finished() const {
    return recording() && uxSemaphoreGetCount(complete_) != 0;
}

Recorder::Result Recorder::stop() {
    if (!recording()) return Result::None;
    stopping_ = true;
    xSemaphoreTake(complete_, portMAX_DELAY);
    task_ = nullptr;
    mode_ = Mode::Idle;
    return result_;
}
