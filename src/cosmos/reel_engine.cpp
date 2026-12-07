#include "reel_engine.h"
#include <algorithm>
#include <cmath>

using namespace spotykach;

namespace {

static constexpr float   kSoftGuardPeak    = 1.25f;   // +1.9 dBFS headroom ceiling before hard guard
static constexpr float   kParamEps         = 1e-4f;   // Deadband avoiding redundant powf/window rebuilds
static constexpr float   kCvDeadband       = 0.01f;   // 1% bipolar CV center deadband
static constexpr float   kFullWindowThresh = 0.995f;  // Size >= 99.5% snaps to exact 100% tape length
static constexpr float   kEnvActiveThresh  = 0.02f;   // Env <= 2% bypasses boundary envelope shaping
static constexpr float   kEnvEdgeMin       = 0.01f;   // Minimum 1% edge fade width
static constexpr float   kEnvEdgeSpan      = 0.49f;   // Max edge width 0.01 + 0.49 = 0.50 (triangle pulse)
static constexpr float   kEnvSlewAlpha     = 0.014f;  // ~1.5 ms 1-pole slew @ 48 kHz (zero click on Pos jumps)
static constexpr float   kMinSpeed         = 0.125f;  // -3 octaves varispeed floor
static constexpr float   kMaxSpeed         = 3.0f;    // +1.58 octaves varispeed ceiling
static constexpr float   kHpR              = 0.996f;  // ~30 Hz DC/sub-mud 1-pole HPF @ 48 kHz
static constexpr float   kTapeCeilK        = 0.06f;   // Mild odd-symmetric tape ceiling x/(1 + 0.06*x^2)
static constexpr float   kGateActiveEps    = 0.0001f; // SoftSwitch audible threshold (-80 dBFS)
static constexpr float   kRecGateEps       = 0.0005f; // Active overdub write threshold
static constexpr float   kSignalPresentEps = 0.002f;  // ~-54 dBFS live input presence threshold
static constexpr float   kSoftHealScale    = 0.35f;   // Gentle oxide healing on quiet overdub passages
static constexpr float   kClearEraseThresh = 0.05f;   // Alt+Seq full-clear erase threshold
static constexpr float   kErodedRmsThresh  = 0.015f;  // ~-36 dBFS silence threshold for auto oxide reset
static constexpr float   kErodedHealthMax  = 0.65f;   // Health threshold below which silent tape auto-resets
static constexpr float   kShimmerEps       = 0.001f;  // Minimum ahead-of-head shimmer offset (samples)
static constexpr int32_t kStoppedClearStep = 4;       // 4x silent wipe speed when holding Alt+Seq stopped
static constexpr int32_t kMaxWriteStep     = 8;       // Max frames filled per sample by write-behind loop

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

inline float soft_guard(const float x)
{
    if (x > kSoftGuardPeak) return kSoftGuardPeak;
    if (x < -kSoftGuardPeak) return -kSoftGuardPeak;
    return x;
}

inline int32_t wrap_idx(int32_t idx, const int32_t len)
{
    if (idx >= len) {
        idx -= len;
        if (idx >= len) idx %= len;
    }
    else if (idx < 0) {
        idx += len;
        if (idx < 0) {
            idx %= len;
            if (idx < 0) idx += len;
        }
    }
    return idx;
}

inline void advance_abs(int32_t& pos_int, float& pos_frac, const float step, const int32_t len)
{
    float f = pos_frac + step;
    int32_t si = static_cast<int32_t>(f);
    f -= static_cast<float>(si);
    if (f < 0.0f) {
        f += 1.0f;
        --si;
    }
    pos_int = wrap_idx(pos_int + si, len);
    pos_frac = f;
}

} // namespace

