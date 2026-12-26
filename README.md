# hurusat — multiband saturation, first cut

![hurusat window](docs/screenshot.png)

A standalone multiband saturator in the spirit of FabFilter Saturn 2's core
engine: up to 6 bands split with Linkwitz-Riley crossovers, per-band distortion
style, drive, mix, tone and level, with selectable oversampling (1–8×).
Pure C core + CLI + LADSPA plugin + PipeWire chain + a Qt6/QML window that plays
audio through the DSP live.

```
make
make install                # hurusat + hurusat.so -> ~/.local, ctl + presets
./hurusat --list-models
./hurusat --preset warm in.wav out.wav
./hurusat --raw --rate 48000 --style amp_uk --drive 18 --bands 3 \
          --cross 400,3500 --tone 0,0,0,0 < in.raw > out.raw
./hurusat --print-config --preset crunch
./hurusat --emit-conf --plugin "$HOME/.local/lib/ladspa/hurusat.so" --target SINK
hurusat-ctl on              # PipeWire filter chain (restarts audio ~2 s)
bash bin/sat-check          # numeric verification (see below)
```

## What it does

Signal path per channel, frame-major (in mid/side stereo mode the channel
pair is M/S instead of L/R, see **Stereo mode** below):

```
split (Linkwitz-Riley tree, phase-aligned with split-sum allpasses;
      or the zero-phase FIR tree when linear_phase = on, see Crossover)
  -> per band: (+ feedback) -> drive gain (global LFO- and
     envelope-follower-modulated, see Modulation) -> oversampled waveshaper
     (halfband 95/31-tap)
     -> DC blocker (20 Hz) -> tone stack (bass/mid/treble/presence biquads)
     -> level -> dry/wet mix (LFO/EF-modulated too, see Modulation matrix)
     -> dynamics gain (detector on the band input)
  -> sum -> output gain
```

- **Crossover**: Linkwitz-Riley, up to 6 bands, slope selectable per preset
  (`slope = 12|24|48`, default 24 dB/oct):
  - 12 dB/oct (LR2): two identical 1st-order sections per branch
    (critically damped); the HP branch is inverted, so `LP − HP` is a
    1st-order allpass, and the alignment allpasses are that same `LP − HP`.
  - 24 dB/oct (LR4): two identical 2nd-order Butterworth sections
    (Q = 1/√2) per branch; `LP + HP` is one 2nd-order allpass (Q = 1/√2).
  - 48 dB/oct (LR8): two cascaded 4th-order Butterworth filters per branch
    (four biquads, Q = 0.54119610 / 1.30656296, repeated twice);
    `LP + HP` is a 4th-order allpass (two allpass sections, one per
    Butterworth pair).
  The phase-alignment allpasses match each slope's split-sum identity, so
  the band sum is magnitude-flat at every slope: a 4-band and a 6-band clean
  preset measure 0.000 dB max deviation (20 Hz–18 kHz) at 12, 24 and 48
  dB/oct, instead of the 1–2 dB tree ripple of a naive LR tree. The LP branch
  is −6.02 dB at fc at every slope, and the measured stopband rolloff
  (solo band 0, fc = 250 Hz) is 10.7 / 23.6 / 48.2 dB/oct over 2fc–4fc and
  11.7 / 24.2 / 47.5 dB/oct over 4fc–8fc for 12 / 24 / 48 dB/oct.
- **Linear-phase mode** (`linear_phase = on|off`, CLI `--linear-phase on|off`,
  default `off` = the minimum-phase tree above, bit-identical): the crossover
  tree is replaced by a zero-phase complementary FIR tree at the same
  crossover frequencies and the same selected slope. Per split at fc with
  n = slope/12, the low-pass is a symmetric FIR (odd length N, centre delay
  D = (N−1)/2) whose magnitude targets
  `|LP_n(f)| = 1 / (1 + (f/fc)^(2n))` — so −6.02 dB at fc and 12n dB/oct in
  the stopband — designed by frequency sampling that target on a 4096-point
  grid, inverse-FFTing, truncating and Kaiser-windowing (β = 5 at 12/24 dB/oct,
  8 at 48 dB/oct), then scaling to unity DC gain. Lengths follow
  `N = clamp(odd(ceil(C·fs/fc)), 127, 2047)` with C = 10 / 8 / 14 for
  12 / 24 / 48 dB/oct (e.g. at 48 kHz, slope 24: fc 150→2047, 600→641,
  2500→155, 7000/12000→127 taps). The high-pass is never convolved
  separately: `HP = (input delayed by D) − LP` with the stored taps, i.e.
  HP taps are the unit impulse at the centre tap minus the LP taps, so
  LP + HP is **exactly** a D-sample pure delay by construction and the band
  sum stays flat by telescoping at every band count and slope. Each split
  delays both branches by its D; band k's raw stream (delay cum_k =
  Σ_{s≤k} D_s; last band Σ_s D_s) then waits extra_k = T − cum_k samples
  in an alignment delay line, so all bands line up at the deepest-path
  delay **T = Σ_{s=0}^{nb−2} D_s** — the mode's added output latency,
  exposed as `hs_crossover_latency()` (0 in min-phase mode; a wet band adds
  its oversampler latency on top, with the existing fractional dry-delay
  alignment unchanged). Measured T at 48 kHz: 4 bands at 150/600/2500 Hz →
  1519 / 1420 / 1717 samples (31.65 / 29.58 / 35.77 ms) at 12 / 24 / 48 dB/oct;
  6 bands at 150/600/2500/7000/12000 Hz → 1645 / 1546 / 1843 samples
  (34.27 / 32.21 / 38.40 ms). The LADSPA plugin has no latency port, so
  those delays come on top of the PipeWire graph quantum in the chain
  (the host check verifies the plugin path: an impulse through a live
  shared-file lin-phase edit emerges at exactly 100 + T). Measured
  (Verification): clean 4- and 6-band sums flat to 0.000 dB (20 Hz–18 kHz);
  LP −5.83…−5.96 dB at fc = 150/250/600/2500 Hz at every slope; rolloffs
  within ±3 dB/oct of nominal at 2fc–4fc and 4fc–8fc over that fc range
  (48 dB/oct worst cases 49.3/50.8 dB/oct at fc 150 and 48.4/46.4 at 2500);
  solo-LP impulse exactly symmetric about the centre tap; band-sum group
  delay constant at T (variation 0.00 samples) vs 131 / 219 / 481 samples
  of variation for the min-phase tree at 12 / 24 / 48 dB/oct; LP magnitude
  within 0.51 / 0.17 / 0.88 dB of the min-phase LP where the latter is
  ≥ −50 dB (fc 250). CPU: 10 s of stereo at 48 kHz through a clean 6-band
  48 dB/oct lin-phase preset (oversample 1×, isolating the crossover cost)
  took 0.73 s here — realtime ×13.7 — with the design done at apply time
  into preallocated buffers and no allocation in `hs_process`. Use it for
  offline/mastering work and anywhere the bands must sum phase-coherently
  with other linear-phase processing; ~30–38 ms of latency (more at lower
  crossover frequencies) makes it the wrong choice for live monitoring.
  Accuracy is specified for fc ≥ 150 Hz at 48 kHz: below that the 2047-tap
  cap is reached and the @fc point/rolloff drift (e.g. 48 dB/oct at
  120 Hz measures ~41 dB/oct over 4fc–8fc). Toggling the mode (or moving a
  crossover while it is on) through `hs_apply_rt` is a topology change:
  the FIR histories and alignment queues are dropped and the new tree
  refills — the first T samples after the switch are the zero-padded
  startup transient, then the render is the new tree's. There is no window
  control (the face is fixed hardware); the setting rides the preset file,
  the CLI and the shared state like `slope`.
