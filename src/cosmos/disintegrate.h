#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "nocopy.h"
#include "stereo_frame.h"

namespace spotykach {

/**
 * Disintegrate: William Basinski-inspired destructive magnetic tape oxide shedding,
 * extended for Cosmos drifting loops with:
 *   - 256-bin cumulative oxide health map (drives Palimpsest Crater-Reveal VCA)
 *   - Smoothed instantaneous flaking signal (drives Palimpsest Flake-Gate VCA & LED shimmer)
 *   - Optional Sync-Age rate scaling and Tape-Drive-only patina mode
 */
class Disintegrate {
public:
    static constexpr size_t kHealthBins = 256;

    Disintegrate();
    ~Disintegrate() = default;

    void init(const float sample_rate, const uint32_t seed_salt = 0x6D2B79F5u);

    // Destructive per-frame tape wear applied directly to SDRAM loop/tank buffer
    // (map_offset / map_span allow SmearEngine's 4 tank lines to partition the 256-bin oxide map cleanly)
    void erode_frame(StereoFrame* buf,
                     const size_t loop_len,
                     const int32_t idx,
                     const float weight,
                     const float rate_scale = 1.0f,
                     const bool drive_only = false,
                     const size_t map_offset = 0,
                     const size_t map_span = kHealthBins);

    // Batched zero-SDRAM in-register tape erosion for all 4 SmearEngine tank lines in a single call:
    // eliminates 4x-8x function-call overhead, 20-40 SDRAM neighbor reads/sample, and 2x-3x varispeed
    // re-erosion while maintaining staggered 16x flake evaluation, 8x decimated 256-bin oxide health/spark
    // updates, per-line 1-pole HF wear dulling, warm saturation, and once-per-sample micro-crackle.
    void erode_tank4(StereoFrame (&frames)[4],
                     StereoFrame (&wear_lp)[4],
                     const size_t (&lens)[4],
                     const int32_t (&idxs)[4],
                     const int32_t (&deltas)[4],
                     const float (&rate_scales)[4],
                     const uint8_t erode_mask,
                     const bool drive_only);

    // Block-batched zero-SDRAM line-by-line register erosion for SmearEngine::process_block():
    // keeps per-line HF wear LPF & coefficients in FPU registers across all n <= 96 samples,
    // updates oxide flake field once per 32 samples (~0.67 ms) and health map once per 32 samples (~4.5x faster!).
    void erode_tank4_block(StereoFrame (&wr_val)[4][96],
                           const int32_t (&wr_start)[4][96],
                           const int32_t (&wr_delta)[4][96],
                           StereoFrame (&wear_lp)[4],
                           const size_t (&lens)[4],
                           const float (&rate_scales)[4],
                           const float eff_gate,
                           const size_t n,
                           const uint8_t erode_mask,
                           const bool drive_only);

    // Block-batched single-line erosion (Cosmos DriftingLine): 100% DTCMRAM, zero SDRAM neighbor reads
    void erode_line_block(StereoFrame* wr_val,
                          const int32_t* wr_start,
                          const int32_t* wr_delta,
                          StereoFrame& wear_lp,
                          const size_t loop_len,
                          const float rate_scale,
                          const size_t n,
                          const bool drive_only);

    // Fresh live recording re-magnetizes the local oxide health bin
    void restore_health_at(const size_t loop_len,
                           const int32_t idx,
                           const float amount,
                           const size_t map_offset = 0,
                           const size_t map_span = kHealthBins);

    // Resets physical tape defect topology and restores oxide health to 100%
    void reset_tape();

    // Smooth SoftSwitch gate [0..1]
    void set_gate(const float gate) { _gate = gate; }
    float gate() const { return _gate; }
    bool is_active() const { return _gate > 0.0001f && _intensity >= 0.005f; }
    bool is_pristine() const { return _health_sum >= static_cast<double>(kHealthBins) - 0.001; }
    // Smoothly decays _active_flake & _activity toward 0 (~10 ms @ 48 kHz) when not actively eroding
    inline void decay_idle()
    {
        if (_active_flake <= 0.0f && _activity <= 0.0f) return;
        _active_flake *= 0.998f;
        _activity *= 0.998f;
        if (_active_flake < 1e-5f) _active_flake = 0.0f;
        if (_activity < 1e-5f) _activity = 0.0f;
    }
    inline void decay_idle_block(const size_t n)
    {
        if (_active_flake <= 0.0f && _activity <= 0.0f) return;
        // Exact 0.998^96 = 0.825151f for full 96-sample blocks; linear fallback for partial blocks
        const float f = (n == 96) ? 0.825151f : (1.0f - 0.002f * static_cast<float>(n));
        const float fc = f > 0.0f ? f : 0.0f;
        _active_flake *= fc;
        _activity *= fc;
        if (_active_flake < 1e-5f) _active_flake = 0.0f;
        if (_activity < 1e-5f) _activity = 0.0f;
    }

    // Palimpsest VCA signals
    float active_flake() const { return _active_flake; } // [0..1] smooth instantaneous shedding rate
    float health_at(const float norm_pos) const;          // [0..1] 1 = pristine, 0 = fully eroded
    float health_bin32(const size_t bin32) const;         // [0..1] average health across LED segment b (8 bins)
    float mean_health() const;                            // [0..1] O(1) cached average health across entire tape
    float wear_at(const float norm_pos) const { return 1.0f - health_at(norm_pos); }

    // Recent flaking activity [0..1] for LED shimmer & 32-bin always-on ring flaking map
    static constexpr size_t kSparkBins = 32;
    float activity() const { return _activity; }
    float flake_spark(const size_t bin) const { return bin < kSparkBins ? _flake_spark[bin] : 0.0f; }
    void decay_flake_sparks(const float factor = 0.88f);
    float visual_flake_at(const float norm_pos, const size_t loop_len) const;

    // Pitch knob (while holding Grit): Erosion rate [0..1]
    float intensity() const { return _intensity; }
    void set_intensity(const float norm);

    // Pos knob (while holding Grit): Dropout character / patch size [0..1]
    float character() const { return _character; }
    void set_character(const float norm);

    // SOS knob (while holding Grit): HF tape wear, saturation warmth & micro-crackle [0..1]
    float mix() const { return _mix; }
    void set_mix(const float norm);

private:
    NOCOPY(Disintegrate)

    void _apply();
    uint32_t _next_u32();
    float _next_bipolar();

    float _sample_rate;
    float _intensity;
    float _character;
    float _mix;
    float _gate;

    float _rate;
    float _spatial_freq;
    float _drift_inc;
    float _stereo_link;

    float _drift_phase;
    float _detail_phase;
    float _dust_lp_l;
    float _dust_lp_r;
    float _activity;
    float _active_flake;
    double _health_sum;

    uint32_t _rng_state;
    uint32_t _tape_seed_l;
    uint32_t _tape_seed_r;

    size_t   _cached_loop_len[4];
    size_t   _cached_span[4];
    float    _cached_bins_per_frame[4];
    float    _cached_flake_l[4];
    float    _cached_flake_r[4];
    int32_t  _last_flake_idx[4];
    uint8_t  _flake_decim[4];
    uint8_t  _tank_map_decim;

    std::array<float, kHealthBins> _health;
    std::array<float, kSparkBins>  _flake_spark;
};

} // namespace spotykach
