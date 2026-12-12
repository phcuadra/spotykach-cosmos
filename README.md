# Spotykach Cosmos — Drifting Memory, Stereo Reel & Giant Smear Station

A standalone alternative firmware for the [Synthux Academy Spotykach](https://synthux.academy/store/spotykach) combining SOMA Cosmos–style asynchronous drifting memory loops, **Giant Smearing Reverb (`Smear Mode`)**, William Basinski–style destructive magnetic tape disintegration, **Stereo Reel Mode** looping & window slicing, and an analog **BBD Stereo Chorus** across all three engine modes.

## Highlights

- **Three Per-Deck Engine Modes on the Physical 3-Way `Mod A/B` Switch** (click-free 40 ms crossfades):
  - **Stereo Reel Mode (`Mod A/B` Up):** Full-stereo variable-window tape looper sharing **Line 1's stereo SDRAM buffer**—slice, scrub, retrigger, varispeed, reverse, overdub, and disintegrate the exact loop you built in Cosmos.
  - **Cosmos Mode (`Mod A/B` Center):** Each deck owns **2 stereo circular SDRAM lines** (4 stereo lines total, up to 20 s each @ 48 kHz / 32-bit float) running at incommensurate prime-second / golden-ratio lengths.
  - **Smear Reverb Mode (`Mod A/B` Down):** Dedicated SOMA Cosmos–inspired **Giant Smearing Reverb**—quadratic `Pos`-gated 2-stage stereo prime allpass input diffuser + 4-line grand prime-second Hadamard FDN tank in SDRAM (up to 4.0 s/line) + per-line in-loop stereo prime allpass diffusers + **4 progressive golden/silver-ratio secondary stereo taps** that fade in over 5–14 s as notes dissolve into a cloud (ducking gently on fresh attacks), true **tape-tank varispeed (`0.25×`–`2.0×` + V/Oct)**, **`Alt + Pitch` tank damping**, reverse smear, and **~750 ms Melt-In** handoff that pours your outgoing Cosmos or Reel audio straight into the Smear cloud while preserving Line 1 & Line 2 intact for instant return.
- **Live Input OR WAV Compositions**: Record live audio into circulating memory (`Play` in Cosmos & Smear / `Alt + Play` in Reel) or load separate stereo WAV files from the SD card onto Deck A and Deck B (`Hold Tap + Play` → `Play` loads Line 1 + seeds coprime Line 2, or bursts into the Smear tank in Smear Mode; in Cosmos Mode, `Rev` or `Alt + Play` loads a second distinct WAV directly into Line 2).
- **Strictly Unitary `Blur` Matrix**: 2×2 Givens rotation per Cosmos deck, 4×4 unitary Givens-Hadamard mixing inside each Smear tank and across coupled Cosmos decks—norm-preserving at every knob angle so 100% feedback never blows up or dips.
- **Chaotic Stereo `Drift` & Modulated Shimmer**: Asynchronous LFOs modulated by a deterministic logistic-map chaotic oscillator (pitch-pure stereo panorama & Phantom bleed modulation from 0–75% `Glow`, with subtle Lexicon-style micro-tap shimmer above 75% across Cosmos, Reel, and Smear).
- **Four Destructive Disintegration / Grit Modes (`Grit + Tap`)** — *works in Cosmos, Reel, and Smear*:
  - **Strata** *(Cyan)* — Per-line natural pass-count oxide aging (shorter lines/tank modes crumble into dark fragments faster while longer lines/modes linger warmly underneath).
  - **Sync-Age** *(Mint)* — Wall-clock normalized decay across coprime lines / 4 Smear tank quadrants while independent spatial defect maps drift out of phase.
  - **Phantom Bleed** *(Violet)* — Buried pristine subsurface memory (Line 2 in Cosmos; Tank Lines 2–3 in Smear) stays hidden underground and only surfaces into the eroding foreground via `Blur × Chaotic Drift`.
  - **Tape Drive** *(Amber)* — Warm odd-symmetric tape saturation and subtle HF patina without deep dropouts.
- **Three Deck A ↔ Deck B Coupling Modes (Center Route Switch)** — *including Hybrid Reel/Cosmos/Smear*:
  - **Left — Independent Worlds**: Separate stereo Reel, Cosmos, or Smear decks blended by the **`Mixer`** crossfader.
  - **Center — Coupled 4-Line / Hybrid Bleed**:
    - *Cosmos + Cosmos:* Unified 4×4 unitary `Blur` matrix across A1, A2, B1, B2 (muting Deck B with `Alt + Play B` turns Deck B into a cross-deck Phantom donor!).
    - *Hybrid Reel → Cosmos:* The Reel deck feeds a smooth `Blur`-scaled bleed into the partner Cosmos deck's drifting cluster without altering the Reel's own loop.
    - *Hybrid Reel/Cosmos → Smear:* A Reel or Cosmos deck blooms smoothly into the partner Smear deck's input diffuser (scaled by the Smear deck's `Blur`).
  - **Right — Palimpsest (Oxide-Gate Cross-Deck VCA)**: Deck A's oxide shedding (in **Cosmos, Reel, or Smear Mode!**) opens smooth VCA windows into Deck B:
    - **`Mixer` slider Left (0% → 50%) — Active Flake-Gate**: Deck B swells in during Deck A's active oxide-shedding patches.
    - **`Mixer` slider Right (50% → 100%) — Cumulative Crater-Reveal**: Deck B permanently emerges wherever Deck A's oxide has worn away.
