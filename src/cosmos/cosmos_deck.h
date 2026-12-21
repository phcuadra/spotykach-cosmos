#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include "nocopy.h"
#include "config.h"
#include "stereo_frame.h"
#include "drifting_line.h"
#include "reel_engine.h"
#include "smear_engine.h"
#include "chaotic_drift.h"
#include "blur_matrix.h"
#include "sup_com.h"
#include "giant_hall.h"
#include "dsp/filter.h"
#include "dsp/bbd_chorus.h"
#include "dsp/softswitch.h"
#include "dsp/smooth.h"

namespace spotykach {

class CosmosDeck {
public:
    enum class EngineMode : uint8_t {
        Cosmos = 0,
        Reel = 1,
        Smear = 2
    };

    enum class LengthScale : uint8_t {
        Short = 0,
        Medium = 1,
        Long = 2
    };

    enum class GritMode : uint8_t {
        Strata = 0,       // Per-line natural pass-count aging (short line crumbles faster)
        SyncAge = 1,      // Wall-clock normalized aging across coprime lines
        PhantomBleed = 2, // Subsurface pristine donor bleeding into eroding foreground via Blur x Drift
        TapeDrive = 3     // Warm analog tape drive + gentle patina without deep dropouts
    };

    enum class FluxMode : uint8_t {
        GiantHall = 0,
        Filter = 1,
        BbdChorus = 2
    };

    struct Params {
        DeckRef ref;
        float sample_rate;
        StereoFrame* line0_buf;
        StereoFrame* line1_buf;
        size_t line_capacity;
        float* hall_buf;
        StereoFrame* smear_buf = nullptr;
    };

    CosmosDeck();
    ~CosmosDeck() = default;

    void init(const Params& p);
    void clear();

    DeckRef ref() const { return _ref; }

    // Per-deck 3-way mode switch: Cosmos (2-line looper) / Reel (stereo tape slicer) / Smear (giant smearing reverb)
    void set_engine_mode(const EngineMode mode, const bool immediate = false);
    EngineMode engine_mode() const { return _req_engine_mode.load(std::memory_order_relaxed); }
    EngineMode audio_engine_mode() const { return _engine_mode; }
    bool is_reel_mode() const { return _req_engine_mode.load(std::memory_order_relaxed) == EngineMode::Reel; }
    bool is_smear_mode() const { return _req_engine_mode.load(std::memory_order_relaxed) == EngineMode::Smear; }
    bool is_audio_reel_mode() const { return _engine_mode == EngineMode::Reel; }
    bool is_audio_smear_mode() const { return _engine_mode == EngineMode::Smear; }
    bool is_mode_xfading() const { return _mode_w[static_cast<size_t>(_engine_mode)] < 1.0f; }
    bool needs_cosmos_audio() const {
        return _engine_mode == EngineMode::Cosmos || _mode_w[0] > 0.0f
            || (_melt_env > 0.0f && _melt_src == EngineMode::Cosmos);
    }
    bool needs_reel_audio() const {
        return _engine_mode == EngineMode::Reel || _mode_w[1] > 0.0f
            || (_melt_env > 0.0f && _melt_src == EngineMode::Reel);
    }
    bool needs_smear_audio() const {
        return _engine_mode == EngineMode::Smear || _mode_w[2] > 0.0f;
    }

    // Exclusive SDRAM lock during SD card WAV load/finalize (pauses audio ISR line access cleanly)
    void set_load_muting(const bool muting) { _load_muting.store(muting, std::memory_order_release); }
    bool is_load_muting() const { return _load_muting.load(std::memory_order_acquire); }
    void set_loading(const bool loading) { _loading.store(loading, std::memory_order_release); }
    bool is_loading() const { return _loading.load(std::memory_order_acquire); }
    bool is_output_silent() const { return _mute_switch.is_idle(); }

    // Parameter setters (all normalized 0..1)
    void set_length_scale(const LengthScale scale);
    LengthScale length_scale() const { return _scale; }

    void set_size_norm(const float norm);
    void set_size_mod(const float bipolar);

    void set_blur_norm(const float norm);
    void set_blur_mod(const float bipolar);
    float effective_blur() const;

    void set_feedback_norm(const float norm);
    void set_feedback_mod(const float bipolar);
    void set_dry_wet_norm(const float norm);
    float dry_wet_norm() const { return _dry_wet_norm; }

    void set_pitch_norm(const float norm);
    void set_voct_mult(const float mult);
    void set_line2_interval_norm(const float norm); // Alt+Pitch snapped musical ratio (Cosmos)
    uint8_t line2_interval_idx() const { return _line2_interval_idx; }
    void set_smear_damping_norm(const float norm);  // Alt+Pitch tank brightness/damping (Smear)
    float smear_damping_norm() const { return _req_smear_damp; }

