// WASAPI shared-mode, event-driven backend for Mic and Speaker.

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "audio/Audio.hpp"
#include "audio/AudioConfig.hpp"
#include "audio/AudioFormat.hpp"
#include "audio/ChunkReader.hpp"

#include <windows.h>

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <future>
#include <iostream>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

// How long the audio thread waits for a device event before it warns.
constexpr DWORD kEventTimeoutMs = 2000;

bool check(HRESULT result, const char* what) {
    if (SUCCEEDED(result)) {
        return true;
    }
    if (result == AUDCLNT_E_DEVICE_INVALIDATED) {
        std::cerr << what << " failed: audio device invalidated (unplugged, disabled or "
                  << "reconfigured); audio stopped\n";
        return false;
    }
    std::cerr << what << " failed: 0x" << std::hex << static_cast<unsigned long>(result)
              << std::dec << "\n";
    return false;
}

// Closes a Win32 handle when it goes out of scope.
struct UniqueHandle {
    HANDLE handle = nullptr;
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE ownedHandle) : handle(ownedHandle) {}
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    ~UniqueHandle() { reset(); }
    void reset() {
        if (handle != nullptr) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }
};

// Joins MMCSS "Pro Audio" for the calling thread and leaves it on destruction.
class ProAudioTask {
  public:
    ProAudioTask() {
        DWORD taskIndex = 0;
        task_ = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        if (task_ == nullptr) {
            static std::atomic_bool isWarned{false};
            if (!isWarned.exchange(true)) {
                std::cerr << "warning: MMCSS Pro Audio refused (error " << GetLastError()
                          << "); audio threads run at normal priority.\n";
            }
        }
    }
    ProAudioTask(const ProAudioTask&) = delete;
    ProAudioTask& operator=(const ProAudioTask&) = delete;
    ~ProAudioTask() {
        if (task_ != nullptr) {
            AvRevertMmThreadCharacteristics(task_);
        }
    }

  private:
    HANDLE task_ = nullptr;
};

// One opened WASAPI stream. Lives on the audio thread only.
struct Endpoint {
    ComPtr<IAudioClient> audioClient;
    ComPtr<IAudioCaptureClient> captureClient;
    ComPtr<IAudioRenderClient> renderClient;
    DeviceSampleFormat format;
    UINT32 bufferFrames = 0; // stream frames at AudioConfig::sampleRate
};

// What a stream asks of the device.
struct StreamRequest {
    EDataFlow flow = eRender;
    AudioConfig audio;
    DeviceConfig device;
    std::uint32_t bufferChunks = 1; // device periods the WASAPI buffer should hold
    SampleType sampleType = SampleType::Int16;
};

WAVEFORMATEX makeWaveFormat(std::uint32_t sampleRate, const DeviceSampleFormat& format) {
    WAVEFORMATEX waveFormat{};
    const bool isFloat = format.sampleType == SampleType::Float32;
    waveFormat.wFormatTag = isFloat ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
    waveFormat.nChannels = format.channels;
    waveFormat.nSamplesPerSec = sampleRate;
    waveFormat.wBitsPerSample = isFloat ? 32 : 16;
    waveFormat.nBlockAlign = static_cast<WORD>(getBytesPerFrame(format));
    waveFormat.nAvgBytesPerSec = sampleRate * waveFormat.nBlockAlign;
    waveFormat.cbSize = 0;
    return waveFormat;
}

// Prints the device's own mix format, which the engine converts our stream to.
void printMixFormat(IAudioClient* audioClient, const char* name) {
    WAVEFORMATEX* mixFormat = nullptr;
    if (!check(audioClient->GetMixFormat(&mixFormat), "GetMixFormat")) {
        return;
    }
    std::cout << name << " mix format: " << mixFormat->nSamplesPerSec << " Hz, "
              << mixFormat->nChannels << " ch, " << mixFormat->wBitsPerSample << " bit\n";
    CoTaskMemFree(mixFormat);
}