- **Three Shared `Flux` Output FX (`Flux + Tap`)** — *available in Cosmos, Reel, and Smear*:
  - **Giant Hall** *(Ice Blue)* — 4-stage nested stereo allpass + 4-line prime Hadamard FDN diffusion reverb.
  - **Bipolar Filter** *(Purple LPF / Green HPF)* — Click-free resonant LPF/HPF sculpting filter with smooth 4 ms noon crossfade.
  - **BBD Stereo Chorus** *(Warm Rose/Coral)* — Dual-tap analog Bucket-Brigade Device stereo chorus with anti-phase + quadrature LFOs, depth-linked BBD anti-aliasing warmth LPF, subtle cross-feedback, and 0–100% Chorus-to-Vibrato mix.
- **Click-Free Engine Hardening**: Immutable 5.3 ms SRAM snapshot crossfades on `Rev`, loop wraps, window jumps, retriggers, and length shrinks; 4 ms live crossfades on `Grit`, `Flux`, and coupling/route switches; 40 ms 3-way mode crossfades + 750 ms Smear Melt-In; and smooth mute-dwell SD WAV loading.
- **Live 32-LED Memory, Reel & Cloud Maps**: Real-time 32-LED rings composite tape/cloud energy, dark oxide craters with glowing rims, always-on shimmering oxide flaking sparks, mode-specific motion (dual comets in Cosmos; highlighted loop-window arc + slice ticks + white comet in Reel; Aqua/Ice diffused cloud + 4 soft orbital mist nodes in Smear), and Palimpsest reveal glow.

---

## Hardware Controls