ReelEngine::ReelEngine():
_line              { nullptr },
_sample_rate       { kSampleRate },
_req_pos_norm      { 0.0f },
_req_pos_mod       { 0.0f },
_req_size_norm     { 1.0f },
_req_size_mod      { 0.0f },
_req_env_norm      { 0.0f },
_req_speed         { 1.0f },
_req_reverse       { false },
_req_playing       { true },
_req_play_imm      { false },
_req_recording     { false },
_req_rec_imm       { false },
_win_dirty         { false },
_env_dirty         { false },
_rev_dirty         { false },
_play_dirty        { false },
_rec_dirty         { false },
_retrigger_pending { false },
_env_norm          { 0.0f },
_env_edge          { kEnvEdgeMin },
_inv_env_edge      { 1.0f / kEnvEdgeMin },
_speed             { 1.0f },
_reverse           { false },
_cached_tape_len   { kMinLineFrames },
_win_start         { 0 },
_win_len           { kMinLineFrames },
_inv_win_len       { 1.0f / static_cast<float>(kMinLineFrames) },
_inv_tape_len      { 1.0f / static_cast<float>(kMinLineFrames) },
_rel_int           { 0 },
_rel_frac          { 0.0f },
_clear_cursor      { 0 },
_env_smooth        { 1.0f },
_last_micro_tap    { 0.0f },
_last_out          { 0.0f, 0.0f },
_xfade_idx         { 0 },
_xfade_rem         { 0 },
_inv_xfade_total   { 1.0f / static_cast<float>(kSwitchXfade) },
_xfade_buf         {},
_hp_x_l            { 0.0f },
_hp_y_l            { 0.0f },
_hp_x_r            { 0.0f },
_hp_y_r            { 0.0f },
_acc_fb            { 0.0f, 0.0f },
_acc_rec           { 0.0f, 0.0f },
_acc_rec_gate      { 0.0f },
_acc_erase         { 0.0f },
_acc_count         { 0 },
_playing           { true },
_recording         { false }
{}

void ReelEngine::_reset_acc()
{
    _acc_fb = { 0.0f, 0.0f };
    _acc_rec = { 0.0f, 0.0f };
    _acc_rec_gate = 0.0f;
    _acc_erase = 0.0f;
    _acc_count = 0;
}

void ReelEngine::_reset_hp()
{
    _hp_x_l = _hp_y_l = _hp_x_r = _hp_y_r = 0.0f;
}

void ReelEngine::init(DriftingLine* shared_line, const float sample_rate)
{
    _line = shared_line;
    _sample_rate = sample_rate > 1000.0f ? sample_rate : kSampleRate;
    _play_switch.init(_sample_rate);
    _rec_switch.init(_sample_rate);
    _play_switch.set_on(true, true);
    _rec_switch.set_on(false, true);
    _playing = true;
    _recording = false;
    _req_playing.store(true, std::memory_order_relaxed);
    _req_recording.store(false, std::memory_order_relaxed);
    _req_reverse.store(false, std::memory_order_relaxed);
    _win_dirty.store(false, std::memory_order_relaxed);
    _env_dirty.store(false, std::memory_order_relaxed);
    _rev_dirty.store(false, std::memory_order_relaxed);
    _play_dirty.store(false, std::memory_order_relaxed);
    _rec_dirty.store(false, std::memory_order_relaxed);
    _retrigger_pending.store(false, std::memory_order_relaxed);
    _reset_hp();
    _clear_cursor = 0;
    _env_smooth = 1.0f;
    _last_micro_tap = 0.0f;
    _last_out = { 0.0f, 0.0f };
    _xfade_idx = 0;
    _xfade_rem = 0;
    _reset_acc();
    _update_window(false);
    sync_from_line();
}

void ReelEngine::sync_from_line()
{
    if (_line == nullptr || _line->length() < 8) return;
    _update_window(false);
    const int32_t tape_len = static_cast<int32_t>(_cached_tape_len);
    const int32_t abs_p = wrap_idx(static_cast<int32_t>(_line->norm_pos() * static_cast<float>(tape_len)), tape_len);
    int32_t rel = abs_p - _win_start;
    if (rel < 0) rel += tape_len;
    if (rel >= _win_len) rel %= _win_len;
    _rel_int = rel;
    _rel_frac = 0.0f;
    _env_smooth = 1.0f;
    _last_out = { 0.0f, 0.0f };
    _xfade_idx = 0;
    _xfade_rem = 0;
    _reset_hp();
    _reset_acc();
}

