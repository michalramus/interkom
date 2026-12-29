// PulseAudio threaded-mainloop backend for Mic and Speaker.

#include "audio/Audio.hpp"
#include "audio/AudioConfig.hpp"
#include "Converters.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <pulse/pulseaudio.h>
#include <string>
#include <utility>
#include <vector>

namespace {

// A stream that asks the sound server for one chunk per period. PulseAudio
// takes that from the buffer attributes; PipeWire's pulse layer schedules by
// node.latency (the device period, in device frames at the device rate), which
// is requested explicitly. The defaults, 128/48000, are PipeWire's minimum
// period. Other servers ignore the property.
pa_stream* new_chunk_stream(pa_context* context, const char* name, const pa_sample_spec& spec,
                            const DeviceConfig& device) {
    pa_proplist* props = pa_proplist_new();
    const std::string latency =
        std::to_string(device.framesPerChunk) + "/" + std::to_string(device.sampleRate);
    pa_proplist_sets(props, "node.latency", latency.c_str());
    pa_stream* stream = pa_stream_new_with_proplist(context, name, &spec, nullptr, props);
    pa_proplist_free(props);
    return stream;
}

// Prints what the server actually granted, once the stream is ready: if the
// period is larger than a chunk, callbacks come in bursts of several chunks,
// which is also warned about in yellow.
void print_buffer_attr(pa_stream* stream, const char* name, const pa_sample_spec& spec,
                       std::uint32_t framesPerChunk, bool isPlayback) {
    const pa_buffer_attr* attr = pa_stream_get_buffer_attr(stream);
    if (attr == nullptr) {
        return;
    }
    const auto ms = [&](std::uint32_t bytes) {
        return bytes == static_cast<std::uint32_t>(-1)
                   ? -1.0
                   : static_cast<double>(pa_bytes_to_usec(bytes, &spec)) / 1000.0;
    };
    std::cout << name << ": tlength " << ms(attr->tlength) << " ms, minreq " << ms(attr->minreq)
              << " ms, fragsize " << ms(attr->fragsize) << " ms\n";

    const std::uint32_t periodBytes = isPlayback ? attr->minreq : attr->fragsize;
    const std::uint32_t chunkBytes = framesPerChunk * sizeof(std::int16_t);
    if (periodBytes != static_cast<std::uint32_t>(-1) && periodBytes != chunkBytes) {
        std::cerr << "\033[33mwarning: " << name << " period is " << ms(periodBytes)
                  << " ms, not one chunk (" << ms(chunkBytes)
                  << " ms); audio comes in bursts and the jitter buffer runs deeper.\033[0m\n";
    }
}

// Wakes the thread waiting in pa_threaded_mainloop_wait.
void on_stream_state(pa_stream* /*stream*/, void* userdata) {
    pa_threaded_mainloop_signal(static_cast<pa_threaded_mainloop*>(userdata), 0);
}

void on_context_state(pa_context* /*context*/, void* userdata) {
    pa_threaded_mainloop_signal(static_cast<pa_threaded_mainloop*>(userdata), 0);
}

// Starts the mainloop and connects the context. Returns with the mainloop
// locked on success; on failure it is unlocked.
bool connect_context(pa_threaded_mainloop*& mainloop, pa_context*& context, const char* name) {
    mainloop = pa_threaded_mainloop_new();
    context = pa_context_new(pa_threaded_mainloop_get_api(mainloop), name);
    pa_context_set_state_callback(context, on_context_state, mainloop);

    pa_threaded_mainloop_lock(mainloop);
    if (pa_threaded_mainloop_start(mainloop) < 0 ||
        pa_context_connect(context, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
        std::cerr << "pa_context_connect: " << pa_strerror(pa_context_errno(context)) << "\n";
        pa_threaded_mainloop_unlock(mainloop);
        return false;
    }

    // Block until the server either accepts us or refuses.
    pa_context_state_t context_state = PA_CONTEXT_UNCONNECTED;
    while ((context_state = pa_context_get_state(context)) != PA_CONTEXT_READY) {
        if (!PA_CONTEXT_IS_GOOD(context_state)) {
            std::cerr << "context failed: " << pa_strerror(pa_context_errno(context)) << "\n";
            pa_threaded_mainloop_unlock(mainloop);
            return false;
        }
        pa_threaded_mainloop_wait(mainloop);
    }
    return true;
}

// Waits (mainloop locked) until the stream is ready. Unlocks on failure.
bool wait_stream_ready(pa_threaded_mainloop* mainloop, pa_context* context, pa_stream* stream) {
    pa_stream_state_t stream_state = PA_STREAM_UNCONNECTED;
    while ((stream_state = pa_stream_get_state(stream)) != PA_STREAM_READY) {
        if (!PA_STREAM_IS_GOOD(stream_state)) {
            std::cerr << "stream failed: " << pa_strerror(pa_context_errno(context)) << "\n";
            pa_threaded_mainloop_unlock(mainloop);
            return false;
        }
        pa_threaded_mainloop_wait(mainloop);
    }
    return true;
}

// True when the stream or its context failed or was terminated on its own.
bool is_stream_dead(pa_threaded_mainloop* mainloop, pa_context* context, pa_stream* stream) {
    if (mainloop == nullptr || context == nullptr || stream == nullptr) {
        return false;
    }
    pa_threaded_mainloop_lock(mainloop);
    const bool isDead = !PA_STREAM_IS_GOOD(pa_stream_get_state(stream)) ||
                        !PA_CONTEXT_IS_GOOD(pa_context_get_state(context));
    pa_threaded_mainloop_unlock(mainloop);
    return isDead;
}

void disconnect(pa_threaded_mainloop*& mainloop, pa_context*& context, pa_stream*& stream) {
    if (mainloop == nullptr) {
        return;
    }
    pa_threaded_mainloop_stop(mainloop);
    if (stream != nullptr) {
        pa_stream_unref(stream);
    }
    pa_context_disconnect(context);
    pa_context_unref(context);
    pa_threaded_mainloop_free(mainloop);
    mainloop = nullptr;
    context = nullptr;
    stream = nullptr;
}

} // namespace

// ---- Mic ----

struct Mic::Impl {
    AudioConfig audio;
    DeviceConfig device;
    Callback callback;
    pa_threaded_mainloop* mainloop = nullptr;
    pa_context* context = nullptr;
    pa_stream* stream = nullptr;
    std::vector<std::int32_t> widened; // one fragment, widened for the callback
};

namespace {

// Called by the mainloop thread whenever captured audio is available.
void on_stream_read(pa_stream* stream, std::size_t /*nbytes*/, void* userdata) {
    auto* impl = static_cast<Mic::Impl*>(userdata);

    // Drain every queued fragment; peek can also report a hole (data == nullptr).
    while (pa_stream_readable_size(stream) > 0) {
        const void* data = nullptr;
        std::size_t size = 0;
        if (pa_stream_peek(stream, &data, &size) < 0 || size == 0) {
            return;
        }
        if (data != nullptr) {
            // A fragment can be larger than the buffer: hand it on in slices.
            const auto* samples = static_cast<const std::int16_t*>(data);
            // pa_buffer_attr sizes are uint32, so a fragment's samples fit uint32;
            // widened holds at most captureChunks * framesPerChunk < 2^32 (see Mic::Mic).
            const auto total = static_cast<std::uint32_t>(size / sizeof(std::int16_t));
            for (std::uint32_t done = 0; done < total;) {
                const std::uint32_t n =
                    std::min(total - done, static_cast<std::uint32_t>(impl->widened.size()));
                std::copy_n(samples + done, n, impl->widened.begin());
                impl->callback(impl->widened.data(), n);
                done += n;
            }
        }
        pa_stream_drop(stream);
    }
}

} // namespace

Mic::Mic(const AudioConfig& audio, const DeviceConfig& device, Callback callback)
    : impl_(std::make_unique<Impl>()) {
    impl_->audio = audio;
    impl_->device = device;
    impl_->callback = std::move(callback);
    // validate(): captureChunks <= 2236962 and framesPerChunk <= 960, so the
    // product (and the 2-byte fragsize in start()) fits uint32.
    assert(std::uint64_t{device.captureChunks} * audio.framesPerChunk * 2 <=
           std::numeric_limits<std::uint32_t>::max());
    impl_->widened.resize(std::max<std::uint32_t>(device.captureChunks * audio.framesPerChunk, 1));
}

Mic::~Mic() {
    stop();
}

bool Mic::start() {
    if (!connect_context(impl_->mainloop, impl_->context, "interkom-mic")) {
        return false;
    }

    const pa_sample_spec spec{PA_SAMPLE_S16LE, impl_->audio.sampleRate, 1};
    impl_->stream = new_chunk_stream(impl_->context, "mic", spec, impl_->device);
    pa_stream_set_state_callback(impl_->stream, on_stream_state, impl_->mainloop);
    pa_stream_set_read_callback(impl_->stream, on_stream_read, impl_.get());

    // captureChunks chunks per fragment; ADJUST_LATENCY lets the server pick the rest.
    const pa_buffer_attr attr{
        .maxlength = static_cast<std::uint32_t>(-1),
        .tlength = static_cast<std::uint32_t>(-1),
        .prebuf = static_cast<std::uint32_t>(-1),
        .minreq = static_cast<std::uint32_t>(-1),
        .fragsize = narrowed<std::uint32_t>(std::uint64_t{impl_->device.captureChunks} *
                                            impl_->audio.framesPerChunk * pa_frame_size(&spec)),
    };
    if (pa_stream_connect_record(impl_->stream, nullptr, &attr, PA_STREAM_ADJUST_LATENCY) < 0) {
        std::cerr << "pa_stream_connect_record: " << pa_strerror(pa_context_errno(impl_->context))
                  << "\n";
        pa_threaded_mainloop_unlock(impl_->mainloop);
        return false;
    }

    if (!wait_stream_ready(impl_->mainloop, impl_->context, impl_->stream)) {
        return false;
    }
    print_buffer_attr(impl_->stream, "mic", spec, impl_->audio.framesPerChunk, false);
    pa_threaded_mainloop_unlock(impl_->mainloop);
    return true;
}

bool Mic::hasFailed() const {
    return is_stream_dead(impl_->mainloop, impl_->context, impl_->stream);
}

void Mic::stop() {
    disconnect(impl_->mainloop, impl_->context, impl_->stream);
}

// ---- Speaker ----

struct Speaker::Impl {
    AudioConfig audio;
    DeviceConfig device;
    Source source;
    pa_threaded_mainloop* mainloop = nullptr;
    pa_context* context = nullptr;
    pa_stream* stream = nullptr;
    const std::int32_t* chunk = nullptr; // last chunk from source
    std::uint16_t offset = 0;            // samples of it already played, <= framesPerChunk
};

namespace {

// Called by the mainloop thread when the sink can take more audio. Chunks go
// straight into Pulse's buffer.
void on_stream_write(pa_stream* stream, std::size_t nbytes, void* userdata) {
    auto* impl = static_cast<Speaker::Impl*>(userdata);
    const std::uint32_t chunkFrames = impl->audio.framesPerChunk; // <= kMaxFrames (validated)

    void* buffer = nullptr;
    std::size_t size = nbytes;
    if (pa_stream_begin_write(stream, &buffer, &size) < 0 || buffer == nullptr) {
        std::cerr << "pa_stream_begin_write failed\n";
        return;
    }

    auto* out = static_cast<std::int16_t*>(buffer);
    // Granted by the server, whose buffer sizes are uint32.
    const auto frames = static_cast<std::uint32_t>(size / sizeof(std::int16_t));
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
            out[written + i] = toL16(impl->chunk[impl->offset + i]);
        }
        written += count;
        impl->offset = static_cast<std::uint16_t>(impl->offset + count);
    }

