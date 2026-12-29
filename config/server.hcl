# interkom server config. Fields left out keep the values shown here.

server {
  # Name of this intercom, shown to clients.
  domainId = "studio-1"
  # Address the ports listen on.
  bindAddress = "0.0.0.0"
  # UDP port of the control protocol; WebSocket uses the same TCP port.
  controlPort = 7700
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
  # How much a direct talk to a client lowers the rest of its mix, -60..0 dB.
  dimDb = -12
}

# What both ends of a stream must agree on.
audio {
  # Samples per second.
  sampleRate = 12000
  # Samples per RTP packet, at most 960.
  framesPerChunk = 32
}

# Audio processing, int32 fixed point. Levels in dBFS (0 = int16 full scale).
# Missing blocks are disabled, except the output limiter (enabled at -1 dB).
dsp {
  # Each client's microphone, in this order; a client may override single fields.
  input {
    # Butterworth highpass: removes rumble.
    highpass {
      enabled = true
      # Cutoff, 10 Hz .. below sampleRate / 2.
      frequencyHz = 80
    }
    # Butterworth lowpass.
    lowpass {
      enabled = false
      frequencyHz = 5000
    }
    # Up to 4 bands "1".."4"; a listed band is on unless enabled = false.
    eq {
      band "1" {
        enabled = false
        # highpass, lowpass, peaking, lowShelf or highShelf.
        type = "peaking"
        frequencyHz = 1000
        # Boost or cut, -15..15 dB (peaking and shelves).
        gainDb = 0
        # Bandwidth, > 0 .. 20.
        q = 1.0
      }
    }
    # Feed-forward compressor.
    compressor {
      enabled = true
      # Level where compression starts, -60..0.
      thresholdDb = -20
      # Input dB above threshold per output dB, 1..20.
      ratio = 3
      # Envelope time constants.
      attackMs = 5
      releaseMs = 100
      # Gain added after compression, 0..24 dB.
      makeupDb = 0
      # Soft knee width, 0..24 dB; 0 is a hard knee.
      kneeDb = 0
    }
    # Peak limiter, instant attack.
    limiter {
      enabled = true
      # Output never exceeds this, -40..0.
      ceilingDb = -1
      releaseMs = 50
    }
  }
  # Every output mix: a limiter only.
  output {
    limiter {
      enabled = true
      ceilingDb = -1
      releaseMs = 50
    }
  }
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

# Groups, by name. Names are unique across groups and clients.
group "Stage" {}
group "FOH" {}
group "Cam" {}

# A known client, by name.
client "Anna" {
  # The id in its client.hcl; binds the device to this client.
  id = "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10"
  # Optional: forces this jitter profile, whatever the client reports.
  link = "wifi"
  # Optional: per-field changes on top of the profile.
  jitter {
    storeChunks = 384
  }
  # Optional: per-field changes on top of dsp.input.
  dsp {
    input {
      highpass {
        frequencyHz = 120
      }
      compressor {
        thresholdDb = -26
      }
    }
  }
  # Keys in display order: a group or another client. autoJoin and autoTalk are the start state; autoJoin defaults to true, autoTalk to false.
  key "Stage" {
    autoJoin = true
  }
  key "FOH" {
    autoJoin = true
  }
  key "Ben" {
    autoJoin = true
  }
}

client "Ben" {
  id = "c1f4e8d6-2b3a-4a7e-8d90-5f6a7b8c9d01"
  key "Stage" {
    autoJoin = true
    autoTalk = true
  }
}

client "Cleo" {
  id = "5d2e9a40-7c1b-4f3e-a6d8-0b9c8e7f6a52"
  key "FOH" {
    autoJoin = true
  }
  key "Anna" {
    autoJoin = false
  }
}