void ReelEngine::apply_pending()
{
    _speed = _req_speed;

    if (_env_dirty.exchange(false, std::memory_order_acquire)) {
        _env_norm = _req_env_norm;
        _env_edge = kEnvEdgeMin + kEnvEdgeSpan * _env_norm;
        _inv_env_edge = 1.0f / _env_edge;
    }

    if (_play_dirty.exchange(false, std::memory_order_acquire)) {
        const bool on = _req_playing.load(std::memory_order_relaxed);
        const bool imm = _req_play_imm.load(std::memory_order_relaxed);
        _playing = on;
        _play_switch.set_on(_playing, imm);
    }

    if (_rec_dirty.exchange(false, std::memory_order_acquire)) {
        const bool on = _req_recording.load(std::memory_order_relaxed);
        const bool imm = _req_rec_imm.load(std::memory_order_relaxed);
        if (on && !_recording && _line != nullptr) {
            // Auto-reset oxide map if recording fresh audio onto an eroded-to-silence tape
            if (_line->mean_rms() < kErodedRmsThresh && _line->disintegrator().mean_health() < kErodedHealthMax) {
                _line->disintegrator().reset_tape();
            }
        }
        _recording = on;
        _rec_switch.set_on(_recording, imm);
    }

    if (_rev_dirty.exchange(false, std::memory_order_acquire)) {
        const bool rev = _req_reverse.load(std::memory_order_relaxed);
        if (rev != _reverse) {
            if (play_gate_active()) {
                _start_xfade(kSwitchXfade, false);
            }
            _reverse = rev;
            _reset_acc();
        }
    }

    const bool len_changed = (_line != nullptr && _line->length() != _cached_tape_len);
    if (_win_dirty.exchange(false, std::memory_order_acquire) || len_changed) {
        _update_window(true);
    }

    if (_retrigger_pending.exchange(false, std::memory_order_acquire)) {
        _do_retrigger();
    }
}

void ReelEngine::_update_window(const bool allow_xfade)
{
    if (_line == nullptr || _line->length() < 8) return;
    const size_t old_tlen = _cached_tape_len;
    const int32_t old_tape_len = static_cast<int32_t>(old_tlen >= 8 ? old_tlen : _line->length());
    const int32_t old_abs = wrap_idx(_win_start + _rel_int, old_tape_len);

    const size_t tlen = _line->length();
    _cached_tape_len = tlen;
    const int32_t tape_len = static_cast<int32_t>(tlen);
    _inv_tape_len = 1.0f / static_cast<float>(tape_len);

    const float eff_pos = clamp01(_req_pos_norm + _req_pos_mod * 0.5f);
    const float eff_size = clamp01(_req_size_norm + _req_size_mod * 0.5f);

    const int32_t min_w = std::min<int32_t>(kMinWinFrames, tape_len);
    // Exponential window length curve from 40 ms up to 100% of active tape length
    int32_t new_w = tape_len;
    if (eff_size < kFullWindowThresh && tape_len > min_w) {
        const float ratio = static_cast<float>(tape_len) / static_cast<float>(min_w);
        new_w = static_cast<int32_t>(static_cast<float>(min_w) * std::pow(ratio, eff_size));
        new_w = std::clamp(new_w, min_w, tape_len);
    }

    int32_t new_start = static_cast<int32_t>(eff_pos * static_cast<float>(tape_len));
    if (new_start >= tape_len) new_start = tape_len - 1;
    if (new_start < 0) new_start = 0;

    // Keep absolute playhead continuous while inside the new window (eliminates Pos/Size/CV zipper noise)
    if (tlen == old_tlen) {
        int32_t new_rel = old_abs - new_start;
        if (new_rel < 0) new_rel += tape_len;
        if (new_rel < new_w) {
            _win_start = new_start;
            _win_len = new_w;
            _inv_win_len = 1.0f / static_cast<float>(_win_len);
            _rel_int = new_rel;
            return;
        }
    }

    // Playhead fell outside new window (or Short/Medium/Long length changed): snapshot outgoing tap into SRAM
    // preserving old_tape_len (SDRAM valid up to capacity), active shimmer offset, and exact C0 overlap residual.
    if (allow_xfade && play_gate_active()) {
        _capture_xfade(old_abs, _rel_frac, old_tape_len, std::min<int32_t>(kWrapXfade, new_w >> 2), false);
    }

    _win_start = new_start;
    _win_len = new_w;
    _inv_win_len = 1.0f / static_cast<float>(_win_len);
    _rel_int = _reverse ? (_win_len - 1) : 0;
    _rel_frac = 0.0f;
    if (_env_norm > kEnvActiveThresh) _env_smooth = 0.0f;
    _reset_acc();
}

