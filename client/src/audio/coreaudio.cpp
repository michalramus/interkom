// CoreAudio AUHAL backend for Mic and Speaker.

#include "audio/Audio.hpp"
#include "audio/AudioConfig.hpp"
#include "Converters.hpp"

#include <AudioToolbox/AudioToolbox.h>
#include <AudioUnit/AudioUnit.h>
#include <CoreAudio/CoreAudio.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>

namespace {

constexpr AudioUnitElement kInputElement = 1;  // the device-facing side of AUHAL
constexpr AudioUnitElement kOutputElement = 0; // the app-facing side

bool check(OSStatus status, const char* what) {
    if (status == noErr) {
        return true;
    }
    std::cerr << what << " failed: " << status << "\n";
    return false;
}

// selector: kAudioHardwarePropertyDefaultInputDevice or ...DefaultOutputDevice.
AudioDeviceID default_device(AudioObjectPropertySelector selector, const char* what) {
    AudioObjectPropertyAddress address{selector, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (!check(AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size,
                                          &device),
               what)) {
        return kAudioObjectUnknown;
    }
    return device;
}

// Asks the device for one period per callback: device.framesPerChunk frames at
// device.sampleRate, scaled if the device's nominal rate differs. The device
// may refuse and keep its own.
// Returns the device's nominal sample rate.
Float64 request_chunk_buffer(AudioDeviceID device, const DeviceConfig& config) {
    AudioObjectPropertyAddress rate_address{kAudioDevicePropertyNominalSampleRate,
                                            kAudioObjectPropertyScopeGlobal,
                                            kAudioObjectPropertyElementMain};
    Float64 deviceRate = config.sampleRate;
    UInt32 size = sizeof(deviceRate);
    AudioObjectGetPropertyData(device, &rate_address, 0, nullptr, &size, &deviceRate);

    AudioObjectPropertyAddress buffer_address{kAudioDevicePropertyBufferFrameSize,
                                              kAudioObjectPropertyScopeGlobal,
                                              kAudioObjectPropertyElementMain};
    auto frames = static_cast<UInt32>(
        std::lround(static_cast<double>(config.framesPerChunk) * deviceRate / config.sampleRate));
    AudioObjectSetPropertyData(device, &buffer_address, 0, nullptr, sizeof(frames), &frames);

    UInt32 actual = 0;
    size = sizeof(actual);
    if (AudioObjectGetPropertyData(device, &buffer_address, 0, nullptr, &size, &actual) == noErr) {
        std::cout << "device " << device << ": " << actual << " frames at " << deviceRate << " Hz ("
                  << (1000.0 * actual / deviceRate) << " ms)\n";
    }
    return deviceRate;
}

// A fresh AUHAL instance in `unit`.
bool new_auhal(AudioUnit& unit) {
    const AudioComponentDescription desc{
        .componentType = kAudioUnitType_Output,
        .componentSubType = kAudioUnitSubType_HALOutput,
        .componentManufacturer = kAudioUnitManufacturer_Apple,
        .componentFlags = 0,
        .componentFlagsMask = 0,
    };
    AudioComponent component = AudioComponentFindNext(nullptr, &desc);
    if (component == nullptr) {
        std::cerr << "no HAL output component\n";
        return false;
    }
    return check(AudioComponentInstanceNew(component, &unit), "AudioComponentInstanceNew");
}

bool set_max_frames(AudioUnit unit, UInt32 maxFrames) {
    UInt32 max_frames = maxFrames;
    return check(AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice,
                                      kAudioUnitScope_Global, kOutputElement, &max_frames,
                                      sizeof(max_frames)),
                 "set max frames per slice");
}

// True when the device behind a running AUHAL unit is gone (e.g. unplugged).
bool is_unit_device_dead(AudioUnit unit) {
    if (unit == nullptr) {
        return false;
    }
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioUnitGetProperty(unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0,
                             &device, &size) != noErr) {
        return true;
    }
    AudioObjectPropertyAddress address{kAudioDevicePropertyDeviceIsAlive,
                                       kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    UInt32 isAlive = 1;
    size = sizeof(isAlive);
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &isAlive) != noErr) {
        return true;
    }
    return isAlive == 0;
}

