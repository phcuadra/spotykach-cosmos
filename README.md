# Spotykach Cosmos

An alternative firmware for [Synthux Academy Spotykach](https://synthux.academy/store/spotykach) built around SOMA Cosmos–inspired drifting memory loops, a giant slow-blooming Smear reverb and William Basinski–style tape disintegration.

---

## The Three Modes (`Mode A/B` Switch)

Each deck independently switches between three modes on the **`Mode A/B`** (`Reel / Slice / Drift`) switch:

- **Up (`Reel`) — Stereo Reel:** A full-stereo tape loop slicer that shares your Cosmos loop. Carve a window with `Size` and `Pos`, scrub, retrigger with `Seq`, overdub, reverse, varispeed, or erode it in place.
- **Center (`Slice`) — Cosmos:** Two asynchronous stereo tape loops per deck whose mismatched lengths drift slowly out of phase so chords and phrases continually recombine without ever sounding like a rigid loop.
- **Down (`Drift`) — Giant Smear:** A massive, slow-blooming reverb cloud. Notes enter cleanly and gradually dissolve over several seconds into an evolving wash. Flipping from Cosmos or Reel into Smear smoothly **melts** your playing loop straight into the cloud—while keeping your original loop untouched if you flip back.

---

## Tape Disintegration, Effects & Deck Routing

### Grit (`Grit + Tap` to cycle)
Destructively ages the tape or reverb cloud while held (or latched with `Alt + Grit`), carving out dark gaps, dust crackle, and HF loss that you can heal anytime by recording fresh audio:
- **Strata** *(Coral)* — Shorter layers crumble first while longer, deeper layers linger underneath.
- **Sync-Age** *(Mint)* — All layers age together at an even pace while drifting out of sync.
- **Phantom Bleed** *(Violet)* — Keeps a pristine hidden layer underground that ghosts through the eroding foreground as you turn up `Pos` (*Blur*) and `Glow`.
- **Tape Drive** *(Amber)* — Warm tape saturation and gentle high-frequency patina without dropouts.

### Flux (`Flux + Tap` to cycle)
Output effects per deck (hold, or latch with `Alt + Flux`):
- **Giant Hall** *(Ice Blue)* — Expansive cathedral reverb tail.
- **Filter** *(Purple LPF / Green HPF)* — Bipolar low-pass / high-pass filter centered flat at noon, with adjustable resonance (`Flux + Pos`).
- **BBD Stereo Chorus** *(Warm Rose)* — Lush, warm stereo bucket-brigade chorus (turns into pitch vibrato at 100% mix).

### Deck A ↔ Deck B Routing (`Center` Switch)
- **Left — Independent:** Two separate stereo worlds blended by the `Mixer` slider.
- **Center — Coupled:** Both decks cross-feed and weave together (`Pos` controls how much they blur into each other). Muting Deck B (`Alt + Play B`) in Cosmos mode turns Deck B into a hidden ghost donor feeding Deck A.
- **Right — Palimpsest:** As Deck A disintegrates under `Grit`, Deck B automatically rises through the gaps. Slide `Mixer` left (`0–50%`) to swell Deck B only during active flaking; slide right (`50–100%`) to permanently reveal Deck B wherever Deck A has worn away.

---

## Controls

| Control | Reel | Cosmos | Smear | Hold `Alt` / `Grit` / `Flux` |
| :--- | :--- | :--- | :--- | :--- |
| **`Mode A/B`** | **Up** (`Reel`) | **Center** (`Slice`) | **Down** (`Drift`) | — |
| **`Mod A/B`** | Tape scale: **Up** Short · **Center** Med · **Down** Long | Loop scale: **Up** Short · **Center** Med · **Down** Long | Room scale: **Up** Chamber · **Center** Cathedral · **Down** Abyss | — |
| **`Mix`** | Loop feedback / sustain | Loop feedback / sustain | Reverb decay / infinite sustain | `Alt`: Dry/Wet · `Grit`: Wear & Crackle · `Flux`: FX Mix |
| **`Size`** | Window length | Loop length scale | Reverb room size | — |
| **`Pos`** | Window start | Blur / cross-feedback | Smear / diffusion | `Grit`: Dropout patch size · `Flux`: Hall Damp / Filter Q / Chorus Depth |
| **`Pitch`** | Tape speed (`0.25×`–`2×`, noon = `1×`) | Tape speed (`0.25×`–`2×`, noon = `1×`) | Reverb speed (`0.25×`–`2×` + V/Oct) | `Alt`: Line 2 interval (Cosmos) / Tank brightness (Smear) · `Grit`: Erosion rate · `Flux`: Hall Decay / Filter Cutoff / Chorus Rate |
| **`Env`** | Window edge fade | CCW: Suppressor · CW: Upward Comp | CCW: Suppressor · CW: Upward Comp | — |
| **`Cycle`** | Stereo pan drift rate | Stereo pan drift rate | Reverb modulation rate | — |
| **`Glow`** | Stereo pan drift depth | Stereo pan drift depth | Reverb modulation depth | — |
| **`Play`** | Play / Stop | Toggle Record (*Red* = rec) | Toggle Record (*Red* = rec) | Reel `Alt+Play`: Overdub · Cosmos/Smear `Alt+Play`: Mute · `Hold Tap+Play`: SD WAV Loader |
| **`Rev`** | Reverse | Reverse | Reverse reverb | Cosmos SD Loader: load WAV into second loop only |
| **`Seq`** | Retrigger window | Hold to erase | Hold to carve out cloud | `Alt+Seq` (hold): Clear deck · SD Loader: next / `Alt+Seq` prev file |
| **`Grit`** | Momentary disintegration | Momentary disintegration | Momentary cloud disintegration | `Alt+Grit`: Latch · `Grit+Tap`: Cycle 4 Grit modes |
| **`Flux`** | Momentary Flux FX | Momentary Flux FX | Momentary Flux FX | `Alt+Flux`: Latch · `Flux+Tap`: Cycle Hall / Filter / BBD Chorus |
| **`Spot`** | Momentary Freeze | Momentary Freeze | Momentary Freeze | — |
| **Size/Pos CV** | Up: Length · Center: Both · Down: Start | Up: Size · Center: Both · Down: Blur | Up: Size · Center: Both · Down: Smear | — |
| **Mod Outs** | Out A: Deck A Drift · Out B: Deck B Drift (or Palimpsest reveal) | Same | Same | — |

> **Soft Knob Pickup:** Because knobs share layers (`Alt`, `Grit`, `Flux`, and the 3 modes), a knob that doesn't match the stored value shows a **red breathing arc** on the ring. Sweep past the stored position to pick it up smoothly.

---

## First 60 Seconds

1. **Set `In` and `Out`** to taste. Decks start at 100% feedback and 65% wet (`Alt + Mix` fully CW = 100% wet).
2. **Record in Cosmos (`Mode A` Center):** Tap **`Play A`** (red), play a few notes or chords, then tap **`Play A`** again (indigo).
3. **Melt into Smear (`Mode A` Down):** Flip **`Mode A` Down**—your loop melts smoothly into a drifting reverb cloud. Raise **`Pos A`** for deeper smear, hold **`Alt + Pitch A`** to darken or brighten, or flip **`Rev A`** for reverse clouds. Flip back to **Center** anytime and your original Cosmos loop is still waiting.
4. **Slice in Reel (`Mode A` Up):** Flip **`Mode A` Up**, turn **`Size A`** down for a tight loop slice, scrub **`Pos A`**, and tap **`Seq A`** to retrigger.
5. **Erode & color:** Latch **`Grit A`** (`Alt + Grit A`) to watch dark craters and sparks form as the loop decays, or latch **`Flux A`** (`Alt + Flux A`) and tap **`Flux + Tap`** to switch between Giant Hall, Filter, and BBD Chorus.
6. **Load SD WAVs:** Hold **`Tap`** and press **`Play A/B`** to browse files (`Seq` / `Alt + Seq`), then press **`Play`** to load (or **`Rev`** in Cosmos to load a second contrasting WAV onto the partner layer).

### Reading the LED Rings
Both decks share the same mode colors across their rings, `Play` LEDs, and `Cycle` LEDs:
- **Reel (`Mode` Up):** **Warm amber** active window arc with crisp **cyan-white** edge ticks and a single white playhead comet.
- **Cosmos (`Mode` Center):** **Indigo** tape energy with **white** and **gold** chasing playhead comets and pitch-black craters wherever oxide has eroded.
- **Smear (`Mode` Down):** Soft **teal-aqua** cloud glow with four slowly drifting mist nodes.
- **Oxide Activity:** Rings stay pure mode color while pristine; bright **coral / mint / violet** sparks erupt while `Grit` is actively eroding, leaving dark craters where oxide has shed.

---

## Patch Ideas

### 1. Slow-Blooming Chorused Cloud
- **Switches:** `Mode A` Down (*Smear*) · `Mod A` Center or Down · `Center` Left
- **Knobs:** `Mix A` `96–100%` · `Alt + Mix A` `90%` · `Pos A` `75%` · `Pitch A` noon or `-1 oct` · `Alt + Pitch A` `50%` · `Glow A` `80%`
- **FX:** Latch `Flux A` in **BBD Chorus** *(Warm Rose)* — `Rate` `35%`, `Depth` `60%`, `Mix` `55%`
- Arm `Play A`, play sparse notes, disarm `Play A`, and let them bloom.

### 2. Disintegrating Cathedral
- **Switches:** `Mode A` Down (*Smear*) · `Mod A` Down (*Abyss*) · `Center` Left
- **Knobs:** `Mix A` `98–100%` · `Pos A` `65%` · `Alt + Pitch A` `70%` · `Env A` `70%` *(lifts quiet tails)*
- **FX:** Latch `Grit A` in **Strata** *(Coral)* or **Phantom Bleed** *(Violet)* — `Rate` `60%`, `Patch` `50%`, `Wear` `55%`
- Flip `Mode A` Down from an active Cosmos loop to melt it in, then listen as bright reflections erode away while deep resonances (or the hidden Phantom layer) linger underneath.

### 3. Palimpsest (Two Hidden Worlds)
- **Switches:** `Center` Right (*Palimpsest*) · `Mixer` slider ~`70%` right
- Record or load a bright loop on **Deck A** (any mode) and a dark drone on **Deck B** (`Cosmos` or `Smear`).
- Latch `Grit A` in **Strata** or **Sync-Age**. As Deck A wears into black craters, Deck B rises smoothly through the gaps.

### 4. Reel Slicer → Octave-Down Smear Cavern
- **Switches:** `Mode A` Up (*Reel*) · `Mode B` Down (*Smear*) · `Center` Center (*Coupled*) · `Mixer` center
- **Deck A:** Load a rhythmic loop, set `Size A` `25%`, `Env A` `30%`, and retrigger with `Seq A`.
- **Deck B:** Set `Mix B` `98%`, `Pos B` `75%`, `Pitch B` `-1 oct`, and latch **BBD Chorus** on `Flux B`.
- Every slice on Deck A feeds straight into Deck B's octave-down cavern.

---

## Flashing

1. Download the latest `spotykach-cosmos.bin` from [Releases](https://github.com/phcuadra/spotykach-cosmos/releases).
2. Connect Spotykach via the rear main-board USB-C port.
3. Hold the rear **Reset** button for ~3 seconds until the bottom LEDs breathe white.
4. Flash with [WebDFU](https://flash.daisy.audio) (*DFU in FS Mode*), or via CLI:
   ```bash
   dfu-util -a 0 -s 0x90040000:leave -D spotykach-cosmos.bin -d ,0483:df11
   ```

## Building from Source

```bash
git submodule update --init --recursive
make -j8 libs
make -j8            # outputs build/spotykach-cosmos.bin
make program-dfu    # build & flash via dfu-util
make test           # run DSP test suite & render WAV demos
```
