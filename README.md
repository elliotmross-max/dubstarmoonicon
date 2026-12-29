# DubStarMooniCon

A two-oscillator subharmonic voice for Ableton Move, as a
[Schwung](https://github.com/charlesvestal/schwung) sound generator.

**Status: working.** Builds for the Move, installs from the module tarball, and
plays on hardware.

**The manual: [PDF](docs/DubStarMooniCon-manual.pdf)** — what it is, the tap
ratios, the envelope, and five minutes to get started.

---

## What it is

Two oscillators, each with two subharmonic taps that divide its pitch:

```
                 ┌───────── core (÷1) ─────────┐
   note pitch ──►│                             ├──► mixer ──┐
                 ├──── tap 1 (÷N) ─────────────┤            │
                 └──── tap 2 (÷M) ─────────────┘            ├──► filter ──► VCA ──► out
                                                            │
                 ┌───────── core (÷1) ─────────┐            │
   note pitch ──►│                             ├──► mixer ──┘
                 ├──── tap 1 (÷N) ─────────────┤
                 └──── tap 2 (÷M) ─────────────┘
```

**The first oscillator is polyphonic** — four voices, each with its own
oscillator, divide chain and envelope, so chords ring and lifting one finger
releases that note alone. **The second is monophonic** and follows the lowest
key held, which keeps the low end solid under whatever the first is playing.

Each tap runs one cycle for every N cycles of the core, so it sits *below* the
note and stays phase-locked to it. That is what makes a divider chain sound
like one instrument rather than three oscillators that happen to be in tune.

**Aftertouch** lengthens the release: press harder before lifting a pad and the
tail can be up to four times as long.

**There is no tuning.** Every pitch control is a stepped selector — waveform,
octave, and the two tap divisions — so there is nothing to set by ear on a
device with no keyboard display.

## Installing on Move

Install with Schwung Manager (`http://move.local:7700`), or from the release
tarball:

```bash
scp dubstarmoonicon-module.tar.gz ableton@move.local:/data/UserData/
ssh ableton@move.local 'tar -xzf /data/UserData/dubstarmoonicon-module.tar.gz \
  -C /data/UserData/schwung/modules/sound_generators/'
```

The tarball's top level is `dubstarmoonicon/`. Extract it into the folder
**above** the module folder, not into the module folder itself.

Reboot the Move, then add DubStarMooniCon to a Signal Chain slot.

## First five minutes

1. Play pads. The first oscillator spreads across four voices; the second sits
   underneath, monophonic.
2. Turn **Sub 1 Level** up on the Osc 1 page to hear the divided tap an octave
   and a fifth below the core.
3. Set the two **Sub Ratio** selectors on Osc 1 to different divisions — 1:3 and
   1:2, say — and the tap pair becomes a chord against the core.
4. **Env Amount** starts at Off, so the filter is still. Raise it on the Filter
   page and the cutoff moves with each note.

## Pages

| Page | Knobs 1–8 |
|---|---|
| **root** | Cutoff · Resonance · VCO 1 · Sub 1 · Sub 2 · VCO 2 · Sustain · Volume |
| **Osc 1** | Wave · Sub 1 Ratio · Sub 2 Ratio · Octave · VCO 1 Level · Sub 1 Level · Sub 2 Level |
| **Osc 2** | the same seven, for VCO 2 |
| **Envelope** | Attack · Decay · Sustain · Release (with Level and Stage readouts) |
| **Filter** | Cutoff · Resonance · Mode · Env Amount · Attack · Decay · Sustain · Release |
| **Tune** | VCO 1 Octave · VCO 2 Octave · Volume · Cutoff |

Root declares its own knobs: root is where the instrument is played from, not a
menu.

## Browser panel

With the module in a slot, open Schwung Manager (`http://move.local:7700`) →
Remote UI. The panel lays the 23 controls out over five pages (Trig, Src,
Amp, Fltr, Out), eight encoders at a time, with the oscillator waves, tap
ratios, envelope and filter drawn on screen.

## Parameters

23 controls and five read-only readouts. Every pitch control is a **stepped
selector**; there is no Hz anywhere in the UI. `get_param("state")` returns all
23 as JSON, which is how Schwung saves a slot and a preset.

Subharmonic taps use 3-limit ratios only — 1:2, 1:3, 1:4, 1:6, 1:8, 1:9, 1:12 —
so every division stays in tune with the core and with the other tap.

## Files

```
src/suborg.h                    engine API and types; no host types
src/suborg.c                    the engine: oscillators, taps, filter, render
src/suborg_meta.h               chain_params and ui_hierarchy, as JSON strings
src/schwung_dubstarmoonicon.c   the plugin wrapper
src/host_sim.c                  off-device engine and plugin test
web_ui.html, remote-ui.*        the browser panel and its layout
tests/                          panel layout check
module.json                     the manifest
vendor/schwung/plugin_api_v1.h  Schwung's header, vendored
scripts/{build,install,test}.sh build, deploy, verify
docs/DubStarMooniCon-manual.pdf the manual
```

## Build and test

Needs a C compiler and Python 3. No Schwung checkout, no Docker, no device:

```bash
bash scripts/test.sh
```

That compiles the engine plus the plugin wrapper and checks what a player
would hear, through the plugin's own entry points: both oscillators, every tap
ratio, chords and note-offs, aftertouch, the filter, waveforms and aliasing,
saved state, and a long run of random notes and knob moves. It then checks the
browser panel against the module's parameter list.

To build for the Move and deploy:

```bash
bash scripts/build.sh                 # cross-compile dsp.so in Docker
DEVICE=ableton@move.local bash scripts/install.sh
```

## Design notes

### `plugin_api_v2_t` is closed and the wrapper does not restate it

It includes the host's header, uses designated initializers (so a missing field
stays NULL rather than shifting every pointer after it), and carries a
`_Static_assert` on the field order. Appending to that struct from a module is
what boot-looped a device via header drift.

### No worker thread

`create_instance` builds the engine itself: a `calloc`, a 1025 point sine table
and a few `pow()` calls, about 10 µs on a desktop with nothing that can block.
An earlier version handed this to a worker thread, so a saved sound restored
right after loading could be overwritten when the worker finished.

### A sound generator's `ui_hierarchy` is read only from the plugin

A hierarchy declared in `module.json` is silently ignored.

### The package has one folder

The tarball holds a `dubstarmoonicon/` folder, so it extracts into
`modules/sound_generators/`, one level above the module's own folder.

### The filter

A trapezoidal state-variable filter: stable at every setting, and the Cutoff
knob reads true from 30 Hz to 15 kHz. The default moved from 0.75 to 0.85
(6 kHz) so a new instance sounds about as bright as before.

## Removed features

**Polyrhythmic step sequencers.** Removed before release, not for lack of
function but because the instrument reads better without them: the voice is the
instrument, and the sequencers made it a different one.

**A lattice quantise mode.** Its table was correct and its purity was tested,
but it went with the sequencers — with nothing generating pitch from scale
degrees, a quantise mode has nothing to quantise.

## Credits and licensing

Original code, MIT. No third-party source is copied. Schwung's plugin API header
is MIT, © Charles Vestal and contributors, and is vendored verbatim in
`vendor/schwung/`.

Thanks to [Schwung](https://github.com/charlesvestal/schwung) for the module
platform and its documentation, and to
[Model-72](https://github.com/sd88me/schwung-model72) and
[setBfree for Schwung](https://github.com/pdubucq/schwung-setbfree) for the
module layout conventions followed here.
