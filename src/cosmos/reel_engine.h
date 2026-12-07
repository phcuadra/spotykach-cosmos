#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include "nocopy.h"
#include "config.h"
#include "stereo_frame.h"
#include "drifting_line.h"
#include "dsp/softswitch.h"

namespace spotykach {

/**
 * ReelEngine: Single-voice full-stereo tape reel looper operating directly on a
 * shared DriftingLine SDRAM buffer (Option 2A) for zero-copy, instant handoff
 * between Spotykach Reel Mode and Cosmos Mode.
 *
 * Controls:
 *   - Pos  [0..1]: Loop start position on tape
 *   - Size [0..1]: Loop window length (40 ms .. 100% of tape length)
 *   - Pitch      : Stereo tape varispeed (pitch & speed bound, 0.125x .. 3.0x)
 *   - Env  [0..1]: Loop boundary fade / rhythmic window shaping
 *   - Play       : Smooth Play / Stop
 *   - Alt + Play : Manual Record / Overdub into shared stereo tape buffer
 *   - Rev        : 40 ms crossfaded Reverse
 *   - Seq        : Tap to retrigger playhead to Pos (40 ms crossfaded)
 *   - Shared Grit (Disintegration) & Flux (GiantHall / Filter) via CosmosDeck
 */
class ReelEngine {
public:
    ReelEngine();
    ~ReelEngine() = default;

    void init(DriftingLine* shared_line, const float sample_rate);

    // Must be called from the audio thread (or before audio starts)
    void sync_from_line();
    void apply_pending();

    // Thread/ISR-safe parameter & transport setters (staged & applied atomically on audio thread)
    void set_pos_norm(const float norm);
    void set_pos_mod(const float bipolar);
    void set_size_norm(const float norm);
    void set_size_mod(const float bipolar);
    void set_env_norm(const float norm);
    void set_speed(const float speed);
    void set_reverse(const bool rev);

    // Transport (Option 3A: manual Play/Stop + manual Alt+Play Record/Overdub)
    void set_playing(const bool on, const bool immediate = false);
    void toggle_playing() { set_playing(!_req_playing.load(std::memory_order_relaxed)); }
    bool is_playing() const { return _req_playing.load(std::memory_order_relaxed); }
    bool play_gate_active() const { return _playing || !_play_switch.is_idle(); }

    void set_recording(const bool on, const bool immediate = false);
    void toggle_recording() { set_recording(!_req_recording.load(std::memory_order_relaxed)); }
    bool is_recording() const { return _req_recording.load(std::memory_order_relaxed); }

    void retrigger();

    // Per-sample stereo processing: reads windowed tape, applies optional overdub/erosion/clear,
    // and returns stereo playback audio (ready for shared pan / Flux / Dry-Wet in CosmosDeck).
    StereoFrame process(const StereoFrame& dry_in,
                        const float fb_gain,
                        const float erase_mult,
                        const bool drive_only,
                        const bool frozen,
                        const float micro_tap_offset = 0.0f);

    // LED ring telemetry (all normalized [0, 1])
    float norm_pos() const;
    float norm_win_start() const;
    float norm_win_size() const;

private:
    NOCOPY(ReelEngine)

    void _reset_acc();
    void _reset_hp();
    void _update_window(const bool allow_xfade);
    void _do_retrigger();
    void _start_xfade(const int32_t xfade_samples, const bool advance_one_step);
    void _capture_xfade(int32_t abs_int,
                        float frac,
                        const int32_t tape_len,
                        const int32_t xfade_samples,
                        const bool advance_one_step);
    StereoFrame _read_abs(const int32_t abs_int, const float frac, const int32_t tape_len) const;
    void _write_abs(const int32_t abs_idx,
                    const int32_t tape_len,
                    const StereoFrame& fb_sample,
                    const StereoFrame& dry_in,
                    const float fb_gain,
                    const float rec_gate,
                    const float erase_mult,
                    const bool drive_only);

    static constexpr int32_t kMinWinFrames = 1920; // 40 ms minimum sub-window @ 48 kHz
    static constexpr int32_t kSwitchXfade  = 256;  // ~5.3 ms immutable snapshot crossfade for reverse / retrigger
    static constexpr int32_t kWrapXfade    = 256;  // ~5.3 ms immutable snapshot crossfade for loop-wrap & window jumps
    static constexpr int32_t kMinXfade     = 32;   // ~0.67 ms floor so inv_xfade stays well-conditioned

    DriftingLine* _line;
    float         _sample_rate;

    // Staged parameter requests (written by main loop / CV, consumed on audio thread in apply_pending)
    float _req_pos_norm;
    float _req_pos_mod;
    float _req_size_norm;
    float _req_size_mod;
    float _req_env_norm;
    float _req_speed;
    std::atomic<bool> _req_reverse;
    std::atomic<bool> _req_playing;
    std::atomic<bool> _req_play_imm;
    std::atomic<bool> _req_recording;
    std::atomic<bool> _req_rec_imm;

    std::atomic<bool> _win_dirty;
    std::atomic<bool> _env_dirty;
    std::atomic<bool> _rev_dirty;
    std::atomic<bool> _play_dirty;
    std::atomic<bool> _rec_dirty;
    std::atomic<bool> _retrigger_pending;

    // Audio-thread active parameters
    float   _env_norm;
    float   _env_edge;
    float   _inv_env_edge;
    float   _speed;
    bool    _reverse;

    size_t  _cached_tape_len;
    int32_t _win_start;
    int32_t _win_len;
    float   _inv_win_len;
    float   _inv_tape_len;

    // Playhead relative to _win_start in [0, _win_len)
    int32_t _rel_int;
    float   _rel_frac;
    int32_t _clear_cursor;
    float   _env_smooth;      // ~1.5 ms slew preventing 1-sample clicks on sudden Pos/Size jumps
    float   _last_micro_tap;  // Last ahead-of-head shimmer offset (samples) for seamless xfade capture

    // Pre-snapshotted immutable outgoing crossfade buffer (immune to write-behind & Pos/Size/Retrigger collisions)
    StereoFrame _last_out;       // Last pre-play_gate stereo output sample for seamless overlap capture
    int32_t     _xfade_idx;
    int32_t     _xfade_rem;
    float       _inv_xfade_total;
    StereoFrame _xfade_buf[kWrapXfade];

    // Feedback DC blocker state (matches DriftingLine warmth)
    float   _hp_x_l;
    float   _hp_y_l;
    float   _hp_x_r;
    float   _hp_y_r;

    // Fractional write accumulator for speeds < 1.0x
    StereoFrame _acc_fb;
    StereoFrame _acc_rec;
    float       _acc_rec_gate;
    float       _acc_erase;
    int32_t     _acc_count;

    SoftSwitch _play_switch;
    SoftSwitch _rec_switch;
    bool       _playing;
    bool       _recording;
};

} // namespace spotykach
