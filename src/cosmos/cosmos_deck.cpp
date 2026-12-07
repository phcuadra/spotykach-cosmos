#include "cosmos_deck.h"
#include "fast_math.h"
#include <algorithm>
#include <cmath>

using namespace spotykach;

namespace {

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// Prime-second coprime line lengths @ 48 kHz for Deck A (nimble) and Deck B (tidal)
static constexpr float kDeckALengthsSec[3][2] = {
    { 1.97f,  2.63f }, // Short
    { 4.19f,  6.13f }, // Medium
    { 9.77f, 14.53f }  // Long
};

static constexpr float kDeckBLengthsSec[3][2] = {
    {  3.53f,  4.67f }, // Short
    {  8.87f, 13.21f }, // Medium
    { 13.61f, 19.93f }  // Long
};

// Snapped musical interval ratios for Alt + Pitch (Line 2 harmony / shimmer canons)
static constexpr float kIntervalRatios[5] = {
    0.5f,        // -12 st (sub-octave)
    0.66741993f, // -7 st  (fourth below / fifth down)
    1.0f,        // Unison
    1.49830708f, // +7 st  (fifth up)
    2.0f         // +12 st (octave shimmer)
};

// 4 ms linear crossfade step @ 48 kHz for live PhantomBleed feedback & Flux mode switches
static constexpr float kFastModeXfadeStep = 1.0f / (0.004f * kSampleRate);

inline StereoFrame pan_stereo(const StereoFrame& in, const float pan_bipolar)
{
    // Equal-power stereo balance/panning preserving stereo width while drifting L <-> R
    const float p = clamp01(0.5f * (pan_bipolar + 1.0f)); // 0 = hard L, 0.5 = center, 1 = hard R
    float sr = 0.0f, cl = 0.0f;
    fast_sincos_qturn(p, sr, cl);
    const float gl = cl * 1.41421356f;
    const float gr = sr * 1.41421356f;
    // Slight stereo cross-blend at extreme pans so mono-sided signals still sweep across the field
    const float mono = 0.5f * (in.l + in.r);
    const float side_blend = std::fabs(pan_bipolar) * 0.45f;
    const float src_l = in.l * (1.0f - side_blend) + mono * side_blend;
    const float src_r = in.r * (1.0f - side_blend) + mono * side_blend;
    return { src_l * gl, src_r * gr };
}

} // namespace

CosmosDeck::CosmosDeck():
_ref                { DeckRef::A },
_sample_rate        { kSampleRate },
_engine_mode        { EngineMode::Cosmos },
_scale              { LengthScale::Medium },
_grit_mode          { GritMode::Strata },
_flux_mode          { FluxMode::GiantHall },
_req_engine_mode    { EngineMode::Cosmos },
_req_engine_imm     { false },
_engine_mode_dirty  { false },
_len_dirty          { false },
_speed_dirty        { false },
_req_reverse        { false },
_rev_dirty          { false },
_req_rec_on         { false },
_rec_dirty          { false },
_req_muted          { false },
_mute_dirty         { false },
_filt_dirty         { false },
_load_muting        { false },
_loading            { false },
_req_filt_cutoff    { 0.5f },
_req_filt_q         { 0.0f },
_req_filt_mix       { 1.0f },
_filter_active      { false },
_mode_mix           { 0.0f },
_phantom_fb_mix     { 0.0f },
_flux_mode_mix      { 0.0f },
_cur_rec_gate       { 0.0f },
_cur_fb             { 1.0f },
_cur_erase          { 1.0f },
_base_len           { 48000 * 4, 48000 * 6 },
_has_wav_seed       { false },
_size_norm          { 0.5f },
_size_mod           { 0.0f },
_blur_norm          { 0.25f },
_blur_mod           { 0.0f },
_fb_norm            { 1.0f },
_fb_mod             { 0.0f },
_dry_wet_norm       { 0.65f },
_pitch_norm         { 0.5f },
_voct_mult          { 1.0f },
_line2_interval_idx { 2 }, // Unison
_rec_on             { false },
_muted              { false },
_reverse            { false },
_erase_held         { false },
_clear_all_held     { false },
_grit_on            { false },
_grit_lock          { false },
_flux_on            { false },
_flux_lock          { false }
{}