// Opens the default device for request.flow and initializes a
// shared, event-driven stream at the stream rate; the engine converts rate and channels.
bool openEndpoint(const StreamRequest& request, HANDLE audioEvent, Endpoint& endpoint) {
    const char* name = request.flow == eCapture ? "capture" : "render";

    ComPtr<IMMDeviceEnumerator> enumerator;
    if (!check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(&enumerator)),
               "create device enumerator")) {
        return false;
    }
    ComPtr<IMMDevice> device;
    if (!check(enumerator->GetDefaultAudioEndpoint(request.flow, eConsole, &device),
               "get default audio endpoint")) {
        return false;
    }
    if (!check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(endpoint.audioClient.GetAddressOf())),
               "activate audio client")) {
        return false;
    }
    printMixFormat(endpoint.audioClient.Get(), name);

    const REFERENCE_TIME bufferDuration = getDurationHns(
        request.device.framesPerChunk * request.bufferChunks, request.device.sampleRate);
    constexpr DWORD kStreamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                   AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                   AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    // Mono first; stereo if the engine refuses mono.
    HRESULT initializeResult = AUDCLNT_E_UNSUPPORTED_FORMAT;
    for (const std::uint16_t channels : {std::uint16_t{1}, std::uint16_t{2}}) {
        endpoint.format = {.channels = channels, .sampleType = request.sampleType};
        const WAVEFORMATEX waveFormat = makeWaveFormat(request.audio.sampleRate, endpoint.format);
        initializeResult = endpoint.audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED, kStreamFlags, bufferDuration, 0, &waveFormat, nullptr);
        if (initializeResult != AUDCLNT_E_UNSUPPORTED_FORMAT) {
            break;
        }
    }
    if (!check(initializeResult, "IAudioClient::Initialize")) {
        return false;
    }

    if (!check(endpoint.audioClient->SetEventHandle(audioEvent), "SetEventHandle") ||
        !check(endpoint.audioClient->GetBufferSize(&endpoint.bufferFrames), "GetBufferSize")) {
        return false;
    }
    REFERENCE_TIME defaultPeriod = 0;
    REFERENCE_TIME minimumPeriod = 0;
    if (SUCCEEDED(endpoint.audioClient->GetDevicePeriod(&defaultPeriod, &minimumPeriod))) {
        std::cout << name << ": " << endpoint.bufferFrames << " frames at "
                  << request.audio.sampleRate << " Hz ("
                  << (1000.0 * endpoint.bufferFrames / request.audio.sampleRate)
                  << " ms buffer), " << endpoint.format.channels << " ch, engine period "
                  << (static_cast<double>(defaultPeriod) / 10000.0) << " ms\n";
    }

    if (request.flow == eCapture) {
        return check(endpoint.audioClient->GetService(IID_PPV_ARGS(&endpoint.captureClient)),
                     "get capture client");
    }
    return check(endpoint.audioClient->GetService(IID_PPV_ARGS(&endpoint.renderClient)),
                 "get render client");
}

// Runs one stream on its own thread: COM, MMCSS and every WASAPI call stay there.
class StreamThread {
  public:
    // Runs on the audio thread after the stream opens, before it starts.
    using Prepare = std::function<bool(Endpoint&)>;
    // Runs on the audio thread on every device event. Returns false to stop.
    using Service = std::function<bool(Endpoint&)>;

    StreamThread() = default;
    StreamThread(const StreamThread&) = delete;
    StreamThread& operator=(const StreamThread&) = delete;
    ~StreamThread() { stop(); }

