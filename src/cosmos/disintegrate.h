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
    // Smoothly decays _active_flake & _activity toward 0 (~10 ms @ 48 kHz) when not actively eroding
    void decay_idle();

    // Palimpsest VCA signals
    float active_flake() const { return _active_flake; } // [0..1] smooth instantaneous shedding rate
    float health_at(const float norm_pos) const;          // [0..1] 1 = pristine, 0 = fully eroded
    float health_bin32(const size_t bin32) const;         // [0..1] average health across LED segment b (8 bins)
    float mean_health() const;                            // [0..1] average health across entire tape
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

    uint32_t _rng_state;
    uint32_t _tape_seed_l;
    uint32_t _tape_seed_r;

    size_t   _cached_loop_len;
    float    _cached_bins_per_frame;

    std::array<float, kHealthBins> _health;
    std::array<float, kSparkBins>  _flake_spark;
};

} // namespace spotykach
