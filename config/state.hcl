# interkom live state. The server edits this file at runtime; comments are kept.

# Per-key state of a known client (names as in server.hcl).
# Missing means the key's autoJoin and autoTalk, volume 100.
client "Anna" {
  key "Stage" {
    hear   = true
    talk   = false
    volume = 100
  }
  # Joined outside the configured keys.
  key "Cam" {
    hear   = true
    talk   = false
    volume = 80
    adhoc  = true
  }
}

# A client that connected without being in server.hcl.
unknown "0e9d8c7b-6a5f-4e3d-8c2b-1a0f9e8d7c6b" {
  firstSeen = "2026-12-28T20:15:00Z"
  lastSeen  = "2026-12-28T20:16:03Z"
  link      = "wifi"
  type      = "desktop"
}
