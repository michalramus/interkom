#pragma once

#include "audio/Audio.hpp"
#include "client/AudioDevice.hpp"

#include <memory>

// The default input and output devices as an AudioDevice, through Mic and Speaker.
class SystemAudioDevice : public AudioDevice {
  public:
    explicit SystemAudioDevice(const DeviceConfig& device) : device_(device) {}
    ~SystemAudioDevice() override { stop(); }

    bool start(const AudioConfig& audio, CaptureCallback capture, PlaybackSource playback) override;
    void stop() override;
    bool hasFailed() const override;

  private:
    DeviceConfig device_;
    std::unique_ptr<Speaker> speaker_;
    std::unique_ptr<Mic> mic_;
};
