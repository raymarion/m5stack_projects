#pragma once

#include <Arduino.h>

class VoiceRepeat {
public:
    enum class Status { Ready, Recording, Finishing, Playing, TooShort, Unavailable };

    void press();
    void update(bool held);
    Status status() const { return status_; }
    bool busy() const {
        return status_ == Status::Recording || status_ == Status::Finishing || status_ == Status::Playing;
    }

private:
    void releaseClip(Status next);
    void playClip();

    Status status_ = Status::Ready;
    int16_t* samples_ = nullptr;
    size_t count_ = 0;
    uint8_t previousVolume_ = 0;
};
