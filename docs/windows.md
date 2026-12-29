# Windows

Back to the [README](../README.md).

Status: untested. The WASAPI backend (`client/src/audio/wasapi.cpp`) is
written but has never been compiled or run on Windows. The core library
still uses POSIX headers (`unistd.h`, `sys/socket.h`), so the full build
does not work on Windows yet.

Intended build with Visual Studio 2022 (MSVC) and CMake 3.25+:

```bat
cmake --preset windows
cmake --build --preset windows-debug
```

## WASAPI backend

- Default device (`eConsole`), shared mode,
  event-driven (`AUDCLNT_STREAMFLAGS_EVENTCALLBACK`).
- The stream is opened at the stream rate (12 kHz) mono, int16 for the mic
  and float for the speaker; `AUTOCONVERTPCM | SRC_DEFAULT_QUALITY` lets the
  Windows audio engine convert rate and channels to the device mix format
  (like AUHAL on macOS). If mono is refused, stereo is opened and
  down/upmixed (`lib/src/audio/AudioFormat.hpp`).
- Buffer: `playoutChunks` (speaker) or `captureChunks` (mic) device periods.
  Shared mode has an engine period of about 10 ms, so latency is higher than
  on macOS or PipeWire.
- Each stream runs on its own thread with COM (MTA) and MMCSS "Pro Audio".
- If the device is unplugged or reconfigured (`AUDCLNT_E_DEVICE_INVALIDATED`)
  the stream prints an error and stops; it is not reopened.
