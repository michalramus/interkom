# interkom client config. Fields left out keep the values shown here.

client {
  # Identity of this client; generated and written here on first start.
  # id = "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10"
  # Network link: ethernet or wifi; picks the jitter profile on the server.
  link = "ethernet"
  # Host name or address of the server.
  serverHost = "intercom.local"
  # TCP port of the server's control protocol.
  serverPort = 7000
  # Local UDP port for audio, 0 = any free port.
  rtpPort = 0
  # true: the server sends audio to rtpPort instead of learning the port; needs rtpPort != 0.
  fixedRtpPort = false
  # Speaker volume in percent, 0..200.
  volume = 100
  # Microphone gain in percent, 0..200.
  gain = 100
}

# Local audio device buffering.
device {
  # Device sample rate in Hz.
  sampleRate = 48000
  # Device frames per period; must last exactly one chunk.
  framesPerChunk = 128
  # PulseAudio speaker buffer in chunks.
  playoutChunks = 2
  # PulseAudio speaker minimum request in chunks.
  minreqChunks = 1
  # PulseAudio mic fragment size in chunks.
  captureChunks = 1
  # CoreAudio largest slice in device frames.
  maxFramesPerSlice = 4096
}