    // Returns once the stream runs or has failed to start.
    bool start(const StreamRequest& request, Prepare prepare, Service service) {
        stop();
        hasFailed_ = false;
        stopEvent_.handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stopEvent_.handle == nullptr) {
            std::cerr << "CreateEvent failed: " << GetLastError() << "\n";
            return false;
        }
        std::promise<bool> startPromise;
        std::future<bool> startResult = startPromise.get_future();
        thread_ = std::thread([this, request, prepare = std::move(prepare),
                               service = std::move(service),
                               startPromise = std::move(startPromise)]() mutable {
            run(request, prepare, service, startPromise);
        });
        if (!startResult.get()) {
            stop();
            return false;
        }
        return true;
    }

    // True once the stream died on its own (device invalidated or fatal error).
    bool hasFailed() const { return hasFailed_; }

    void stop() {
        if (thread_.joinable()) {
            SetEvent(stopEvent_.handle);
            thread_.join();
        }
        stopEvent_.reset();
    }

  private:
    void run(const StreamRequest& request, const Prepare& prepare, const Service& service,
             std::promise<bool>& startPromise) {
        const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (!check(comResult, "CoInitializeEx")) {
            startPromise.set_value(false);
            return;
        }
        runStream(request, prepare, service, startPromise);
        CoUninitialize();
    }

    // Every COM object lives in this scope, so all are released before CoUninitialize.
    void runStream(const StreamRequest& request, const Prepare& prepare, const Service& service,
                   std::promise<bool>& startPromise) {
        const UniqueHandle audioEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (audioEvent.handle == nullptr) {
            std::cerr << "CreateEvent failed: " << GetLastError() << "\n";
            startPromise.set_value(false);
            return;
        }
        Endpoint endpoint;
        if (!openEndpoint(request, audioEvent.handle, endpoint) || !prepare(endpoint)) {
            startPromise.set_value(false);
            return;
        }
        const ProAudioTask proAudioTask;
        if (!check(endpoint.audioClient->Start(), "IAudioClient::Start")) {
            startPromise.set_value(false);
            return;
        }
        startPromise.set_value(true);

        const HANDLE waitHandles[] = {stopEvent_.handle, audioEvent.handle};
        bool isRunning = true;
        while (isRunning) {
            const DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, kEventTimeoutMs);
            if (waitResult == WAIT_OBJECT_0) {
                isRunning = false;
            } else if (waitResult == WAIT_OBJECT_0 + 1) {
                isRunning = service(endpoint);
                hasFailed_ = !isRunning;
            } else if (waitResult == WAIT_TIMEOUT) {
                std::cerr << "warning: no audio event for " << kEventTimeoutMs << " ms\n";
            } else {
                std::cerr << "WaitForMultipleObjects failed: " << GetLastError() << "\n";
                hasFailed_ = true;
                isRunning = false;
            }
        }
        endpoint.audioClient->Stop();
    }

    std::thread thread_;
    std::atomic_bool hasFailed_{false};
    UniqueHandle stopEvent_; // manual reset: stays set until the thread has seen it
};

} // namespace

// ---- Mic ----

struct Mic::Impl {
    AudioConfig audio;
    DeviceConfig device;
    Callback callback;
    std::vector<std::int32_t> widenedSamples; // one callback's samples, maxFramesPerSlice long
    StreamThread stream;
};

namespace {

// Runs on the audio thread: hand every captured packet on, widenedSamples and downmixed.
bool readCapturedPackets(Mic::Impl& impl, Endpoint& endpoint) {
    const std::uint32_t bytesPerFrame = getBytesPerFrame(endpoint.format);
    const auto sliceFrames = static_cast<UINT32>(impl.widenedSamples.size());
    while (true) {
        BYTE* packetData = nullptr;
        UINT32 packetFrames = 0;
        DWORD packetFlags = 0;
        const HRESULT result =
            endpoint.captureClient->GetBuffer(&packetData, &packetFrames, &packetFlags, nullptr,
                                              nullptr);
        if (result == AUDCLNT_S_BUFFER_EMPTY) {
            return true;
        }
        if (!check(result, "IAudioCaptureClient::GetBuffer")) {
            return false;
        }
        const bool isSilent = (packetFlags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        const auto* packetBytes = reinterpret_cast<const std::byte*>(packetData);
        // Packets longer than one slice go to the callback in slices.
        for (UINT32 framesDone = 0; framesDone < packetFrames;) {
            const UINT32 sliceCount = std::min(packetFrames - framesDone, sliceFrames);
            if (isSilent) {
                std::fill_n(impl.widenedSamples.begin(), sliceCount, 0);
            } else {
                downmixToMono(packetBytes + std::size_t{framesDone} * bytesPerFrame, sliceCount,
                              endpoint.format, impl.widenedSamples.data());
            }
            impl.callback(impl.widenedSamples.data(), sliceCount);
            framesDone += sliceCount;
        }
        if (!check(endpoint.captureClient->ReleaseBuffer(packetFrames),
                   "IAudioCaptureClient::ReleaseBuffer")) {
            return false;
        }
    }
}

} // namespace

Mic::Mic(const AudioConfig& audio, const DeviceConfig& device, Callback callback)
    : impl_(std::make_unique<Impl>()) {
    impl_->audio = audio;
    impl_->device = device;
    impl_->callback = std::move(callback);
    impl_->widenedSamples.resize(std::max<std::uint32_t>(device.maxFramesPerSlice, 1));
}

Mic::~Mic() {
    stop();
}

bool Mic::start() {
    const StreamRequest request{
        .flow = eCapture,
        .audio = impl_->audio,
        .device = impl_->device,
        .bufferChunks = std::max<std::uint32_t>(impl_->device.captureChunks, 1),
        .sampleType = SampleType::Int16,
    };
    Impl* impl = impl_.get();
    return impl_->stream.start(
        request, [](Endpoint& /*endpoint*/) { return true; },
        [impl](Endpoint& endpoint) { return readCapturedPackets(*impl, endpoint); });
}

bool Mic::hasFailed() const {
    return impl_->stream.hasFailed();
}

void Mic::stop() {
    impl_->stream.stop();
}

// ---- Speaker ----

struct Speaker::Impl {
    AudioConfig audio;
    DeviceConfig device;
    ChunkReader reader;
    std::vector<std::int32_t> monoFrames; // one buffer's samples, sized once the stream opens
    StreamThread stream;