void ReelEngine::_capture_xfade(int32_t abs_int,
                                float frac,
                                const int32_t tape_len,
                                const int32_t xfade_samples,
                                const bool advance_one_step)
{
    if (_line == nullptr || _line->raw() == nullptr || tape_len < 8) {
        _xfade_idx = 0;
        _xfade_rem = 0;
        return;
    }

    const bool overlapping = (_xfade_rem > 0);
    const int32_t dur = std::clamp<int32_t>(xfade_samples, kMinXfade, kWrapXfade);
    const float old_gain = _env_smooth;
    const float old_step = _reverse ? -_speed : _speed;

    // Match the exact ahead-of-head shimmer tap that was just output so Glow > 75% never clicks on xfade
    if (_last_micro_tap > kShimmerEps) {
        const float signed_ahead = _reverse ? -_last_micro_tap : _last_micro_tap;
        advance_abs(abs_int, frac, signed_ahead, tape_len);
    }
    if (advance_one_step) {
        advance_abs(abs_int, frac, old_step, tape_len);
    }

    // Snapshot the outgoing trajectory into immutable SRAM BEFORE _win_start/_rel_int change
    // or Step 5 write-behind mutates _buf, eliminating all outgoing/write-behind collisions.
    StereoFrame res { 0.0f, 0.0f };
    for (int32_t k = 0; k < dur; ++k) {
        const StereoFrame s = _read_abs(abs_int, frac, tape_len);
        const StereoFrame scaled { s.l * old_gain, s.r * old_gain };
        if (k == 0 && overlapping) {
            // Exact C0 continuity when a new jump/wrap/reverse overlaps an active crossfade
            res.l = std::clamp(_last_out.l - scaled.l, -3.0f, 3.0f);
            res.r = std::clamp(_last_out.r - scaled.r, -3.0f, 3.0f);
        }
        _xfade_buf[k] = { scaled.l + res.l, scaled.r + res.r };
        advance_abs(abs_int, frac, old_step, tape_len);
    }

    _xfade_idx = 0;
    _xfade_rem = dur;
    _inv_xfade_total = 1.0f / static_cast<float>(dur);
}

void ReelEngine::_start_xfade(const int32_t xfade_samples, const bool advance_one_step)
{
    if (_line == nullptr || _cached_tape_len < 8) return;
    const int32_t tape_len = static_cast<int32_t>(_cached_tape_len);
    _capture_xfade(wrap_idx(_win_start + _rel_int, tape_len), _rel_frac, tape_len, xfade_samples, advance_one_step);
}

void ReelEngine::_do_retrigger()
{
    if (_win_len < 8) return;
    // Crossfade only if audio was actively playing; from stopped, _play_switch gives a crisp 4 ms attack
    if (play_gate_active() && !_play_switch.is_idle()) {
        _start_xfade(std::min<int32_t>(kSwitchXfade, _win_len >> 1), false);
    }
    else {
        _xfade_idx = 0;
        _xfade_rem = 0;
    }
    _rel_int = _reverse ? (_win_len - 1) : 0;
    _rel_frac = 0.0f;
    if (_env_norm > kEnvActiveThresh) _env_smooth = 0.0f;
    _reset_acc();
}

void ReelEngine::set_pos_norm(const float norm)
{
    const float c = clamp01(norm);
    if (std::fabs(c - _req_pos_norm) < kParamEps) return;
    _req_pos_norm = c;
    _win_dirty.store(true, std::memory_order_release);
}

void ReelEngine::set_pos_mod(const float bipolar)
{
    const float v = std::fabs(bipolar) < kCvDeadband ? 0.0f : bipolar;
    if (std::fabs(v - _req_pos_mod) < kParamEps) return;
    _req_pos_mod = v;
    _win_dirty.store(true, std::memory_order_release);
}

void ReelEngine::set_size_norm(const float norm)
{
    const float c = clamp01(norm);
    if (std::fabs(c - _req_size_norm) < kParamEps) return;
    _req_size_norm = c;
    _win_dirty.store(true, std::memory_order_release);
}

void ReelEngine::set_size_mod(const float bipolar)
{
    const float v = std::fabs(bipolar) < kCvDeadband ? 0.0f : bipolar;
    if (std::fabs(v - _req_size_mod) < kParamEps) return;
    _req_size_mod = v;
    _win_dirty.store(true, std::memory_order_release);
}

void ReelEngine::set_env_norm(const float norm)
{
    const float c = clamp01(norm);
    if (std::fabs(c - _req_env_norm) < kParamEps) return;
    _req_env_norm = c;
    _env_dirty.store(true, std::memory_order_release);
}