void CosmosDeck::init(const Params& p)
{
    _ref = p.ref;
    _sample_rate = p.sample_rate > 1000.0f ? p.sample_rate : kSampleRate;

    const uint32_t salt_base = (_ref == DeckRef::A) ? 0x6D2B79F5u : 0x9E3779B9u;
    _lines[0].init(p.line0_buf, p.line_capacity, _sample_rate, salt_base ^ 0x11111111u);
    _lines[1].init(p.line1_buf, p.line_capacity, _sample_rate, salt_base ^ 0x5A5A5A5Au);

    // Distinct irrational logistic-map seeds & initial phases keep all 4 lines asynchronous
    if (_ref == DeckRef::A) {
        _drift[0].init(_sample_rate, 0.3719f, 0.00f);
        _drift[1].init(_sample_rate, 0.6183f, 0.31f);
    }
    else {
        _drift[0].init(_sample_rate, 0.2891f, 0.57f);
        _drift[1].init(_sample_rate, 0.7843f, 0.83f);
    }

    _supcom.init(_sample_rate);
    _hall.init(_sample_rate, p.hall_buf);
    _filter.init(_sample_rate);
    _filter.set_mix(1.0f);

    _rec_switch.init(_sample_rate);
    _mute_switch.init(_sample_rate);
    _grit_switch.init(_sample_rate);
    _flux_switch.init(_sample_rate);

    _fb_smooth.init(_sample_rate);
    _erase_smooth.init(_sample_rate);
    _phantom_out_smooth.init(_sample_rate);
    _fb_smooth.reset(1.0f);
    _erase_smooth.reset(1.0f);
    _phantom_out_smooth.reset(1.0f);

    _mute_switch.set_on(true, true); // Unmuted by default (1.0 = audible)
    _rec_switch.set_on(false, true);
    _grit_switch.set_on(false, true);
    _flux_switch.set_on(false, true);

    _engine_mode = EngineMode::Cosmos;
    _req_engine_mode.store(EngineMode::Cosmos, std::memory_order_relaxed);
    _req_engine_imm.store(false, std::memory_order_relaxed);
    _engine_mode_dirty.store(false, std::memory_order_relaxed);
    _len_dirty.store(false, std::memory_order_relaxed);
    _speed_dirty.store(false, std::memory_order_relaxed);
    _req_reverse.store(false, std::memory_order_relaxed);
    _rev_dirty.store(false, std::memory_order_relaxed);
    _req_rec_on.store(false, std::memory_order_relaxed);
    _rec_dirty.store(false, std::memory_order_relaxed);
    _req_muted.store(false, std::memory_order_relaxed);
    _mute_dirty.store(false, std::memory_order_relaxed);
    _filt_dirty.store(false, std::memory_order_relaxed);
    _load_muting.store(false, std::memory_order_relaxed);
    _loading.store(false, std::memory_order_relaxed);
    _req_filt_cutoff = _filter.cutoff();
    _req_filt_q = _filter.q();
    _req_filt_mix = _filter.mix();
    _filter_active = false;
    _mode_mix = 0.0f;
    _phantom_fb_mix = (_grit_mode == GritMode::PhantomBleed) ? 1.0f : 0.0f;
    _flux_mode_mix = (_flux_mode == FluxMode::Filter) ? 1.0f : 0.0f;

    _update_lengths(true);
    _reel.init(&_lines[0], _sample_rate);
    _update_speeds();
}

void CosmosDeck::clear()
{
    _lines[0].clear();
    _lines[1].clear();
    _hall.clear();
    _filter.reset();
    _filter_active = false;
    _has_wav_seed = false;
    _update_lengths(true);
    _reel.sync_from_line();
}