- **Styles** (12): `clean` (identity), `tube_clean`, `tube_juicy`, `tape_warm`,
  `tape_extreme`, `amp_us`, `amp_uk`, `trans_subtle`, `trans_warm`,
  `foldback`, `rectify`, `destroy` (bit crush + sample-rate reduction). Clean-room
  approximations; each normalized by its small-signal slope with a
  per-style makeup exponent so drive stays roughly level.
- **Oversampling**: per band, polyphase halfband cascade. The stage touching the
  base rate uses a 95-tap Blackman halfband (flat to 22 kHz, −78 dB at 27 kHz);
  outer stages use 31 taps. `oversample = 1|2|4|8` (default 4).
- **Feedback** (per band): the band output is filtered by a constant-peak
  bandpass and added back into the band input, so the loop rings at the chosen
  **Feedback Frequency** (80–8000 Hz). The bandpass centre is solved for the
  phase lead that cancels the one-sample loop delay, so the ring lands on the
  set frequency (measured 1000→1004.9 Hz, 3000→3064.5 Hz at 90 %). Amount is the
  loop gain 0–95 %; the returned signal is `tanh`-limited, so even 95 % with 30 dB
  drive across 6 bands stays bounded (peak 2.98 in the harness).
- **Dynamics** (per band, `dyn` −1..+1, 0 = off): positive is a feed-forward
  compressor (ratio `1 + 19·dyn`, up to 20:1), negative is a downward expander /
  gate (ratio `1 + 9·|dyn|`, max attenuation `36·|dyn|` dB). The detector is a
  peak envelope on the band input (pre-feedback, per channel) with attack and
  release one-poles; a 6 dB soft knee around the threshold; the resulting gain is
  applied after the band's mix/level. The `Dynamics` knob maps directly onto the
  signed amount; `Dyn Thr` (−60..0 dBFS), `Attack` (0.5–100 ms) and `Release`
  (5–2000 ms) shape it. Measured: compression slope 0.095 for R = 10.5
  (= 1/R), gate reaches its −18 dB range at −50 dBFS and passes −6 dBFS
  untouched, release 200 ms takes 4× as long as 50 ms (550 ms vs 136 ms).