void stop_unit(AudioUnit& unit) {
    if (unit == nullptr) {
        return;
    }
    AudioOutputUnitStop(unit);
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    unit = nullptr;
}

} // namespace

// ---- Mic ----

struct Mic::Impl {
    AudioConfig audio;
    DeviceConfig device;
    Callback callback;
    AudioUnit unit = nullptr;
    std::vector<std::int16_t> scratch;
    std::vector<std::int32_t> widened; // scratch as int32, same size
    double deviceRate = 0; // frames reach on_input at this rate
};

namespace {

// Runs on the CoreAudio thread: pull the input out of AUHAL, hand it on.
OSStatus on_input(void* userdata, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* stamp,
                  UInt32 bus, UInt32 frames, AudioBufferList* /*io*/) {
    auto* impl = static_cast<Mic::Impl*>(userdata);
    // inNumberFrames counts device frames; AUHAL converts to our rate, so ask
    // for that many of ours.
    frames = static_cast<UInt32>(static_cast<double>(frames) * impl->audio.sampleRate /
                                 impl->deviceRate);
    if (frames > impl->scratch.size()) {
        return noErr; // would overflow our preallocated buffer
    }

    AudioBufferList list{};
    list.mNumberBuffers = 1;
    list.mBuffers[0].mNumberChannels = 1;
    list.mBuffers[0].mDataByteSize = frames * sizeof(std::int16_t);
    list.mBuffers[0].mData = impl->scratch.data();

    const OSStatus status = AudioUnitRender(impl->unit, flags, stamp, bus, frames, &list);
    if (status != noErr) {
        return status;
    }
    std::copy_n(impl->scratch.begin(), frames, impl->widened.begin());
    impl->callback(impl->widened.data(), frames);
    return noErr;
}

} // namespace

Mic::Mic(const AudioConfig& audio, const DeviceConfig& device, Callback callback)
    : impl_(std::make_unique<Impl>()) {
    impl_->audio = audio;
    impl_->device = device;
    impl_->callback = std::move(callback);
    impl_->scratch.resize(device.maxFramesPerSlice);
    impl_->widened.resize(device.maxFramesPerSlice);
}

Mic::~Mic() {
    stop();
}

bool Mic::start() {
    AudioUnit& unit = impl_->unit;
    if (!new_auhal(unit)) {
        return false;
    }

    // AUHAL starts out playback-only: enable input, disable output.
    UInt32 enable = 1;
    UInt32 disable = 0;
    if (!check(AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input,
                                    kInputElement, &enable, sizeof(enable)),
               "enable input") ||
        !check(AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output,
                                    kOutputElement, &disable, sizeof(disable)),
               "disable output")) {
        return false;
    }

    AudioDeviceID device =
        default_device(kAudioHardwarePropertyDefaultInputDevice, "get default input device");
    if (device == kAudioObjectUnknown) {
        return false;
    }
    impl_->deviceRate =
        request_chunk_buffer(device, impl_->device);
    if (!check(AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                    kAudioUnitScope_Global, kOutputElement, &device,
                                    sizeof(device)),
               "set current device")) {
        return false;
    }

    // Signed 16-bit straight from AUHAL, which converts from the device format.
    AudioStreamBasicDescription format{};
    format.mSampleRate = impl_->audio.sampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    format.mChannelsPerFrame = 1;
    format.mBitsPerChannel = 16;
    format.mFramesPerPacket = 1;
    format.mBytesPerFrame = sizeof(std::int16_t);
    format.mBytesPerPacket = format.mBytesPerFrame;
    if (!check(AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output,
                                    kInputElement, &format, sizeof(format)),
               "set input stream format")) {
        return false;
    }

    if (!set_max_frames(unit, impl_->device.maxFramesPerSlice)) {
        return false;
    }

    const AURenderCallbackStruct callback{.inputProc = on_input, .inputProcRefCon = impl_.get()};
    if (!check(AudioUnitSetProperty(unit, kAudioOutputUnitProperty_SetInputCallback,
                                    kAudioUnitScope_Global, kOutputElement, &callback,
                                    sizeof(callback)),
               "set input callback")) {
        return false;
    }

    return check(AudioUnitInitialize(unit), "AudioUnitInitialize") &&
           check(AudioOutputUnitStart(unit), "AudioOutputUnitStart");
}

