#pragma once

#include "audio/AudioConfig.hpp"
#include "client/AudioDevice.hpp"
#include "jitter/JitterBuffer.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

// Settings of a ClientMedia.
struct ClientMediaConfig {
    AudioConfig audio;
    JitterConfig jitter;
    std::uint8_t payloadType = 96;
    std::chrono::milliseconds keepaliveInterval{5000}; // keepalive period while no audio is sent
    int rtPriorityOffset = 10;
};

// Where the client's RTP goes, from the control connection and REGISTER.
struct ClientMediaEndpoints {
    std::string localAddress;    // the local IP of the TCP control connection
    std::uint16_t localPort = 0; // 0 picks a free one
    std::string serverAddress;   // the server IP the TCP connection went to
    std::uint16_t serverRtpPort = 0;
    std::uint32_t ssrc = 0;
};

// The client's audio path: mic to the server as RTP, the server's mix through a jitter buffer to
// the speaker, on one UDP socket. Applies mute, gain, volume and the alarm tone.
//
// Threads: one control thread calls everything. The audio device's threads, the sender thread and
// the receive thread never lock or allocate.
class ClientMedia {
  public:
    // device must outlive this.
    ClientMedia(AudioDevice& device, const ClientMediaConfig& config);
    ~ClientMedia();
    ClientMedia(const ClientMedia&) = delete;
    ClientMedia& operator=(const ClientMedia&) = delete;

    // Opens the socket, starts the audio and sends a keepalive at once; false, nothing running, if
    // a part fails.
    bool start(const ClientMediaEndpoints& endpoints);
    void stop();

    bool isRunning() const {
        return streams_ != nullptr;
    }

    // The bound UDP port, 0 when stopped.
    std::uint16_t getLocalPort() const;

    // Muted sends no audio, only a keepalive every keepaliveInterval.
    void setMuted(bool isMuted);
    // Speaker level in percent, 0..200; higher values are clamped.
    void setVolume(std::uint32_t volumePercent);
    // Mic level in percent, 0..200; higher values are clamped.
    void setGain(std::uint32_t gainPercent);
    // Plays the alarm tone over the speaker for duration; zero stops it.
    void playAlarm(std::chrono::milliseconds duration);

    // Restarts the streams with the new settings on the same port if running; false if the restart
    // failed.
    bool reconfigure(const AudioConfig& audio, const JitterConfig& jitter);

    // Mic chunks dropped because the sender fell behind, 0 when stopped.
    std::uint64_t getDroppedChunkCount() const;
    // Test hook: holds the sender thread back while true.
    void setSenderPaused(bool isPaused);

    // The jitter buffer's numbers, all zero when stopped.
    JitterBuffer::Stats getJitterStats() const;

  private:
    struct Streams;

    // What the control thread sets and the audio threads read.
    struct Controls {
        std::atomic<bool> isMuted{false};
        std::atomic<std::uint32_t> volumePercent{100};
        std::atomic<std::uint32_t> gainPercent{100};
        std::atomic<std::uint64_t> alarmRemainingFrames{0};
    };

    AudioDevice& device_;
    ClientMediaConfig config_;
    ClientMediaEndpoints endpoints_;
    Controls controls_;
    std::unique_ptr<Streams> streams_;
};
