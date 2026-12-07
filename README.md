# Spotykach Cosmos — Drifting Memory & Stereo Reel Station

A standalone alternative firmware for the [Synthux Academy Spotykach](https://synthux.academy/store/spotykach) combining SOMA Cosmos–style asynchronous drifting memory loops, William Basinski–style destructive magnetic tape disintegration, and per-deck **Stereo Reel Mode** looping & window slicing over the same shared stereo SDRAM tape.

## Highlights

- **Two Independent Stereo Worlds (Deck A & Deck B) — Each Switchable Between Cosmos & Stereo Reel Mode**:
  - **Cosmos Mode (`Mod A/B` Down):** Each deck owns **2 stereo circular SDRAM lines** (4 stereo lines total, up to 20 s each @ 48 kHz / 32-bit float) running at incommensurate prime-second / golden-ratio lengths.
  - **Stereo Reel Mode (`Mod A/B` Up):** Flip either deck's **`Mod`** switch at any time for a click-free **40 ms crossfade** into a full-stereo variable-window tape looper sharing **Line 1's stereo SDRAM buffer**—slice, scrub, retrigger, varispeed, reverse, overdub, and disintegrate the exact loop you just built in Cosmos (or flip back to Cosmos to let your sliced reel dissolve into drifting memory!).
- **Live Input OR Dual-WAV Compositions**: Record live audio into circulating memory (`Play` in Cosmos / `Alt + Play` in Reel) or load separate stereo WAV files from the SD card onto Deck A and Deck B (`Hold Tap + Play` → `Play` loads Line 1 and auto-seeds coprime Line 2; in Cosmos Mode, `Rev` or `Alt + Play` loads a second distinct WAV directly into Line 2).
- **Strictly Unitary `Blur` Matrix**: 2×2 Givens rotation per deck and 4×4 Givens-Hadamard butterfly when coupled—norm-preserving at every knob angle so 100% feedback never blows up or dips.
- **Chaotic Stereo `Drift`**: Asynchronous LFOs modulated by a deterministic logistic-map chaotic oscillator (pitch-pure stereo panorama & Phantom bleed modulation from 0–75% `Glow`, with subtle Lexicon-style micro-tap shimmer above 75% in both Cosmos and Reel modes).
- **Four Destructive Disintegration / Grit Modes (`Grit + Tap`)**:
  - **Strata** *(Cyan)* — Per-line natural pass-count oxide aging (shorter lines crumble into dark fragments while longer lines stay warm and intact).
  - **Sync-Age** *(Mint)* — Wall-clock normalized decay across coprime lines while independent spatial defect maps drift out of phase.
  - **Phantom Bleed** *(Violet)* — Line 2 is muted from direct output and only surfaces inside Line 1 via `Blur × Chaotic Drift`, where emerging ghosts imprint and disintegrate.
  - **Tape Drive** *(Amber)* — Warm odd-symmetric tape saturation and subtle HF patina without deep dropouts.
- **Three Deck A ↔ Deck B Coupling Modes (Center Route Switch)** — *including Hybrid Reel + Cosmos*:
  - **Left — Independent Worlds**: Separate stereo Cosmos or Reel decks blended by the **`Mixer`** crossfader.
  - **Center — Coupled 4-Line Cosmos / Hybrid Bleed**:
    - *Cosmos + Cosmos:* Unified 4×4 unitary `Blur` matrix across A1, A2, B1, B2 (muting Deck B with `Alt + Play B` turns Deck B into a cross-deck Phantom donor!).
    - *Hybrid Reel + Cosmos:* The Reel deck feeds a smooth `Blur`-scaled bleed into the partner Cosmos deck's drifting cluster without altering the Reel's own loop.
  - **Right — Palimpsest (Oxide-Gate Cross-Deck VCA)**: Deck A's oxide shedding (in **either** Cosmos or Stereo Reel Mode!) opens smooth VCA windows into Deck B:
    - **`Mixer` slider Left (0% → 50%) — Active Flake-Gate**: Deck B swells in during Deck A's active oxide-shedding patches.
    - **`Mixer` slider Right (50% → 100%) — Cumulative Crater-Reveal**: Deck B permanently emerges wherever Deck A's oxide has worn away.
- **Cosmos `Flux` Output FX (`Flux + Tap`)**: Giant Hall diffusion reverb (4-stage nested stereo allpass + 4-line prime Hadamard FDN) & click-free bipolar HPF/LPF sculpting filter (smooth 4 ms LPF ↔ HPF noon crossfade).
- **Click-Free Engine Hardening**: Immutable 5.3 ms SRAM snapshot crossfades on `Rev`, loop wraps, window jumps, retriggers, and length shrinks; 4 ms live crossfades on `Grit`, `Flux`, and coupling/route switches; and smooth mute-dwell SD WAV loading.
- **Live 32-LED Memory & Reel Maps**: Both 32-LED rings composite real-time tape energy, dark oxide craters with glowing rims, always-on shimmering oxide flaking sparks, chasing playhead comets (dual comets in Cosmos; highlighted loop-window arc + cyan-white slice ticks + single white comet in Reel Mode), and Palimpsest reveal glow.

---

## Hardware Controls

| Control | Cosmos Mode (`Mod` Down) | Stereo Reel Mode (`Mod` Up) | Alt / FX Modifier |
| :--- | :--- | :--- | :--- |
| **`Mod A/B`** *(toggle)* | **Down** = Cosmos (2-line drifting memory) | **Up** = Stereo Reel (shares Line 1 buffer, 40 ms xfade) | — |
| **`Mix`** *(knob)* | Feedback / Sustain (0–100%) | Loop Feedback / Sustain (0–100%) | `Alt + Mix` = Dry/Wet Mix · `Grit + Mix` = HF Wear & Crackle · `Flux + Mix` = Flux Mix |
| **`Size`** *(knob)* | Cluster Time Scale (preserves coprime ratio) | **Loop Window Length** (40 ms → 100% tape) | — |
| **`Pos`** *(knob)* | Blur (Unitary Cross-Feedback / Phantom Bleed) | **Loop Start Position** (0–100% of tape) | `Grit + Pos` = Dropout Patch Size · `Flux + Pos` = Hall Damping / Filter Q |
| **`Pitch`** *(knob)* | Deck Varispeed (`0.25x` – `2.0x`, center = `1x`) | Tape Varispeed (`0.25x` – `2.0x`, center = `1x`) | `Alt + Pitch` = Line 2 Interval (`-12, -7, 0, +7, +12` st, Cosmos) · `Grit + Pitch` = Erosion Rate · `Flux + Pitch` = Hall Decay / Filter Cutoff |
| **`Envelope` (`Env`)** | Bipolar `SUP \| COM` (CCW = Suppressor, CW = Upward Compressor) | **Loop Window Fade** (0% = hard splice, CW = smooth Hann edge fade up to 50%) | — |
| **`Cycle`** *(knob)* | Chaotic Drift Rate | Chaotic Drift Rate | — |
| **`Glow`** *(knob)* | Chaotic Drift Depth (0–75% pan/bleed, >75% micro-tap shimmer) | Chaotic Drift Depth (0–75% stereo pan, >75% micro-tap shimmer) | — |
| **`Mixer` slider** | Deck A ↔ Deck B Blend (Left = A, Right = B) | Deck A ↔ Deck B Blend (Left = A, Right = B) | In **Palimpsest**: Left = Flake-Gate, Right = Crater-Reveal |
| **`Play A/B`** | Toggle smooth Input Record Gate (*Red* = rec, *Amber/Indigo* = play) | **Play / Stop** transport (*Amber/Indigo* = play, dim breathing = stopped) | Cosmos: `Alt + Play` = Mute/Unmute · Reel: `Alt + Play` = **Arm/Disarm Overdub Record** (*Red*) · Both: `Hold Tap + Play` = SD WAV Loader |
| **`Rev A/B`** | Toggle click-free Reverse | Toggle click-free Reverse | In Cosmos SD Loader: loads WAV into **Line 2** only |
| **`Seq A/B`** | Hold for Sculptural Erase | **Retrigger** playhead to window start (also resumes playback if stopped) | `Alt + Seq` hold = **Full Smooth Clear** (works even while Reel is stopped!) · In SD Loader: next / `Alt + Seq` prev tape |
| **`Grit A/B`** | Momentary Disintegration / Grit | Momentary Disintegration / Grit (erodes active window) | `Alt + Grit` = Latch · `Grit + Tap` = Cycle mode |
| **`Flux A/B`** | Momentary Giant Hall / Filter | Momentary Giant Hall / Filter | `Alt + Flux` = Latch · `Flux + Tap` = Cycle mode |
| **`Spot`** | Momentary Infinite Freeze (holds 100% FB & pauses wear) | Momentary Infinite Freeze (holds 100% FB & pauses wear) | — |
| **`Mode A/B` Switch** | Delay Scale: `Short` / `Medium` / `Long` | Underlying shared tape length scale: `Short` / `Medium` / `Long` | — |
| **Center Switch** | `Independent` (L) / `Coupled 4-Line` (C) / `Palimpsest` (R) | `Independent` (L) / `Hybrid Bleed` (C) / `Palimpsest` (R) | — |
| **Size/Pos CV Switch** | Up = Size · Center = Both · Down = Blur | Up = Loop Length · Center = Both · Down = Loop Start | — |
| **CV / Mod Outs** | Out A = Deck A Chaotic Drift · Out B = Deck B Drift (or live Palimpsest VCA!) | Same | — |

---

## Quick Start & Suggested Settings

### First 60 Seconds
1. **Set levels:** Set analog **`In`** and **`Out`** knobs to taste. *(Decks start at 100% feedback sustain and 65% wet / 35% dry. Hold **`Alt`** and turn **`Mix A` / `Mix B`** fully clockwise for 100% wet with zero dry pass-through.)*
2. **Record into drifting memory (Cosmos Mode — `Mod A` Down):** Tap **`Play A`** (LED turns **red**), play a chord or phrase, then tap **`Play A`** again (LED turns **amber**).
3. **Smear & animate:** **`Mix A`** (*Feedback*) defaults to `100%` infinite sustain (dial back for gradual fadeout); turn **`Pos A`** (*Blur*) up to weave Line 1 and Line 2 together, and sweep **`Glow A`** (*Drift Depth*) past 50% (above 75% adds smooth micro-tap shimmer).
4. **Slice it live in Stereo Reel Mode:** Flip **`Mod A` Up** — audio crossfades seamlessly over 40 ms onto the exact same stereo buffer! Turn **`Size A`** CCW to narrow a loop window, sweep **`Pos A`** to scrub through your recording, tap **`Seq A`** to retrigger rhythmically, tap **`Alt + Play A`** to overdub inside the window, or turn **`Env A`** up for pillowy windowed swells. Flip **`Mod A` Down** anytime to release it back into Cosmos drift.
5. **Disintegrate & wash:** Hold or latch **`Grit A`** (`Alt + Grit A`) to carve oxide dropouts and watch bright flaking sparks + dark craters form on the ring; hold or latch **`Flux A`** (`Alt + Flux A`) for Giant Hall reverb or bipolar Filter (`Flux + Tap` to switch). When a loop erodes to silence, arming recording automatically loads a fresh tape oxide map for your next take.

> **Soft Knob Catch-Up:** Because knobs share layers (`Alt`, `Grit`, `Flux`, and Cosmos vs. Reel), turning a knob that doesn't match the stored parameter shows a **red breathing arc** between the stored value and your knob position. Sweep through the stored value to pick it up smoothly.

### Reading the 32-LED Rings
- **Cosmos Mode (`Mod` Down):**
  - **Tape Ribbon:** **Amber** (Deck A) / **Indigo** (Deck B) showing live loop energy, punched with **pitch-black craters** where oxide has worn away.
  - **Always-On Oxide Flaking:** Subtle glints along the tape's weak oxide patches when idle; erupts into bright **Cyan / Mint / Violet** sparks with glowing crater rims when **`Grit`** is held or latched.
  - **Chasing Playheads:** **White** comet (Line 1) and **Magenta** (Deck A) / **Gold** (Deck B) comet (Line 2) with directional tails that flip when **`Rev`** is engaged.
- **Stereo Reel Mode (`Mod` Up):**
  - **Loop Window Arc:** The active slice `[Pos, Pos + Size)` lights at full brightness bounded by crisp **cyan-white edge ticks**, while the rest of the tape stays visible as a dim outline.
  - **Overdub & Transport:** Recording (`Alt + Play`) adds a **breathing red glow** inside the active window; stopping (`Play`) dims the ring while preserving your tape and window markers.
  - **Single White Comet:** Tracks the stereo reel playhead inside the window, with oxide craters and live **`Grit`** sparks composited directly onto the tape map.

### Glossary
- **Stereo Reel Mode & Shared Buffer (`Mod A/B` Up):** Rather than resetting audio on mode switch, each deck's Stereo Reel engine reads and writes **Line 1's stereo SDRAM buffer** directly with a click-free 40 ms crossfade. Switching `Cosmos → Reel` syncs the reel playhead to Line 1's position; switching `Reel → Cosmos` hands playhead phase right back to Line 1 while Line 2 fades back in.
- **Hybrid Reel + Cosmos Coupling (Center Route Switch):** Run one deck in **Stereo Reel Mode** and the other in **Cosmos Mode**. In **Coupled** *(Center)*, the Reel deck bleeds into the partner Cosmos deck's drifting cluster according to `Blur`; in **Palimpsest** *(Right)*, a disintegrating Reel on Deck A opens live Oxide-Gate windows into Deck B's Cosmos wash.
- **Micro-Tap Shimmer (`Glow > 75%`):** From `0–75%` **`Glow`**, Chaotic Drift only sweeps stereo panning (and Phantom bleed) so pitch stays strictly pure. Above `75%`, a gently drifting `0–4.5 ms` modulated output tap ahead of the playhead adds subtle Lexicon-style chorus / tape-wow lushness at the **`Cycle`** rate—without modulating the circulating feedback path, so loops stay in tune.
- **Palimpsest — Active Flake-Gate vs. Cumulative Crater-Reveal (`Mixer` slider, Center Switch Right):**
  - **Active Flake-Gate (Left, `0–50%`) — *momentary / reactive*:** Deck B swells in only during the moments Deck A is actively shedding oxide, fading back out over intact tape or when **`Grit`** is off.
  - **Cumulative Crater-Reveal (Right, `50–100%`) — *permanent / sculptural*:** Deck B permanently emerges wherever Deck A has worn away into craters—staying audible in those hollowed-out gaps even after **`Grit`** is turned off, until you heal Deck A by recording fresh audio over it.
  - **Center (`50%`):** A 50/50 blend of both.

### Suggested Patch Settings

#### 1. SOMA Cosmos Shimmer Cloud
- **Mod A/B:** Down (*Cosmos*) · **Center Switch:** Center (*Coupled 4-Line*) · **Mode A/B:** Center (*Medium*) or Right (*Long*)
- **`Mix A/B`** *(Feedback)*: `95–100%` · **`Alt + Mix A/B`** *(Dry/Wet)*: `80–100%`
- **`Pos A/B`** *(Blur)*: `55–70%` · **`Size A/B`**: noon (`50%`)
- **`Pitch A/B`**: noon (`1×`) · **`Alt + Pitch A`**: fully CW (`+12 st` octave shimmer on Line 2)
- **`Cycle A/B`**: `35%` · **`Glow A/B`**: `80–90%` *(stereo pan + gentle micro-tap shimmer)*
- **`Flux A`**: latched (`Alt + Flux A`) in **Giant Hall** *(Ice Blue)* with **`Flux + Pitch`** (Decay) `75%`, **`Flux + Mix`** `55%`
- **Play:** Arm **`Play A`**, drop sparse single notes or chords in, disarm **`Play A`**, and let the 4 coprime lines bloom into an endless halo.

#### 2. Basinski Disintegration Loops
- **Mod A:** Down (*Cosmos*) · **Center Switch:** Left (*Independent*) · **`Mixer` slider**: Left (Deck A) · **Mode A:** Center (*Medium*)
- **`Mix A`**: `98–100%` · **`Pos A`** *(Blur)*: `10–20%` *(low blur keeps craters spatially sharp)*
- **`Envelope A`**: `65–75%` *(Upward Compressor lifts quiet decaying ghosts)*
- **`Grit A`**: **Strata** *(Cyan — cycle with `Grit A + Tap`)*, **`Grit + Pitch`** (Rate) `55–70%`, **`Grit + Pos`** (Patch Size) `45%`, **`Grit + Mix`** (HF Wear/Crackle) `55%`
- **Play:** Record a warm chord (or load a WAV from SD), disarm **`Play A`**, latch **`Alt + Grit A`**, and watch Line 1 crumble into dark craters while longer Line 2 lingers underneath. Hold **`Spot`** anytime to freeze a crumbling moment forever.

#### 3. Palimpsest Crater-Reveal (Two Hidden Worlds)
- **Center Switch:** Right (*Palimpsest*) · **`Mixer` slider**: ~`70%` to the Right *(Crater-Reveal bias)*
- **Deck A** *(Cosmos OR Stereo Reel)*: Record or load a bright harmonic loop (`Mix A` `96–100%`, `Pos A` `15%` in Cosmos or a sliced loop in Reel)
- **Deck B** *(Cosmos)*: Record or load a contrasting drone, texture, or melody (`Mix B` `98–100%`, `Pos B` `45%`, `Flux B` Giant Hall latched)
- **Grit A:** Latch **`Alt + Grit A`** in **Strata** *(Cyan)* or **Sync-Age** *(Mint)* with **`Grit + Pitch`** around `60%`
- **Play:** As Deck A's oxide flakes away into black craters, the right fader LED glows violet and Deck B rises smoothly through the gaps. Slide **`Mixer`** toward the Left (`0–50%`) to switch from permanent *Crater-Reveal* to reactive *Active Flake-Gate*.

#### 4. Subsurface Phantom Ghosts
- **Mod A:** Down (*Cosmos*) · **Center Switch:** Left (*Independent*) · **`Mixer` slider**: Left (Deck A)
- **Grit A:** Cycle (`Grit A + Tap`) to **Phantom Bleed** *(Violet)*
- **`Mix A`**: `96–100%` · **`Pos A`** *(Blur / Bleed)*: start at `0%`, then slowly raise to `60–80%`
- **`Cycle A`**: `45%` · **`Glow A`**: `70%` · **`Envelope A`**: `25%` *(Suppressor — live notes gently carve space out of older loops)*
- **Play:** Load a distinct WAV into Line 2 (`Hold Tap + Play A` → pick slot → tap **`Rev A`**) or record into Deck A. Line 2 stays hidden underground until **`Pos A`** and Chaotic Drift let ghosts surface into Line 1.

#### 5. Hybrid Stereo Reel Slicer → Cosmos Halo
- **Mod A:** Up (*Stereo Reel*) · **Mod B:** Down (*Cosmos*) · **Center Switch:** Center (*Coupled / Hybrid Bleed*) · **`Mixer` slider:** Center (`50%`)
- **Deck A (Reel):** Load a stereo WAV or overdub a phrase (`Alt + Play A`), dial **`Size A`** to `20–40%` for a tight loop slice, set **`Env A`** around `30%` for smooth edges, and scrub **`Pos A`** or tap **`Seq A`** to retrigger phrases (`Rev A` to flip backward).
- **Deck B (Cosmos):** Set **`Mix B`** `96–100%`, **`Pos B`** (*Blur*) `65%`, **`Pitch B`** `0.5x` (one octave down) or `1x`, and latch **`Flux B`** in **Giant Hall** *(Ice Blue)*.
- **Play:** Every rhythmic slice and retrigger on Reel A bleeds into Cosmos B's asynchronous drifting cloud—latch **`Grit A`** to gradually erode the foreground slice while its echoes keep smearing across Deck B, or flip **`Mod A` Down** to dissolve Deck A itself into 4-line Cosmos.

---

## Building, Testing & Flashing

### 1. Run Host DSP Tests & Render WAV Demos
```bash
make test
```
Runs the 24 ASan/UBSan stability, click-free crossfade, and DSP verification tests (`tests/test_cosmos.cpp`) and renders stereo demos (`build/demo_strata.wav`, `build/demo_phantom_bleed.wav`, `build/demo_palimpsest_reveal.wav`).

### 2. Build ARM Firmware Binary
```bash
git submodule update --init --recursive
make -j8 libs
make -j8
```
Outputs `build/spotykach-cosmos.bin` and `build/spotykach-cosmos.elf`.

### 3. Flash to Spotykach
1. Connect Spotykach via the rear main-board USB-C port.
2. Hold the **Reset** button on the back for ~3 seconds until the bottom LEDs breathe white.
3. Run `make program-dfu`, or flash directly with `dfu-util` (or WebDFU):
```bash
dfu-util -a 0 -s 0x90040000:leave -D build/spotykach-cosmos.bin -d ,0483:df11
```
