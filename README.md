# hurusat — multiband saturation, first cut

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
split (Linkwitz-Riley tree, phase-aligned with split-sum allpasses)
  -> per band: (+ feedback) -> drive gain -> oversampled waveshaper (halfband 95/31-tap)
     -> DC blocker (20 Hz) -> tone stack (bass/mid/treble/presence biquads)
     -> level -> dry/wet mix -> dynamics gain (detector on the band input)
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
  Linear phase is not implemented yet.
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

Not yet (next stages): linear-phase options, modulation
(LFO/EG/EF/matrix). Status: ~21 % of one core for 6 bands at 8× realtime on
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
live one, so the live quantum stays unmeasured here.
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
  HQ buttons 1×/2×/4×/8×, output slider (−24..+12 dB).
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
output = 0.0
cross = 150 600 2500
band = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0
       style      drive mix bass mid treble pres level
       [feedback fb_freq dyn dyn_thresh dyn_att dyn_rel]   # optional tail
```

The six optional tail fields default to `0 1200 0 -24 5 120` when omitted, so
older 8-field lines keep loading with feedback and dynamics off.
`hs_preset_print` always writes all 14 fields. The `slope` line is optional
too: preset files without it load as 24 dB/oct, and invalid slopes clamp to 24.
The `stereo` line is optional likewise: files without it (or with an unknown
value) load as `lr`, `hs_preset_print` always writes it, and the shared-file
schema is HSU5 (schema 4; HSU4 files migrate with `stereo = lr`).

CLI overrides apply to band 0: `--style --drive --mix --tone b,m,t,p --level
--feedback --fb-freq --dynamics --dyn-thresh --dyn-att --dyn-rel`,
plus `--bands N --cross f1,f2,.. --oversample N --slope 12|24|48
--stereo lr|ms --solo N --output dB`.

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
- preset round-trip incl. all 6 feedback/dynamics fields, `slope`
  (48 dB/oct) and `stereo` (ms), and old 8-field band lines /
  slope-less / stereo-less files parse with feedback and dynamics off,
  slope 24 and stereo lr (invalid slope/stereo values clamp likewise)

CLI checks cover preset parsing, `--raw`, and an ffmpeg wav→wav round-trip.

Plugin/chain checks in the same script:

- `tools/hs_host_check` loads `hurusat.so` the way a LADSPA host does: 5 ports
  in order, output bit-identical to the standalone CLI on the same preset
  (0 differing samples), a live preset edit through the shared file steps the
  output by exactly −9.000 dB on the next block, bypass is sample-transparent,
  the shared meter publishes running/frames/levels/96 spectrum bins, and
  deactivate clears the running flag (15 checks)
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