- **Modulation** (global LFO → per-band drive): the preset header carries
  `lfo_rate` (Hz, 0.05–20, default 1.0) and `lfo_shape`
  (`sine|tri|saw|square`, default `sine`); each band carries an `lfo`
  amount (−1..+1, default 0 = off). The effective drive of band *b* at any
  moment is
  `clamp(band.drive_db + (band.lfo * lfo_value + band.ef * ef_value) * 12.0, 0, 36)`
  dB (the `ef` term is the envelope follower's, see the next bullet; with
  every `ef` at 0 this reduces to the LFO-only formula; the mix
  destination is the modulation matrix below), and the shaper receives
  that effective drive as its
  `drive_db`, so its normalisation/makeup follows exactly as after a static
  drive change and levels stay roughly constant as the drive moves. With
  phase `p` in cycles (p = 0 at reset, advancing `rate/fs` per sample),
  `lfo_value` is exactly:
  - sine: `sin(2πp)` (0 at p=0, +1 at ¼, 0 at ½, −1 at ¾)
  - tri: `p < 0.5 ? -1+4p : 3-4p` (−1 at p=0, 0 at ¼, +1 at ½, 0 at ¾)
  - saw: `2p-1` (−1 at p=0, 0 at ½, →+1 as p→1)
  - square: `p < 0.5 ? +1 : -1` (+1 for the first half cycle)

  The phase starts at 0 on `hs_init`/`hs_apply` and is a function of samples
  processed since then (evaluated in closed form from the global sample
  index, re-anchored only when the rate changes): `hs_process` aligns its
  64-sample control blocks to the global sample count, so arbitrary host
  block sizes give the same
  render. Per block the effective drive (and the drive gain derived from
  it with one `powf` per band per boundary — no new `powf` per sample) is
  evaluated at the block boundaries and linearly interpolated per sample,
  so there is no zipper; a saw wrap or square step inside a block ramps
  across that one 64-sample block. In the live (`hs_apply_rt`) path the
  per-band amounts and the rate blend like drive (~10 ms) and the shape
  switches instantly like style; the phase is never reset by control
  changes or topology switches there (a direct `hs_apply` restarts it at
  0). Measured on band 0 `tube_juicy`, drive 12 dB, lfo +1, 1 kHz at
  −12 dBFS in 25 ms windows over 1 s: at 2 Hz sine the window THD runs
  30.25, 33.48, 35.06, 35.52 (= peak, phase ¼, eff. drive 24 dB; static
  24 dB reference 35.55 %), 35.11, 33.64, … down to 8.95 % (= trough,
  phase ¾, eff. drive 0 dB) — peak/trough ×3.97, and the DFT of the window
  sequence is dominated by bin 2 (2 Hz, magnitude 271.9 vs 10.4 at bin 4
  and 4.0 at bin 6). A negative amount swaps peak and trough half a period
  later; 4 Hz moves the dominant bin to 4 (266.5 vs 0.002 at bin 2).
  Square gives two flat plateaus (35.55 % high, 8.90 % low, the straddling
  windows at 24.90 %/22.21 %, DFT bin6/bin2 = 0.311 vs sine's 0.015);
  triangle peaks at phase ½ (35.11 % vs static 35.55 %), where sine is
  back near its mean (win 3: tri 20.90 % vs sine 35.52 %); saw climbs
  11.10 % → 34.60 % across the cycle and falls off the wrap cliff
  (34.60 % → 23.63 % → 9.99 %), passing through the static 12 dB value at
  phase ½ (20.99 % vs 21.06 %). With every amount at 0 (or an old preset
  without the keys) the path is bit-identical to the build before this
  feature existed.
- **Envelope follower** (per-band → drive, summed with the LFO): the preset
  header carries `ef_attack_ms` (0.5–100 ms, default 10) and
  `ef_release_ms` (1–2000 ms, default 150); each band carries an `ef`
  amount (−1..+1, default 0 = off; the 16th band field). Per band and
  channel a peak envelope follows that band's own input signal — the
  sample after the crossover (the same pre-feedback band input the
  dynamics detector sees), *before* the drive gain, so the follower reads
  signal level, not driven level:
  `a = |x|; env = a + coef·(env − a)` per sample, with
  `coef = exp(−1/(attack_ms·fs/1000))` when `a > env` and
  `exp(−1/(release_ms·fs/1000))` otherwise (the same one-pole shape as the
  dynamics detector). The linear envelope is mapped over a fixed
  −60..0 dBFS window: `ef_db = 20·log10(max(env, 1e-9))`,
  `ef_value = clamp((ef_db + 60)/60, 0, 1)` (−60 dBFS → 0, −12 dBFS → 0.8,
  0 dBFS → 1). The effective drive is the combined formula in the LFO
  bullet — both sources summed before the clamp — and the shaper's
  normalisation/makeup follows the effective drive, as a static change
  would (the mix destination is the modulation matrix below). The
  envelope runs per sample, but
  the mapping to a drive value rides the LFO's 64-sample control grid:
  at a grid boundary the envelope accumulated up to that boundary is
  mapped once (one `log10f` + `powf` per band per channel per boundary,
  none per sample), and the following block linearly interpolates the EF
  term from the previous boundary's value to this one while the LFO term
  interpolates ahead to the next boundary, so the EF term lags its ideal
  by at most one block (~1.3 ms at 48 kHz). Boundary values are kept in
  the state, so arbitrary host chunk sizes render identically (measured:
  64-frame and 37-frame chunks vs one call, max diff exactly 0). The
  envelope state tracks continuously — it runs even while `ef` is 0, so
  raising the amount later starts from a warm envelope — through
  `hs_apply_rt` control changes (where `ef` blends like `lfo`/drive and
  `ef_attack_ms`/`ef_release_ms` blend like the dynamics times, with the
  coefficients re-derived per control update), and it resets exactly
  where the other per-band states reset (a stereo-mode `hs_apply`).
  In `stereo = ms` the two channels are M and S, so centre and side get
  their own followers. Measured (band 0 `tube_juicy`, drive 6 dB, `ef` +1,
  1 kHz, THD in the last 25 ms of 1 s): at −12 dBFS the settled envelope
  maps to `ef_value` 0.785 (theory 0.8; the end-of-render sample sits
  below the sine peak) and the THD is 25.40 % vs 25.65 % for a static
  preset at drive 15.6 dB (= 6 + 0.8·12); at −6 dBFS `ef_value` 0.885
  (theory 0.9), THD 34.49 % vs static 16.8 dB 34.65 %; at −24 dBFS
  `ef_value` 0.585 (theory 0.6), THD 9.84 % vs static 13.2 dB 10.01 % —
  louder is driven harder. With `ef` −1 at base drive 18 dB the sense
  inverts: −24 dBFS settles at effective 11.0 dB (THD 8.03 % vs static
  10.8 dB 7.88 %) and −6 dBFS at 7.4 dB (22.67 % vs static 7.2 dB
  22.45 %), so the quiet tone keeps more drive. Step response (silence →
  −6 dBFS burst, attack 40 ms): the envelope reaches 63 % of its settled
  value at 54.1 ms (63 % of the sine peak itself at 91.0 ms, because a
  peak follower attacks only near the sine peaks and settles below the
  peak; the log-mapped `ef_value` reaches 63 % of its settled 0.9 at
  5.9 ms), and the 20 ms window THD climbs 28.38 % (+0 ms) → 32.72
  (+20) → 33.39 (+40) → 33.72 (+60) → 34.02 (+100) → 34.29 % (+380,
  settled); at attack 10 ms the settled-normalised 63 % time is 16.1 ms
  (×3.37 scaling for ×4 attack). Release (loud −6 dBFS → quiet −24 dBFS
  probe, release 150 ms): the envelope falls to 37 % of the step at
  115.6 ms (134.9 ms normalised to the settled envelopes 0.452 → 0.057),
  and the window THD decays 13.82 % (+0 ms) → 13.23 (+20) → 12.77 (+60)
  → 12.16 (+120) → 11.25 (+200) → 9.87 % (+480, settled). LFO + EF
  together (drive 24, `lfo` 1 sine 2 Hz, `ef` 1, −6 dBFS) stay clamped
  at ≤36 dB and finite (peak 0.44). With every amount at 0 (or an old
  preset without the keys) the path is bit-identical to the build before
  this feature existed.
- **Modulation matrix** (the two sources above → drive *and* mix): each
  band carries four amounts, −1..+1, default 0 = off — `lfo` and `ef`
  (drive, the 15th/16th band fields) plus `lfo_mix` and `ef_mix` (mix,
  the new 17th/18th band fields):

  | source \ destination | drive | mix |
  |---|---|---|
  | LFO (global, `lfo_rate`/`lfo_shape`) | `lfo` | `lfo_mix` |
  | envelope follower (per band/channel) | `ef` | `ef_mix` |

  The effective values of band *b* (channel *c* for the EF terms) are

  ```
  eff_drive_b = clamp(drive_db + (lfo*lfo_value + ef*ef_value_b,c) * 12, 0, 36) dB
  mix_eff_b   = clamp(mix + lfo_mix*lfo_value + ef_mix*ef_value_b,c, 0, 1)
  ```

  Modulation adds directly in mix units: `lfo_mix` 1.0 at base mix 0.0
  sweeps the mix over the positive half of the LFO cycle and clamps the
  negative half to dry, at base 0.5 it sweeps the full 0..1, and a
  negative amount inverts the phase. Both destinations ride exactly
  the paths above — the same 64-sample control grid, clamped at the
  block boundaries and linearly interpolated per sample, the EF terms
  interpolating previous→current boundary values (≤1 block lag) while
  the LFO terms interpolate ahead, boundary values cached in the state
  so chunk sizes render identically, and no extra per-sample `powf`/
  `log10f` (the EF boundary recompute derives drive *and* mix together;
  on the LFO-only path the mix boundaries come from the same `v0`/`v1`
  as the drive). `mix_eff` replaces the static mix everywhere mix is
  used: the dry/wet blend and the `mix > 0` gate that decides whether
  the shaper runs at all (solo-muted bands included, so a band whose
  modulated mix falls to 0 freezes its shaper state exactly as a static
  mix 0 does); level and the dynamics gain after the blend are
  untouched, so a modulated mix behaves sample-by-sample like a static
  mix change. The EF envelope runs continuously as before (warm if
  `ef_mix` is raised later), and in the live path `lfo_mix`/`ef_mix`
  blend like `lfo`/`ef`/drive. Measured (band 0 `tube_juicy`, drive
  12 dB, 1 kHz at −12 dBFS, 25 ms windows over 1 s, sine 2 Hz): at
  base mix 0 with `lfo_mix` +1 the window THD runs 15.17, 18.59, 20.42,
  21.02 (= phase ¼, mix 1; static mix 1 reference 21.06 %), 20.48,
  18.70, 15.34, 9.65, 1.57, then 0.00 % for windows 9–17 (the clamped
  negative half-cycle is pure dry; static mix 0 measures 0.000 %) —
  the DFT of the window sequence is dominated by bin 2 (2 Hz, 227.8
  vs 75.6 bin 4, 21.8 bin 6, ~0 bin 1/3). At base mix 0.5 with
  `lfo_mix` +1 the mix sweeps the full 0..1: THD plateaus at 21.06 %
  while clamped at mix 1 (windows 1–6), falls through 18.76, 13.81,
  6.59 % to 0.00 % at mix 0 (window 13, phase ¾), and climbs back —
  modulating both ways, dominant DFT bin again 2 Hz. `lfo_mix` −1 at
  base 0 swaps them (window 13 peaks at 21.02 %, window 3 is dry).
  EF → mix steady state (base mix 0, `ef_mix` +1, drive 12 dB, THD in
  the last 25 ms of 1 s) matches a static preset at mix = `ef_value`
  exactly at the printed precision: −6 dBFS settles at env 0.452,
  `ef_value`/mix_eff 0.885, THD 26.04 % vs static mix 0.885 26.04 %;
  −24 dBFS at env 0.057, mix_eff 0.585, THD 6.99 % vs static 6.99 % —
  louder is wetter. Negative `ef_mix` −1 at base mix 1 inverts it:
  −6 dBFS drops to mix_eff 0.115 (THD 3.64 % vs static 3.64 %) while
  −24 dBFS keeps mix_eff 0.415 (5.77 % vs 5.77 %), so the loud tone
  gets *less* wet signal. Step response (silence → −6 dBFS burst,
  attack 40 ms): the envelope reaches 63 % of settled at 54.1 ms (the
  same follower as the EF→drive bullet), the window-end mix_eff
  climbs 0.701 (+0 ms window) → 0.773 (+20) → 0.806 (+40) → 0.826
  (+60) → 0.846 (+100) → 0.861 (+180), and the 20 ms window THD
  climbs 16.29 % → 21.98 → 23.41 → 24.14 → 24.86 → 25.34 %; release
  (loud → −24 dBFS probe, release 150 ms) falls to 37 % at 134.9 ms
  settled-normalised (env 0.452 → 0.057, mix_eff 0.885 → 0.585), with
  window THD decaying 10.71 % (+0 ms) → 8.42 (+20) → 8.01 (+120) →
  7.66 (+220) → 7.01 % settled. Both sources summed clamp observably
  (square LFO plateaus, −12 dBFS, env settled at `ef_value` 0.785):
  base mix 0.8 with `lfo_mix` 1 + `ef_mix` 1 has a raw sum of 2.58 on
  the + plateau, clamped to mix 1 — window THD 21.06 % vs static mix 1
  21.06 % (peak 0.58, no overshoot) — and 0.585 on the − plateau
  (15.25 % vs static 0.585); base 0 with both amounts −1 stays clamped
  at dry on the + plateau (raw −1.78, THD 0.000 %) and lands on mix
  0.215 on the − plateau (7.11 % vs static). All four amounts together
  (+1 each, base mix 0.5) stay finite and bounded (peak 0.52) with the
  window THD oscillating 7.68..38.46 %. Chunk invariance with all four
  amounts on: 64-frame and 37-frame chunks vs one call, max diff
  exactly 0; the matrix also runs finite on every slope in lr and ms
  and in linear-phase mode (4-band peak 1.87). The smoothing check's
  live cases step 0.0390 instantly vs 0.0093 blended for `ef_mix`
  0 → 1 (ratio 0.24) and 0.1052 vs 0.0117 for `lfo_mix` 1 → 0 (0.11),
  both settling to the same level. With every amount at 0 (or an old
  preset without the keys) the path is bit-identical to the build before
  this feature existed (warm/full raw renders keep their sha256).
- **Mix** uses a fractional delay on the dry band matched to the oversampler's
  exact latency (47 / 54.5 / 58.25 samples at 2× / 4× / 8×), so dry+wet does
  not comb and the level is identical across oversampling factors.
- **Stereo mode** (`stereo = lr|ms`, CLI `--stereo lr|ms`, default `lr`):
  in `ms` mode each frame's stereo pair is transformed to
  `M = (L+R)/2`, `S = (L-R)/2`, the entire per-channel chain above —
  crossover tree at any slope, per-band shaper/tone/level/mix/dynamics/
  feedback, solo and output gain — runs on M as channel 0 and S as
  channel 1 exactly as it runs on L/R, and the processed pair is
  reconstructed as `L = M' + S'`, `R = M' − S'`. So saturation, dynamics
  and level act on the mid and the side independently (a hot centre can
  be driven harder than the sides, or tamed separately): for a clean
  (linear) preset ms and lr agree to float rounding, while through a
  saturating band they measurably differ (see Verification). The default
  `lr` path is bit-identical to the build before this mode existed, mono
  (`ch == 1`) ignores the setting, and the plugin/GUI metering keeps
  reporting the real L/R input and output. Switching lr↔ms live is a
  topology change (instant re-apply through `hs_apply_rt`, like slope:
  crossover and per-band states are dropped so no stale L/R history
  rings into the M/S tree) and settles onto the new mode's render.

Not yet (next stages): an envelope generator (EG) source for the
modulation matrix (the LFO/EF × drive/mix matrix above is in). Status: ~21 % of one core for 6 bands at 8× realtime on
this machine (halfband filtering dominates); dynamics on all 6 bands at 8×
measured 20.8 → 21.8 % — the `log10f`/`powf` in the detector is small next to
the halfband work.

## PipeWire chain (`hurusat.so`, `hurusat-ctl`)

The LADSPA plugin (`src/hurusat_ladspa.c`) is a stereo class `hurusat_sat`
(id 22001, MIT) with 2 audio in, 2 audio out and one `Bypass` control port.
Everything else rides the shared mmap file the window already uses:

- the window (or any writer) puts the full `HsPreset` in
  `$XDG_RUNTIME_DIR/hurusat-<uid>.shared` under `seq`;
- the plugin snapshots it at the top of every `run()` and calls `hs_apply()`
  when the sequence changed — so dragging a band, changing a style or
  crossover in the window while audio plays takes effect on the next block,
  with no PipeWire restart and no config rewrite;
- the plugin publishes in/out spectrum bins, levels, the frame counter and the
  `running` flag back into the same file, so the window's analyser shows the
  audio the chain actually processed. When no audio flows the last published
  meter stays stale (the same caveat as the standalone engine).

`hurusat-ctl on|off|use|unuse|retarget|bypass|latency|sources|sinks|input|output|status`: `on` writes
`~/.config/pipewire/pipewire.conf.d/90-hurusat-sink.conf` from
`hurusat --emit-conf`, restarts `pipewire`/`pipewire-pulse`/`wireplumber`
(reset-failed first + 2.1 s cadence floor, then verifies all three are active),
and routes the default sink through the `hurusat.sink` node; `off` removes the
config and restores the hardware sink. `HURUSAT_CTL_DRYRUN=1` tests the script
without touching the session. Plugin goes to `~/.local/lib/ladspa/hurusat.so`.

`bypass` routes audio straight to hardware with no restart (`use` routes
back); `latency 256`/`latency auto` pins/releases the graph quantum live.
The emitted chain requests `node.latency = "256/48000"` (~5.3 ms;
`$HURUSAT_LATENCY` frames, `0` disables). It is a **request, not a
guarantee**: the driver owns the quantum, so read back what actually
happened — `pw-top`'s QUANT column, or `keep quantum:<n>` in the daemon's
own debug log (`PIPEWIRE_DEBUG=4`), with audio flowing. A private-host A/B
logged `new quantum:1024->256` while the request was in place and no
quantum change at all with `HURUSAT_LATENCY=0`, but that graph is not the
live one, so the live quantum stays unmeasured here. That quantum is on
top of the plugin's own latency: with `linear_phase = on` the crossover
adds `hs_crossover_latency()` frames (e.g. 1420 samples / 29.6 ms for the
4-band 150/600/2500 Hz 24 dB/oct preset at 48 kHz, plus the oversampler
latency on wet bands) — the plugin exposes no latency port, so hosts
cannot compensate automatically and the emitted `node.latency` request
does not cover it.
`sources|sinks` list selectable devices; `input NAME` taps that source (mic
or sink monitor) through the saturator to the output sink instead of
presenting `hurusat.sink` (`input system` restores it; the default sink is
then left alone), and `output NAME` selects the playback sink. A name ending
in `.monitor` is a Pulse-layer source: the emitter targets the **sink
itself** and sets `stream.capture.sink = true` (the native Wayland/PipeWire
tap), because `<sink>.monitor` exists only inside `pipewire-pulse`. Names are
validated against the live device list — in a dry run too, since listing is
read-only — so a typo is refused before anything is written. Selecting a
device while the chain is **off** only records it (`output recorded: X
(enable the chain with: hurusat-ctl on)`): it does not install the config or
enable the chain. While `hurusat_sat` is a hururack slot the rack owns this
routing — `hurusat-ctl input|output|retarget` selections refuse (exit 1,
nothing written, no restart) and point at `hururack-ctl input|output`; bare
`input`/`output` reads and `status` are unaffected. Re-selecting the device already selected is a no-op
(`output already X (no restart)`). Input/output changes restart PipeWire to
apply; in source mode bypass mutes the processed output, and `off` leaves the
default sink alone because the chain never owned it in that mode.

When the chain is enabled, `hurusat-gui` is its editor: the preset edits apply
live and the spectrum is the chain's. The footer has a **chain: on/off** button
that runs `hurusat-ctl on|off` (async, status line reports the switch; PipeWire
restarts so audio drops ~2 s) and polls `hurusat-ctl status` every 3 s so it
follows changes made from a terminal. Next to it, a **bypass: on/off** button
while the chain is on (`hurusat-ctl bypass|use`, no restart), and footer
**in:/out:** pickers (from `hurusat-ctl sources|sinks`) for the input source
and output sink (applying one restarts the chain). While the saturator is a
slot in the hururack rack (`hururack --slot-of hurusat_sat` finds it), the
rack owns routing: the pickers and refresh are disabled and dimmed with a
`slot N — in/out follow the chain (routing is set in hururack)` hint, and
`hurusat-ctl input|output|retarget` refuse without touching state, config or
the session (use `hururack-ctl input|output`); bare reads still work. The
chain/bypass buttons then drive the rack's chain (`hururack-ctl`), as they do
in the sibling windows. While the chain is on, Play is refused:
the standalone preview engine (its own ffmpeg → paplay sink) would otherwise be
processed a second time by the chain.

## Window (`hurusat-gui`)

```bash
bin/gui-build                 # builds in the Qt image (host has no Qt6 -devel)
bin/gui-test                  # ctest + offscreen render smoke shot
make install-gui              # hurusat-gui -> ~/.local/bin, desktop entry + icon
hurusat-gui                   # window; source defaults to generated pink noise
hurusat-gui --source song.wav --play
```

- **Canvas** (`SatCanvas.qml`): live in (grey) / out (accent) spectrum from the
  audio thread, band regions tinted by style family, draggable crossover lines
  (drag = one undo step), click a region to select the band. Labels show band
  number + style.
- **Band panel**: style combo (12 styles with descriptions), knobs for drive,
  mix %, bass/mid/treble/presence, level; solo and remove.
- **Header**: preset popup (load/save `.sat`), undo/redo, + band (up to 6),
  modulation popup toggle, HQ buttons 1×/2×/4×/8×, output slider (−24..+12 dB).
- **Modulation popup** (`model ▾` sibling, Esc or the button closes it): the
  modulation matrix — global LFO shape (sine/tri/saw/square), LFO rate
  (0.05–20 Hz, log knob), EF attack/release (log knobs), and the selected
  band's four amounts — LFO → drive, EF → drive, LFO → mix, EF → mix —
  each −100..+100 % (the knob reads `0` at rest; double-click an amount
  knob, or the rate knob, to return it to 0 / 1 Hz). Click a band on the
  canvas to edit a different band. Every edit goes through the shared
  mmap and the undo history.
- **Footer**: chain on/off button (`hurusat-ctl`), play/stop, "open file…"
  (audio files decoded by ffmpeg, looped), source name, engine state, in/out
  levels, status line. Play is blocked while the PipeWire chain is enabled.
- **Audio thread** (`SatEngine`): reads a source block (ffmpeg pipe or generated
  pink noise), reads the preset from the shared mmap file (`hs_shared`), runs
  `hs_process`, publishes in/out spectrum + levels into the same file, and
  pipes f32 stereo to `paplay --raw --latency-msec=80` (default sink).
  `HURUSAT_PLAYER=null` runs the thread without an output device (tests);
  `HURUSAT_PLAYER=/path/script` replaces the writer (used for end-to-end checks).
- Live editing path: the window writes the preset to `$XDG_RUNTIME_DIR/hurusat-<uid>.shared`
  under a seqlock; the thread calls `hs_apply()` when the sequence changes.
  This is the same handoff a LADSPA plugin will use when the chain is added.

## Presets

`presets/*.sat`, plain text:

```
oversample = 4
slope = 24
stereo = lr
linear_phase = off
lfo_rate = 1.0
lfo_shape = sine
ef_attack_ms = 10.0
ef_release_ms = 150.0
output = 0.0
cross = 150 600 2500
band = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0
       style      drive mix bass mid treble pres level
       [feedback fb_freq dyn dyn_thresh dyn_att dyn_rel lfo ef lfo_mix ef_mix]  # optional tail
```

The ten optional tail fields default to `0 1200 0 -24 5 120 0 0 0 0` when omitted, so
older 8-field, 14-field, 15-field and 16-field lines keep loading with feedback, dynamics,
the LFO/EF drive amounts and the LFO/EF mix amounts off. `hs_preset_print` always writes
all 18 fields. The
`lfo_rate`/`lfo_shape` lines are optional too: files without them (or with
an unknown shape) load as 1.0 Hz sine, out-of-range rates clamp to
0.05–20 Hz, `hs_preset_print` always writes both lines, and the shared-file
schema is HSU9 (schema 8; HSU8 files migrate with `lfo_mix`/`ef_mix` at 0 —
their `linear_phase`, LFO and ef fields preserved). The `ef_attack_ms`/`ef_release_ms` lines are
optional likewise: files without them load as 10/150 ms, out-of-range times
clamp to 0.5–100 ms / 1–2000 ms, and `hs_preset_print` always writes both
lines. The `slope` line is optional
too: preset files without it load as 24 dB/oct, and invalid slopes clamp to 24.
The `stereo` line is optional likewise: files without it (or with an unknown
value) load as `lr`, and `hs_preset_print` always writes it. The
`linear_phase` line is optional too: files without it (or with any value
other than `on`) load as `off`, and `hs_preset_print` always writes it.

Bundled presets: `warm`, `crunch`, `full`, `growl`, `mangle`, `tape`, and
`pulse` — the modulation-matrix demo (LFO → mix on the low band, EF → drive
+ EF → mix on the mid band, LFO → drive on the top band; open the window's
modulation popup and click a band to see its amounts).

CLI overrides apply to band 0: `--style --drive --mix --tone b,m,t,p --level
--feedback --fb-freq --dynamics --dyn-thresh --dyn-att --dyn-rel --lfo --ef
--lfo-mix --ef-mix`,
plus `--bands N --cross f1,f2,.. --oversample N --slope 12|24|48
--stereo lr|ms --linear-phase on|off --lfo-rate HZ --lfo-shape sine|tri|saw|square
--ef-attack MS --ef-release MS --solo N --output dB`.

## Verification (`bin/sat-check`)

`tools/sat_harness` measures behaviour numerically and fails on violated bounds:

- 4-band crossover sum vs a bin-aligned multi-sine: max deviation 0.000 dB,
  RMS within 0.01 dB; solo band 0 lifts 97 Hz by +11.5 dB and rejects 999 Hz
  by −44 dB
- crossover slopes 12/24/48 dB/oct: 4-band and 6-band clean sums flat to
  0.000 dB max deviation (20 Hz–18 kHz, bound 0.05 dB) at every slope; LP
  −6.02 dB at fc (250 Hz) at every slope, stopband rolloff 10.7/23.6/48.2
  dB/oct (2fc–4fc) and 11.7/24.2/47.5 dB/oct (4fc–8fc); 48 dB/oct with
  6 bands at 36 dB drive stays finite (peak 1.73 in the harness), and a live
  `hs_apply_rt` slope switch (24→48→12) settles to unity gain with no NaNs
- linear-phase mode (`linear_phase = on`): 4-band (150/600/2500 Hz) and
  6-band (150/600/2500/7000/12000 Hz) clean sums flat to 0.000 dB max
  deviation (20 Hz–18 kHz, bound 0.05 dB) at 12/24/48 dB/oct — the
  complementary FIR pair makes the sum a pure delay by construction;
  solo-LP (fc 150/250/600/2500 Hz) measures −5.87…−5.96 / −5.92…−5.96 /
  −5.83…−5.96 dB at fc (12/24/48 dB/oct, bound −6.0 ± 0.3 dB) with rolloff
  10.6–10.7 and 11.7 dB/oct (12 dB/oct), 23.7 and 24.1 (24), 48.4–49.3 and
  46.4–50.8 (48) over 2fc–4fc / 4fc–8fc — within ±3 dB/oct of nominal at
  every fc; the solo-LP impulse response at fc 250 is symmetric about its
  centre tap (max asymmetry 0 at the printed precision); the clean band
  sum's impulse is a single impulse at T (residual 0 at 1e-3 amp) and its
  group delay (impulse-DFT, 201 log-spaced points 20 Hz–18 kHz) is
  constant at T to 0.00 samples of variation, vs 131.31 / 218.99 / 481.29
  samples for the min-phase tree at 12/24/48 dB/oct; vs min-phase the LP
  magnitude (fc 250, where the min-phase magnitude is ≥ −50 dB) differs by
  at most 0.51 / 0.17 / 0.88 dB (12/24/48); added latencies T at 48 kHz are
  1519/1420/1717 samples (31.65/29.58/35.77 ms, 4-band) and 1645/1546/1843
  (34.27/32.21/38.40 ms, 6-band) at 12/24/48 dB/oct, reported by
  `hs_crossover_latency()`; CPU (clean 6-band 48 dB/oct, oversample 1×):
  10 s of stereo in 0.73 s (realtime ×13.7, bound ×10); a live `hs_apply_rt`
  toggle off→on drops the FIR histories (impulse right after the switch
  peaks at exactly 100+T with ~0 residual), toggling back settles to
  −0.002 dB at 1 kHz with latency 0, and a crossover change in lin mode
  redesigns/resets the same way (peak at the new 100+T), all finite;
  clean `stereo = ms` equals lr to 8.9e-08, a saturating ms+LFO lin preset
  stays finite (peak 0.59), and chunk invariance holds exactly (37-frame
  chunks vs one call, max diff 0). The default `linear_phase = off` path
  is bit-identical to the pre-lin-phase build (all harness numbers above
  unchanged, warm/full raw renders keep their sha256)
- mid/side stereo (`stereo = ms`): clean 4-band ms output equals lr to
  2.2e-06 max (12/24/48 dB/oct; bound 1e-4 — the chain is linear, so M/S
  commutes); the decomposition test (L = A+B, R = A−B with A at 1 kHz and
  B at 2.5 kHz, through a 4-band tube_juicy preset at 12 dB drive) matches
  the lr engine fed (A, B) and recombined to 5.6e-06 max, proving the
  per-channel state runs on M/S unchanged; the same saturating signal
  differs ms vs lr by 0.466 max (rms diff −15.3 dB rel. lr); mono input
  keeps L == R and pure-side input keeps L == −R exactly through the
  saturator (0 mismatched frames), and the mono path (ch == 1) ignores
  ms bit-for-bit; a live `hs_apply_rt` switch lr→ms→lr settles to
  1.3e-06 of the never-switched lr render with no NaNs (switch steps
  0.45 / 0.25 vs the steady tone's own 0.104 adjacent step; the smoothing
  check's stereo case passes with identical instant/smoothed output).
  The default `stereo = lr` path is bit-identical to the pre-ms build
  (all harness numbers above unchanged, warm/full raw renders keep
  their sha256)
- oversampler impulse delay matches `hs_os_latency()` (0 / 47 / 54.5 / 58.25)
- dry/wet mix 0.5 level identical across 1×..8× within 0.2 dB
- THD per style at −12 dBFS, drive 12 dB (tube_clean 6.8 %, tube_juicy 21 %,
  amp_uk 26 %, rectify doubles the frequency, destroy 17 %…)
- drive auto-level within ±6.5 dB to 24 dB drive, ±16 dB at 36 dB
- mix = 0 returns the dry band (0.01 dB, < 0.05 % THD)
- tone controls give ~12 dB at their frequencies, DC blocker removes rectify's
  offset (−157 dBFS)
- aliasing on a 9 kHz tone through amp_uk at drive 24: residual −53 dB at 8×
  vs −10 dB at 1×
- extreme drive 36 dB, 6 bands, ±1.5 noise: all outputs finite, peak 2.7
- feedback (clean loop, impulse): rings at 1000→1004.9 Hz and 3000→3064.5 Hz
  for 90 % loop gain, decays, and at 95 % with 30 dB drive across 6 bands and
  every style stays finite (peak 2.98)
- dynamics: compressor slope 0.095 at R = 10.5 (= 1/R), gain −15.7 dB @ −12
  and −21.1 dB @ −6 dBFS above a −30 dBFS threshold; gate −0.5 attenuates
  −50 dBFS by its −18 dB range and leaves −6 dBFS at 0.00 dB; release recovery
  time 136 ms (50 ms) vs 550 ms (200 ms), ratio 4×; attack 1 ms vs 40 ms
  differs by 11.8 dB at 20–50 ms
- LFO → drive (band 0 `tube_juicy`, drive 12 dB, lfo +1, 1 kHz at −12 dBFS,
  THD measured in 25 ms windows over 1 s, see **Modulation**): sine 2 Hz
  window THD sequence 30.25, 33.48, 35.06, 35.52, 35.11, 33.64, 30.58,
  25.91, 21.24, 17.59, 14.21, 11.37, 9.60, 8.95, 9.40, 10.98, 13.70, 17.10,
  20.80, 25.45 (then repeats) — peak/trough 35.52/8.95 % = ×3.97, DFT of
  the window sequence dominated by bin 2 (2 Hz, 271.9 vs 10.4 bin 4, 4.0
  bin 6, ~0 bin 1/3); lfo −1 swaps peak (window 13) and trough (3); 4 Hz
  moves the dominant bin to 4 (266.5 vs 0.002 at bin 2, half the period).
  At known phases the measured window THD matches the static reference at
  the effective drive (sine phase ¼: 35.52 % vs static 24 dB 35.55 %;
  square plateaus 35.55 %/8.90 % vs static 24/0 dB 35.55 %/8.90 %, DFT
  bin6/bin2 0.311; tri phase ½: 35.11 % vs 35.55 %, and tri at phase ¼ is
  20.90 % vs sine's 35.52 %; saw phase ½: 20.99 % vs static 12 dB 21.06 %,
  saw climbs 11.10 % → 34.60 % then 23.63 % → 9.99 % across the wrap).
  Chunk-size invariance: 64-frame chunks and 37-frame chunks both match a
  single-call render with max diff 0, for square steps as well as sine.
  Explicit lfo 0 (any rate/shape) is
  bit-identical to no modulation; both stereo channels oscillate (quiet
  R at −24 dBFS: 21.00/2.40 % = ×8.74); at drive 36 with lfo ±1 (effective
  drive clamped 24–36 dB) the output stays finite (peak 0.32), and a
  4-band tri LFO runs finite on every slope in lr and ms (peak 2.12). The
  smoothing check's live lfo 1.0 → 0 case steps 0.057 instantly vs 0.0122
  blended (ratio 0.21) and settles to the same level. The default
  (all amounts 0 / old presets) path is bit-identical to the pre-LFO build
  (all harness numbers above unchanged, warm/full raw renders keep their
  sha256)
- envelope follower → drive (band 0 `tube_juicy`, drive 6 dB, `ef` +1, see
  **Envelope follower**): steady state at −12 dBFS measured THD 25.40 % vs
  static 15.6 dB (= base + 0.8·12) 25.65 % (ratio 0.99; settled `ef_value`
  0.785 vs theory 0.800); level dependence −6 dBFS THD 34.49 % vs static
  16.8 dB 34.65 % (×1.00, `ef_value` 0.885 vs 0.900) and −24 dBFS 9.84 % vs
  static 13.2 dB 10.01 % (×0.98, 0.585 vs 0.600) — louder drives harder;
  negative `ef` −1 at base 18 dB inverts (quiet −24 dBFS eff. 11.0 dB THD
  8.03 % vs static 10.8 dB 7.88 %; loud −6 dBFS eff. 7.4 dB 22.67 % vs
  static 7.2 dB 22.45 %). Step response (silence → −6 dBFS burst): attack
  40 ms envelope 63 % of settled at 54.1 ms (63 % of peak 91.0 ms;
  `ef_value` 63 % at 5.9 ms) with 20 ms THD windows 28.38 → 32.72 → 33.39
  → 33.72 → 34.02 → … → 34.29 % settled; attack 10 ms gives 16.1 ms
  (×3.37 for ×4 attack); release 150 ms (loud → −24 dBFS probe) falls to
  37 % at 115.6 ms (134.9 ms settled-normalised), THD 13.82 % → 9.87 %
  settled. LFO + EF at drive 24 (`lfo` 1 sine, `ef` 1, −6 dBFS) stays
  finite and clamped (peak 0.44). Chunk invariance with EF + LFO: 64-frame
  and 37-frame chunks vs one call both max diff exactly 0. EF runs finite
  (peak 2.05) on every slope × lr/ms × linear-phase/min-phase (4-band).
  Explicit `ef` 0 with any attack/release is bit-identical to the defaults.
  The smoothing check's live `ef` 0 → 1 case steps 0.0461 instantly vs
  0.0154 smoothed (ratio 0.33) and settles to the same level. The default
  (all amounts 0 / old presets) path is bit-identical to the pre-EF build
  (all harness numbers above unchanged, warm/full raw renders keep their
  sha256, and an LFO-only render against the previous build matches
  byte-for-byte)
- modulation matrix → mix (band 0 `tube_juicy`, drive 12 dB, 1 kHz, see
  **Modulation matrix**): LFO → mix at base 0 (`lfo_mix` +1, sine 2 Hz,
  −12 dBFS) window THD sequence 15.17, 18.59, 20.42, 21.02, 20.48, 18.70,
  15.34, 9.65, 1.57, then 0.00 % for windows 9–17 (clamped dry half-cycle;
  static mix 1 = 21.06 %, static mix 0 = 0.000 %), DFT dominated by bin 2
  (2 Hz, 227.8 vs 75.6 bin 4, ~0 bin 1/3); at base 0.5 the full 0..1 swing
  plateaus at 21.06 % clamped at mix 1 and returns to 0.00 % at mix 0;
  `lfo_mix` −1 swaps peak (window 13) and dry (window 3). EF → mix steady
  state (base 0, `ef_mix` +1) matches static mix = `ef_value` exactly at
  printed precision (−6 dBFS: mix_eff 0.885, THD 26.04 % vs static 26.04 %;
  −24: 0.585, 6.99 % vs 6.99 %); negative `ef_mix` at base 1 lowers the mix
  when loud (−6: mix_eff 0.115, THD 3.64 %; −24: 0.415, 5.77 %). Burst
  (attack 40 ms): envelope 63 % of settled at 54.1 ms, window-end mix_eff
  0.701 → 0.773 → 0.806 → 0.846 → 0.861 with THD 16.29 → 21.98 → 23.41 →
  24.86 → 25.34 %; release 150 ms falls to 37 % at 134.9 ms
  settled-normalised, THD 10.71 % → 7.01 % settled. Sum clamp (square
  plateaus): base 0.8 `lfo_mix`/`ef_mix` +1 clamps raw 2.58 to mix 1
  (21.06 % vs static mix 1, peak 0.58) and lands on 0.585 on the other
  plateau; base 0 with both −1 stays at dry on the + plateau (0.000 %).
  All four amounts together stay finite (peak 0.52, window THD
  7.68..38.46 %). Chunk invariance with all four on: 64- and 37-frame
  chunks vs one call both exactly 0. The matrix runs finite (peak 1.87)
  on every slope × lr/ms × linear-phase/min-phase (4-band). Explicit
  `lfo_mix`/`ef_mix` 0 with any rate/shape/ef times is bit-identical to
  the defaults. The smoothing check's live `ef_mix` 0 → 1 case steps
  0.0390 instantly vs 0.0093 smoothed (ratio 0.24) and its `lfo_mix`
  1 → 0 case 0.1052 vs 0.0117 (0.11), both settling to the same level.
  CLI `--lfo-mix`/`--ef-mix` appear in `--print-config` as the 17th/18th
  band fields (negative values ok, out-of-range clamps to ±1). The default
  (all amounts 0 / old presets) path is bit-identical to the pre-matrix
  build (all harness numbers above unchanged, warm/full raw renders keep
  their sha256)
- preset round-trip incl. all 6 feedback/dynamics fields, the per-band
  `lfo` 15th field, the per-band `ef` 16th field, the per-band
  `lfo_mix` 17th field and `ef_mix` 18th field (incl. negative values),
  `lfo_rate`/`lfo_shape`
  header keys (2.5 Hz saw), `ef_attack_ms`/`ef_release_ms` header keys
  (25/300 ms), `slope`
  (48 dB/oct), `stereo` (ms) and `linear_phase` (on; explicit off and
  unknown values parse as off, invalid values clamp to off), print writing
  18 band fields, and old 8-field / 14-field / 15-field / 16-field band lines /
  slope-less / stereo-less / linear_phase-less / lfo-less / ef-less files
  parse with feedback,
  dynamics, lfo, ef, lfo_mix and ef_mix off, slope 24, stereo lr, linear_phase off, 1.0 Hz
  sine and 10/150 ms ef times (invalid slope/stereo/lfo/ef/lfo_mix/ef_mix values clamp likewise)

CLI checks cover preset parsing, `--raw`, and an ffmpeg wav→wav round-trip.

Plugin/chain checks in the same script:

- `tools/hs_host_check` loads `hurusat.so` the way a LADSPA host does: 5 ports
  in order, output bit-identical to the standalone CLI on the same preset
  (0 differing samples), a live preset edit through the shared file steps the
  output by exactly −9.000 dB on the next block, bypass is sample-transparent,
  the shared meter publishes running/frames/levels/96 spectrum bins, a live
  `linear_phase = on` edit through the shared file delays an impulse by
  exactly the crossover latency (peak at 100 + 1420 samples for the
  150/600/2500 Hz 24 dB/oct clean preset, residual 0), and deactivate clears
  the running flag (19 checks)
- `bin/sat-check` also pins the emitted shapes: a `.monitor` input becomes
  `stream.capture.sink = true` + `target.object = <sink>` (never the
  Pulse-layer `<sink>.monitor` name), a mic keeps its plain target, and the
  default `system` mode still presents `hurusat.sink`
- `bin/chain-check` runs a private PipeWire daemon (own runtime dir, no session)
  with the `--emit-conf` output: every control accepted, `Bypass` mapped as
  control 0, audio ports 0/1 in and 2/3 out
- `bin/ctl-check` drives `hurusat-ctl` with `HURUSAT_CTL_DRYRUN=1` in a
  throwaway HOME: on/off/use/unuse/--no-restart/status/unknown option, config
  written with the target and chain name, `bypass`/`latency` without restart,
  device selection against a fake `pactl` (sources/sinks listing, source-mode
  capture target with no virtual sink, monitor→native tap, re-selecting the
  current input/output = no restart, unlisted names refused, a selection made
  while the chain is off only recorded, `off` in source mode not touching the
  default sink), live `pw-metadata` argv against a stub plus the new
  "pw-metadata not found (package pipewire-utils)" message when it is absent,
  and source-mode bypass resolving `hurusat.playback` through a stub
  `wpctl status -n` whose `inspect -n` is rejected
- `bin/gui-test` runs both Qt suites: the footer pickers bind `currentIndex`
  through a `Binding` object on `sat.inputIndex`/`outputIndex` (and re-sync
  after a JS write, which is what a ComboBox activation does), a selection
  missing from the list reads `<name> (not present)`, and a click during the
  3 s status poll is not dropped