| Control | Stereo Reel (`Mod` Up) | Cosmos (`Mod` Center) | Smear Reverb (`Mod` Down) | Alt / FX Modifier |
| :--- | :--- | :--- | :--- | :--- |
| **`Mod A/B`** *(3-way)* | **Up** = Stereo Reel (shares Line 1, 40 ms xfade) | **Center** = Cosmos (2-line drifting memory) | **Down** = Giant Smear (750 ms Melt-In from Reel/Cosmos) | — |
| **`Mix`** *(knob)* | Loop Feedback / Sustain (0–100%) | Feedback / Sustain (0–100%) | Reverb Decay / Infinite Sustain (0–100%) | `Alt + Mix` = Dry/Wet Mix · `Grit + Mix` = HF Wear & Crackle · `Flux + Mix` = Flux Mix |
| **`Size`** *(knob)* | **Loop Window Length** (40 ms → 100% tape) | Cluster Time Scale (preserves coprime ratio) | **Tank Size / Room Scale** (prime FDN lengths) | — |
| **`Pos`** *(knob)* | **Loop Start Position** (0–100% of tape) | Blur (Unitary Cross-Feedback / Phantom Bleed) | **Smear / Diffusion** (Input + In-Loop Allpass & Hadamard Mix) | `Grit + Pos` = Dropout Patch Size · `Flux + Pos` = Hall Damp / Filter Q / **Chorus Depth** |
| **`Pitch`** *(knob)* | Tape Varispeed (`0.25×` – `2.0×`, center = `1×`) | Deck Varispeed (`0.25×` – `2.0×`, center = `1×`) | **Tank Varispeed** (`0.25×` – `2.0×` + V/Oct) | `Alt + Pitch` = Line 2 Ratio (Cosmos) / **Tank Damping** (Smear) · `Grit + Pitch` = Erosion Rate · `Flux + Pitch` = Hall Decay / Filter Cutoff / **Chorus Rate** |
| **`Envelope` (`Env`)** | **Loop Window Fade** (0% = splice, CW = Hann up to 50%) | Bipolar `SUP \| COM` (CCW = Suppressor, CW = Upward Comp) | Bipolar `SUP \| COM` (CCW = Suppressor, CW = Upward Comp) | — |
| **`Cycle`** *(knob)* | Chaotic Drift Rate | Chaotic Drift Rate | Tank Modulation Rate | — |
| **`Glow`** *(knob)* | Drift Depth (0–75% pan, >75% micro-tap shimmer) | Drift Depth (0–75% pan/bleed, >75% shimmer) | Tank Modulation Depth (0–75% subtle, >75% deep chorus shimmer) | — |
| **`Mixer` slider** | Deck A ↔ Deck B Blend | Deck A ↔ Deck B Blend | Deck A ↔ Deck B Blend | In **Palimpsest**: Left = Flake-Gate, Right = Crater-Reveal |
| **`Play A/B`** | **Play / Stop** transport | Toggle smooth Input Record Gate (*Red* = rec) | Toggle smooth Input Record Gate (*Red* = rec) | Reel: `Alt + Play` = Overdub Record · Cosmos/Smear: `Alt + Play` = Mute/Unmute · All: `Hold Tap + Play` = SD WAV Loader |
| **`Rev A/B`** | Toggle click-free Reverse | Toggle click-free Reverse | Toggle click-free **Reverse Smear** | In Cosmos SD Loader: loads WAV into **Line 2** only |
| **`Seq A/B`** | **Retrigger** playhead to window start | Hold for Sculptural Erase | Hold for Sculptural Erase (carves out tank cloud) | `Alt + Seq` hold = **Full Smooth Clear** · In SD Loader: next / `Alt + Seq` prev tape |
| **`Grit A/B`** | Momentary Disintegration / Grit (erodes window) | Momentary Disintegration / Grit | Momentary Spatial-Modal Tank Disintegration | `Alt + Grit` = Latch · `Grit + Tap` = Cycle 4 modes |
| **`Flux A/B`** | Momentary Hall / Filter / BBD Chorus | Momentary Hall / Filter / BBD Chorus | Momentary Hall / Filter / BBD Chorus | `Alt + Flux` = Latch · `Flux + Tap` = Cycle **Hall → Filter → BBD Chorus** |
| **`Spot`** | Momentary Infinite Freeze | Momentary Infinite Freeze | Momentary Infinite Freeze | — |
| **`Mode A/B` Switch** | Shared tape length scale: `Short` / `Medium` / `Long` | Delay Scale: `Short` / `Medium` / `Long` | Tank Scale: `Short` (Chamber) / `Medium` (Cathedral) / `Long` (Abyss) | — |
| **Center Switch** | `Independent` (L) / `Hybrid Bleed` (C) / `Palimpsest` (R) | `Independent` (L) / `Coupled 4-Line` (C) / `Palimpsest` (R) | `Independent` (L) / `Hybrid Bleed` (C) / `Palimpsest` (R) | — |
| **Size/Pos CV Switch** | Up = Loop Length · Center = Both · Down = Loop Start | Up = Size · Center = Both · Down = Blur | Up = Tank Size · Center = Both · Down = Smear | — |
| **CV / Mod Outs** | Out A = Deck A Drift · Out B = Deck B Drift (or live Palimpsest VCA!) | Same | Same | — |

---

## Quick Start & Suggested Settings

