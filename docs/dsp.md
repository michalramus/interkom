# DSP

Back to the [README](../README.md). Code: `lib/src/dsp/`.

Configured by the `dsp` block of `server.hcl`.
`dsp.input` runs on each client's microphone: highpass → lowpass → eq (4 bands) →
compressor → limiter; `dsp.output` is a limiter on every output mix. Disabled stages are
skipped (bit-exact). Missing blocks are disabled, except the output limiter (-1 dB).
A `client` block may hold `dsp { input { ... } }` with single fields that replace the
global ones (`resolveClientDsp()`). For `eq` bands: a client `band "N"` that sets only fields
keeps the global `enabled` of that band; `enabled = false` disables it, `enabled = true`
enables it; a band the global block does not define is added enabled. In the global block a
`band` without `enabled` is enabled. Levels are dBFS against int16 full scale (32767).
Validated for every stage, enabled or not (the frequency upper bound only when enabled): frequency 10 Hz .. below `sampleRate / 2`, q in (0, 20],
gain -15..15 dB, threshold -60..0, ratio 1..20, attack 0.1..1000 ms, release 1..5000 ms,
makeup and knee 0..24 dB, ceiling -40..0.

- **Biquad**: RBJ Audio EQ Cookbook (highpass, lowpass, peaking, lowShelf, highShelf;
  highpass/lowpass in the chain are Butterworth, q = 1/sqrt(2)). Coefficients designed in
  double on the control thread, applied as Q4.27 int32 in direct form I with an int64
  accumulator; the rounding remainder is fed into the next sample (first-order error
  feedback), so a highpass removes DC exactly. Samples and history saturate at ±2^27.
- **Compressor**: feed-forward, peak envelope with one-pole attack/release (Q2.30
  coefficients `1 - exp(-1/(t·fs))`), envelope in Q.8 samples. Gain from a table built on the
  control thread (32 steps per octave of envelope, linear interpolation, Q8.24), soft knee as
  in Giannoulis et al.: no libm per sample.
- **Limiter**: instant attack, one-pole release, no lookahead; gain `ceiling / |x|` per sample
  (integer division), output also clipped to the ceiling, so it never exceeds it.
- **Threads**: same scheme as the `Mixer` layouts. `setConfig()` on the control thread
  publishes a whole parameter set into a 3-slot pool (`ParameterPool`: an atomic pointer to the
  latest slot plus the version RT last took); `produce()` takes the latest with one atomic load.
  A slot is rewritten only once RT has taken a newer version, so control can publish twice
  between two ticks and a third publish returns false (retry after a tick). Filter state
  survives updates. `produce()` never allocates (checked in `dsp_test`).
