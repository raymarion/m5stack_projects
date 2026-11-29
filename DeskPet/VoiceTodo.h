#pragma once

#include <Arduino.h>
#include <atomic>

class VoiceTodo {
public:
    enum class Status { Ready, Recording, Finishing, Sending, Saved, Retry, NeedsService, NoSpeech, TooShort, Unavailable };

    void press(bool discard);
    void update(bool held);
    bool capturing() const { return status_ == Status::Recording || status_ == Status::Finishing; }
    Status status() const { return status_; }

private:
    static void sendTask(void* context);
    Status sendClip();
    void startRecording();
    void queueSamples();
    void startSending();
    void releaseClip();

    Status status_ = Status::Ready;
    std::atomic<Status> uploadResult_{Status::Sending};
    int16_t* samples_ = nullptr;
    size_t count_ = 0;
    uint32_t startedAt_ = 0;
    bool longEnough_ = false;
    char recordingId_[33] = {};
};