### First 60 Seconds
1. **Set levels:** Set analog **`In`** and **`Out`** knobs to taste. *(Decks start at 100% feedback sustain and 65% wet / 35% dry. Hold **`Alt`** and turn **`Mix A` / `Mix B`** fully clockwise for 100% wet with zero dry pass-through.)*
2. **Record into drifting memory (Cosmos Mode — `Mod A` Center):** Tap **`Play A`** (LED turns **red**), play a chord or phrase, then tap **`Play A`** again (LED turns **amber**).
3. **Melt into Giant Smear Reverb (`Mod A` Down):** Flip **`Mod A` Down** — your playing Cosmos loop smoothly **melts over ~750 ms** into the 4-line Smear tank and dissolves into an endless atmospheric cloud! Turn **`Pos A`** (*Smear*) up for deeper diffusion, hold **`Alt + Pitch A`** to darken or brighten the tank, pitch the whole cavern down (`Pitch A` CCW) or flip **`Rev A`** for Reverse Smear. Flip **`Mod A` Center** anytime and your original Line 1 & Line 2 loops are still waiting intact!
4. **Slice it live in Stereo Reel Mode (`Mod A` Up):** Flip **`Mod A` Up** to crossfade onto Line 1's shared stereo buffer — turn **`Size A`** CCW for a tight loop slice, scrub **`Pos A`**, tap **`Seq A`** to retrigger rhythmically, or tap **`Alt + Play A`** to overdub inside the window.
5. **Disintegrate & chorus/wash:** Hold or latch **`Grit A`** (`Alt + Grit A`) to carve oxide dropouts and watch flaking sparks + dark craters form on the ring; hold or latch **`Flux A`** (`Alt + Flux A`) and cycle **`Flux + Tap`** through **Giant Hall** *(Ice Blue)*, **Bipolar Filter** *(Purple/Green)*, and **BBD Stereo Chorus** *(Warm Rose/Coral)*.

> **Soft Knob Catch-Up:** Because knobs share layers (`Alt`, `Grit`, `Flux`, and Reel / Cosmos / Smear), turning a knob that doesn't match the stored parameter shows a **red breathing arc** between the stored value and your knob position. Sweep through the stored value to pick it up smoothly.

### Reading the 32-LED Rings
- **Cosmos Mode (`Mod` Center):**
  - **Tape Ribbon:** **Amber** (Deck A) / **Indigo** (Deck B) showing live loop energy, punched with **pitch-black craters** where oxide has worn away.
  - **Always-On Oxide Flaking:** Subtle glints along the tape's weak oxide patches when idle; erupts into bright **Cyan / Mint / Violet** sparks with glowing crater rims when **`Grit`** is held or latched.
  - **Chasing Playheads:** **White** comet (Line 1) and **Magenta** (Deck A) / **Gold** (Deck B) comet (Line 2) with directional tails that flip when **`Rev`** is engaged.
- **Stereo Reel Mode (`Mod` Up):**
  - **Loop Window Arc:** The active slice `[Pos, Pos + Size)` lights at full brightness bounded by crisp **cyan-white edge ticks**, while the rest of the tape stays visible as a dim outline.
  - **Overdub & Transport:** Recording (`Alt + Play`) adds a **breathing red glow** inside the active window; stopping (`Play`) dims the ring while preserving your tape and window markers.
  - **Single White Comet:** Tracks the stereo reel playhead inside the window, with oxide craters and live **`Grit`** sparks composited directly onto the tape map.
- **Smear Reverb Mode (`Mod` Down):**
  - **Diffused Cloud Ribbon:** **Warm Aqua** (Deck A) / **Ice Indigo** (Deck B) ethereal glow reflecting the 4-line tank's 32-bin energy (with dark craters punched into whichever tank modes are eroding under **`Grit`**; in **Phantom Bleed**, the buried ghost tank half dims subtly beneath violet shimmer).
  - **Four Soft Orbital Mist Nodes:** Four wide, slow-drifting mist nodes orbit across the ring at the 4 prime tank line phases (reversing direction with **`Rev`**).