    void set_supcom_norm(const float norm);
    void set_drift_rate_norm(const float norm);
    void set_drift_depth_norm(const float norm);

    // Reel Mode parameters & transport (shared Line 1 stereo SDRAM buffer)
    void set_reel_pos_norm(const float norm) { _reel.set_pos_norm(norm); }
    void set_reel_pos_mod(const float bipolar) { _reel.set_pos_mod(bipolar); }
    void set_reel_size_norm(const float norm) { _reel.set_size_norm(norm); }
    void set_reel_size_mod(const float bipolar) { _reel.set_size_mod(bipolar); }
    void set_reel_env_norm(const float norm) { _reel.set_env_norm(norm); }
    void set_reel_playing(const bool on, const bool immediate = false) { _reel.set_playing(on, immediate); }
    void toggle_reel_play() { _reel.toggle_playing(); }
    void set_reel_recording(const bool on, const bool immediate = false) { _reel.set_recording(on, immediate); }
    void toggle_reel_record() { _reel.toggle_recording(); }
    void retrigger_reel() { _reel.retrigger(); }
    const ReelEngine& reel() const { return _reel; }
    ReelEngine& reel() { return _reel; }
    const SmearEngine& smear() const { return _smear; }
    SmearEngine& smear() { return _smear; }

    // Transport & performance gestures
    void toggle_record();
    void set_record(const bool on);
    bool is_recording() const { return is_reel_mode() ? _reel.is_recording() : _req_rec_on.load(std::memory_order_relaxed); }

    void toggle_mute();
    void set_mute(const bool muted);
    bool is_muted() const { return _req_muted.load(std::memory_order_relaxed); }

    void set_reverse(const bool rev);
    void toggle_reverse() { set_reverse(!is_reverse()); }
    bool is_reverse() const { return _req_reverse.load(std::memory_order_relaxed); }

    void set_erase_held(const bool held);
    void set_clear_all_held(const bool held);
    bool is_erasing() const { return _erase_held || _clear_all_held; }

    // Grit (Disintegration / Phantom / Drive)
    GritMode grit_mode() const { return _grit_mode; }
    void set_grit_mode(const GritMode mode);
    void switch_grit_mode();
    void set_grit_on(const bool on);
    void toggle_grit_lock();
    bool is_grit_on() const { return _grit_switch.is_on(); }

    void set_grit_rate(const float norm);
    void set_grit_patch(const float norm);
    void set_grit_wear(const float norm);
    float grit_rate() const { return _lines[0].disintegrator().intensity(); }
    float grit_patch() const { return _lines[0].disintegrator().character(); }
    float grit_wear() const { return _lines[0].disintegrator().mix(); }

    // Flux (GiantHall / Live HPF-LPF Filter / BBD Stereo Chorus)
    FluxMode flux_mode() const { return _flux_mode; }
    void set_flux_mode(const FluxMode mode);
    void switch_flux_mode();
    void set_flux_on(const bool on);
    void toggle_flux_lock();
    bool is_flux_on() const { return _flux_switch.is_on(); }

    void set_flux_param1(const float norm); // Hall decay / Filter cutoff / Chorus rate
    void set_flux_param2(const float norm); // Hall damping / Filter Q / Chorus depth+warmth
    void set_flux_mix(const float norm);
    float flux_param1() const {
        if (_flux_mode == FluxMode::GiantHall) return _hall.decay();
        if (_flux_mode == FluxMode::Filter)    return _req_filt_cutoff;
        return _req_chor_rate;
    }
    float flux_param2() const {
        if (_flux_mode == FluxMode::GiantHall) return _hall.damping();
        if (_flux_mode == FluxMode::Filter)    return _req_filt_q;
        return _req_chor_depth;
    }
    float flux_mix() const {
        if (_flux_mode == FluxMode::GiantHall) return _hall.mix();
        if (_flux_mode == FluxMode::Filter)    return _req_filt_mix;
        return _req_chor_mix;
    }

    // WAV seeding (SD card load)
    void finalize_loaded_wav(const size_t loaded_frames, const bool line2_only);

    // Block-rate control staging buffer (1 LFO trig & 1 idle-decay per 96-sample block for ALL modes!)
    struct BlockCtrl {
        float rec[kAudioBlockSize];
        float fb[kAudioBlockSize];
        float erase[kAudioBlockSize];
        float grit_smear[kAudioBlockSize];
        float drift0_pan[kAudioBlockSize];
        float drift0_uni[kAudioBlockSize];
        float drift0_tap[kAudioBlockSize];
        float drift1_pan[kAudioBlockSize];
        float drift1_tap[kAudioBlockSize];
    };

