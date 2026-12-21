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
_chor_dirty         { false },
_smear_damp_dirty   { false },
_load_muting        { false },
_loading            { false },
_req_filt_cutoff    { 0.5f },
_req_filt_q         { 0.0f },
_req_filt_mix       { 1.0f },
_filter_active      { false },
_req_chor_rate      { 0.35f },
_req_chor_depth     { 0.55f },
_req_chor_mix       { 0.55f },
_chorus_active      { false },
_req_smear_damp     { 0.70f },
_mode_w             { 1.0f, 0.0f, 0.0f },
_melt_env           { 0.0f },
_melt_src           { EngineMode::Cosmos },
_phantom_fb_mix     { 0.0f },
_flux_w             { 1.0f, 0.0f, 0.0f },
_cur_rec_gate       { 0.0f },
_cur_fb             { 1.0f },
_cur_erase          { 1.0f },
_cur_grit_gate      { 0.0f },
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
_drift_rate_norm    { 0.30f },
_drift_depth_norm   { 0.35f },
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
    _smear.init(_ref, p.smear_buf, _sample_rate, salt_base ^ 0xA5A5A5A5u);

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
    _chorus.init(_sample_rate);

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
    _chor_dirty.store(false, std::memory_order_relaxed);
    _smear_damp_dirty.store(false, std::memory_order_relaxed);
    _load_muting.store(false, std::memory_order_relaxed);
    _loading.store(false, std::memory_order_relaxed);

    _req_filt_cutoff = _filter.cutoff();
    _req_filt_q = _filter.q();
    _req_filt_mix = _filter.mix();
    _filter_active = false;

    _req_chor_rate = _chorus.rate();
    _req_chor_depth = _chorus.depth();
    _req_chor_mix = _chorus.mix();
    _chorus_active = false;

    _req_smear_damp = _smear.damping_norm();

    _mode_w[0] = 1.0f;
    _mode_w[1] = 0.0f;
    _mode_w[2] = 0.0f;
    _melt_env = 0.0f;
    _melt_src = EngineMode::Cosmos;
    _phantom_fb_mix = (_grit_mode == GritMode::PhantomBleed) ? 1.0f : 0.0f;
    _flux_w[0] = (_flux_mode == FluxMode::GiantHall) ? 1.0f : 0.0f;
    _flux_w[1] = (_flux_mode == FluxMode::Filter)    ? 1.0f : 0.0f;
    _flux_w[2] = (_flux_mode == FluxMode::BbdChorus) ? 1.0f : 0.0f;

    _update_lengths(true);
    _reel.init(&_lines[0], _sample_rate);
    _update_speeds();
}

