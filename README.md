# hurusat — multiband saturation, first cut

A standalone multiband saturator in the spirit of FabFilter Saturn 2's core
engine: up to 6 bands split with Linkwitz-Riley crossovers, per-band distortion
style, drive, mix, tone and level, with selectable oversampling (1–8×).
Pure C core + CLI + a Qt6/QML window that plays audio through the DSP live.
No LADSPA plugin / PipeWire chain yet.

```
make
./hurusat --list-models
./hurusat --preset warm in.wav out.wav
./hurusat --raw --rate 48000 --style amp_uk --drive 18 --bands 3 \
          --cross 400,3500 --tone 2,0,2,3 < in.raw > out.raw
./hurusat --print-config --preset crunch
bash bin/sat-check          # numeric verification (see below)
make install                # hurusat -> ~/.local/bin, presets -> ~/.config/hurusat
```

## What it does

Signal path per channel, frame-major:

```
split (LR4 tree, phase-aligned with LR4 allpasses)
  -> per band: drive gain -> oversampled waveshaper (halfband 95/31-tap)
     -> DC blocker (20 Hz) -> tone stack (bass/mid/treble/presence biquads)
     -> level -> dry/wet mix
  -> sum -> output gain
```

- **Crossover**: Linkwitz-Riley 4th order (24 dB/oct), up to 6 bands. The split
  tree is combined with the allpass identity `LP4 + HP4 = AP` (one 2nd-order
  allpass, Q = 1/√2) on every shallower band, so the band sum is
  magnitude-flat (< 0.01 dB measured) instead of the 1–2 dB tree ripple of a
  naive LR tree. 6/12/48 dB slopes and linear phase are not implemented yet.
- **Styles** (12): `clean` (identity), `tube_clean`, `tube_juicy`, `tape_warm`,
  `tape_extreme`, `amp_us`, `amp_uk`, `trans_subtle`, `trans_warm`,
  `foldback`, `rectify`, `destroy` (bit crush + sample-rate reduction). Clean-room
  approximations; each normalized by its small-signal slope with a
  per-style makeup exponent so drive stays roughly level.
- **Oversampling**: per band, polyphase halfband cascade. The stage touching the
  base rate uses a 95-tap Blackman halfband (flat to 22 kHz, −78 dB at 27 kHz);
  outer stages use 31 taps. `oversample = 1|2|4|8` (default 4).
- **Mix** uses a fractional delay on the dry band matched to the oversampler's
  exact latency (47 / 54.5 / 58.25 samples at 2× / 4× / 8×), so dry+wet does
  not comb and the level is identical across oversampling factors.

Not yet (next stages): per-band feedback, per-band dynamics, mid/side,
slope and linear-phase options, modulation (LFO/EG/EF/matrix), GUI, LADSPA /
PipeWire chain. Status: ~20 % of one core for 6 bands at 8× realtime on this
machine (mostly halfband filtering); 4× is roughly half that.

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
- **Footer**: play/stop, "open file…" (audio files decoded by ffmpeg, looped),
  source name, engine state, in/out levels, status line.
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
output = 0.0
cross = 150 600 2500
band = tube_clean 5.0 0.75 1.5 0.0 1.0 0.0 -1.0
       style      drive mix bass mid treble pres level
```

CLI overrides apply to band 0: `--style --drive --mix --tone b,m,t,p --level`,
plus `--bands N --cross f1,f2,.. --oversample N --solo N --output dB`.

## Verification (`bin/sat-check`)

`tools/sat_harness` measures behaviour numerically and fails on violated bounds:

- 4-band crossover sum vs a bin-aligned multi-sine: max deviation 0.000 dB,
  RMS within 0.01 dB; solo band 0 lifts 97 Hz by +11.5 dB and rejects 999 Hz
  by −44 dB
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

CLI checks cover preset parsing, `--raw`, and an ffmpeg wav→wav round-trip.
