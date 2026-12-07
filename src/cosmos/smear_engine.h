#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "nocopy.h"
#include "config.h"
#include "stereo_frame.h"
#include "blur_matrix.h"
#include "disintegrate.h"
#include "dsp/smooth.h"

namespace spotykach {

/**
 * SmearEngine: SOMA Cosmos-inspired Giant Smearing Reverb with Option A
 * true tape-tank varispeed (0.25x..2.0x + V/Oct), Reverse Smear, and
 * Spatial-Modal William Basinski Tape Oxide Disintegration.
 *
 * Topology:
 *   - 4-stage stereo prime allpass input diffuser in on-chip SRAM
 *   - 4-line stereo prime-ratio FDN tank in SDRAM (up to 2.0 s/line, cache-staggered)
 *   - 4 dedicated per-line stereo in-loop allpass smear diffusers in on-chip SRAM
 *   - Strictly unitary 4x4 Givens-Hadamard mixing scaled by Pos (Blur), plus
 *     PhantomBleed subsurface 2+2 ghost tank mode
 *   - Immutable 256-frame (5.3 ms) SRAM snapshot crossfades on Reverse & wrapping Size shrinks
 *   - 256-bin Disintegrate oxide map partitioned 4 x 64 bins across the 4 tank lines
 */
class SmearEngine {
public:
    static constexpr size_t  kNumTankLines   = 4;
    static constexpr size_t  kMaxTankFrames  = 96000; // 2.0 s @ 48 kHz per stereo line
    static constexpr size_t  kMinTankFrames  = 960;   // 20 ms floor
    static constexpr size_t  kTankStride     = kMaxTankFrames + 32; // 256-byte cache-set stagger
    static constexpr size_t  kRequiredFrames = kNumTankLines * kTankStride;

    // Prime allpass lengths in on-chip SRAM (L/R decorrelated, zero SDRAM traffic)
    static constexpr size_t kInDiffLen[4][2] = {
        { 131, 139 },
        { 227, 239 },
        { 379, 397 },
        { 577, 599 }
    };
    static constexpr size_t kLoopDiffLen[4][2] = {
        { 173, 181 },
        { 211, 223 },
        { 263, 277 },
        { 331, 347 }
    };
    static constexpr size_t kInDiffFloats =
        131 + 139 + 227 + 239 + 379 + 397 + 577 + 599; // 2,688 floats (~10.75 KB)
    static constexpr size_t kLoopDiffFloats =
        173 + 181 + 211 + 223 + 263 + 277 + 331 + 347; // 2,006 floats (~8.02 KB)

    SmearEngine();
    ~SmearEngine() = default;

    void init(const DeckRef ref, StereoFrame* tank_buf, const float sample_rate, const uint32_t seed_salt);
    void clear();

    // Audio-thread control setters (called from CosmosDeck::apply_pending_controls)
    void set_scale_and_size(const uint8_t scale_idx, const float size_val, const bool hard = false);
    void set_speed(const float speed);
    void set_reverse(const bool rev, const bool hard = false);
    void set_damping_norm(const float norm); // Alt + Pitch: 0 = dark cavern, 1 = bright glass
    void cancel_xfade();

    // Seed a smooth Hann-windowed burst from a loaded SD WAV into the 4 tank lines
    void inject_wav_burst(const StereoFrame* src, const size_t frames);

    // Per-sample stereo processing
    // grit_mode_u8: 0=Strata, 1=SyncAge, 2=PhantomBleed, 3=TapeDrive
    StereoFrame process(const StereoFrame& dry_in,
                        const float rec_gate,
                        const StereoFrame& melt_in,
                        const float fb_gain,
                        const float erase_mult,
                        const float blur_norm,
                        const float drift_unipolar,
                        const float mod_depth_norm,
                        const float mod_rate_norm,
                        const uint8_t grit_mode_u8,
                        const bool frozen);

