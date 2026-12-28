# interkom live state. The server edits this file at runtime; comments are kept.

# Per-group state of a known client (ids as in server.hcl); missing means not muted, not deaf, volume 100.
client "7b0c3a52-6f1e-4d2a-9c58-3e1d0a4b9f10" {
  group "stage" {
    mute   = false
    deaf   = false
    volume = 100
  }
}

# A client that connected without being in server.hcl.
unknown "0e9d8c7b-6a5f-4e3d-8c2b-1a0f9e8d7c6b" {
  firstSeen = "2026-12-28T20:15:00Z"
  lastSeen  = "2026-12-28T20:16:03Z"
  link      = "wifi"
  type      = "desktop"
}