bool Mic::hasFailed() const {
    return is_unit_device_dead(impl_->unit);
}

void Mic::stop() {
    stop_unit(impl_->unit);
}

// ---- Speaker ----

struct Speaker::Impl {
    AudioConfig audio;
    DeviceConfig device;
    Source source;
    AudioUnit unit = nullptr;
    const std::int32_t* chunk = nullptr; // last chunk from source
    std::uint16_t offset = 0;            // samples of it already played, <= framesPerChunk
};

namespace {

// Runs on the CoreAudio render thread: convert chunks into the device buffer.
OSStatus on_render(void* userdata, AudioUnitRenderActionFlags* /*flags*/,
                   const AudioTimeStamp* /*stamp*/, UInt32 /*bus*/, UInt32 frames,
                   AudioBufferList* io) {
    auto* impl = static_cast<Speaker::Impl*>(userdata);
    const std::uint32_t chunkFrames = impl->audio.framesPerChunk; // <= kMaxFrames (validated)

    auto* out = static_cast<float*>(io->mBuffers[0].mData);
    std::uint32_t written = 0;
    while (written < frames) {
        if (impl->chunk == nullptr || impl->offset == chunkFrames) {
            impl->chunk = impl->source();
            impl->offset = 0;
        }
        // offset <= chunkFrames, so the rest is >= 0 and count <= chunkFrames - offset.
        const std::uint32_t count =
            std::min(frames - written, static_cast<std::uint32_t>(chunkFrames - impl->offset));
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::int16_t sample = toL16(impl->chunk[impl->offset + i]);
            out[written + i] = static_cast<float>(sample) / 32768.0F;
        }
        written += count;
        impl->offset = static_cast<std::uint16_t>(impl->offset + count);
    }

    // Mono source into a possibly multi-channel device buffer layout.
    for (UInt32 b = 1; b < io->mNumberBuffers; ++b) {
        std::memcpy(io->mBuffers[b].mData, out, frames * sizeof(float));
    }
    return noErr;
}

} // namespace

Speaker::Speaker(const AudioConfig& audio, const DeviceConfig& device, Source source)
    : impl_(std::make_unique<Impl>()) {
    impl_->audio = audio;
    impl_->device = device;
    impl_->source = std::move(source);
}

Speaker::~Speaker() {
    stop();
}

bool Speaker::start() {
    AudioUnit& unit = impl_->unit;
    if (!new_auhal(unit)) {
        return false;
    }

    AudioDeviceID device =
        default_device(kAudioHardwarePropertyDefaultOutputDevice, "get default output device");
    if (device == kAudioObjectUnknown) {
        return false;
    }
    request_chunk_buffer(device, impl_->device);
    if (!check(AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice,
                                    kAudioUnitScope_Global, kOutputElement, &device,
                                    sizeof(device)),
               "set current device")) {
        return false;
    }

    // Mono float32 in; AUHAL converts to whatever the device runs at.
    AudioStreamBasicDescription format{};
    format.mSampleRate = impl_->audio.sampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    format.mChannelsPerFrame = 1;
    format.mBitsPerChannel = 32;
    format.mFramesPerPacket = 1;
    format.mBytesPerFrame = sizeof(float);
    format.mBytesPerPacket = format.mBytesPerFrame;
    if (!check(AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input,
                                    kOutputElement, &format, sizeof(format)),
               "set output stream format")) {
        return false;
    }

    if (!set_max_frames(unit, impl_->device.maxFramesPerSlice)) {
        return false;
    }

    const AURenderCallbackStruct callback{.inputProc = on_render, .inputProcRefCon = impl_.get()};
    if (!check(AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback,
                                    kAudioUnitScope_Input, kOutputElement, &callback,
                                    sizeof(callback)),
               "set render callback")) {
        return false;
    }

    return check(AudioUnitInitialize(unit), "AudioUnitInitialize") &&
           check(AudioOutputUnitStart(unit), "AudioOutputUnitStart");
}

bool Speaker::hasFailed() const {
    return is_unit_device_dead(impl_->unit);
}

void Speaker::stop() {
    stop_unit(impl_->unit);
    impl_->chunk = nullptr;
}
