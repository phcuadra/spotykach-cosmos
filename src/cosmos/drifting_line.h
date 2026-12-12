#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "nocopy.h"
#include "config.h"
#include "stereo_frame.h"
#include "disintegrate.h"

namespace spotykach {

/**
 * DriftingLine: Circular stereo SDRAM tape delay line supporting:
 *   - Fractional varispeed (0.25x .. 2.5x) via linear interpolation
 *   - Click-free 40ms dual-tap crossfades on Reverse and Length changes
 *   - Exact once-per-frame write-behind (Feedback + Blur -> Disintegrate -> Live Record)
 *   - Sculptural Erase and Momentary Freeze
 *   - 32-bin live RMS energy map for LED ring visualization
 */
class DriftingLine {
public:
    DriftingLine();
    ~DriftingLine() = default;

    void init(StereoFrame* buf, const size_t capacity, const float sample_rate, const uint32_t seed_salt);
    void clear();

    // Sets active circular length with click-free dual-tap crossfade
    void set_length(const size_t new_len, const bool hard = false);
    size_t length() const { return _len; }
    size_t target_length() const { return _target_len; }
    size_t capacity() const { return _capacity; }

    void set_speed(const float speed);
    float speed() const { return _speed; }

    void set_reverse(const bool rev, const bool hard = false);
    bool is_reverse() const { return _reverse; }
    void cancel_xfade();

    // Normalised playhead position [0, 1)
    float norm_pos() const;
    void sync_pos_norm(const float norm);

    // Step 1 of audio sample: read stereo output at current readhead (+ optional ahead-of-head micro-tap shimmer)
    StereoFrame read(const float micro_tap_offset = 0.0f);
    void read_pair(const float micro_tap_offset, StereoFrame& fb_out, StereoFrame& shimmer_out);

    // Step 2 of audio sample: advance playhead and write feedback + disintegration + live input behind head
    void advance_and_write(const StereoFrame& fb_only,
                           const StereoFrame& rec_in,
                           const float rec_gate,
                           const float erase_mult,
                           const float disintegrate_rate_scale,
                           const bool drive_only,
                           const bool frozen);

    // Block-batched read-only sequential SDRAM read + playhead advance (for Cosmos Melt-In & outgoing crossfade)
    void read_block_frozen(const float* micro_tap, StereoFrame* sh_out, const size_t n);

    // Block-batched active Cosmos sequential SDRAM read & write (zero bank-bouncing & zero SDRAM neighbor reads!)
    void read_block(const float* micro_tap, StereoFrame* fb_out, StereoFrame* sh_out, const size_t n);
    void write_block(const StereoFrame* fb_only,
                     const StereoFrame* rec_in,
                     const float* rec_gate,
                     const float* erase_mult,
                     const float disintegrate_rate_scale,
                     const bool drive_only,
                     const bool frozen,
                     const size_t n);

    // WAV loading helpers
    StereoFrame* raw() { return _buf; }
    const StereoFrame* raw() const { return _buf; }
    void finalize_loaded_wav(const size_t loaded_frames);
    void seed_coprime_copy_from(const DriftingLine& src);
    void recompute_bin_rms();
    void update_bin_rms_frame(const int32_t idx);

    // Accessors for Disintegrate & LED visualization
    Disintegrate& disintegrator() { return _disintegrator; }
    const Disintegrate& disintegrator() const { return _disintegrator; }

    float bin_rms(const size_t bin) const { return bin < kRingBins ? _bin_rms[bin] : 0.0f; }
    float mean_rms() const;
    float current_wear() const { return _disintegrator.wear_at(norm_pos()); }
    float current_flake() const { return _disintegrator.active_flake(); }

private:
    NOCOPY(DriftingLine)

    StereoFrame _read_at(const int32_t pos_int, const float pos_frac, const size_t len) const;
    void _write_frame_at(const int32_t idx,
                         const StereoFrame& fb_only,
                         const StereoFrame& rec_in,
                         const float rec_gate,
                         const float erase_mult,
                         const float disintegrate_rate_scale,
                         const bool drive_only);
    void _start_xfade();
    void _update_len_cache();
    void _reset_acc();

    static constexpr int32_t kXfadeSamples = 256; // ~5.3 ms @ 48 kHz (immutable snapshot eliminates write-behind collisions)

    StereoFrame* _buf;
    size_t       _capacity;
    size_t       _len;
    size_t       _target_len;
    float        _inv_len;
    float        _bins_per_frame;
    float        _sample_rate;

    int32_t      _pos_int;
    float        _pos_frac;
    int32_t      _last_int;
    float        _speed;
    bool         _reverse;

    // Pre-snapshotted immutable outgoing crossfade buffers (immune to write-behind & length shrinks)
    float        _last_micro_tap;
    StereoFrame  _last_fb_out;
    StereoFrame  _last_sh_out;
    int32_t      _xfade_idx;
    int32_t      _xfade_rem;
    StereoFrame  _xfade_fb[kXfadeSamples];
    StereoFrame  _xfade_sh[kXfadeSamples];

    // Fractional accumulator for speeds < 1.0x (ensures once-per-frame write-behind)
    StereoFrame  _acc_fb;
    StereoFrame  _acc_rec;
    float        _acc_rec_gate;
    float        _acc_erase;
    int32_t      _acc_count;

    // Per-line feedback DC/anti-mud 1-pole HPF state
    float        _hp_x_l;
    float        _hp_y_l;
    float        _hp_x_r;
    float        _hp_y_r;
    StereoFrame  _wear_lp;
    uint8_t      _rms_decim;

    Disintegrate _disintegrator;
    std::array<float, kRingBins> _bin_rms;
};

} // namespace spotykach
