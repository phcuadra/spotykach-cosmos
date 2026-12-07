#include "cosmos.sdram.h"
#include <cstring>

using namespace spotykach;

#define ALIGN32K __attribute__((aligned(32768)))
#define ALIGN32  __attribute__((aligned(32)))

inline constexpr size_t aligned32k(size_t in)
{
    return in + (32768 - (in % 32768));
}

// 4 x 20s stereo delay lines (~7.68 MB each, ~30.72 MB total)
static StereoFrame DSY_SDRAM_BSS ALIGN32K _line_buf_0[aligned32k(kMaxLineFrames)];
static StereoFrame DSY_SDRAM_BSS ALIGN32K _line_buf_1[aligned32k(kMaxLineFrames)];
static StereoFrame DSY_SDRAM_BSS ALIGN32K _line_buf_2[aligned32k(kMaxLineFrames)];
static StereoFrame DSY_SDRAM_BSS ALIGN32K _line_buf_3[aligned32k(kMaxLineFrames)];

// Stagger buffer bases by 256 bytes (8 cache lines / 8 distinct L1 D-cache sets) inside the
// 32K-overallocated arrays so the 4 lines + 2 reverb tanks never alias onto L1 D-cache Set 0.
static StereoFrame* _line_bufs[kTotalLines] = {
    _line_buf_0 + 32 * 0,
    _line_buf_1 + 32 * 1,
    _line_buf_2 + 32 * 2,
    _line_buf_3 + 32 * 3
};

// 2 x GiantHall reverb tanks (~106.4 KB each = ~213 KB total) in on-chip cacheable RAM_D2CACHE
// Eliminates external SDRAM traffic spikes completely when Flux (GiantHall) engages!
#define D2_CACHE_BSS __attribute__((section(".d2_bss")))
static float D2_CACHE_BSS ALIGN32 _hall_buf_a[GiantHall::kRequiredFloats];
static float D2_CACHE_BSS ALIGN32 _hall_buf_b[GiantHall::kRequiredFloats];

static float* _hall_bufs[kDecksCount] = {
    _hall_buf_a,
    _hall_buf_b
};

// 2 x SmearEngine 4-line stereo FDN tanks (~3.07 MB each = ~6.15 MB total in SDRAM, cache-staggered)
static StereoFrame DSY_SDRAM_BSS ALIGN32K _smear_buf_a[aligned32k(SmearEngine::kRequiredFrames + 64)];
static StereoFrame DSY_SDRAM_BSS ALIGN32K _smear_buf_b[aligned32k(SmearEngine::kRequiredFrames + 64)];

static StereoFrame* _smear_bufs[kDecksCount] = {
    _smear_buf_a + 32 * 0,
    _smear_buf_b + 32 * 4
};

// SD card chunk buffer & unused cue scratch
static uint8_t DSY_SDRAM_BSS ALIGN32 _card_buf[Card::kChunk];
static size_t  DSY_SDRAM_BSS ALIGN32 _cue_scratch[kMaxSlicePointCount];

CosmosSDRAM::CosmosSDRAM()
{
    // DriftingLine::init(), GiantHall::init(), and SmearEngine::init() zero their assigned buffers on startup;
    // avoid zeroing ~37 MB of SDRAM twice at boot.
}

StereoFrame* CosmosSDRAM::line_buffer(const size_t idx) const
{
    assert(idx < kTotalLines);
    return _line_bufs[idx];
}

float* CosmosSDRAM::hall_buffer(const size_t deck_idx) const
{
    assert(deck_idx < kDecksCount);
    return _hall_bufs[deck_idx];
}

StereoFrame* CosmosSDRAM::smear_buffer(const size_t deck_idx) const
{
    assert(deck_idx < kDecksCount);
    return _smear_bufs[deck_idx];
}

uint8_t* CosmosSDRAM::card_buffer() const
{
    return _card_buf;
}

size_t* CosmosSDRAM::scratch_cues() const
{
    return _cue_scratch;
}