    if (pa_stream_write(stream, buffer, frames * sizeof(std::int16_t), nullptr, 0, PA_SEEK_RELATIVE) < 0) {
        std::cerr << "pa_stream_write failed\n";
        pa_stream_cancel_write(stream);
    }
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
    if (!connect_context(impl_->mainloop, impl_->context, "interkom-speaker")) {
        return false;
    }

    // Mono: the source hands out mono chunks.
    const pa_sample_spec spec{PA_SAMPLE_S16LE, impl_->audio.sampleRate, 1};
    impl_->stream = new_chunk_stream(impl_->context, "speaker", spec, impl_->device);
    pa_stream_set_state_callback(impl_->stream, on_stream_state, impl_->mainloop);
    pa_stream_set_write_callback(impl_->stream, on_stream_write, impl_.get());

    // playoutChunks queued in the server, refilled minreqChunks at a time.
    // Bytes: chunks * framesPerChunk * 2 fits uint32 (validate(), see DeviceConfig).
    const auto chunk =
        narrowed<std::uint32_t>(std::uint64_t{impl_->audio.framesPerChunk} * pa_frame_size(&spec));
    const pa_buffer_attr attr{
        .maxlength = static_cast<std::uint32_t>(-1),
        .tlength = narrowed<std::uint32_t>(std::uint64_t{impl_->device.playoutChunks} * chunk),
        .prebuf = static_cast<std::uint32_t>(-1),
        .minreq = narrowed<std::uint32_t>(std::uint64_t{impl_->device.minreqChunks} * chunk),
        .fragsize = static_cast<std::uint32_t>(-1),
    };
    const auto flags =
        static_cast<pa_stream_flags_t>(PA_STREAM_ADJUST_LATENCY | PA_STREAM_AUTO_TIMING_UPDATE);
    if (pa_stream_connect_playback(impl_->stream, nullptr, &attr, flags, nullptr, nullptr) < 0) {
        std::cerr << "pa_stream_connect_playback: " << pa_strerror(pa_context_errno(impl_->context))
                  << "\n";
        pa_threaded_mainloop_unlock(impl_->mainloop);
        return false;
    }

    if (!wait_stream_ready(impl_->mainloop, impl_->context, impl_->stream)) {
        return false;
    }
    print_buffer_attr(impl_->stream, "speaker", spec, impl_->audio.framesPerChunk, true);
    pa_threaded_mainloop_unlock(impl_->mainloop);
    return true;
}

bool Speaker::hasFailed() const {
    return is_stream_dead(impl_->mainloop, impl_->context, impl_->stream);
}

void Speaker::stop() {
    disconnect(impl_->mainloop, impl_->context, impl_->stream);
    impl_->chunk = nullptr;
}
