# Spotykach Cosmos — Drifting Memory Station

A standalone alternative firmware for the [Synthux Academy Spotykach](https://synthux.academy/store/spotykach) combining SOMA Cosmos–style asynchronous drifting memory loops with William Basinski–style destructive magnetic tape disintegration.

## Highlights

- **Two Independent Stereo Drifting Worlds (Deck A & Deck B)**: Each deck owns **2 stereo circular SDRAM lines** (4 stereo lines total, up to 20 s each @ 48 kHz / 32-bit float) running at incommensurate prime-second / golden-ratio lengths.
- **Live Input OR Dual-WAV Compositions**: Record live audio into circulating memory (`Play`) or load separate WAV files from the SD card onto Deck A and Deck B (`Tap + Play` → `Play` auto-seeds Line 1 + coprime Line 2; `Rev` or `Alt + Play` loads a second distinct WAV directly into Line 2).
- **Strictly Unitary `Blur` Matrix**: 2×2 Givens rotation per deck and 4×4 Givens-Hadamard butterfly when coupled—norm-preserving at every knob angle so 100% feedback never blows up or dips.
- **Chaotic Stereo `Drift`**: Asynchronous LFOs modulated by a deterministic logistic-map chaotic oscillator (pitch-pure stereo panorama & Phantom bleed modulation from 0–75% `Glow`, with subtle Lexicon-style micro-tap shimmer above 75%).
- **Four Destructive Disintegration / Grit Modes (`Grit + Tap`)**:
  - **Strata** *(Cyan)* — Per-line natural pass-count oxide aging (shorter lines crumble into dark fragments while longer lines stay warm and intact).
  - **Sync-Age** *(Mint)* — Wall-clock normalized decay across coprime lines while independent spatial defect maps drift out of phase.
  - **Phantom Bleed** *(Violet)* — Line 2 is muted from direct output and only surfaces inside Line 1 via `Blur × Chaotic Drift`, where emerging ghosts imprint and disintegrate.
  - **Tape Drive** *(Amber)* — Warm odd-symmetric tape saturation and subtle HF patina without deep dropouts.
- **Three Deck A ↔ Deck B Coupling Modes (Center Route Switch)**:
  - **Left — Independent Worlds**: Separate stereo drifting compositions blended by Crossfader.
  - **Center — Coupled 4-Line Cosmos**: Unified 4×4 unitary `Blur` matrix across A1, A2, B1, B2 (muting Deck B with `Alt + Play B` turns Deck B into a cross-deck Phantom donor!).
  - **Right — Palimpsest (Oxide-Gate Cross-Deck VCA)**: Deck A's oxide shedding opens smooth VCA windows into Deck B:
    - **`Mixer` slider Left (0% → 50%) — Active Flake-Gate**: Deck B swells in during Deck A's active oxide-shedding patches.
    - **`Mixer` slider Right (50% → 100%) — Cumulative Crater-Reveal**: Deck B permanently emerges wherever Deck A's oxide has worn away.
- **Cosmos `Flux` Output FX (`Flux + Tap`)**: Giant Hall diffusion reverb (4-stage nested stereo allpass + 4-line prime Hadamard FDN) & live bipolar HPF/LPF sculpting filter.
- **Live 32-LED Memory Maps**: Both 32-LED rings composite real-time tape energy, dark oxide craters with glowing rims, always-on shimmering oxide flaking sparks, two directional chasing playhead comets (Line 1 White & Line 2 Magenta/Gold), and Palimpsest reveal glow.

---

## Hardware Controls

| Control | Function | Alt / FX Modifier |
| :--- | :--- | :--- |
| **`Mix`** *(knob)* | Feedback / Sustain (0–100%) | `Alt + Mix` = Dry/Wet Mix · `Grit + Mix` = HF Wear & Crackle · `Flux + Mix` = Flux Mix |
| **`Size`** *(knob)* | Cluster Time Scale (preserves coprime ratio) | — |
| **`Pos`** *(knob)* | Blur (Unitary Cross-Feedback / Phantom Bleed) | `Grit + Pos` = Dropout Patch Size · `Flux + Pos` = Hall Damping / Filter Q |
| **`Pitch`** *(knob)* | Deck Varispeed (`0.25x` – `2.0x`, center = `1x`) | `Alt + Pitch` = Line 2 Harmony Interval (`-12, -7, 0, +7, +12` st) · `Grit + Pitch` = Erosion Rate · `Flux + Pitch` = Hall Decay / Filter Cutoff |
| **`Envelope` (`Env`)** | Bipolar `SUP \| COM` (CCW = Suppressor, CW = Upward Compressor) | — |
| **`Cycle`** *(knob)* | Chaotic Drift Rate | — |
| **`Glow`** *(knob)* | Chaotic Drift Depth (0–75% pan/bleed, >75% micro-tap shimmer) | — |
| **`Mixer` slider** | Deck A ↔ Deck B Blend (Left = A, Right = B) | In **Palimpsest**: Left = Flake-Gate, Right = Crater-Reveal |
| **`Play A/B`** | Toggle smooth Input Record Gate | `Alt + Play` = Mute/Unmute direct output (lines keep drifting) · `Tap + Play` = SD WAV Loader |
| **`Rev A/B`** | Toggle 40 ms crossfaded Reverse | In SD Loader: loads WAV directly into **Line 2** only |
| **`Seq A/B`** | Hold for Sculptural Erase | `Alt + Seq` hold = Full Smooth Clear · In SD Loader: next/prev tape |
| **`Grit A/B`** | Momentary Disintegration / Grit | `Alt + Grit` = Latch · `Grit + Tap` = Cycle mode |
| **`Flux A/B`** | Momentary Giant Hall / Filter | `Alt + Flux` = Latch · `Flux + Tap` = Cycle mode |
| **`Spot`** | Momentary Infinite Freeze (holds 100% FB & pauses wear) | — |
| **Mode A/B Switch** | Delay Scale: `Short` (Reel) / `Medium` (Center) / `Long` (Drift) | — |
| **Center Switch** | `Independent` (L) / `Coupled 4-Line` (C) / `Palimpsest` (R) | — |
| **CV / Mod Outs** | Out A = Deck A Chaotic Drift · Out B = Deck B Drift (or live Palimpsest VCA!) | — |

---

## Building, Testing & Flashing

### 1. Run Host DSP Tests & Render WAV Demos
```bash
make test
```
Runs ASan/UBSan stability and audio verification tests (`tests/test_cosmos.cpp`) and renders stereo demos (`build/demo_strata.wav`, `build/demo_phantom_bleed.wav`, `build/demo_palimpsest_reveal.wav`).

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
3. Run `make program-dfu` (or flash `build/spotykach-cosmos.bin` via WebDFU).