void ReelEngine::set_speed(const float speed)
{
    _req_speed = std::clamp(speed, kMinSpeed, kMaxSpeed);
}

void ReelEngine::set_reverse(const bool rev)
{
    _req_reverse.store(rev, std::memory_order_relaxed);
    _rev_dirty.store(true, std::memory_order_release);
}

void ReelEngine::set_playing(const bool on, const bool immediate)
{
    _req_playing.store(on, std::memory_order_relaxed);
    _req_play_imm.store(immediate, std::memory_order_relaxed);
    _play_dirty.store(true, std::memory_order_release);
    if (!on && _req_recording.load(std::memory_order_relaxed)) {
        _req_recording.store(false, std::memory_order_relaxed);
        _req_rec_imm.store(immediate, std::memory_order_relaxed);
        _rec_dirty.store(true, std::memory_order_release);
    }
}

void ReelEngine::set_recording(const bool on, const bool immediate)
{
    _req_recording.store(on, std::memory_order_relaxed);
    _req_rec_imm.store(immediate, std::memory_order_relaxed);
    _rec_dirty.store(true, std::memory_order_release);
    if (on && !_req_playing.load(std::memory_order_relaxed)) {
        _req_playing.store(true, std::memory_order_relaxed);
        _req_play_imm.store(immediate, std::memory_order_relaxed);
        _play_dirty.store(true, std::memory_order_release);
    }
}

void ReelEngine::retrigger()
{
    _retrigger_pending.store(true, std::memory_order_release);
    if (!_req_playing.load(std::memory_order_relaxed)) {
        set_playing(true);
    }
}

StereoFrame ReelEngine::_read_abs(const int32_t abs_int, const float frac, const int32_t tape_len) const
{
    const StereoFrame* buf = _line->raw();
    const int32_t i0 = wrap_idx(abs_int, tape_len);
    const int32_t i1 = (i0 + 1 == tape_len) ? 0 : (i0 + 1);
    const StereoFrame& a = buf[i0];
    const StereoFrame& b = buf[i1];
    return {
        a.l + frac * (b.l - a.l),
        a.r + frac * (b.r - a.r)
    };
}

void ReelEngine::_write_abs(const int32_t abs_idx,
                            const int32_t tape_len,
                            const StereoFrame& fb_sample,
                            const StereoFrame& dry_in,
                            const float fb_gain,
                            const float rec_gate,
                            const float erase_mult,
                            const bool drive_only)
{
    StereoFrame* buf = _line->raw();
    const int32_t i0 = wrap_idx(abs_idx, tape_len);

    // Gentle feedback DC/anti-mud 1-pole HPF (~30 Hz) + mild odd-symmetric tape ceiling
    const float fbl_raw = fb_sample.l * fb_gain * erase_mult;
    const float fbr_raw = fb_sample.r * fb_gain * erase_mult;
    const float fbl = fbl_raw - _hp_x_l + kHpR * _hp_y_l;
    const float fbr = fbr_raw - _hp_x_r + kHpR * _hp_y_r;
    _hp_x_l = fbl_raw;
    _hp_y_l = fbl;
    _hp_x_r = fbr_raw;
    _hp_y_r = fbr;

    auto warm_ceil = [](const float x) {
        return x / (1.0f + kTapeCeilK * x * x);
    };

    buf[i0].l = soft_guard(warm_ceil(fbl));
    buf[i0].r = soft_guard(warm_ceil(fbr));

    // Shared destructive Basinski disintegration directly on Line 1's stereo tape
    if (_line->disintegrator().is_active()) {
        _line->disintegrator().erode_frame(buf, static_cast<size_t>(tape_len), i0, 1.0f, 1.0f, drive_only);
    }

    // Overdub fresh stereo input on top & heal oxide health
    if (rec_gate > kRecGateEps) {
        const float rl = dry_in.l * rec_gate;
        const float rr = dry_in.r * rec_gate;
        buf[i0].l = soft_guard(buf[i0].l + rl);
        buf[i0].r = soft_guard(buf[i0].r + rr);
        const bool has_sig = (std::fabs(rl) > kSignalPresentEps || std::fabs(rr) > kSignalPresentEps);
        _line->disintegrator().restore_health_at(static_cast<size_t>(tape_len), i0, has_sig ? rec_gate : (rec_gate * kSoftHealScale));
    }
    else if (erase_mult < kClearEraseThresh) {
        _line->disintegrator().restore_health_at(static_cast<size_t>(tape_len), i0, 1.0f);
    }

    _line->update_bin_rms_frame(i0);
}

