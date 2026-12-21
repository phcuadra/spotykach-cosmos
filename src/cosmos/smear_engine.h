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
 * Topology (tuned for STM32H750IB 16 KB L1 cache & real-time dual-deck headroom):
 *   - 2-stage stereo prime allpass input diffuser in on-chip SRAM (quadratic Pos-gated)
 *   - 4-line stereo grand prime-second FDN tank in SDRAM (up to 4.0 s/line, cache-staggered)
 *   - 4 dedicated per-line stereo in-loop prime allpass smear diffusers in on-chip SRAM (~11 KB/deck total)
 *   - 4 progressive golden/silver-ratio secondary stereo taps that fade in over time as the cloud blooms
 *   - Strictly unitary 4x4 Givens-Hadamard mixing scaled by Pos (Blur), plus
 *     PhantomBleed subsurface 2+2 ghost tank mode
 *   - Immutable 256-frame (5.3 ms) SRAM snapshot crossfades on Reverse & Size/tap changes
 *   - Batched zero-SDRAM 256-bin Disintegrate oxide erosion partitioned 4 x 64 bins across tank lines
 */
class SmearEngine {
public:
    static constexpr size_t  kNumTankLines   = 4;
    static constexpr size_t  kMaxTankFrames  = 192000; // 4.0 s @ 48 kHz per stereo line
    static constexpr size_t  kMinTankFrames  = 1440;   // 30 ms floor (>= 3x varispeed block + tap2 margin)
    static constexpr size_t  kTankStride     = kMaxTankFrames + 32; // 256-byte cache-set stagger
    static constexpr size_t  kRequiredFrames = kNumTankLines * kTankStride;
    static constexpr size_t  kMaxBlockSize   = kAudioBlockSize;

    // Compact prime allpass lengths (placed in zero-wait-state DTCMRAM on ARM, ~10.96 KB/deck)
    static constexpr size_t kNumInDiffStages = 2;
    static constexpr size_t kInDiffLen[kNumInDiffStages][2] = {
        { 131, 139 },
        { 227, 239 }
    };
    static constexpr size_t kLoopDiffLen[kNumTankLines][2] = {
        { 173, 181 },
        { 211, 223 },
        { 263, 277 },
        { 331, 347 }
    };
    static constexpr size_t kInDiffFloats =
        131 + 139 + 227 + 239; // 736 floats (~2.94 KB)
    static constexpr size_t kLoopDiffFloats =
        173 + 181 + 211 + 223 + 263 + 277 + 331 + 347; // 2,006 floats (~8.02 KB)

    struct BlockIn {
        const StereoFrame* dry_in;
        const StereoFrame* melt_in;
        const float*       rec_gate;
        const float*       fb_gain;
        const float*       erase_mult;
        const float*       drift_unipolar;
        const float*       grit_gate; // Optional per-sample Grit SoftSwitch gate (nullptr -> keep current)
        float              blur_norm;
        float              mod_depth_norm;
        float              mod_rate_norm;
        uint8_t            grit_mode_u8;
        bool               frozen;
        bool               smear_is_active_mode;
    };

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

    // Block-batched sequential-SDRAM stereo processing (line-by-line SDRAM reads/writes + DTCMRAM DSP)
    void process_block(const BlockIn& in, StereoFrame* out_buf, const size_t count);

    // Per-sample stereo processing wrapper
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
    float bloom_env() const { return _bloom_env; }
    float norm_phase(const size_t line_idx) const;
    float bin_rms(const size_t bin) const { return bin < kRingBins ? _bin_rms[bin] : 0.0f; }
    float mean_rms() const;
    float current_flake() const { return _disintegrator.active_flake(); }
    float current_wear() const { return 1.0f - _disintegrator.mean_health(); }
    size_t line_length(const size_t line_idx) const { return line_idx < kNumTankLines ? _len[line_idx] : kMinTankFrames; }
    bool is_ready() const { return _buf[0] != nullptr; }
#ifdef COSMOS_UNIT_TEST
    static void poison_scratch_for_test(const uint32_t even_word, const uint32_t odd_word);
#endif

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

    inline StereoFrame _read_line(const size_t i, const int32_t pos_int, const float pos_frac, const size_t len) const;
    inline StereoFrame _mix_output(const StereoFrame (&o)[kNumTankLines],
                                   const StereoFrame (&o2)[kNumTankLines],
                                   const float vis23,
                                   const float (&w2)[kNumTankLines],
                                   const float norm) const;
    inline void _compute_tap2_weights(const float bloom, const float scale, float (&w2)[kNumTankLines]) const;
    inline float _compute_mix_norm(const float vis23, const float (&w2)[kNumTankLines]) const;
    void _process_chunk(const BlockIn& in, const size_t off, StereoFrame* out_buf, const size_t n);
    void _clear_in_diff();
    void _clear_loop_diff();
    void _capture_xfade();
    void _reset_acc(const size_t i);
    void _reset_all_acc();
    void _reset_filters();

    static constexpr int32_t kXfadeSamples = 64; // ~1.33 ms immutable SRAM snapshot

    DeckRef      _ref;
    float        _sample_rate;
    float        _inv_sr;
    StereoFrame* _buf[kNumTankLines];
    size_t       _len[kNumTankLines];
    float        _inv_len[kNumTankLines];
    int32_t      _pos_int[kNumTankLines];
    float        _pos_frac[kNumTankLines];
    int32_t      _last_int[kNumTankLines];
    int32_t      _tap2_off[kNumTankLines];

    float        _speed;
    bool         _reverse;
    float        _damping_norm;
    float        _damp_alpha;
    float        _phantom_mix;
    float        _phantom_vis;
    float        _mod_phase[kNumTankLines];
    float        _mod_max_smooth;
    float        _blur_smooth;
    float        _last_mod_inc;
    bool         _mod_primed;

    // Rate-limited / crossfade-safe Size & Scale tracking (prevents xfade starvation on continuous CV)
    uint8_t      _scale_idx;
    float        _last_size_val;
    uint8_t      _pending_scale;
    float        _pending_size;
    bool         _size_pending;

    // Slow cloud-bloom envelope driving progressive golden-ratio secondary taps
    float        _bloom_env;
    float        _in_env_fast;
    float        _in_env_slow;
    float        _tank_env;
    float        _cached_mix_norm;
    uint8_t      _norm_decim;
    uint8_t      _heal_decim;

    // Cached unitary Givens-Hadamard coefficients (zero per-sample libm trig)
    float             _cached_blur;
    BlurMatrix::Coeff _cached_kb;

    // Per-line feedback damping LPF, 30 Hz DC blocker, and zero-SDRAM Grit wear LPF state
    float        _damp_lp_l[kNumTankLines];
    float        _damp_lp_r[kNumTankLines];
    float        _hp_x_l[kNumTankLines];
    float        _hp_y_l[kNumTankLines];
    float        _hp_x_r[kNumTankLines];
    float        _hp_y_r[kNumTankLines];
    StereoFrame  _wear_lp[kNumTankLines];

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

    // On-chip allpass diffusers (in zero-wait-state DTCMRAM on ARM; member arrays on host)
#ifndef __ARM_ARCH
    float        _in_diff_sram[kInDiffFloats];
    float        _loop_diff_sram[kLoopDiffFloats];
#endif
    float*       _in_diff_base;
    float*       _loop_diff_base;
    Allpass      _in_diff[kNumInDiffStages][2];
    Allpass      _loop_diff[kNumTankLines][2];

    uint8_t      _rms_decim[kNumTankLines];
    Disintegrate _disintegrator;
    std::array<float, kRingBins> _bin_rms;
};

} // namespace spotykach