    // Split per-sample & block-batched stages (orchestrated by CosmosCore)
    void apply_pending_controls();
    void begin_sample(const StereoFrame& dry_in, const bool frozen = false, const bool defer_smear_gate = false);
    void begin_block(const StereoFrame* dry_in,
                     BlockCtrl& ctrl,
                     const size_t n,
                     const bool frozen,
                     const bool defer_smear_gate,
                     const bool need_cos,
                     const bool need_reel);
    void begin_block_smear(const StereoFrame* dry_in,
                           float* rec_out,
                           float* fb_out,
                           float* erase_out,
                           float* drift_out,
                           float* grit_out,
                           const size_t n,
                           const bool frozen);
    void read_lines(StereoFrame& fb0, StereoFrame& fb1, StereoFrame& out0, StereoFrame& out1);
    void read_lines_tap(const float tap0, const float tap1, StereoFrame& fb0, StereoFrame& fb1, StereoFrame& out0, StereoFrame& out1);
    void read_lines(StereoFrame& out0, StereoFrame& out1);
    void route_internal_blur(const StereoFrame& r0, const StereoFrame& r1, StereoFrame& fb0, StereoFrame& fb1);
    void route_internal_blur_cs(const BlurMatrix::Coeff& k, const StereoFrame& r0, const StereoFrame& r1, StereoFrame& fb0, StereoFrame& fb1);
    void write_lines(const StereoFrame& fb_in0, const StereoFrame& fb_in1, const StereoFrame& dry_in, const bool frozen);
    void write_lines_ctrl(const StereoFrame& fb_in0,
                          const StereoFrame& fb_in1,
                          const StereoFrame& dry_in,
                          const float cur_fb,
                          const float cur_rec,
                          const float cur_erase,
                          const bool frozen);
    void process_cosmos_frozen_block(const BlockCtrl& ctrl, StereoFrame* cos_wet_out, const size_t n);
    void read_lines_block(const BlockCtrl& ctrl,
                          StereoFrame* fb0,
                          StereoFrame* fb1,
                          StereoFrame* sh0,
                          StereoFrame* sh1,
                          const size_t n);
    void write_lines_block(StereoFrame* fb_in0,
                           StereoFrame* fb_in1,
                           const StereoFrame* dry_in,
                           const BlockCtrl& ctrl,
                           const bool frozen,
                           const size_t n);
    StereoFrame process_reel(const StereoFrame& dry_in, const bool frozen);
    StereoFrame process_reel_ctrl(const StereoFrame& dry_in,
                                  const float cur_fb,
                                  const float cur_erase,
                                  const float pan0,
                                  const float tap0,
                                  const bool frozen);
    StereoFrame process_smear(const StereoFrame& dry_in,
                              const StereoFrame& cos_wet,
                              const StereoFrame& reel_wet,
                              const StereoFrame& coupled_in,
                              const bool frozen);
    void process_smear_block(const StereoFrame* dry_in,
                             const StereoFrame* cos_wet,
                             const StereoFrame* reel_wet,
                             const StereoFrame* coupled_in,
                             const float* rec_gate,
                             const float* fb_gain,
                             const float* erase_mult,
                             const float* drift_uni,
                             const float* grit_gate,
                             StereoFrame* smear_out,
                             const size_t n,
                             const bool frozen);
    StereoFrame render_cosmos_wet(const StereoFrame& r0, const StereoFrame& r1);
    StereoFrame render_cosmos_wet_pan(const StereoFrame& r0, const StereoFrame& r1, const float pan0, const float pan1);
    StereoFrame render_deck_output(const StereoFrame& cos_wet,
                                   const StereoFrame& reel_wet,
                                   const StereoFrame& smear_wet,
                                   const StereoFrame& dry_in);
    void render_deck_output_block(const StereoFrame* cos_wet,
                                  const StereoFrame* reel_wet,
                                  const StereoFrame* smear_wet,
                                  const StereoFrame* dry_in,
                                  StereoFrame* out_buf,
                                  const size_t n);
    StereoFrame render_deck_output(const StereoFrame& cos_wet, const StereoFrame& reel_wet, const StereoFrame& dry_in);
    StereoFrame render_output(const StereoFrame& r0, const StereoFrame& r1, const StereoFrame& dry_in);

    float cur_rec_gate() const  { return _cur_rec_gate; }
    float cur_fb() const        { return _cur_fb; }
    float cur_erase() const     { return _cur_erase; }
    float cur_grit_gate() const { return _cur_grit_gate; }

    // Telemetry for Palimpsest cross-deck VCA & LED rings
    DriftingLine& line(const size_t idx) { return _lines[idx & 1]; }
    const DriftingLine& line(const size_t idx) const { return _lines[idx & 1]; }

    float active_flake() const;
    float cumulative_wear() const;
    float grit_activity() const;
    float drift_visual() const { return _drift[0].unipolar(); }

private:
    NOCOPY(CosmosDeck)

    void _update_lengths(const bool hard = false);
    void _update_speeds();

