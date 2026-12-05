#pragma once

#include <array>
#include <cstdint>
#include "nocopy.h"
#include "config.h"
#include "stereo_frame.h"
#include "drifting_line.h"
#include "chaotic_drift.h"
#include "blur_matrix.h"
#include "sup_com.h"
#include "giant_hall.h"
#include "dsp/filter.h"
#include "dsp/softswitch.h"
#include "dsp/smooth.h"

namespace spotykach {

class CosmosDeck {
public:
    enum class LengthScale : uint8_t {
        Short = 0,
        Medium = 1,
        Long = 2
    };

    enum class GritMode : uint8_t {
        Strata = 0,       // Per-line natural pass-count aging (short line crumbles faster)
        SyncAge = 1,      // Wall-clock normalized aging across coprime lines
        PhantomBleed = 2, // Line 2 muted from output; bleeds into Line 1 via Blur x Drift
        TapeDrive = 3     // Warm analog tape drive + gentle patina without deep dropouts
    };

    enum class FluxMode : uint8_t {
        GiantHall = 0,
        Filter = 1
    };

    struct Params {
        DeckRef ref;
        float sample_rate;
        StereoFrame* line0_buf;
        StereoFrame* line1_buf;
        size_t line_capacity;
        float* hall_buf;
    };

    CosmosDeck();
    ~CosmosDeck() = default;

    void init(const Params& p);
    void clear();

    DeckRef ref() const { return _ref; }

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

    void set_pitch_norm(const float norm);
    void set_voct_mult(const float mult);
    void set_line2_interval_norm(const float norm); // Alt+Pitch snapped musical ratio
    uint8_t line2_interval_idx() const { return _line2_interval_idx; }

    void set_supcom_norm(const float norm);
    void set_drift_rate_norm(const float norm);
    void set_drift_depth_norm(const float norm);

    // Transport & performance gestures
    void toggle_record();
    void set_record(const bool on);
    bool is_recording() const { return _rec_on; }

    void toggle_mute();
    void set_mute(const bool muted);
    bool is_muted() const { return _muted; }

    void set_reverse(const bool rev);
    void toggle_reverse() { set_reverse(!is_reverse()); }
    bool is_reverse() const { return _reverse; }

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

    // Flux (GiantHall / Live HPF-LPF Filter)
    FluxMode flux_mode() const { return _flux_mode; }
    void set_flux_mode(const FluxMode mode);
    void switch_flux_mode();
    void set_flux_on(const bool on);
    void toggle_flux_lock();
    bool is_flux_on() const { return _flux_switch.is_on(); }

    void set_flux_param1(const float norm); // Hall decay / Filter cutoff
    void set_flux_param2(const float norm); // Hall damping / Filter Q
    void set_flux_mix(const float norm);
    float flux_param1() const { return _flux_mode == FluxMode::GiantHall ? _hall.decay() : _filter.cutoff(); }
    float flux_param2() const { return _flux_mode == FluxMode::GiantHall ? _hall.damping() : _filter.q(); }
    float flux_mix() const { return _flux_mode == FluxMode::GiantHall ? _hall.mix() : _filter.mix(); }

    // WAV seeding (SD card load)
    void finalize_loaded_wav(const size_t loaded_frames, const bool line2_only);

    // Split per-sample stages (orchestrated by CosmosCore so 4x4 coupled Blur works seamlessly)
    void read_lines(StereoFrame& fb0, StereoFrame& fb1, StereoFrame& out0, StereoFrame& out1);
    void read_lines(StereoFrame& out0, StereoFrame& out1);
    void route_internal_blur(const StereoFrame& r0, const StereoFrame& r1, StereoFrame& fb0, StereoFrame& fb1);
    void route_internal_blur_cs(const BlurMatrix::Coeff& k, const StereoFrame& r0, const StereoFrame& r1, StereoFrame& fb0, StereoFrame& fb1);
    void write_lines(const StereoFrame& fb_in0, const StereoFrame& fb_in1, const StereoFrame& dry_in, const bool frozen);
    StereoFrame render_output(const StereoFrame& r0, const StereoFrame& r1, const StereoFrame& dry_in);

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

    DeckRef _ref;
    float   _sample_rate;

    std::array<DriftingLine, kLinesPerDeck> _lines;
    std::array<ChaoticDrift, kLinesPerDeck> _drift;
    SupCom     _supcom;
    GiantHall  _hall;
    Filter     _filter;

    SoftSwitch _rec_switch;
    SoftSwitch _mute_switch;
    SoftSwitch _grit_switch;
    SoftSwitch _flux_switch;

    OnePoleSmoother _fb_smooth;
    OnePoleSmoother _erase_smooth;
    OnePoleSmoother _phantom_out_smooth;

    LengthScale _scale;
    GritMode    _grit_mode;
    FluxMode    _flux_mode;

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