void CosmosDeck::clear()
{
    _lines[0].clear();
    _lines[1].clear();
    _smear.clear();
    _hall.clear();
    _filter.reset();
    _filter_active = false;
    _chorus.reset();
    _chorus_active = false;
    _melt_env = 0.0f;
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

void CosmosDeck::_update_lengths(const bool hard_all)
{
    const float size_val = clamp01(_size_norm + _size_mod * 0.5f);
    // Exponential scale around noon (0.5 -> ~0.87x; 0.0 -> 0.5x; 1.0 -> 1.5x)
    const float scale_mult = 0.5f * std::pow(3.0f, size_val);
    const bool cos_hard = hard_all || !needs_cosmos_audio();
    const bool smear_hard = hard_all || !needs_smear_audio();

    if (_has_wav_seed) {
        // Scale relative to loaded WAV lengths while keeping their coprime relationship
        static constexpr float kScaleMult[3] = { 0.5f, 1.0f, 1.35f };
        const float sm = kScaleMult[static_cast<uint8_t>(_scale)] * scale_mult;
        _lines[0].set_length(static_cast<size_t>(_base_len[0] * sm), cos_hard);
        _lines[1].set_length(static_cast<size_t>(_base_len[1] * sm), cos_hard);
    }
    else {
        const auto& tbl = (_ref == DeckRef::A) ? kDeckALengthsSec : kDeckBLengthsSec;
        const uint8_t s = static_cast<uint8_t>(_scale);
        _base_len[0] = static_cast<size_t>(tbl[s][0] * _sample_rate);
        _base_len[1] = static_cast<size_t>(tbl[s][1] * _sample_rate);
        _lines[0].set_length(static_cast<size_t>(_base_len[0] * scale_mult), cos_hard);
        _lines[1].set_length(static_cast<size_t>(_base_len[1] * scale_mult), cos_hard);
    }

    _smear.set_scale_and_size(static_cast<uint8_t>(_scale), size_val, smear_hard);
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

void CosmosDeck::set_smear_damping_norm(const float norm)
{
    const float c = clamp01(norm);
    if (std::fabs(c - _req_smear_damp) < 1e-4f) return;
    _req_smear_damp = c;
    _smear_damp_dirty.store(true, std::memory_order_release);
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
    _smear.set_speed(base_speed);
}

void CosmosDeck::set_supcom_norm(const float norm)
{
    _supcom.set_norm(norm);
}

void CosmosDeck::set_drift_rate_norm(const float norm)
{
    _drift_rate_norm = clamp01(norm);
    _drift[0].set_rate(_drift_rate_norm);
    _drift[1].set_rate(_drift_rate_norm * 0.91f + 0.03f); // Slightly offset rate (~91% + 3%) for Line 2 asynchrony
}

void CosmosDeck::set_drift_depth_norm(const float norm)
{
    _drift_depth_norm = clamp01(norm);
    _drift[0].set_depth(_drift_depth_norm);
    _drift[1].set_depth(_drift_depth_norm);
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
    _smear.disintegrator().set_intensity(norm);
}

void CosmosDeck::set_grit_patch(const float norm)
{
    _lines[0].disintegrator().set_character(norm);
    _lines[1].disintegrator().set_character(norm);
    _smear.disintegrator().set_character(norm);
}

void CosmosDeck::set_grit_wear(const float norm)
{
    _lines[0].disintegrator().set_mix(norm);
    _lines[1].disintegrator().set_mix(norm);
    _smear.disintegrator().set_mix(norm);
}

void CosmosDeck::set_flux_mode(const FluxMode mode)
{
    _flux_mode = mode;
}

void CosmosDeck::switch_flux_mode()
{
    const uint8_t next = (static_cast<uint8_t>(_flux_mode) + 1) % 3;
    _flux_mode = static_cast<FluxMode>(next);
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
    else if (_flux_mode == FluxMode::Filter) {
        _req_filt_cutoff = clamp01(norm);
        _filt_dirty.store(true, std::memory_order_release);
    }
    else {
        _req_chor_rate = clamp01(norm);
        _chor_dirty.store(true, std::memory_order_release);
    }
}

void CosmosDeck::set_flux_param2(const float norm)
{
    if (_flux_mode == FluxMode::GiantHall) {
        _hall.set_damping(norm);
    }
    else if (_flux_mode == FluxMode::Filter) {
        _req_filt_q = std::clamp(norm, 0.0f, 0.9f);
        _filt_dirty.store(true, std::memory_order_release);
    }
    else {
        _req_chor_depth = clamp01(norm);
        _chor_dirty.store(true, std::memory_order_release);
    }
}

void CosmosDeck::set_flux_mix(const float norm)
{
    if (_flux_mode == FluxMode::GiantHall) {
        _hall.set_mix(norm);
    }
    else if (_flux_mode == FluxMode::Filter) {
        _req_filt_mix = clamp01(norm);
        _filt_dirty.store(true, std::memory_order_release);
    }
    else {
        _req_chor_mix = clamp01(norm);
        _chor_dirty.store(true, std::memory_order_release);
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
        if (_req_engine_mode.load(std::memory_order_relaxed) == EngineMode::Smear) {
            _smear.clear();
            _smear.inject_wav_burst(_lines[0].raw(), _lines[0].length());
        }
    }
    _has_wav_seed = true;
    _size_norm = 0.5f;
    _len_dirty.store(false, std::memory_order_relaxed);
    // Ensure feedback is high enough to sustain a newly loaded WAV composition
    if (_fb_norm < 0.85f) _fb_norm = 0.96f;
    _hall.clear();
    _filter.reset();
    _filter_active = false;
    _chorus.reset();
    _chorus_active = false;
    _melt_env = 0.0f;
    set_mute(false);
    // Release load-muting & exclusive SDRAM lock strictly after all WAV copies & playhead syncs complete
    _load_muting.store(false, std::memory_order_release);
    _loading.store(false, std::memory_order_release);
}

void CosmosDeck::apply_pending_controls()
{
    if (_len_dirty.exchange(false, std::memory_order_acquire)) {
        _update_lengths(false);
    }

    if (_speed_dirty.exchange(false, std::memory_order_acquire)) {
        _update_speeds();
    }

    if (_rev_dirty.exchange(false, std::memory_order_acquire)) {
        const bool rev = _req_reverse.load(std::memory_order_relaxed);
        if (rev != _reverse) {
            _reverse = rev;
            const bool cosmos_idle = !needs_cosmos_audio();
            const bool smear_idle  = !needs_smear_audio();
            _lines[0].set_reverse(rev, cosmos_idle);
            _lines[1].set_reverse(rev, cosmos_idle);
            _reel.set_reverse(rev);
            _smear.set_reverse(rev, smear_idle);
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

    if (_chor_dirty.exchange(false, std::memory_order_acquire)) {
        _chorus.set_params(_req_chor_rate, _req_chor_depth, _req_chor_mix);
        if (!_chorus_active) {
            _chorus.reset();
        }
    }

    if (_smear_damp_dirty.exchange(false, std::memory_order_acquire)) {
        _smear.set_damping_norm(_req_smear_damp);
    }

    if (_rec_dirty.exchange(false, std::memory_order_acquire)) {
        const bool on = _req_rec_on.load(std::memory_order_relaxed);
        if (on && !_rec_on) {
            // If a line/tank's previous loop has eroded to near-silence (< -36 dBFS), load a fresh tape
            // oxide map immediately so the ring lights back up cleanly as soon as recording is armed.
            static constexpr float kErodedRmsThresh = 0.015f; // ~-36 dBFS silence floor
            static constexpr float kErodedHealthMax = 0.65f;  // Reset health below 65%
            for (size_t i = 0; i < kLinesPerDeck; ++i) {
                if (_lines[i].mean_rms() < kErodedRmsThresh && _lines[i].disintegrator().mean_health() < kErodedHealthMax) {
                    _lines[i].disintegrator().reset_tape();
                }
            }
            if (_smear.mean_rms() < kErodedRmsThresh && _smear.disintegrator().mean_health() < kErodedHealthMax) {
                _smear.disintegrator().reset_tape();
            }
        }
        _rec_on = on;
        _rec_switch.set_on(_rec_on);
    }

    if (_engine_mode_dirty.exchange(false, std::memory_order_acquire)) {
        const EngineMode req = _req_engine_mode.load(std::memory_order_relaxed);
        const bool imm = _req_engine_imm.load(std::memory_order_relaxed);
        if (req != _engine_mode) {
            const EngineMode prev = _engine_mode;
            if (req == EngineMode::Reel) {
                // Only sync playhead if Reel wasn't already mid-crossfade (prevents jump on switch bounce)
                if (_mode_w[1] <= 0.0001f) {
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
                _melt_env = 0.0f;
            }
            else if (req == EngineMode::Cosmos) {
                if (_mode_w[0] <= 0.0001f) {
                    if (prev == EngineMode::Reel) {
                        _lines[0].sync_pos_norm(_reel.norm_pos());
                    }
                    else {
                        _lines[0].cancel_xfade();
                    }
                    _lines[1].cancel_xfade();
                }
                _melt_env = 0.0f;
            }
            else { // EngineMode::Smear
                if (_mode_w[2] <= 0.0001f) {
                    _smear.cancel_xfade();
                }
                if (!imm) {
                    // Arm ~250 ms cosine-tapered Melt-In handoff from outgoing Cosmos or Reel audio
                    _melt_src = prev;
                    _melt_env = 1.0f;
                }
                else {
                    _melt_env = 0.0f;
                }
            }
            if (imm) {
                _mode_w[0] = (req == EngineMode::Cosmos) ? 1.0f : 0.0f;
                _mode_w[1] = (req == EngineMode::Reel)   ? 1.0f : 0.0f;
                _mode_w[2] = (req == EngineMode::Smear)  ? 1.0f : 0.0f;
            }
            _engine_mode = req;
        }
    }

    _reel.apply_pending();
}

void CosmosDeck::begin_sample(const StereoFrame& dry_in, const bool frozen, const bool defer_smear_gate)
{
    _drift[0].process();
    if (needs_cosmos_audio()) {
        _drift[1].process();
    }

    const float grit_gate = _grit_switch.process();
    const bool gate_l0 = (_engine_mode == EngineMode::Cosmos) || (_engine_mode == EngineMode::Reel);
    const bool gate_l1 = (_grit_mode != GritMode::PhantomBleed) && (_engine_mode == EngineMode::Cosmos);
    const bool gate_sm = (_engine_mode == EngineMode::Smear);
    _cur_grit_gate = gate_sm ? grit_gate : 0.0f;
    _lines[0].disintegrator().set_gate(gate_l0 ? grit_gate : 0.0f);
    _lines[1].disintegrator().set_gate(gate_l1 ? grit_gate : 0.0f);
    if (!defer_smear_gate) {
        _smear.disintegrator().set_gate(_cur_grit_gate);
    }

    // Centralize Palimpsest Flake-Gate idle decay once per sample per engine so crossfades
    // never fight active erosion and frozen/stopped/TapeDrive/inactive states decay uniformly.
    const bool reel_stopped = (_engine_mode == EngineMode::Reel) && !_reel.play_gate_active();
    const bool l0_idle = !_lines[0].disintegrator().is_active()
                      || frozen
                      || (_grit_mode == GritMode::TapeDrive)
                      || reel_stopped
                      || (_engine_mode == EngineMode::Smear);
    const bool l1_idle = !_lines[1].disintegrator().is_active()
                      || frozen
                      || (_grit_mode == GritMode::TapeDrive)
                      || (_engine_mode != EngineMode::Cosmos);
    if (l0_idle) _lines[0].disintegrator().decay_idle();
    if (l1_idle) _lines[1].disintegrator().decay_idle();
    if (!defer_smear_gate) {
        const bool sm_idle = !_smear.disintegrator().is_active()
                          || frozen
                          || (_grit_mode == GritMode::TapeDrive)
                          || (_engine_mode != EngineMode::Smear);
        if (sm_idle) _smear.disintegrator().decay_idle();
    }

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

void CosmosDeck::begin_block_smear(const StereoFrame* dry_in,
                                   float* rec_out,
                                   float* fb_out,
                                   float* erase_out,
                                   float* drift_out,
                                   float* grit_out,
                                   const size_t n,
                                   const bool frozen)
{
    if (n == 0) return;

    // 1. Block-rate chaotic drift LFO (1 trig call instead of 96!)
    _drift[0].process_block_uni(drift_out, n);

    // 2. Grit switch gate (fast constant fill when settled ON or OFF)
    const bool gate_sm = (_engine_mode == EngineMode::Smear);
    _lines[0].disintegrator().set_gate(0.0f);
    _lines[1].disintegrator().set_gate(0.0f);
    _lines[0].disintegrator().decay_idle_block(n);
    _lines[1].disintegrator().decay_idle_block(n);

    if (_grit_switch.is_settled_off()) {
        for (size_t k = 0; k < n; ++k) grit_out[k] = 0.0f;
        _cur_grit_gate = 0.0f;
    }
    else if (_grit_switch.is_settled_on()) {
        const float g = gate_sm ? 1.0f : 0.0f;
        for (size_t k = 0; k < n; ++k) grit_out[k] = g;
        _cur_grit_gate = g;
    }
    else {
        float last_g = 0.0f;
        for (size_t k = 0; k < n; ++k) {
            last_g = gate_sm ? _grit_switch.process() : (_grit_switch.process(), 0.0f);
            grit_out[k] = last_g;
        }
        _cur_grit_gate = last_g;
    }

    // 3. Record gate (fast constant fill when settled)
    if (_rec_switch.is_settled_off()) {
        for (size_t k = 0; k < n; ++k) rec_out[k] = 0.0f;
        _cur_rec_gate = 0.0f;
    }
    else if (_rec_switch.is_settled_on()) {
        for (size_t k = 0; k < n; ++k) rec_out[k] = 1.0f;
        _cur_rec_gate = 1.0f;
    }
    else {
        for (size_t k = 0; k < n; ++k) rec_out[k] = _rec_switch.process();
        _cur_rec_gate = rec_out[n - 1];
    }

    // 4. Feedback & suppressor + erase smoothers
    const float raw_fb = clamp01(_fb_norm + _fb_mod * 0.5f);
    const float inv_fb = 1.0f - raw_fb;
    const float shaped_fb = 1.0f - inv_fb * inv_fb * inv_fb;
    const bool  sup_active = (_supcom.norm() < 0.48f);
    static constexpr float kSculptEraseMult = 0.14f;
    const float target_erase = _clear_all_held ? 0.0f : (_erase_held ? kSculptEraseMult : 1.0f);

    if (sup_active) {
        for (size_t k = 0; k < n; ++k) {
            fb_out[k]    = _fb_smooth.process(shaped_fb) * _supcom.process_suppressor(dry_in[k]);
            erase_out[k] = _erase_smooth.process(target_erase);
        }
    }
    else {
        for (size_t k = 0; k < n; ++k) {
            fb_out[k]    = _fb_smooth.process(shaped_fb);
            erase_out[k] = _erase_smooth.process(target_erase);
        }
    }
    _cur_fb    = fb_out[n - 1];
    _cur_erase = erase_out[n - 1];

    // 5. Block-step PhantomBleed feedback crossfade (unused in Smear, kept in sync for instant Cosmos return)
    const float target_phantom = (_grit_mode == GritMode::PhantomBleed) ? 1.0f : 0.0f;
    const float ph_step = kFastModeXfadeStep * static_cast<float>(n);
    if (_phantom_fb_mix < target_phantom) _phantom_fb_mix = std::fmin(1.0f, _phantom_fb_mix + ph_step);
    else if (_phantom_fb_mix > target_phantom) _phantom_fb_mix = std::fmax(0.0f, _phantom_fb_mix - ph_step);
    (void)frozen;
}

void CosmosDeck::begin_block(const StereoFrame* dry_in,
                             BlockCtrl& ctrl,
                             const size_t n,
                             const bool frozen,
                             const bool defer_smear_gate,
                             const bool need_cos,
                             const bool need_reel)
{
    if (n == 0) return;

    // 1. Block-rate chaotic drift LFOs (1 trig call/block instead of 96-192!)
    _drift[0].process_block((need_cos || need_reel) ? ctrl.drift0_pan : nullptr,
                            ctrl.drift0_uni,
                            (need_cos || need_reel) ? ctrl.drift0_tap : nullptr,
                            n);
    if (need_cos) {
        _drift[1].process_block(ctrl.drift1_pan, nullptr, ctrl.drift1_tap, n);
    }

    // 2. Grit switch gate (fast constant fill when settled ON or OFF)
    const bool gate_l0 = (_engine_mode == EngineMode::Cosmos) || (_engine_mode == EngineMode::Reel);
    const bool gate_l1 = (_grit_mode != GritMode::PhantomBleed) && (_engine_mode == EngineMode::Cosmos);
    const bool gate_sm = (_engine_mode == EngineMode::Smear);

    float grit_mid = 0.0f;
    float grit_end = 0.0f;
    if (_grit_switch.is_settled_off()) {
        for (size_t k = 0; k < n; ++k) ctrl.grit_smear[k] = 0.0f;
        grit_mid = 0.0f;
        grit_end = 0.0f;
    }
    else if (_grit_switch.is_settled_on()) {
        const float gs = gate_sm ? 1.0f : 0.0f;
        for (size_t k = 0; k < n; ++k) ctrl.grit_smear[k] = gs;
        grit_mid = 1.0f;
        grit_end = 1.0f;
    }
    else {
        float g0 = 0.0f;
        for (size_t k = 0; k < n; ++k) {
            const float g = _grit_switch.process();
            if (k == 0) g0 = g;
            grit_end = g;
            ctrl.grit_smear[k] = gate_sm ? g : 0.0f;
        }
        grit_mid = 0.5f * (g0 + grit_end);
    }

    _cur_grit_gate = gate_sm ? grit_end : 0.0f;
    _lines[0].disintegrator().set_gate(gate_l0 ? grit_mid : 0.0f);
    _lines[1].disintegrator().set_gate(gate_l1 ? grit_mid : 0.0f);
    if (!defer_smear_gate) {
        _smear.disintegrator().set_gate(_cur_grit_gate);
    }

    // Block-rate Palimpsest Flake-Gate idle decay (1 call/block instead of 288!)
    const bool reel_stopped = (_engine_mode == EngineMode::Reel) && !_reel.play_gate_active();
    const bool l0_idle = !_lines[0].disintegrator().is_active()
                      || frozen
                      || (_grit_mode == GritMode::TapeDrive)
                      || reel_stopped
                      || (_engine_mode == EngineMode::Smear);
    const bool l1_idle = !_lines[1].disintegrator().is_active()
                      || frozen
                      || (_grit_mode == GritMode::TapeDrive)
                      || (_engine_mode != EngineMode::Cosmos);
    if (l0_idle) _lines[0].disintegrator().decay_idle_block(n);
    if (l1_idle) _lines[1].disintegrator().decay_idle_block(n);
    if (!defer_smear_gate) {
        const bool sm_idle = !_smear.disintegrator().is_active()
                          || frozen
                          || (_grit_mode == GritMode::TapeDrive)
                          || (_engine_mode != EngineMode::Smear);
        if (sm_idle) _smear.disintegrator().decay_idle_block(n);
    }

    // 3. Record gate (fast constant fill when settled)
    if (_rec_switch.is_settled_off()) {
        for (size_t k = 0; k < n; ++k) ctrl.rec[k] = 0.0f;
        _cur_rec_gate = 0.0f;
    }
    else if (_rec_switch.is_settled_on()) {
        for (size_t k = 0; k < n; ++k) ctrl.rec[k] = 1.0f;
        _cur_rec_gate = 1.0f;
    }
    else {
        for (size_t k = 0; k < n; ++k) ctrl.rec[k] = _rec_switch.process();
        _cur_rec_gate = ctrl.rec[n - 1];
    }

    // 4. Feedback & suppressor + erase smoothers
    const float raw_fb = clamp01(_fb_norm + _fb_mod * 0.5f);
    const float inv_fb = 1.0f - raw_fb;
    const float shaped_fb = 1.0f - inv_fb * inv_fb * inv_fb;
    const bool  sup_active = (_engine_mode != EngineMode::Reel) && (_supcom.norm() < 0.48f);
    static constexpr float kSculptEraseMult = 0.14f;
    const float target_erase = _clear_all_held ? 0.0f : (_erase_held ? kSculptEraseMult : 1.0f);

    if (sup_active) {
        for (size_t k = 0; k < n; ++k) {
            ctrl.fb[k]    = _fb_smooth.process(shaped_fb) * _supcom.process_suppressor(dry_in[k]);
            ctrl.erase[k] = _erase_smooth.process(target_erase);
        }
    }
    else {
        for (size_t k = 0; k < n; ++k) {
            ctrl.fb[k]    = _fb_smooth.process(shaped_fb);
            ctrl.erase[k] = _erase_smooth.process(target_erase);
        }
    }
    _cur_fb    = ctrl.fb[n - 1];
    _cur_erase = ctrl.erase[n - 1];

    // 5. Block-step PhantomBleed feedback crossfade only when Cosmos isn't running per-sample route_internal_blur_cs()
    if (!need_cos) {
        const float target_phantom = (_grit_mode == GritMode::PhantomBleed) ? 1.0f : 0.0f;
        const float ph_step = kFastModeXfadeStep * static_cast<float>(n);
        if (_phantom_fb_mix < target_phantom) _phantom_fb_mix = std::fmin(1.0f, _phantom_fb_mix + ph_step);
        else if (_phantom_fb_mix > target_phantom) _phantom_fb_mix = std::fmax(0.0f, _phantom_fb_mix - ph_step);
    }
}

void CosmosDeck::read_lines(StereoFrame& fb0, StereoFrame& fb1, StereoFrame& out0, StereoFrame& out1)
{
    _lines[0].read_pair(_drift[0].tap_offset(), fb0, out0);
    _lines[1].read_pair(_drift[1].tap_offset(), fb1, out1);
}

void CosmosDeck::read_lines_tap(const float tap0,
                                const float tap1,
                                StereoFrame& fb0,
                                StereoFrame& fb1,
                                StereoFrame& out0,
                                StereoFrame& out1)
{
    _lines[0].read_pair(tap0, fb0, out0);
    _lines[1].read_pair(tap1, fb1, out1);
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
    const float target_phantom = (_grit_mode == GritMode::PhantomBleed) ? 1.0f : 0.0f;
    if (_phantom_fb_mix < target_phantom) {
        _phantom_fb_mix = std::fmin(1.0f, _phantom_fb_mix + kFastModeXfadeStep);
    }
    else if (_phantom_fb_mix > target_phantom) {
        _phantom_fb_mix = std::fmax(0.0f, _phantom_fb_mix - kFastModeXfadeStep);
    }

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

void CosmosDeck::write_lines_ctrl(const StereoFrame& fb_in0,
                                  const StereoFrame& fb_in1,
                                  const StereoFrame& dry_in,
                                  const float cur_fb,
                                  const float cur_rec,
                                  const float cur_erase,
                                  const bool frozen)
{
    // During Cosmos -> Reel/Smear crossfade & Melt-In, outgoing Cosmos runs read-only so buffers stay preserved
    const bool cos_frozen = frozen || (_engine_mode != EngineMode::Cosmos);

    const StereoFrame fb0 { fb_in0.l * cur_fb, fb_in0.r * cur_fb };
    const StereoFrame fb1 { fb_in1.l * cur_fb, fb_in1.r * cur_fb };

    // Sync-Age normalizes Line 2's erosion rate so both lines decay on the same wall-clock timeline
    const float rate_scale0 = 1.0f;
    float rate_scale1 = 1.0f;
    if (_grit_mode == GritMode::SyncAge && _lines[0].length() > 0) {
        rate_scale1 = static_cast<float>(_lines[1].length()) / static_cast<float>(_lines[0].length());
    }
    const bool drive_only = (_grit_mode == GritMode::TapeDrive);

    _lines[0].advance_and_write(fb0, dry_in, cur_rec, cur_erase, rate_scale0, drive_only, cos_frozen);
    // In PhantomBleed, live recording feeds Line 1 at 100% while Line 2 absorbs 35% as subsurface memory
    static constexpr float kPhantomRecScale = 0.35f;
    const float rec_gate1 = (_grit_mode == GritMode::PhantomBleed) ? (cur_rec * kPhantomRecScale) : cur_rec;
    _lines[1].advance_and_write(fb1, dry_in, rec_gate1, cur_erase, rate_scale1, drive_only, cos_frozen);
}

void CosmosDeck::write_lines(const StereoFrame& fb_in0,
                             const StereoFrame& fb_in1,
                             const StereoFrame& dry_in,
                             const bool frozen)
{
    write_lines_ctrl(fb_in0, fb_in1, dry_in, _cur_fb, _cur_rec_gate, _cur_erase, frozen);
}

void CosmosDeck::process_cosmos_frozen_block(const BlockCtrl& ctrl, StereoFrame* cos_wet_out, const size_t n)
{
    if (n == 0) return;
    // Sequential line-by-line SDRAM reads (zero Line0<->Line1 bank-bouncing, 10x faster Melt-In!)
    StereoFrame r0[kAudioBlockSize];
    StereoFrame r1[kAudioBlockSize];
    _lines[0].read_block_frozen(ctrl.drift0_tap, r0, n);
    _lines[1].read_block_frozen(ctrl.drift1_tap, r1, n);

    const float target_vis = (_grit_mode == GritMode::PhantomBleed) ? 0.0f : 1.0f;
    for (size_t k = 0; k < n; ++k) {
        const StereoFrame p0 = pan_stereo(r0[k], ctrl.drift0_pan[k]);
        const StereoFrame p1 = pan_stereo(r1[k], ctrl.drift1_pan[k]);
        const float line2_vis = _phantom_out_smooth.process(target_vis);
        float norm_gain = 1.0f;
        if (line2_vis >= 0.999f) {
            norm_gain = 0.70710678f;
        }
        else if (line2_vis > 0.01f) {
            norm_gain = 1.0f / std::sqrt(1.0f + line2_vis * line2_vis);
        }
        cos_wet_out[k] = {
            (p0.l + p1.l * line2_vis) * norm_gain,
            (p0.r + p1.r * line2_vis) * norm_gain
        };
    }
}

void CosmosDeck::read_lines_block(const BlockCtrl& ctrl,
                                  StereoFrame* fb0,
                                  StereoFrame* fb1,
                                  StereoFrame* sh0,
                                  StereoFrame* sh1,
                                  const size_t n)
{
    _lines[0].read_block(ctrl.drift0_tap, fb0, sh0, n);
    _lines[1].read_block(ctrl.drift1_tap, fb1, sh1, n);
}

void CosmosDeck::write_lines_block(StereoFrame* fb_in0,
                                   StereoFrame* fb_in1,
                                   const StereoFrame* dry_in,
                                   const BlockCtrl& ctrl,
                                   const bool frozen,
                                   const size_t n)
{
    if (n == 0) return;
    const bool cos_frozen = frozen || (_engine_mode != EngineMode::Cosmos);
    const bool drive_only = (_grit_mode == GritMode::TapeDrive);

    if (!cos_frozen) {
        for (size_t k = 0; k < n; ++k) {
            const float fbg = ctrl.fb[k];
            fb_in0[k].l *= fbg; fb_in0[k].r *= fbg;
            fb_in1[k].l *= fbg; fb_in1[k].r *= fbg;
        }
    }

    float rate_scale1 = 1.0f;
    if (_grit_mode == GritMode::SyncAge && _lines[0].length() > 0) {
        rate_scale1 = static_cast<float>(_lines[1].length()) / static_cast<float>(_lines[0].length());
    }

    _lines[0].write_block(fb_in0, dry_in, ctrl.rec, ctrl.erase, 1.0f, drive_only, cos_frozen, n);

    if (_grit_mode == GritMode::PhantomBleed && !cos_frozen) {
        static constexpr float kPhantomRecScale = 0.35f;
        float rec1[kAudioBlockSize];
        for (size_t k = 0; k < n; ++k) rec1[k] = ctrl.rec[k] * kPhantomRecScale;
        _lines[1].write_block(fb_in1, dry_in, rec1, ctrl.erase, rate_scale1, drive_only, cos_frozen, n);
    }
    else {
        _lines[1].write_block(fb_in1, dry_in, ctrl.rec, ctrl.erase, rate_scale1, drive_only, cos_frozen, n);
    }
}

StereoFrame CosmosDeck::process_reel_ctrl(const StereoFrame& dry_in,
                                          const float cur_fb,
                                          const float cur_erase,
                                          const float pan0,
                                          const float tap0,
                                          const bool frozen)
{
    // During Reel -> Cosmos/Smear crossfade & Melt-In, outgoing Reel runs read-only so Line 1 stays preserved
    const bool reel_frozen = frozen || (_engine_mode != EngineMode::Reel);
    const bool drive_only = (_grit_mode == GritMode::TapeDrive);
    const StereoFrame r = _reel.process(dry_in, cur_fb, cur_erase, drive_only, reel_frozen, tap0);
    return pan_stereo(r, pan0);
}

StereoFrame CosmosDeck::process_reel(const StereoFrame& dry_in, const bool frozen)
{
    return process_reel_ctrl(dry_in, _cur_fb, _cur_erase, _drift[0].pan(), _drift[0].tap_offset(), frozen);
}

StereoFrame CosmosDeck::process_smear(const StereoFrame& dry_in,
                                      const StereoFrame& cos_wet,
                                      const StereoFrame& reel_wet,
                                      const StereoFrame& coupled_in,
                                      const bool frozen)
{
    // During Smear -> Cosmos/Reel 40 ms crossfade, outgoing Smear runs read-only
    const bool smear_frozen = frozen || (_engine_mode != EngineMode::Smear);

    StereoFrame melt { coupled_in.l, coupled_in.r };
    if (_melt_env > 0.0f) {
        if (!smear_frozen) {
            // Smoothstep attack (25 ms) + release (1.15 s) Melt-In handoff from outgoing Cosmos or Reel audio
            const float att_lin = std::fmin(1.0f, (1.0f - _melt_env) * kMeltAttackInv);
            const float att = att_lin * att_lin * (3.0f - 2.0f * att_lin);
            const float rel = _melt_env * _melt_env * (3.0f - 2.0f * _melt_env);
            const float m = att * rel * kMeltGain;
            const StereoFrame& src = (_melt_src == EngineMode::Reel) ? reel_wet : cos_wet;
            melt.l += src.l * m;
            melt.r += src.r * m;
        }
        _melt_env = std::fmax(0.0f, _melt_env - kMeltStep);
    }

    return _smear.process(dry_in,
                          _cur_rec_gate,
                          melt,
                          _cur_fb,
                          _cur_erase,
                          effective_blur(),
                          _drift[0].unipolar(),
                          _drift_depth_norm,
                          _drift_rate_norm,
                          static_cast<uint8_t>(_grit_mode),
                          smear_frozen);
}

void CosmosDeck::process_smear_block(const StereoFrame* dry_in,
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
                                     const bool frozen)
{
    if (n == 0) return;
    const bool smear_frozen = frozen || (_engine_mode != EngineMode::Smear);

    StereoFrame melt_buf[SmearEngine::kMaxBlockSize];
    size_t off = 0;
    while (off < n) {
        const size_t chunk = std::min<size_t>(SmearEngine::kMaxBlockSize, n - off);
        for (size_t k = 0; k < chunk; ++k) {
            const size_t idx = off + k;
            StereoFrame melt = coupled_in[idx];
            if (_melt_env > 0.0f) {
                if (!smear_frozen) {
                    const float att_lin = std::fmin(1.0f, (1.0f - _melt_env) * kMeltAttackInv);
                    const float att = att_lin * att_lin * (3.0f - 2.0f * att_lin);
                    const float rel = _melt_env * _melt_env * (3.0f - 2.0f * _melt_env);
                    const float m = att * rel * kMeltGain;
                    const StereoFrame& src = (_melt_src == EngineMode::Reel) ? reel_wet[idx] : cos_wet[idx];
                    melt.l += src.l * m;
                    melt.r += src.r * m;
                }
                _melt_env = std::fmax(0.0f, _melt_env - kMeltStep);
            }
            melt_buf[k] = melt;
        }

        SmearEngine::BlockIn blk {};
        blk.dry_in               = dry_in + off;
        blk.melt_in              = melt_buf;
        blk.rec_gate             = rec_gate + off;
        blk.fb_gain              = fb_gain + off;
        blk.erase_mult           = erase_mult + off;
        blk.drift_unipolar       = drift_uni + off;
        blk.grit_gate            = grit_gate + off;
        blk.blur_norm            = effective_blur();
        blk.mod_depth_norm       = _drift_depth_norm;
        blk.mod_rate_norm        = _drift_rate_norm;
        blk.grit_mode_u8         = static_cast<uint8_t>(_grit_mode);
        blk.frozen               = smear_frozen;
        blk.smear_is_active_mode = (_engine_mode == EngineMode::Smear);

        _smear.process_block(blk, smear_out + off, chunk);
        off += chunk;
    }
}

StereoFrame CosmosDeck::render_cosmos_wet_pan(const StereoFrame& r0,
                                              const StereoFrame& r1,
                                              const float pan0,
                                              const float pan1)
{
    const StereoFrame p0 = pan_stereo(r0, pan0);
    const StereoFrame p1 = pan_stereo(r1, pan1);

    // Smoothly silence Line 2 from direct output when in PhantomBleed mode (equal-power 1/sqrt(1 + vis^2))
    const float line2_vis = _phantom_out_smooth.process(_grit_mode == GritMode::PhantomBleed ? 0.0f : 1.0f);
    float norm_gain = 1.0f;
    if (line2_vis >= 0.999f) {
        norm_gain = 0.70710678f; // 1 / sqrt(2)
    }
    else if (line2_vis > 0.01f) {
        norm_gain = 1.0f / std::sqrt(1.0f + line2_vis * line2_vis);
    }

    return {
        (p0.l + p1.l * line2_vis) * norm_gain,
        (p0.r + p1.r * line2_vis) * norm_gain
    };
}

StereoFrame CosmosDeck::render_cosmos_wet(const StereoFrame& r0, const StereoFrame& r1)
{
    return render_cosmos_wet_pan(r0, r1, _drift[0].pan(), _drift[1].pan());
}

StereoFrame CosmosDeck::render_deck_output(const StereoFrame& cos_wet,
                                           const StereoFrame& reel_wet,
                                           const StereoFrame& smear_wet,
                                           const StereoFrame& dry_in)
{
    // Continuous 40 ms 3-way crossfade weights [Cosmos, Reel, Smear] (reverses seamlessly mid-ramp)
    const size_t active_idx = static_cast<size_t>(_engine_mode);
    for (size_t m = 0; m < 3; ++m) {
        const float target = (m == active_idx) ? 1.0f : 0.0f;
        if (_mode_w[m] < target) {
            _mode_w[m] = std::fmin(1.0f, _mode_w[m] + kModeXfadeStep);
        }
        else if (_mode_w[m] > target) {
            _mode_w[m] = std::fmax(0.0f, _mode_w[m] - kModeXfadeStep);
        }
    }

    StereoFrame wet;
    if (_mode_w[0] >= 1.0f && _mode_w[1] <= 0.0f && _mode_w[2] <= 0.0f) {
        wet = cos_wet;
        _supcom.process_compressor(wet);
    }
    else if (_mode_w[1] >= 1.0f && _mode_w[0] <= 0.0f && _mode_w[2] <= 0.0f) {
        wet = reel_wet;
    }
    else if (_mode_w[2] >= 1.0f && _mode_w[0] <= 0.0f && _mode_w[1] <= 0.0f) {
        wet = smear_wet;
        _supcom.process_compressor(wet);
    }
    else {
        float s0 = _mode_w[0] * _mode_w[0] * (3.0f - 2.0f * _mode_w[0]);
        float s1 = _mode_w[1] * _mode_w[1] * (3.0f - 2.0f * _mode_w[1]);
        float s2 = _mode_w[2] * _mode_w[2] * (3.0f - 2.0f * _mode_w[2]);
        const float sum = s0 + s1 + s2;
        if (sum > 1e-6f) {
            const float inv = 1.0f / sum;
            s0 *= inv;
            s1 *= inv;
            s2 *= inv;
        }
        else {
            s0 = (active_idx == 0) ? 1.0f : 0.0f;
            s1 = (active_idx == 1) ? 1.0f : 0.0f;
            s2 = (active_idx == 2) ? 1.0f : 0.0f;
        }

        const float non_reel = s0 + s2;
        if (non_reel <= 1e-6f) {
            wet = reel_wet;
        }
        else if (s1 <= 1e-6f) {
            wet.l = cos_wet.l * s0 + smear_wet.l * s2;
            wet.r = cos_wet.r * s0 + smear_wet.r * s2;
            _supcom.process_compressor(wet);
        }
        else {
            const float inv_nr = 1.0f / non_reel;
            StereoFrame nr {
                (cos_wet.l * s0 + smear_wet.l * s2) * inv_nr,
                (cos_wet.r * s0 + smear_wet.r * s2) * inv_nr
            };
            _supcom.process_compressor(nr);
            wet.l = nr.l * non_reel + reel_wet.l * s1;
            wet.r = nr.r * non_reel + reel_wet.r * s1;
        }
    }

    // Shared Output Flux FX (GiantHall / Live HPF-LPF Filter / BBD Stereo Chorus) with 4 ms 3-way crossfade
    const float flux_gate = _flux_switch.process();
    const size_t active_flux = static_cast<size_t>(_flux_mode);
    if (flux_gate <= 0.0001f) {
        // Snap immediately while Flux is off so arming a new Flux mode never spills into another
        _flux_w[0] = (active_flux == 0) ? 1.0f : 0.0f;
        _flux_w[1] = (active_flux == 1) ? 1.0f : 0.0f;
        _flux_w[2] = (active_flux == 2) ? 1.0f : 0.0f;
    }
    else {
        for (size_t m = 0; m < 3; ++m) {
            const float target = (m == active_flux) ? 1.0f : 0.0f;
            if (_flux_w[m] < target) {
                _flux_w[m] = std::fmin(1.0f, _flux_w[m] + kFastModeXfadeStep);
            }
            else if (_flux_w[m] > target) {
                _flux_w[m] = std::fmax(0.0f, _flux_w[m] - kFastModeXfadeStep);
            }
        }
    }

    float fw0 = _flux_w[0], fw1 = _flux_w[1], fw2 = _flux_w[2];
    const float fsum = fw0 + fw1 + fw2;
    if (fsum > 1e-6f && std::fabs(fsum - 1.0f) > 1e-4f) {
        const float inv = 1.0f / fsum;
        fw0 *= inv;
        fw1 *= inv;
        fw2 *= inv;
    }

    // Always let GiantHall decay naturally and self-sleep (inline check skips out-of-line call when sleeping)
    const float hall_gate = flux_gate * fw0;
    if (_hall.is_awake() || hall_gate > 0.0001f) {
        _hall.process(wet, hall_gate);
    }

    const float filt_gate = flux_gate * fw1;
    const float chor_gate = flux_gate * fw2;
    float fl = wet.l, fr = wet.r;
    float cl = wet.l, cr = wet.r;

    if (filt_gate > 0.0001f) {
        _filter.process(fl, fr);
        _filter_active = true;
    }
    else if (_filter_active) {
        _filter.reset();
        _filter_active = false;
    }

    if (chor_gate > 0.0001f) {
        _chorus.process(cl, cr);
        _chorus_active = true;
    }
    else if (_chorus_active) {
        _chorus.reset();
        _chorus_active = false;
    }

    if (filt_gate > 0.0001f || chor_gate > 0.0001f) {
        const float dry_w = std::fmax(0.0f, 1.0f - filt_gate - chor_gate);
        wet.l = wet.l * dry_w + fl * filt_gate + cl * chor_gate;
        wet.r = wet.r * dry_w + fr * filt_gate + cr * chor_gate;
    }

    // Smooth Alt+Play deck mute (Cosmos/Smear loops continue drifting silently underneath)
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

void CosmosDeck::render_deck_output_block(const StereoFrame* cos_wet,
                                          const StereoFrame* reel_wet,
                                          const StereoFrame* smear_wet,
                                          const StereoFrame* dry_in,
                                          StereoFrame* out_buf,
                                          const size_t n)
{
    if (n == 0) return;

    const size_t active_idx = static_cast<size_t>(_engine_mode);
    const bool single_mode_settled = (_mode_w[active_idx] >= 1.0f)
                                  && (_mode_w[(active_idx + 1) % 3] <= 0.0f)
                                  && (_mode_w[(active_idx + 2) % 3] <= 0.0f);
    const bool flux_settled_off = _flux_switch.is_settled_off()
                               && !_hall.is_awake()
                               && !_filter_active
                               && !_chorus_active;
    const bool mute_settled_on  = _mute_switch.is_settled_on();
    const bool mute_settled_off = _mute_switch.is_settled_off();

    // Fast path A: steady single-mode + Flux completely off/sleeping + settled mute + neutral SupCom
    if (single_mode_settled && flux_settled_off && (mute_settled_on || mute_settled_off) && _supcom.norm() <= 0.52f) {
        const size_t active_flux = static_cast<size_t>(_flux_mode);
        _flux_w[0] = (active_flux == 0) ? 1.0f : 0.0f;
        _flux_w[1] = (active_flux == 1) ? 1.0f : 0.0f;
        _flux_w[2] = (active_flux == 2) ? 1.0f : 0.0f;

        const StereoFrame* src_wet = (active_idx == 0) ? cos_wet : ((active_idx == 1) ? reel_wet : smear_wet);
        const float w = mute_settled_on ? _dry_wet_norm : 0.0f;
        const float d = 1.0f - _dry_wet_norm;
        for (size_t k = 0; k < n; ++k) {
            out_buf[k] = {
                dry_in[k].l * d + src_wet[k].l * w,
                dry_in[k].r * d + src_wet[k].r * w
            };
        }
        return;
    }

    // Fast path B: steady single-mode + settled Flux GiantHall ON (zero per-sample mode/switch/gate work!)
    if (single_mode_settled && n <= kAudioBlockSize && (mute_settled_on || mute_settled_off)
        && _flux_mode == FluxMode::GiantHall && _flux_switch.is_settled_on()
        && _flux_w[0] >= 1.0f && !_filter_active && !_chorus_active) {
        StereoFrame wet_blk[kAudioBlockSize];
        const StereoFrame* src_wet = (active_idx == 0) ? cos_wet : ((active_idx == 1) ? reel_wet : smear_wet);
        std::memcpy(wet_blk, src_wet, n * sizeof(StereoFrame));
        if (active_idx != 1 && _supcom.norm() > 0.52f) {
            for (size_t k = 0; k < n; ++k) _supcom.process_compressor(wet_blk[k]);
        }
        _hall.process_block(wet_blk, nullptr, n);
        const float w = mute_settled_on ? _dry_wet_norm : 0.0f;
        const float d = 1.0f - _dry_wet_norm;
        for (size_t k = 0; k < n; ++k) {
            out_buf[k] = { dry_in[k].l * d + wet_blk[k].l * w, dry_in[k].r * d + wet_blk[k].r * w };
        }
        return;
    }

    // Fast path C: steady single-mode + settled Flux Filter or BbdChorus ON (GiantHall sleeping)
    if (single_mode_settled && n <= kAudioBlockSize && (mute_settled_on || mute_settled_off)
        && _flux_switch.is_settled_on() && !_hall.is_awake()
        && ((_flux_mode == FluxMode::Filter && _flux_w[1] >= 1.0f && !_chorus_active)
            || (_flux_mode == FluxMode::BbdChorus && _flux_w[2] >= 1.0f && !_filter_active))) {
        StereoFrame wet_blk[kAudioBlockSize];
        const StereoFrame* src_wet = (active_idx == 0) ? cos_wet : ((active_idx == 1) ? reel_wet : smear_wet);
        std::memcpy(wet_blk, src_wet, n * sizeof(StereoFrame));
        if (active_idx != 1 && _supcom.norm() > 0.52f) {
            for (size_t k = 0; k < n; ++k) _supcom.process_compressor(wet_blk[k]);
        }
        if (_flux_mode == FluxMode::Filter) {
            _filter_active = true;
            _filter.process_block(wet_blk, wet_blk, n);
        }
        else {
            _chorus_active = true;
            _chorus.process_block(wet_blk, wet_blk, n);
        }
        const float w = mute_settled_on ? _dry_wet_norm : 0.0f;
        const float d = 1.0f - _dry_wet_norm;
        for (size_t k = 0; k < n; ++k) {
            out_buf[k] = { dry_in[k].l * d + wet_blk[k].l * w, dry_in[k].r * d + wet_blk[k].r * w };
        }
        return;
    }

    // Unified block-batched path for ALL remaining <= 96-sample blocks (mode crossfades, Melt-In,
    // Flux crossfades, and Filter/BbdChorus running while GiantHall tail decays!)
    if (n <= kAudioBlockSize) {
        static constexpr float kZeroGate[kAudioBlockSize] = {};
        StereoFrame wet_blk[kAudioBlockSize];
        const bool do_comp = (_supcom.norm() > 0.52f);
        const float nf = static_cast<float>(n);
        const float inv_nm1 = (n > 1u) ? (1.0f / static_cast<float>(n - 1u)) : 0.0f;

        // 1. Mode mix + SupCom (block-linear smoothstep eliminates 96x 1/sum & 1/non_reel divides!)
        if (single_mode_settled) {
            const StereoFrame* src_wet = (active_idx == 0) ? cos_wet : ((active_idx == 1) ? reel_wet : smear_wet);
            std::memcpy(wet_blk, src_wet, n * sizeof(StereoFrame));
            if (active_idx != 1 && do_comp) {
                for (size_t k = 0; k < n; ++k) _supcom.process_compressor(wet_blk[k]);
            }
        }
        else {
            auto norm_smooth = [&](const float w[3], float& s0, float& s1, float& s2) {
                s0 = w[0] * w[0] * (3.0f - 2.0f * w[0]);
                s1 = w[1] * w[1] * (3.0f - 2.0f * w[1]);
                s2 = w[2] * w[2] * (3.0f - 2.0f * w[2]);
                const float sum = s0 + s1 + s2;
                if (sum > 1e-6f) {
                    const float inv = 1.0f / sum;
                    s0 *= inv; s1 *= inv; s2 *= inv;
                }
                else {
                    s0 = (active_idx == 0) ? 1.0f : 0.0f;
                    s1 = (active_idx == 1) ? 1.0f : 0.0f;
                    s2 = (active_idx == 2) ? 1.0f : 0.0f;
                }
            };

            float w_first[3], w_end[3];
            for (size_t m = 0; m < 3; ++m) {
                const float target = (m == active_idx) ? 1.0f : 0.0f;
                const float cur = _mode_w[m];
                if (cur < target) {
                    w_first[m] = std::fmin(1.0f, cur + kModeXfadeStep);
                    w_end[m]   = std::fmin(1.0f, cur + kModeXfadeStep * nf);
                }
                else if (cur > target) {
                    w_first[m] = std::fmax(0.0f, cur - kModeXfadeStep);
                    w_end[m]   = std::fmax(0.0f, cur - kModeXfadeStep * nf);
                }
                else {
                    w_first[m] = cur;
                    w_end[m]   = cur;
                }
                _mode_w[m] = w_end[m];
            }

            float s0, s1, s2, e0, e1, e2;
            norm_smooth(w_first, s0, s1, s2);
            norm_smooth(w_end,   e0, e1, e2);
            const float ds0 = (e0 - s0) * inv_nm1;
            const float ds1 = (e1 - s1) * inv_nm1;
            const float ds2 = (e2 - s2) * inv_nm1;

            if (s1 <= 1e-6f && e1 <= 1e-6f) {
                // Cosmos <-> Smear crossfade (Melt-In): zero Reel involvement
                for (size_t k = 0; k < n; ++k) {
                    StereoFrame wet { cos_wet[k].l * s0 + smear_wet[k].l * s2,
                                      cos_wet[k].r * s0 + smear_wet[k].r * s2 };
                    if (do_comp) _supcom.process_compressor(wet);
                    wet_blk[k] = wet;
                    s0 += ds0; s2 += ds2;
                }
            }
            else if (do_comp) {
                for (size_t k = 0; k < n; ++k) {
                    StereoFrame nr { cos_wet[k].l * s0 + smear_wet[k].l * s2,
                                     cos_wet[k].r * s0 + smear_wet[k].r * s2 };
                    _supcom.process_compressor(nr);
                    wet_blk[k] = { nr.l + reel_wet[k].l * s1, nr.r + reel_wet[k].r * s1 };
                    s0 += ds0; s1 += ds1; s2 += ds2;
                }
            }
            else {
                for (size_t k = 0; k < n; ++k) {
                    wet_blk[k] = { cos_wet[k].l * s0 + reel_wet[k].l * s1 + smear_wet[k].l * s2,
                                   cos_wet[k].r * s0 + reel_wet[k].r * s1 + smear_wet[k].r * s2 };
                    s0 += ds0; s1 += ds1; s2 += ds2;
                }
            }
        }

        // 2. Block-batched Flux (GiantHall / Filter / BbdChorus)
        const size_t active_flux = static_cast<size_t>(_flux_mode);
        const bool flux_settled_on = _flux_switch.is_settled_on()
                                  && (_flux_w[active_flux] >= 1.0f)
                                  && (_flux_w[(active_flux + 1) % 3] <= 0.0f)
                                  && (_flux_w[(active_flux + 2) % 3] <= 0.0f);

        if (flux_settled_off) {
            _flux_w[0] = (active_flux == 0) ? 1.0f : 0.0f;
            _flux_w[1] = (active_flux == 1) ? 1.0f : 0.0f;
            _flux_w[2] = (active_flux == 2) ? 1.0f : 0.0f;
        }
        else if (flux_settled_on) {
            // Steady settled Flux mode (even while GiantHall tail is decaying behind Filter/BbdChorus!)
            if (active_flux == 0u) {
                if (_filter_active) { _filter.reset(); _filter_active = false; }
                if (_chorus_active) { _chorus.reset(); _chorus_active = false; }
                _hall.process_block(wet_blk, nullptr, n);
            }
            else if (active_flux == 1u) {
                if (_chorus_active) { _chorus.reset(); _chorus_active = false; }
                if (_hall.is_awake()) _hall.process_block(wet_blk, kZeroGate, n);
                _filter_active = true;
                _filter.process_block(wet_blk, wet_blk, n);
            }
            else {
                if (_filter_active) { _filter.reset(); _filter_active = false; }
                if (_hall.is_awake()) _hall.process_block(wet_blk, kZeroGate, n);
                _chorus_active = true;
                _chorus.process_block(wet_blk, wet_blk, n);
            }
        }
        else {
            // Active 4 ms Flux SoftSwitch or FluxMode crossfade (all 3 effects still run block-batched!)
            float hall_g[kAudioBlockSize];
            float filt_g[kAudioBlockSize];
            float chor_g[kAudioBlockSize];
            bool any_hall = _hall.is_awake();
            bool any_filt = false;
            bool any_chor = false;

            for (size_t k = 0; k < n; ++k) {
                const float flux_gate = _flux_switch.process();
                if (flux_gate <= 0.0001f) {
                    _flux_w[0] = (active_flux == 0) ? 1.0f : 0.0f;
                    _flux_w[1] = (active_flux == 1) ? 1.0f : 0.0f;
                    _flux_w[2] = (active_flux == 2) ? 1.0f : 0.0f;
                }
                else {
                    for (size_t m = 0; m < 3; ++m) {
                        const float target = (m == active_flux) ? 1.0f : 0.0f;
                        if (_flux_w[m] < target) _flux_w[m] = std::fmin(1.0f, _flux_w[m] + kFastModeXfadeStep);
                        else if (_flux_w[m] > target) _flux_w[m] = std::fmax(0.0f, _flux_w[m] - kFastModeXfadeStep);
                    }
                }
                float fw0 = _flux_w[0], fw1 = _flux_w[1], fw2 = _flux_w[2];
                const float fsum = fw0 + fw1 + fw2;
                if (fsum > 1e-6f && std::fabs(fsum - 1.0f) > 1e-4f) {
                    const float inv = 1.0f / fsum;
                    fw0 *= inv; fw1 *= inv; fw2 *= inv;
                }
                hall_g[k] = flux_gate * fw0;
                filt_g[k] = flux_gate * fw1;
                chor_g[k] = flux_gate * fw2;
                if (hall_g[k] > 0.0001f) any_hall = true;
                if (filt_g[k] > 0.0001f) any_filt = true;
                if (chor_g[k] > 0.0001f) any_chor = true;
            }

            if (any_hall) {
                _hall.process_block(wet_blk, hall_g, n);
            }

            if (any_filt || any_chor) {
                StereoFrame filt_blk[kAudioBlockSize];
                StereoFrame chor_blk[kAudioBlockSize];
                if (any_filt) {
                    _filter.process_block(wet_blk, filt_blk, n);
                    _filter_active = true;
                }
                else if (_filter_active) {
                    _filter.reset();
                    _filter_active = false;
                }
                if (any_chor) {
                    _chorus.process_block(wet_blk, chor_blk, n);
                    _chorus_active = true;
                }
                else if (_chorus_active) {
                    _chorus.reset();
                    _chorus_active = false;
                }

                for (size_t k = 0; k < n; ++k) {
                    const float fg = any_filt ? filt_g[k] : 0.0f;
                    const float cg = any_chor ? chor_g[k] : 0.0f;
                    if (fg > 0.0001f || cg > 0.0001f) {
                        const float dry_w = std::fmax(0.0f, 1.0f - fg - cg);
                        float ol = wet_blk[k].l * dry_w;
                        float or_ = wet_blk[k].r * dry_w;
                        if (any_filt) { ol += filt_blk[k].l * fg; or_ += filt_blk[k].r * fg; }
                        if (any_chor) { ol += chor_blk[k].l * cg; or_ += chor_blk[k].r * cg; }
                        wet_blk[k] = { ol, or_ };
                    }
                }
                if (_filter_active && filt_g[n - 1u] <= 0.0001f) { _filter.reset(); _filter_active = false; }
                if (_chorus_active && chor_g[n - 1u] <= 0.0001f) { _chorus.reset(); _chorus_active = false; }
            }
            else {
                if (_filter_active) { _filter.reset(); _filter_active = false; }
                if (_chorus_active) { _chorus.reset(); _chorus_active = false; }
            }
        }

        // 3. Mute + Dry/Wet blend
        const float w_base = _dry_wet_norm;
        const float d = 1.0f - w_base;
        if (mute_settled_on || mute_settled_off) {
            const float w = mute_settled_on ? w_base : 0.0f;
            for (size_t k = 0; k < n; ++k) {
                out_buf[k] = { dry_in[k].l * d + wet_blk[k].l * w, dry_in[k].r * d + wet_blk[k].r * w };
            }
        }
        else {
            for (size_t k = 0; k < n; ++k) {
                const float unmute = _mute_switch.process();
                const float w = w_base * unmute;
                out_buf[k] = { dry_in[k].l * d + wet_blk[k].l * w, dry_in[k].r * d + wet_blk[k].r * w };
            }
        }
        return;
    }

    for (size_t k = 0; k < n; ++k) {
        out_buf[k] = render_deck_output(cos_wet[k], reel_wet[k], smear_wet[k], dry_in[k]);
    }
}

StereoFrame CosmosDeck::render_deck_output(const StereoFrame& cos_wet,
                                           const StereoFrame& reel_wet,
                                           const StereoFrame& dry_in)
{
    return render_deck_output(cos_wet, reel_wet, { 0.0f, 0.0f }, dry_in);
}

StereoFrame CosmosDeck::render_output(const StereoFrame& r0,
                                      const StereoFrame& r1,
                                      const StereoFrame& dry_in)
{
    const StereoFrame cos_wet = render_cosmos_wet(r0, r1);
    return render_deck_output(cos_wet, { 0.0f, 0.0f }, { 0.0f, 0.0f }, dry_in);
}

float CosmosDeck::active_flake() const
{
    if (_engine_mode == EngineMode::Reel)  return _lines[0].current_flake();
    if (_engine_mode == EngineMode::Smear) return _smear.current_flake();
    return std::fmax(_lines[0].current_flake(), _lines[1].current_flake());
}

float CosmosDeck::cumulative_wear() const
{
    if (_engine_mode == EngineMode::Reel) {
        return _lines[0].disintegrator().wear_at(_reel.norm_pos());
    }
    if (_engine_mode == EngineMode::Smear) {
        return _smear.current_wear();
    }
    return 0.5f * (_lines[0].current_wear() + _lines[1].current_wear());
}

float CosmosDeck::grit_activity() const
{
    if (_engine_mode == EngineMode::Reel)  return _lines[0].disintegrator().activity();
    if (_engine_mode == EngineMode::Smear) return _smear.disintegrator().activity();
    return std::fmax(_lines[0].disintegrator().activity(), _lines[1].disintegrator().activity());
}