void CosmosDeck::set_engine_mode(const EngineMode mode, const bool immediate)
{
    // Strict edge-triggered check: never re-run on repeated main-loop switch polls while dirty
    if (mode == _req_engine_mode.load(std::memory_order_relaxed)) return;

    if (mode == EngineMode::Reel) {
        // Use smooth 4 ms SoftSwitch ramps (unless boot immediate) to avoid bounce/preemption clicks
        _reel.set_playing(true, immediate);
        _reel.set_recording(false, immediate);
        _req_rec_on.store(false, std::memory_order_relaxed);
        _rec_dirty.store(true, std::memory_order_release);
    }
    else {
        _reel.set_recording(false, immediate);
    }

    _req_engine_mode.store(mode, std::memory_order_relaxed);
    _req_engine_imm.store(immediate, std::memory_order_relaxed);
    _engine_mode_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::set_length_scale(const LengthScale scale)
{
    if (scale == _scale) return;
    _scale = scale;
    _len_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::set_size_norm(const float norm)
{
    const float c = clamp01(norm);
    if (std::fabs(c - _size_norm) < 1e-4f) return;
    _size_norm = c;
    _len_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::set_size_mod(const float bipolar)
{
    const float v = std::fabs(bipolar) < 0.01f ? 0.0f : bipolar;
    if (std::fabs(v - _size_mod) < 1e-4f) return;
    _size_mod = v;
    _len_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::_update_lengths(const bool hard)
{
    const float size_val = clamp01(_size_norm + _size_mod * 0.5f);
    // Exponential scale around noon (0.5 -> ~0.87x; 0.0 -> 0.5x; 1.0 -> 1.5x)
    const float scale_mult = 0.5f * std::pow(3.0f, size_val);

    if (_has_wav_seed) {
        // Scale relative to loaded WAV lengths while keeping their coprime relationship
        static constexpr float kScaleMult[3] = { 0.5f, 1.0f, 1.35f };
        const float sm = kScaleMult[static_cast<uint8_t>(_scale)] * scale_mult;
        _lines[0].set_length(static_cast<size_t>(_base_len[0] * sm), hard);
        _lines[1].set_length(static_cast<size_t>(_base_len[1] * sm), hard);
    }
    else {
        const auto& tbl = (_ref == DeckRef::A) ? kDeckALengthsSec : kDeckBLengthsSec;
        const uint8_t s = static_cast<uint8_t>(_scale);
        _base_len[0] = static_cast<size_t>(tbl[s][0] * _sample_rate);
        _base_len[1] = static_cast<size_t>(tbl[s][1] * _sample_rate);
        _lines[0].set_length(static_cast<size_t>(_base_len[0] * scale_mult), hard);
        _lines[1].set_length(static_cast<size_t>(_base_len[1] * scale_mult), hard);
    }
}

void CosmosDeck::set_blur_norm(const float norm)
{
    _blur_norm = clamp01(norm);
}

void CosmosDeck::set_blur_mod(const float bipolar)
{
    _blur_mod = std::fabs(bipolar) < 0.01f ? 0.0f : bipolar;
}

float CosmosDeck::effective_blur() const
{
    return clamp01(_blur_norm + _blur_mod);
}

void CosmosDeck::set_feedback_norm(const float norm)
{
    _fb_norm = clamp01(norm);
}

void CosmosDeck::set_feedback_mod(const float bipolar)
{
    _fb_mod = std::fabs(bipolar) < 0.01f ? 0.0f : bipolar;
}

void CosmosDeck::set_dry_wet_norm(const float norm)
{
    _dry_wet_norm = clamp01(norm);
}

void CosmosDeck::set_pitch_norm(const float norm)
{
    const float c = clamp01(norm);
    if (std::fabs(c - _pitch_norm) < 1e-4f) return;
    _pitch_norm = c;
    _speed_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::set_voct_mult(const float mult)
{
    const float clamped = std::clamp(mult, 0.125f, 4.0f);
    if (std::fabs(clamped - _voct_mult) < 1e-4f) return;
    _voct_mult = clamped;
    _speed_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::set_line2_interval_norm(const float norm)
{
    const float c = clamp01(norm);
    const uint8_t idx = std::min<uint8_t>(4, static_cast<uint8_t>(std::round(c * 4.0f)));
    if (idx == _line2_interval_idx) return;
    _line2_interval_idx = idx;
    _speed_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::_update_speeds()
{
    // Center deadzone (+/-2.5% around noon) locks cleanly to exact 1.0x pitch
    static constexpr float kCenterDeadzone = 0.025f;
    float base_speed = 1.0f;
    if (std::fabs(_pitch_norm - 0.5f) > kCenterDeadzone) {
        // 0.0 -> 0.25x (-2 oct), 0.5 -> 1.0x, 1.0 -> 2.0x (+1 oct)
        if (_pitch_norm < 0.5f) {
            base_speed = 0.25f * std::pow(4.0f, _pitch_norm * 2.0f);
        }
        else {
            base_speed = std::pow(2.0f, (_pitch_norm - 0.5f) * 2.0f);
        }
    }
    base_speed *= _voct_mult;
    _lines[0].set_speed(base_speed);
    _lines[1].set_speed(base_speed * kIntervalRatios[_line2_interval_idx]);
    _reel.set_speed(base_speed);
}

void CosmosDeck::set_supcom_norm(const float norm)
{
    _supcom.set_norm(norm);
}

void CosmosDeck::set_drift_rate_norm(const float norm)
{
    _drift[0].set_rate(norm);
    _drift[1].set_rate(norm * 0.91f + 0.03f); // Slightly offset rate (~91% + 3%) for Line 2 asynchrony
}

void CosmosDeck::set_drift_depth_norm(const float norm)
{
    _drift[0].set_depth(norm);
    _drift[1].set_depth(norm);
}

void CosmosDeck::toggle_record()
{
    set_record(!_req_rec_on.load(std::memory_order_relaxed));
}

void CosmosDeck::set_record(const bool on)
{
    _req_rec_on.store(on, std::memory_order_relaxed);
    _rec_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::toggle_mute()
{
    set_mute(!_req_muted.load(std::memory_order_relaxed));
}

void CosmosDeck::set_mute(const bool muted)
{
    _req_muted.store(muted, std::memory_order_relaxed);
    _mute_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::set_reverse(const bool rev)
{
    _req_reverse.store(rev, std::memory_order_relaxed);
    _rev_dirty.store(true, std::memory_order_release);
}

void CosmosDeck::set_erase_held(const bool held)
{
    _erase_held = held;
}

void CosmosDeck::set_clear_all_held(const bool held)
{
    _clear_all_held = held;
}

void CosmosDeck::set_grit_mode(const GritMode mode)
{
    _grit_mode = mode;
}

void CosmosDeck::switch_grit_mode()
{
    const uint8_t next = (static_cast<uint8_t>(_grit_mode) + 1) % 4;
    _grit_mode = static_cast<GritMode>(next);
}

void CosmosDeck::set_grit_on(const bool on)
{
    _grit_on = on;
    if (_grit_lock) return;
    _grit_switch.set_on(_grit_on);
}

void CosmosDeck::toggle_grit_lock()
{
    _grit_lock = !_grit_lock;
    _grit_switch.set_on(_grit_on || _grit_lock);
}

void CosmosDeck::set_grit_rate(const float norm)
{
    _lines[0].disintegrator().set_intensity(norm);
    _lines[1].disintegrator().set_intensity(norm);
}

void CosmosDeck::set_grit_patch(const float norm)
{
    _lines[0].disintegrator().set_character(norm);
    _lines[1].disintegrator().set_character(norm);
}

void CosmosDeck::set_grit_wear(const float norm)
{
    _lines[0].disintegrator().set_mix(norm);
    _lines[1].disintegrator().set_mix(norm);
}

void CosmosDeck::set_flux_mode(const FluxMode mode)
{
    _flux_mode = mode;
}

void CosmosDeck::switch_flux_mode()
{
    _flux_mode = (_flux_mode == FluxMode::GiantHall) ? FluxMode::Filter : FluxMode::GiantHall;
}

void CosmosDeck::set_flux_on(const bool on)
{
    _flux_on = on;
    if (_flux_lock) return;
    _flux_switch.set_on(_flux_on);
}

void CosmosDeck::toggle_flux_lock()
{
    _flux_lock = !_flux_lock;
    _flux_switch.set_on(_flux_on || _flux_lock);
}

void CosmosDeck::set_flux_param1(const float norm)
{
    if (_flux_mode == FluxMode::GiantHall) {
        _hall.set_decay(norm);
    }
    else {
        _req_filt_cutoff = clamp01(norm);
        _filt_dirty.store(true, std::memory_order_release);
    }
}

void CosmosDeck::set_flux_param2(const float norm)
{
    if (_flux_mode == FluxMode::GiantHall) {
        _hall.set_damping(norm);
    }
    else {
        _req_filt_q = std::clamp(norm, 0.0f, 0.9f);
        _filt_dirty.store(true, std::memory_order_release);
    }
}

void CosmosDeck::set_flux_mix(const float norm)
{
    if (_flux_mode == FluxMode::GiantHall) {
        _hall.set_mix(norm);
    }
    else {
        _req_filt_mix = clamp01(norm);
        _filt_dirty.store(true, std::memory_order_release);
    }
}

void CosmosDeck::finalize_loaded_wav(const size_t loaded_frames, const bool line2_only)
{
    if (line2_only) {
        _lines[1].finalize_loaded_wav(loaded_frames);
        _base_len[1] = _lines[1].length();
    }
    else {
        _lines[0].finalize_loaded_wav(loaded_frames);
        _lines[1].seed_coprime_copy_from(_lines[0]);
        _base_len[0] = _lines[0].length();
        _base_len[1] = _lines[1].length();
        _reel.sync_from_line();
        _reel.set_playing(true);
    }
    _has_wav_seed = true;
    _size_norm = 0.5f;
    _len_dirty.store(false, std::memory_order_relaxed);
    // Ensure feedback is high enough to sustain a newly loaded WAV composition
    if (_fb_norm < 0.85f) _fb_norm = 0.96f;
    _hall.clear();
    _filter.reset();
    _filter_active = false;
    set_mute(false);
    // Release load-muting & exclusive SDRAM lock strictly after all WAV copies & playhead syncs complete
    _load_muting.store(false, std::memory_order_release);
    _loading.store(false, std::memory_order_release);
}

void CosmosDeck::apply_pending_controls()
{
    if (_len_dirty.exchange(false, std::memory_order_acquire)) {
        _update_lengths(!needs_cosmos_audio());
    }

    if (_speed_dirty.exchange(false, std::memory_order_acquire)) {
        _update_speeds();
    }

    if (_rev_dirty.exchange(false, std::memory_order_acquire)) {
        const bool rev = _req_reverse.load(std::memory_order_relaxed);
        if (rev != _reverse) {
            _reverse = rev;
            const bool cosmos_idle = !needs_cosmos_audio();
            _lines[0].set_reverse(rev, cosmos_idle);
            _lines[1].set_reverse(rev, cosmos_idle);
            _reel.set_reverse(rev);
        }
    }

    if (_mute_dirty.exchange(false, std::memory_order_acquire)) {
        _muted = _req_muted.load(std::memory_order_relaxed);
        _mute_switch.set_on(!_muted);
    }

    if (_filt_dirty.exchange(false, std::memory_order_acquire)) {
        // Apply all Filter biquad coefficients atomically on audio thread (prevents torn a1/a2 NaN latch)
        _filter.set_params(_req_filt_cutoff, _req_filt_q, _req_filt_mix);
        if (!_filter_active) {
            // Flux Filter is idle: clear any branch crossfade armed by crossing noon while off
            _filter.reset();
        }
    }

    if (_rec_dirty.exchange(false, std::memory_order_acquire)) {
        const bool on = _req_rec_on.load(std::memory_order_relaxed);
        if (on && !_rec_on) {
            // If a line's previous loop has eroded to near-silence (< -36 dBFS), load a fresh tape
            // oxide map immediately so the ring lights back up cleanly as soon as recording is armed.
            static constexpr float kErodedRmsThresh = 0.015f; // ~-36 dBFS silence floor
            static constexpr float kErodedHealthMax = 0.65f;  // Reset health below 65%
            for (size_t i = 0; i < kLinesPerDeck; ++i) {
                if (_lines[i].mean_rms() < kErodedRmsThresh && _lines[i].disintegrator().mean_health() < kErodedHealthMax) {
                    _lines[i].disintegrator().reset_tape();
                }
            }
        }
        _rec_on = on;
        _rec_switch.set_on(_rec_on);
    }

    if (_engine_mode_dirty.exchange(false, std::memory_order_acquire)) {
        const EngineMode req = _req_engine_mode.load(std::memory_order_relaxed);
        const bool imm = _req_engine_imm.load(std::memory_order_relaxed);
        if (req != _engine_mode) {
            if (req == EngineMode::Reel) {
                // Only sync playhead if Reel wasn't already mid-crossfade (prevents jump on switch bounce)
                if (_mode_mix <= 0.0001f) {
                    _reel.sync_from_line();
                }
                _rec_on = false;
                _rec_switch.set_on(false, true);
                if (_muted
                    && !_loading.load(std::memory_order_acquire)
                    && !_load_muting.load(std::memory_order_acquire)) {
                    _muted = false;
                    _req_muted.store(false, std::memory_order_relaxed);
                    _mute_switch.set_on(true);
                }
                if (imm) _mode_mix = 1.0f;
            }
            else {
                if (_mode_mix >= 0.9999f) {
                    _lines[0].sync_pos_norm(_reel.norm_pos());
                    _lines[1].cancel_xfade();
                }
                if (imm) _mode_mix = 0.0f;
            }
            _engine_mode = req;
        }
    }

    _reel.apply_pending();
}

void CosmosDeck::begin_sample(const StereoFrame& dry_in, const bool frozen)
{
    _drift[0].process();
    if (needs_cosmos_audio()) {
        _drift[1].process();
    }

    const float grit_gate = _grit_switch.process();
    _lines[0].disintegrator().set_gate(grit_gate);
    // In PhantomBleed (Line 2 pristine) or Reel Mode (Line 2 inactive), gate Line 2 off
    const bool gate_l2 = (_grit_mode != GritMode::PhantomBleed) && (_engine_mode == EngineMode::Cosmos);
    _lines[1].disintegrator().set_gate(gate_l2 ? grit_gate : 0.0f);

    // Centralize Palimpsest Flake-Gate idle decay once per sample per line so Cosmos <-> Reel
    // crossfades never fight active erosion and frozen/stopped/TapeDrive states decay uniformly.
    const bool reel_stopped = (_engine_mode == EngineMode::Reel) && !_reel.play_gate_active();
    const bool l0_idle = !_lines[0].disintegrator().is_active()
                      || frozen
                      || (_grit_mode == GritMode::TapeDrive)
                      || reel_stopped;
    const bool l1_idle = !_lines[1].disintegrator().is_active()
                      || frozen
                      || (_grit_mode == GritMode::TapeDrive);
    if (l0_idle) _lines[0].disintegrator().decay_idle();
    if (l1_idle) _lines[1].disintegrator().decay_idle();

    _cur_rec_gate = _rec_switch.process();

    // Cubic-ease feedback curve: 0.0 -> 0.0, 0.5 -> 0.875, 0.85 -> 0.997, 1.0 -> 1.0
    const float raw_fb = clamp01(_fb_norm + _fb_mod * 0.5f);
    const float inv_fb = 1.0f - raw_fb;
    const float shaped_fb = 1.0f - inv_fb * inv_fb * inv_fb;
    const float sup_duck = (_engine_mode == EngineMode::Reel) ? 1.0f : _supcom.process_suppressor(dry_in);
    _cur_fb = _fb_smooth.process(shaped_fb) * sup_duck;

    // Seq sculptural erase dims feedback to 14% (~-17 dB/pass); Alt+Seq wipes to 0%
    static constexpr float kSculptEraseMult = 0.14f;
    const float target_erase = _clear_all_held ? 0.0f : (_erase_held ? kSculptEraseMult : 1.0f);
    _cur_erase = _erase_smooth.process(target_erase);

    // Smooth 4 ms feedback-topology crossfade when toggling GritMode::PhantomBleed live
    const float target_phantom = (_grit_mode == GritMode::PhantomBleed) ? 1.0f : 0.0f;
    if (_phantom_fb_mix < target_phantom) {
        _phantom_fb_mix = std::fmin(1.0f, _phantom_fb_mix + kFastModeXfadeStep);
    }
    else if (_phantom_fb_mix > target_phantom) {
        _phantom_fb_mix = std::fmax(0.0f, _phantom_fb_mix - kFastModeXfadeStep);
    }
}

void CosmosDeck::read_lines(StereoFrame& fb0, StereoFrame& fb1, StereoFrame& out0, StereoFrame& out1)
{
    _lines[0].read_pair(_drift[0].tap_offset(), fb0, out0);
    _lines[1].read_pair(_drift[1].tap_offset(), fb1, out1);
}

void CosmosDeck::read_lines(StereoFrame& out0, StereoFrame& out1)
{
    StereoFrame fb0, fb1;
    read_lines(fb0, fb1, out0, out1);
}

void CosmosDeck::route_internal_blur(const StereoFrame& r0,
                                     const StereoFrame& r1,
                                     StereoFrame& fb0,
                                     StereoFrame& fb1)
{
    route_internal_blur_cs(BlurMatrix::coeff(effective_blur()), r0, r1, fb0, fb1);
}

void CosmosDeck::route_internal_blur_cs(const BlurMatrix::Coeff& k,
                                        const StereoFrame& r0,
                                        const StereoFrame& r1,
                                        StereoFrame& fb0,
                                        StereoFrame& fb1)
{
    if (_phantom_fb_mix <= 0.0f) {
        BlurMatrix::mix2_cs(k, r0, r1, fb0, fb1);
        return;
    }

    // Line 2 is subsurface donor: stays alive underground and bleeds into Line 1 via Blur x Chaotic Drift
    // Floor 12% + 88% drift swell, scaled by max 55% energy-preserving bleed
    const float blur = effective_blur();
    const float bleed = blur * (0.12f + 0.88f * _drift[1].unipolar()) * 0.55f;
    const float keep0 = std::sqrt(std::fmax(0.0f, 1.0f - bleed * bleed));
    const StereoFrame p0 { r0.l * keep0 + r1.l * bleed, r0.r * keep0 + r1.r * bleed };
    if (_phantom_fb_mix >= 1.0f) {
        fb0 = p0;
        fb1 = r1;
        return;
    }

    // Smooth 4 ms convex crossfade between Givens 2x2 and PhantomBleed (row norms remain <= 1)
    StereoFrame g0, g1;
    BlurMatrix::mix2_cs(k, r0, r1, g0, g1);
    const float m = _phantom_fb_mix;
    const float im = 1.0f - m;
    fb0.l = g0.l * im + p0.l * m;
    fb0.r = g0.r * im + p0.r * m;
    fb1.l = g1.l * im + r1.l * m;
    fb1.r = g1.r * im + r1.r * m;
}

void CosmosDeck::write_lines(const StereoFrame& fb_in0,
                             const StereoFrame& fb_in1,
                             const StereoFrame& dry_in,
                             const bool frozen)
{
    // During Cosmos -> Reel 40 ms crossfade, outgoing Cosmos runs read-only so it never collides with Reel writes
    const bool cos_frozen = frozen || (_engine_mode != EngineMode::Cosmos);

    const StereoFrame fb0 { fb_in0.l * _cur_fb, fb_in0.r * _cur_fb };
    const StereoFrame fb1 { fb_in1.l * _cur_fb, fb_in1.r * _cur_fb };

    // Sync-Age normalizes Line 2's erosion rate so both lines decay on the same wall-clock timeline
    const float rate_scale0 = 1.0f;
    float rate_scale1 = 1.0f;
    if (_grit_mode == GritMode::SyncAge && _lines[0].length() > 0) {
        rate_scale1 = static_cast<float>(_lines[1].length()) / static_cast<float>(_lines[0].length());
    }
    const bool drive_only = (_grit_mode == GritMode::TapeDrive);

    _lines[0].advance_and_write(fb0, dry_in, _cur_rec_gate, _cur_erase, rate_scale0, drive_only, cos_frozen);
    // In PhantomBleed, live recording feeds Line 1 at 100% while Line 2 absorbs 35% as subsurface memory
    static constexpr float kPhantomRecScale = 0.35f;
    const float rec_gate1 = (_grit_mode == GritMode::PhantomBleed) ? (_cur_rec_gate * kPhantomRecScale) : _cur_rec_gate;
    _lines[1].advance_and_write(fb1, dry_in, rec_gate1, _cur_erase, rate_scale1, drive_only, cos_frozen);
}

StereoFrame CosmosDeck::process_reel(const StereoFrame& dry_in, const bool frozen)
{
    // During Reel -> Cosmos 40 ms crossfade, outgoing Reel runs read-only so it never collides with Cosmos writes
    const bool reel_frozen = frozen || (_engine_mode != EngineMode::Reel);
    const bool drive_only = (_grit_mode == GritMode::TapeDrive);
    const StereoFrame r = _reel.process(dry_in, _cur_fb, _cur_erase, drive_only, reel_frozen, _drift[0].tap_offset());
    return pan_stereo(r, _drift[0].pan());
}

StereoFrame CosmosDeck::render_cosmos_wet(const StereoFrame& r0, const StereoFrame& r1)
{
    const StereoFrame p0 = pan_stereo(r0, _drift[0].pan());
    const StereoFrame p1 = pan_stereo(r1, _drift[1].pan());

    // Smoothly silence Line 2 from direct output when in PhantomBleed mode (equal-power 1/sqrt(1 + vis^2))
    const float line2_vis = _phantom_out_smooth.process(_grit_mode == GritMode::PhantomBleed ? 0.0f : 1.0f);
    float norm_gain = 1.0f;
    if (line2_vis >= 0.999f) {
        norm_gain = 0.70710678f; // 1 / sqrt(2)
    }
    else if (line2_vis > 0.01f) {
        norm_gain = 1.0f / std::sqrt(1.0f + line2_vis * line2_vis);
    }

    StereoFrame wet {
        (p0.l + p1.l * line2_vis) * norm_gain,
        (p0.r + p1.r * line2_vis) * norm_gain
    };

    // Upward soft-knee compressor lifts decaying ghosts when Env knob > noon
    _supcom.process_compressor(wet);
    return wet;
}

StereoFrame CosmosDeck::render_deck_output(const StereoFrame& cos_wet,
                                           const StereoFrame& reel_wet,
                                           const StereoFrame& dry_in)
{
    // Continuous 40 ms crossfade scalar (reverses seamlessly mid-ramp if switch bounces)
    const float target_mix = (_engine_mode == EngineMode::Reel) ? 1.0f : 0.0f;
    if (_mode_mix < target_mix) {
        _mode_mix = std::fmin(1.0f, _mode_mix + kModeXfadeStep);
    }
    else if (_mode_mix > target_mix) {
        _mode_mix = std::fmax(0.0f, _mode_mix - kModeXfadeStep);
    }

    StereoFrame wet;
    if (_mode_mix <= 0.0f) {
        wet = cos_wet;
    }
    else if (_mode_mix >= 1.0f) {
        wet = reel_wet;
    }
    else {
        const float w_reel = _mode_mix * _mode_mix * (3.0f - 2.0f * _mode_mix);
        const float w_cos = 1.0f - w_reel;
        wet.l = cos_wet.l * w_cos + reel_wet.l * w_reel;
        wet.r = cos_wet.r * w_cos + reel_wet.r * w_reel;
    }

    // Shared Output Flux FX (GiantHall or Live HPF/LPF Filter) with 4 ms click-free mode crossfade
    const float flux_gate = _flux_switch.process();
    const float target_flux_mode = (_flux_mode == FluxMode::Filter) ? 1.0f : 0.0f;
    if (flux_gate <= 0.0001f) {
        // Snap immediately while Flux is off so arming Filter never spills 4 ms into GiantHall (or vice versa)
        _flux_mode_mix = target_flux_mode;
    }
    else if (_flux_mode_mix < target_flux_mode) {
        _flux_mode_mix = std::fmin(1.0f, _flux_mode_mix + kFastModeXfadeStep);
    }
    else if (_flux_mode_mix > target_flux_mode) {
        _flux_mode_mix = std::fmax(0.0f, _flux_mode_mix - kFastModeXfadeStep);
    }

    // Always let GiantHall decay naturally and self-sleep (zero CPU once quiet)
    const float hall_gate = flux_gate * (1.0f - _flux_mode_mix);
    _hall.process(wet, hall_gate);

    const float filt_gate = flux_gate * _flux_mode_mix;
    if (filt_gate > 0.0001f) {
        float fl = wet.l;
        float fr = wet.r;
        _filter.process(fl, fr);
        wet.l = fl * filt_gate + wet.l * (1.0f - filt_gate);
        wet.r = fr * filt_gate + wet.r * (1.0f - filt_gate);
        _filter_active = true;
    }
    else if (_filter_active) {
        _filter.reset();
        _filter_active = false;
    }

    // Smooth Alt+Play deck mute (Cosmos lines continue drifting silently underneath)
    const float unmute = _mute_switch.process();
    wet.l *= unmute;
    wet.r *= unmute;

    // Dry/wet blend
    const float w = _dry_wet_norm;
    const float d = 1.0f - w;
    return {
        dry_in.l * d + wet.l * w,
        dry_in.r * d + wet.r * w
    };
}

StereoFrame CosmosDeck::render_output(const StereoFrame& r0,
                                      const StereoFrame& r1,
                                      const StereoFrame& dry_in)
{
    const StereoFrame cos_wet = render_cosmos_wet(r0, r1);
    return render_deck_output(cos_wet, { 0.0f, 0.0f }, dry_in);
}

float CosmosDeck::active_flake() const
{
    if (_engine_mode == EngineMode::Reel) return _lines[0].current_flake();
    return std::fmax(_lines[0].current_flake(), _lines[1].current_flake());
}

float CosmosDeck::cumulative_wear() const
{
    if (_engine_mode == EngineMode::Reel) {
        return _lines[0].disintegrator().wear_at(_reel.norm_pos());
    }
    return 0.5f * (_lines[0].current_wear() + _lines[1].current_wear());
}

float CosmosDeck::grit_activity() const
{
    if (_engine_mode == EngineMode::Reel) return _lines[0].disintegrator().activity();
    return std::fmax(_lines[0].disintegrator().activity(), _lines[1].disintegrator().activity());
}
