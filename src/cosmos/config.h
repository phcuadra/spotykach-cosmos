#pragma once

#include <cstddef>
#include <cstdint>

namespace spotykach {

static constexpr const char* kFirmwareVersion = "0.1.0-cosmos";

static constexpr float   kSampleRate       = 48000.0f;
static constexpr size_t  kAudioBlockSize   = 96;
static constexpr uint8_t kDecksCount       = 2;
static constexpr uint8_t kLinesPerDeck     = 2;
static constexpr uint8_t kTotalLines       = kDecksCount * kLinesPerDeck;

// 20 seconds per stereo delay line @ 48 kHz = 960,000 stereo frames (~7.68 MB/line, ~30.72 MB total)
static constexpr size_t  kMaxLineSeconds   = 20;
static constexpr size_t  kMaxLineFrames    = 48000 * kMaxLineSeconds;
static constexpr size_t  kMinLineFrames    = 4800; // 100 ms minimum

// LED Ring memory-map resolution
static constexpr size_t  kRingBins         = 32;

// Compatibility with Spotykach SD card WAV reader
static constexpr uint16_t kMaxSlicePointCount = 256;
static constexpr uint16_t kMaxFileCuePoints   = kMaxSlicePointCount - 1;

// MIDI CC map for Cosmos firmware
enum class CC : uint8_t {
    CrossFade    = 3,
    Feedback     = 20,
    DryWet       = 21,
    Size         = 22,
    Blur         = 23,
    Pitch        = 24,
    Line2Ratio   = 25,
    SupCom       = 26,
    DriftRate    = 27,
    DriftDepth   = 28,
    GritOn       = 102,
    GritRate     = 103,
    GritWear     = 104,
    GritPatch    = 109,
    FluxOn       = 105,
    FluxParam1   = 106,
    FluxParam2   = 107,
    FluxMix      = 108,
    Freeze       = 64
};

} // namespace spotykach