### Glossary
- **Melt-In Entry (`Cosmos/Reel → Smear`):** Flipping `Mod` Down crossfades output over 40 ms while pouring ~750 ms of cosine-tapered outgoing Cosmos or Reel audio straight into the Smear diffuser (running Cosmos/Reel read-only so Line 1 & Line 2 SDRAM buffers remain completely untouched if you flip back!).
- **Spatial-Modal Smear Disintegration (`Grit` in Smear Mode):** The 256-bin oxide health map is partitioned `4 × 64` across the 4 prime tank lines. In **Strata**, shorter resonant tank lines erode faster than longer lines, so bright early reflections crumble away first while deep slow resonances linger. In **Phantom Bleed**, Tank Lines 0–1 erode in the foreground while buried Tank Lines 2–3 stay pristine underground and bleed ghost washes back through `Blur × Drift`.
- **BBD Stereo Chorus (`Flux + Tap` → Warm Rose/Coral):** On-chip SRAM 1024-frame analog Bucket-Brigade Device stereo chorus with anti-phase primary + quadrature secondary LFOs, depth-linked anti-aliasing warmth LPF (11 kHz → 4.8 kHz), and subtle cross-feedback (`Flux + Pitch` = Rate, `Flux + Pos` = Depth/Warmth, `Flux + Mix` = 0–100% Chorus-to-Vibrato).
- **Stereo Reel Mode & Shared Buffer (`Mod A/B` Up):** Each deck's Stereo Reel engine reads and writes **Line 1's stereo SDRAM buffer** directly with a click-free 40 ms crossfade.
- **Hybrid Coupling (Center Route Switch):** Mix and match modes across Deck A and Deck B! In **Coupled** *(Center)*, `Reel → Cosmos`, `Reel → Smear`, and `Cosmos → Smear` smoothly bleed Deck A into Deck B (or vice-versa) scaled by the destination deck's `Blur`. In **Palimpsest** *(Right)*, a disintegrating Deck A in **any** mode opens live Oxide-Gate windows into Deck B.
- **Palimpsest — Active Flake-Gate vs. Cumulative Crater-Reveal (`Mixer` slider, Center Switch Right):**
  - **Active Flake-Gate (Left, `0–50%`):** Deck B swells in only during the moments Deck A is actively shedding oxide.
  - **Cumulative Crater-Reveal (Right, `50–100%`):** Deck B permanently emerges wherever Deck A has worn away into craters until healed by fresh recording.

### Suggested Patch Settings

#### 1. SOMA Cosmos Giant Smear Cloud (with BBD Chorus)
- **Mod A:** Down (*Smear*) · **Center Switch:** Left (*Independent*) · **Mode A:** Center (*Medium*) or Right (*Long*)
- **`Mix A`** *(Decay)*: `96–100%` · **`Alt + Mix A`** *(Dry/Wet)*: `85–100%`
- **`Pos A`** *(Smear)*: `70–85%` · **`Size A`**: `55%`
- **`Pitch A`**: noon (`1×`) or `0.5×` (-1 oct cavernous wash) · **`Alt + Pitch A`** *(Damping)*: `40–65%`
- **`Cycle A`**: `30%` · **`Glow A`**: `75–85%`
- **`Flux A`**: latched (`Alt + Flux A`) in **BBD Stereo Chorus** *(Warm Rose/Coral — cycle with `Flux + Tap`)* with **`Flux + Pitch`** (Rate) `35%`, **`Flux + Pos`** (Depth) `60%`, **`Flux + Mix`** `55%`
- **Play:** Arm **`Play A`**, play sparse notes or chords, disarm **`Play A`**, and let every transient dissolve into a wide, warm chorused cloud. Toggle **`Rev A`** anytime for silky Reverse Smear!

#### 2. Disintegrating Cathedral (Smear × Strata / Phantom Bleed)
- **Mod A:** Down (*Smear*) · **Center Switch:** Left (*Independent*) · **Mode A:** Right (*Long*)
- **`Mix A`**: `98–100%` · **`Pos A`** *(Smear)*: `65%` · **`Alt + Pitch A`** *(Damping)*: `70%`
- **`Envelope A`**: `65–75%` *(Upward Compressor lifts fading ghost tails)*
- **`Grit A`**: Latch **`Alt + Grit A`** in **Strata** *(Cyan)* or **Phantom Bleed** *(Violet)* with **`Grit + Pitch`** `55–70%`, **`Grit + Pos`** `50%`, **`Grit + Mix`** `55%`
- **Play:** Feed a chord (or flip `Mod A` Down from an existing Cosmos loop for instant Melt-In!) and listen as high-density reflections crumble into dark oxide gaps while the longest resonant tank modes—or the buried Phantom ghost tank—echo on underneath.

