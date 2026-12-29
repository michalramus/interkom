#include "audio/SystemAudioDevice.hpp"

#include <utility>

bool SystemAudioDevice::start(const AudioConfig& audio, CaptureCallback capture, PlaybackSource playback) {
    stop();
    speaker_ = std::make_unique<Speaker>(audio, device_, std::move(playback));
    mic_ = std::make_unique<Mic>(audio, device_, std::move(capture));
    if (!speaker_->start() || !mic_->start()) {
        stop();
        return false;
    }
    return true;
}

// Stops the mic before the speaker, then frees both.
void SystemAudioDevice::stop() {
    if (mic_) {
        mic_->stop();
    }
    if (speaker_) {
        speaker_->stop();
    }
    mic_.reset();
    speaker_.reset();
}

bool SystemAudioDevice::hasFailed() const {
    return (mic_ && mic_->hasFailed()) || (speaker_ && speaker_->hasFailed());
}