    // Telemetry & Disintegration accessors (for Palimpsest & 32-LED ring)
    Disintegrate& disintegrator() { return _disintegrator; }
    const Disintegrate& disintegrator() const { return _disintegrator; }

    float damping_norm() const { return _damping_norm; }
    float norm_phase(const size_t line_idx) const;
    float bin_rms(const size_t bin) const { return bin < kRingBins ? _bin_rms[bin] : 0.0f; }
    float mean_rms() const;
    float current_flake() const { return _disintegrator.active_flake(); }
    float current_wear() const { return 1.0f - _disintegrator.mean_health(); }
    size_t line_length(const size_t line_idx) const { return line_idx < kNumTankLines ? _len[line_idx] : kMinTankFrames; }
    bool is_ready() const { return _buf[0] != nullptr; }

private:
    NOCOPY(SmearEngine)

    struct Allpass {
        float* buf { nullptr };
        size_t len { 1 };
        size_t idx { 0 };
        float process(const float in, const float g)
        {
            const float d = buf[idx];
            const float v = in + g * d;
            buf[idx] = v;
            if (++idx >= len) idx = 0;
            return d - g * v;
        }
    };

    StereoFrame _read_line(const size_t i, const int32_t pos_int, const float pos_frac, const size_t len) const;
    StereoFrame _mix_output(const StereoFrame (&o)[kNumTankLines], const float vis23) const;
    void _capture_xfade();
    void _write_line_frame(const size_t i,
                           const int32_t idx,
                           const StereoFrame& fb_in,
                           const StereoFrame& feed_in,
                           const float fb_gain,
                           const float erase_mult,
                           const float rec_heal,
                           const float rate_scale,
                           const bool erode_line,
                           const bool drive_only);
    void _reset_acc(const size_t i);
    void _reset_all_acc();
    void _reset_filters();

    static constexpr int32_t kXfadeSamples = 256; // ~5.3 ms immutable SRAM snapshot

    DeckRef      _ref;
    float        _sample_rate;
    StereoFrame* _buf[kNumTankLines];
    size_t       _len[kNumTankLines];
    float        _inv_len[kNumTankLines];
    int32_t      _pos_int[kNumTankLines];
    float        _pos_frac[kNumTankLines];
    int32_t      _last_int[kNumTankLines];

    float        _speed;
    bool         _reverse;
    float        _damping_norm;
    float        _damp_alpha;
    float        _phantom_mix;
    float        _phantom_vis;
    float        _mod_phase[kNumTankLines];
    float        _mod_max_smooth;
    float        _last_mod_inc;
    bool         _mod_primed;

    // Per-line feedback damping LPF + 30 Hz DC blocker state
    float        _damp_lp_l[kNumTankLines];
    float        _damp_lp_r[kNumTankLines];
    float        _hp_x_l[kNumTankLines];
    float        _hp_y_l[kNumTankLines];
    float        _hp_x_r[kNumTankLines];
    float        _hp_y_r[kNumTankLines];

    // Fractional write accumulators for varispeed < 1.0x
    StereoFrame  _acc_fb[kNumTankLines];
    StereoFrame  _acc_feed[kNumTankLines];
    float        _acc_heal[kNumTankLines];
    float        _acc_erase[kNumTankLines];
    int32_t      _acc_count[kNumTankLines];

    // Immutable 5.3 ms SRAM crossfade snapshot
    StereoFrame  _last_out;
    int32_t      _xfade_idx;
    int32_t      _xfade_rem;
    StereoFrame  _xfade_buf[kXfadeSamples];

    // On-chip SRAM allpass diffusers (4 input stereo + 4 per-tank in-loop stereo)
    float        _in_diff_sram[kInDiffFloats];
    float        _loop_diff_sram[kLoopDiffFloats];
    Allpass      _in_diff[4][2];
    Allpass      _loop_diff[kNumTankLines][2];

    uint8_t      _rms_decim[kNumTankLines];
    Disintegrate _disintegrator;
    std::array<float, kRingBins> _bin_rms;
};

} // namespace spotykach