    static constexpr int32_t kModeXfadeSamples = 1920; // 40 ms click-free Cosmos <-> Reel <-> Smear crossfade @ 48 kHz
    static constexpr float   kModeXfadeStep    = 1.0f / static_cast<float>(kModeXfadeSamples);
    static constexpr float   kMeltStep         = 1.0f / (1.25f * kSampleRate); // 1.25 s Melt-In feed into Smear
    static constexpr float   kMeltAttackInv    = 1.25f / 0.025f;               // 25 ms smoothstep fade-in (zero t=0 tank step click)
    static constexpr float   kMeltGain         = 1.50f;                        // Unity loudness match on full Cosmos/Reel -> Smear handoff

    DeckRef _ref;
    float   _sample_rate;

    std::array<DriftingLine, kLinesPerDeck> _lines;
    ReelEngine  _reel;
    SmearEngine _smear;
    std::array<ChaoticDrift, kLinesPerDeck> _drift;
    SupCom      _supcom;
    GiantHall   _hall;
    Filter      _filter;
    BbdChorus   _chorus;

    SoftSwitch _rec_switch;
    SoftSwitch _mute_switch;
    SoftSwitch _grit_switch;
    SoftSwitch _flux_switch;

    OnePoleSmoother _fb_smooth;
    OnePoleSmoother _erase_smooth;
    OnePoleSmoother _phantom_out_smooth;

    EngineMode  _engine_mode;
    LengthScale _scale;
    GritMode    _grit_mode;
    FluxMode    _flux_mode;

    // Audio-thread staged command atomics (eliminates main-loop vs. 1 kHz ISR torn-state races)
    std::atomic<EngineMode> _req_engine_mode;
    std::atomic<bool>       _req_engine_imm;
    std::atomic<bool>       _engine_mode_dirty;
    std::atomic<bool>       _len_dirty;
    std::atomic<bool>       _speed_dirty;
    std::atomic<bool>       _req_reverse;
    std::atomic<bool>       _rev_dirty;
    std::atomic<bool>       _req_rec_on;
    std::atomic<bool>       _rec_dirty;
    std::atomic<bool>       _req_muted;
    std::atomic<bool>       _mute_dirty;
    std::atomic<bool>       _filt_dirty;
    std::atomic<bool>       _chor_dirty;
    std::atomic<bool>       _smear_damp_dirty;
    std::atomic<bool>       _load_muting;
    std::atomic<bool>       _loading;

    float   _req_filt_cutoff; // Staged Filter cutoff [0..1] applied atomically on audio thread
    float   _req_filt_q;      // Staged Filter resonance [0..0.9] applied atomically on audio thread
    float   _req_filt_mix;    // Staged Filter mix [0..1] applied atomically on audio thread
    bool    _filter_active;   // Tracks active Filter processing so biquad state clears on idle

    float   _req_chor_rate;   // Staged BbdChorus rate [0..1] applied atomically on audio thread
    float   _req_chor_depth;  // Staged BbdChorus depth [0..1] applied atomically on audio thread
    float   _req_chor_mix;    // Staged BbdChorus mix [0..1] applied atomically on audio thread
    bool    _chorus_active;   // Tracks active BbdChorus processing so delay line clears on idle

    float   _req_smear_damp;  // Staged Smear Alt+Pitch tank damping [0..1]

    float      _mode_w[3];       // Continuous 40 ms crossfade weights [Cosmos, Reel, Smear]
    float      _melt_env;        // 250 ms cosine-tapered Melt-In send when flipping Cosmos/Reel -> Smear
    EngineMode _melt_src;        // Source engine feeding Melt-In into Smear
    float      _phantom_fb_mix;  // Continuous [0 = Givens .. 1 = PhantomBleed] 4 ms feedback crossfade
    float      _flux_w[3];       // Continuous 4 ms Flux mode weights [GiantHall, Filter, BbdChorus]

    // Per-sample shared control state computed once in begin_sample()
    float   _cur_rec_gate;
    float   _cur_fb;
    float   _cur_erase;
    float   _cur_grit_gate;

    size_t _base_len[kLinesPerDeck];
    bool   _has_wav_seed;

    float  _size_norm;
    float  _size_mod;
    float  _blur_norm;
    float  _blur_mod;
    float  _fb_norm;
    float  _fb_mod;
    float  _dry_wet_norm;
    float  _pitch_norm;
    float  _voct_mult;
    float  _drift_rate_norm;
    float  _drift_depth_norm;
    uint8_t _line2_interval_idx;

    bool _rec_on;
    bool _muted;
    bool _reverse;
    bool _erase_held;
    bool _clear_all_held;

    bool _grit_on;
    bool _grit_lock;
    bool _flux_on;
    bool _flux_lock;
};

} // namespace spotykach