#### 3. Palimpsest Crater-Reveal (Two Hidden Worlds)
- **Center Switch:** Right (*Palimpsest*) · **`Mixer` slider**: ~`70%` to the Right *(Crater-Reveal bias)*
- **Deck A** *(Cosmos, Reel, or Smear)*: Record or load a bright harmonic loop (`Mix A` `96–100%`)
- **Deck B** *(Cosmos or Smear)*: Record or load a contrasting drone or melody (`Mix B` `98–100%`, `Flux B` Giant Hall or BBD Chorus latched)
- **Grit A:** Latch **`Alt + Grit A`** in **Strata** *(Cyan)* or **Sync-Age** *(Mint)* with **`Grit + Pitch`** around `60%`
- **Play:** As Deck A's oxide flakes away into black craters, the right fader LED glows violet and Deck B rises smoothly through the gaps.

#### 4. Hybrid Stereo Reel Slicer → Giant Smear Cavern
- **Mod A:** Up (*Stereo Reel*) · **Mod B:** Down (*Smear*) · **Center Switch:** Center (*Coupled / Hybrid Bleed*) · **`Mixer` slider:** Center (`50%`)
- **Deck A (Reel):** Load a stereo WAV or overdub a rhythmic phrase (`Alt + Play A`), dial **`Size A`** to `20–40%`, set **`Env A`** around `30%`, and scrub **`Pos A`** or tap **`Seq A`** to retrigger slices (`Rev A` to flip backward).
- **Deck B (Smear):** Set **`Mix B`** `96–100%`, **`Pos B`** (*Smear*) `75%`, **`Pitch B`** `0.5×` (one octave down), **`Alt + Pitch B`** *(Damping)* `50%`, and latch **`Flux B`** in **BBD Stereo Chorus** *(Warm Rose/Coral)*.
- **Play:** Every rhythmic slice and retrigger on Reel A blooms smoothly into Deck B's octave-down Smear cavern—or flip **`Mod A` Down** to melt Deck A itself into a second independent Smear world!

#### 5. SOMA Cosmos 4-Line Shimmer Halo
- **Mod A/B:** Center (*Cosmos*) · **Center Switch:** Center (*Coupled 4-Line*) · **Mode A/B:** Center (*Medium*) or Right (*Long*)
- **`Mix A/B`** *(Feedback)*: `95–100%` · **`Alt + Mix A/B`** *(Dry/Wet)*: `80–100%`
- **`Pos A/B`** *(Blur)*: `55–70%` · **`Pitch A/B`**: noon (`1×`) · **`Alt + Pitch A`**: fully CW (`+12 st` octave shimmer on Line 2)
- **`Cycle A/B`**: `35%` · **`Glow A/B`**: `80–90%` *(stereo pan + micro-tap shimmer)*
- **`Flux A`**: latched in **Giant Hall** *(Ice Blue)* with **`Flux + Pitch`** `75%`, **`Flux + Mix`** `55%`
- **Play:** Arm **`Play A`**, drop sparse notes in, disarm **`Play A`**, and let all 4 coprime lines weave into an evolving stereo halo.

---

## Building, Testing & Flashing

### 1. Run Host DSP Tests & Render WAV Demos
```bash
make test
```
Runs the 30 ASan/UBSan stability, click-free crossfade, and DSP verification tests (`tests/test_cosmos.cpp`) and renders stereo demos (`build/demo_strata.wav`, `build/demo_phantom_bleed.wav`, `build/demo_palimpsest_reveal.wav`, `build/demo_smear_disintegrate.wav`). Use `make test-fast` for a quick non-sanitized run.

### 2. Build ARM Firmware Binary
```bash
git submodule update --init --recursive
make -j8 libs
make -j8
```
Outputs `build/spotykach-cosmos.bin` and `build/spotykach-cosmos.elf`. *(Optional profiling builds: `make DIAG=1` for live USB-C DWT cycle telemetry, `make BENCH=1` for the 15-second automated worst-case hardware stress benchmark.)*

### 3. Flash to Spotykach
1. Connect Spotykach via the rear main-board USB-C port.
2. Hold the **Reset** button on the back for ~3 seconds until the bottom LEDs breathe white.
3. Run `make program-dfu`, or flash directly with `dfu-util` (or WebDFU):
```bash
dfu-util -a 0 -s 0x90040000:leave -D build/spotykach-cosmos.bin -d ,0483:df11
```