StereoFrame ReelEngine::process(const StereoFrame& dry_in,
                                const float fb_gain,
                                const float erase_mult,
                                const bool drive_only,
                                const bool frozen,
                                const float micro_tap_offset)
{
    if (_line == nullptr || _line->raw() == nullptr || _line->length() < 8) {
        _last_out = { 0.0f, 0.0f };
        return { 0.0f, 0.0f };
    }

    const int32_t tape_len = static_cast<int32_t>(_cached_tape_len);
    const float play_gate = _play_switch.process();
    const float rec_gate  = _rec_switch.process();

    if (play_gate <= kGateActiveEps && rec_gate <= kGateActiveEps) {
        // Clear feedback HPF and crossfade state while stopped (flake telemetry decayed centrally by CosmosDeck::begin_sample)
        _reset_hp();
        _xfade_idx = 0;
        _xfade_rem = 0;
        _last_out = { 0.0f, 0.0f };
        // Still allow Alt + Seq (Clear All) to wipe the full tape & restore oxide health while stopped
        if (!frozen && erase_mult < kClearEraseThresh) {
            StereoFrame* buf = _line->raw();
            for (int32_t k = 0; k < kStoppedClearStep; ++k) {
                if (_clear_cursor >= tape_len) _clear_cursor = 0;
                buf[_clear_cursor] = { 0.0f, 0.0f };
                _line->disintegrator().restore_health_at(static_cast<size_t>(tape_len), _clear_cursor, 1.0f);
                _line->update_bin_rms_frame(_clear_cursor);
                ++_clear_cursor;
            }
        }
        return { 0.0f, 0.0f };
    }

    _last_micro_tap = micro_tap_offset;
    const int32_t cur_rel = _rel_int;
    const int32_t cur_abs = wrap_idx(_win_start + cur_rel, tape_len);

    // 1. Read exact unmodulated stereo sample for feedback/overdub + optional ahead-of-head shimmer tap
    StereoFrame fb_curr = _read_abs(cur_abs, _rel_frac, tape_len);
    StereoFrame out_curr = fb_curr;
    if (micro_tap_offset > kShimmerEps) {
        int32_t sh_abs = cur_abs;
        float sh_frac = _rel_frac;
        const float signed_ahead = _reverse ? -micro_tap_offset : micro_tap_offset;
        advance_abs(sh_abs, sh_frac, signed_ahead, tape_len);
        out_curr = _read_abs(sh_abs, sh_frac, tape_len);
    }

    // 2. Apply smoothed loop-boundary window envelope strictly to the new tap BEFORE crossfade blend
    //    (1.5 ms slew prevents clicks on sudden Pos/Size jumps or sweeping Env below kEnvActiveThresh)
    float env_target = 1.0f;
    if (_env_norm > kEnvActiveThresh) {
        const float rel_norm = (static_cast<float>(cur_rel) + _rel_frac) * _inv_win_len;
        if (rel_norm < _env_edge) {
            const float u = clamp01(rel_norm * _inv_env_edge);
            env_target = u * u * (3.0f - 2.0f * u);
        }
        else if (rel_norm > (1.0f - _env_edge)) {
            const float u = clamp01((1.0f - rel_norm) * _inv_env_edge);
            env_target = u * u * (3.0f - 2.0f * u);
        }
    }
    _env_smooth += kEnvSlewAlpha * (env_target - _env_smooth);
    out_curr.l *= _env_smooth;
    out_curr.r *= _env_smooth;

    // 3. Apply click-free smoothstep crossfade from immutable SRAM snapshot (zero SDRAM reads, zero collisions)
    if (_xfade_rem > 0) {
        const float t = 1.0f - static_cast<float>(_xfade_rem) * _inv_xfade_total;
        const float w_new = t * t * (3.0f - 2.0f * t);
        const float w_old = 1.0f - w_new;

        const StereoFrame& old_s = _xfade_buf[_xfade_idx++];
        out_curr.l = out_curr.l * w_new + old_s.l * w_old;
        out_curr.r = out_curr.r * w_new + old_s.r * w_old;

        --_xfade_rem;
    }
    _last_out = out_curr;

    // 4. Advance playhead inside [0, _win_len) with click-free wrap crossfade (advancing outgoing tap 1 step)
    const float step = _reverse ? -_speed : _speed;
    float nf = _rel_frac + step;
    int32_t si = static_cast<int32_t>(nf);
    nf -= static_cast<float>(si);
    if (nf < 0.0f) {
        nf += 1.0f;
        --si;
    }

    int32_t next_rel = cur_rel + si;
    bool wrapped = false;
    if (next_rel >= _win_len) {
        next_rel -= _win_len;
        if (next_rel >= _win_len) next_rel %= _win_len;
        wrapped = true;
    }
    else if (next_rel < 0) {
        next_rel += _win_len;
        if (next_rel < 0) {
            next_rel %= _win_len;
            if (next_rel < 0) next_rel += _win_len;
        }
        wrapped = true;
    }

    if (wrapped && _win_len < tape_len) {
        _start_xfade(std::min<int32_t>(kWrapXfade, _win_len >> 2), true);
    }

    // 5. Write-behind tape modification strictly inside active window [0, _win_len)
    //    Includes fb_gain < 0.999 so Mix (Feedback) decays consistently with or without Grit/Record
    if (frozen) {
        _reset_hp();
        _reset_acc();
    }
    else if (rec_gate > kRecGateEps || fb_gain < 0.999f || erase_mult < 0.999f || _line->disintegrator().is_active()) {
        int32_t delta = _reverse ? (cur_rel - next_rel) : (next_rel - cur_rel);
        if (wrapped) delta += _win_len;

        if (_acc_count == 0 && delta == 1) {
            // Write strictly behind next read bracket [next_rel, next_rel + 1] inside active window [0, _win_len)
            int32_t wr_rel = _reverse ? (cur_rel + 1) : cur_rel;
            if (wr_rel >= _win_len) wr_rel -= _win_len;
            const int32_t wr_abs = wrap_idx(_win_start + wr_rel, tape_len);
            _write_abs(wr_abs, tape_len, fb_curr, dry_in, fb_gain, rec_gate, erase_mult, drive_only);
        }
        else if (delta >= 0 && delta <= kMaxWriteStep) {
            _acc_fb.l += fb_curr.l;
            _acc_fb.r += fb_curr.r;
            _acc_rec.l += dry_in.l;
            _acc_rec.r += dry_in.r;
            _acc_rec_gate += rec_gate;
            _acc_erase += erase_mult;
            ++_acc_count;

            if (delta > 0) {
                const float inv_n = (_acc_count == 1) ? 1.0f : (1.0f / static_cast<float>(_acc_count));
                const StereoFrame avg_fb { _acc_fb.l * inv_n, _acc_fb.r * inv_n };
                const StereoFrame avg_rec { _acc_rec.l * inv_n, _acc_rec.r * inv_n };
                const float avg_rg = _acc_rec_gate * inv_n;
                const float avg_er = _acc_erase * inv_n;

                for (int32_t s = 0; s < delta; ++s) {
                    int32_t rk = _reverse ? (cur_rel + 1 - s) : (cur_rel + s);
                    if (rk >= _win_len) rk -= _win_len;
                    else if (rk < 0) rk += _win_len;
                    const int32_t ak = wrap_idx(_win_start + rk, tape_len);
                    _write_abs(ak, tape_len, avg_fb, avg_rec, fb_gain, avg_rg, avg_er, drive_only);
                }

                _reset_acc();
            }
        }
        else {
            _reset_acc();
        }
    }
    else {
        _reset_hp();
        _reset_acc();
    }

    _rel_int = next_rel;
    _rel_frac = nf;

    return { out_curr.l * play_gate, out_curr.r * play_gate };
}

float ReelEngine::norm_pos() const
{
    if (_cached_tape_len < 2) return 0.0f;
    const int32_t tape_len = static_cast<int32_t>(_cached_tape_len);
    const int32_t abs_p = wrap_idx(_win_start + _rel_int, tape_len);
    return (static_cast<float>(abs_p) + _rel_frac) * _inv_tape_len;
}

float ReelEngine::norm_win_start() const
{
    if (_cached_tape_len < 2) return 0.0f;
    return static_cast<float>(_win_start) * _inv_tape_len;
}

float ReelEngine::norm_win_size() const
{
    if (_cached_tape_len < 2) return 1.0f;
    return static_cast<float>(_win_len) * _inv_tape_len;
}