    Impl(const AudioConfig& audioConfig, const DeviceConfig& deviceConfig, Source source)
        : audio(audioConfig), device(deviceConfig),
          reader(audioConfig.framesPerChunk, std::move(source)) {}
};

namespace {

// Runs on the audio thread before start: fill the whole buffer with silence.
bool prefillSilence(Speaker::Impl& impl, Endpoint& endpoint) {
    impl.monoFrames.resize(endpoint.bufferFrames);
    BYTE* bufferData = nullptr;
    return check(endpoint.renderClient->GetBuffer(endpoint.bufferFrames, &bufferData),
                 "IAudioRenderClient::GetBuffer") &&
           check(endpoint.renderClient->ReleaseBuffer(endpoint.bufferFrames,
                                                      AUDCLNT_BUFFERFLAGS_SILENT),
                 "IAudioRenderClient::ReleaseBuffer");
}

// Runs on the audio thread: top the buffer up with chunks from the source.
bool writeRenderFrames(Speaker::Impl& impl, Endpoint& endpoint) {
    UINT32 paddingFrames = 0;
    if (!check(endpoint.audioClient->GetCurrentPadding(&paddingFrames), "GetCurrentPadding")) {
        return false;
    }
    const UINT32 writableFrames = getWritableFrames(endpoint.bufferFrames, paddingFrames);
    if (writableFrames == 0) {
        return true;
    }
    BYTE* bufferData = nullptr;
    if (!check(endpoint.renderClient->GetBuffer(writableFrames, &bufferData),
               "IAudioRenderClient::GetBuffer")) {
        return false;
    }
    impl.reader.readFrames(impl.monoFrames.data(), writableFrames);
    upmixFromMono(impl.monoFrames.data(), writableFrames, endpoint.format,
                  reinterpret_cast<std::byte*>(bufferData));
    return check(endpoint.renderClient->ReleaseBuffer(writableFrames, 0),
                 "IAudioRenderClient::ReleaseBuffer");
}

} // namespace

Speaker::Speaker(const AudioConfig& audio, const DeviceConfig& device, Source source)
    : impl_(std::make_unique<Impl>(audio, device, std::move(source))) {}

Speaker::~Speaker() {
    stop();
}

bool Speaker::start() {
    const StreamRequest request{
        .flow = eRender,
        .audio = impl_->audio,
        .device = impl_->device,
        .bufferChunks = std::max<std::uint32_t>(impl_->device.playoutChunks, 1),
        .sampleType = SampleType::Float32,
    };
    Impl* impl = impl_.get();
    return impl_->stream.start(
        request, [impl](Endpoint& endpoint) { return prefillSilence(*impl, endpoint); },
        [impl](Endpoint& endpoint) { return writeRenderFrames(*impl, endpoint); });
}

bool Speaker::hasFailed() const {
    return impl_->stream.hasFailed();
}

void Speaker::stop() {
    impl_->stream.stop();
    impl_->reader.reset();
}

#endif // _WIN32
