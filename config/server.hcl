# interkom server config. Fields left out keep the values shown here.

server {
  # Name of this intercom, shown to clients.
  domainId = "studio-1"
  # Address the TCP and UDP ports listen on.
  bindAddress = "0.0.0.0"
  # TCP port of the control protocol.
  controlPort = 7000
  # Single UDP port for the audio of all clients.
  rtpPort = 5004
  # State file, relative to this file's directory.
  dbPath = "state.hcl"
  # Seconds without a message before a session is dropped.
  sessionTimeoutS = 300
  # Period of PING in ms.
  pingIntervalMs = 1000
  # Seconds between stats lines.
  statsIntervalS = 1
  # Realtime thread priority above the base, 0..98.
  rtPriorityOffset = 10
}

# What both ends of a stream must agree on.
audio {
  # Samples per second.
  sampleRate = 12000
  # Samples per RTP packet, at most 960.
  framesPerChunk = 32
}

# Jitter buffer profile for clients on a wired link; missing fields keep the defaults.
jitter "ethernet" {
  # Allowed target depths in chunks, strictly increasing.
  depthLevelsChunks = [2, 4, 10, 40]
  # Index of the level used at start and after every restart.
  startLevel = 1
  # Chunks between add() and pull().
  inboxChunks = 256
  # Chunks of packets waiting for their slot.
  storeChunks = 256
  # A packet further than this from the stream is a new stream.
  resyncChunks = 200
  # More late events than this within one window raise the level.
  growLateEvents = 3
  # A run of this many late slots counts as one more event.
  growLateRunChunks = 20
  # Length of the late events window in ms.
  growWindowMs = 1000
  # How long the depth must keep its spare before the level drops, in ms.
  shrinkHoldMs = 5000
  # Spare chunks that must remain above the worst dip after a shrink.
  shrinkMarginChunks = 1
  # A shrink is refused when more slots than this were lost in the window.
  shrinkAllowedLost = 2
  # Time constant of the depth average, in pulls.
  depthSmoothingPulls = 400
  # The regulator does nothing while the average is this close to the target, in samples.
  adjustDeadbandSamples = 16
  # At most one skip or repeat per this many pulls.
  adjustEveryPulls = 2
  # Levels from this depth on keep the shrink margin.
  marginFromChunks = 10
  # The queue is followed across holes of at most this many missing slots.
  maxHoleChunks = 8
}

# Jitter buffer profile for clients on wifi: deeper levels.
jitter "wifi" {
  depthLevelsChunks = [4, 10, 20, 60]
  startLevel = 1
  storeChunks = 512
}

# A known client, by the id in its client.hcl.
client "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10" {
  # Display name.
  name = "Anna"
  # Optional: forces this jitter profile, whatever the client reports.
  link = "wifi"
  # Optional: per-field changes on top of the profile.
  jitter {
    storeChunks = 384
  }
}

client "c1f4e8d6-2b3a-4a7e-8d90-5f6a7b8c9d01" {
  name = "Ben"
}

# A group of clients.
group "stage" {
  # Display name.
  name = "Stage"
  # Client ids of the members.
  members = ["7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10", "c1f4e8d6-2b3a-4a7e-8d90-5f6a7b8c9d01"]
}
