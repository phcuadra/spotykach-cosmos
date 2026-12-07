#include "smear_engine.h"
#include "fast_math.h"
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace spotykach;

namespace {

// Distinct prime tank lengths (~160..540 ms @ Medium, Size=0.5) so Deck A & B never phase-lock
static constexpr size_t kBaseTankLen[kDecksCount][SmearEngine::kNumTankLines] = {
    { 7687, 11177, 16249, 24133 }, // Deck A
    { 8291, 12097, 17573, 25997 }  // Deck B
};

static constexpr float kScaleMult[3] = { 0.50f, 1.00f, 1.80f }; // Short / Medium / Long
static constexpr float kModRatios[SmearEngine::kNumTankLines] = { 1.00f, 1.19f, 0.83f, 1.37f };
static constexpr float kFastModeXfadeStep = 1.0f / (0.004f * kSampleRate); // 4 ms
static constexpr float kModSlew = 0.0010f;  // ~21 ms 1-pole slew @ 48 kHz (zero Glow/MIDI zipper noise)
static constexpr float kHpR = 0.996f;       // ~30 Hz 1-pole DC blocker @ 48 kHz
static constexpr float kSoftKnee = 0.85f;
static constexpr float kSoftMargin = 0.40f; // Soft ceiling at +/-1.25 (+1.9 dBFS)
static constexpr float kSilenceFloor = 1e-12f;
static constexpr float kSignalEps = 0.002f;
static constexpr int32_t kMaxWriteStep = 8;

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

inline float soft_guard(const float x)
{
    const float ax = std::fabs(x);
    if (ax <= kSoftKnee) return x;
    const float ex = ax - kSoftKnee;
    const float y = kSoftKnee + kSoftMargin * (ex / (kSoftMargin + ex));
    return x < 0.0f ? -y : y;
}

inline int32_t wrap_idx(int32_t idx, const int32_t size)
{
    if (size <= 0) return 0;
    if (idx >= size) {
        idx -= size;
        if (idx >= size) idx %= size;
    }
    else if (idx < 0) {
        idx += size;
        if (idx < 0) {
            idx %= size;
            if (idx < 0) idx += size;
        }
    }
    return idx;
}

inline void advance_phase(int32_t& pos_int, float& pos_frac, const float delta, const int32_t size)
{
    float f = pos_frac + delta;
    int32_t step = static_cast<int32_t>(f);
    f -= static_cast<float>(step);
    if (f < 0.0f) {
        f += 1.0f;
        --step;
    }
    pos_int = wrap_idx(pos_int + step, size);
    pos_frac = f;
}

inline float tri_unipolar(const float phase01)
{
    const float p = phase01 - std::floor(phase01);
    return p < 0.5f ? (p * 2.0f) : (2.0f - p * 2.0f);
}

} // namespace

constexpr size_t SmearEngine::kInDiffLen[4][2];
constexpr size_t SmearEngine::kLoopDiffLen[4][2];

SmearEngine::SmearEngine():
_ref           { DeckRef::A },
_sample_rate   { kSampleRate },
_buf           { nullptr, nullptr, nullptr, nullptr },
_len           { kMinTankFrames, kMinTankFrames, kMinTankFrames, kMinTankFrames },
_inv_len       { 1.0f / kMinTankFrames, 1.0f / kMinTankFrames, 1.0f / kMinTankFrames, 1.0f / kMinTankFrames },
_pos_int       { 0, 0, 0, 0 },
_pos_frac      { 0.0f, 0.0f, 0.0f, 0.0f },
_last_int      { 0, 0, 0, 0 },
_speed         { 1.0f },
_reverse       { false },
_damping_norm  { 0.70f },
_damp_alpha    { 0.72f },
_phantom_mix   { 0.0f },
_phantom_vis   { 1.0f },
_mod_phase     { 0.0f, 0.25f, 0.50f, 0.75f },
_mod_max_smooth{ 0.0f },
_last_mod_inc  { 0.0f },
_mod_primed    { false },
_damp_lp_l     { 0.0f, 0.0f, 0.0f, 0.0f },
_damp_lp_r     { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_x_l        { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_y_l        { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_x_r        { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_y_r        { 0.0f, 0.0f, 0.0f, 0.0f },
_acc_fb        {},
_acc_feed      {},
_acc_heal      { 0.0f, 0.0f, 0.0f, 0.0f },
_acc_erase     { 0.0f, 0.0f, 0.0f, 0.0f },
_acc_count     { 0, 0, 0, 0 },
_last_out      { 0.0f, 0.0f },
_xfade_idx     { 0 },
_xfade_rem     { 0 },
_xfade_buf     {},
_in_diff_sram  {},
_loop_diff_sram{},
_rms_decim     { 0, 0, 0, 0 }
{
    _bin_rms.fill(0.0f);
}

void SmearEngine::_reset_acc(const size_t i)
{
    _acc_fb[i] = { 0.0f, 0.0f };
    _acc_feed[i] = { 0.0f, 0.0f };
    _acc_heal[i] = 0.0f;
    _acc_erase[i] = 0.0f;
    _acc_count[i] = 0;
}

void SmearEngine::_reset_all_acc()
{
    for (size_t i = 0; i < kNumTankLines; ++i) _reset_acc(i);
}

void SmearEngine::_reset_filters()
{
    for (size_t i = 0; i < kNumTankLines; ++i) {
        _damp_lp_l[i] = _damp_lp_r[i] = 0.0f;
        _hp_x_l[i] = _hp_y_l[i] = _hp_x_r[i] = _hp_y_r[i] = 0.0f;
    }
}

void SmearEngine::init(const DeckRef ref, StereoFrame* tank_buf, const float sample_rate, const uint32_t seed_salt)
{
    _ref = ref;
    _sample_rate = sample_rate > 1000.0f ? sample_rate : kSampleRate;

    if (tank_buf != nullptr) {
        for (size_t i = 0; i < kNumTankLines; ++i) {
            _buf[i] = tank_buf + i * kTankStride;
        }
    }
    else {
        for (size_t i = 0; i < kNumTankLines; ++i) _buf[i] = nullptr;
    }

    // Wire 4-stage stereo input allpass diffuser in on-chip SRAM
    float* iptr = _in_diff_sram;
    for (size_t s = 0; s < 4; ++s) {
        for (size_t ch = 0; ch < 2; ++ch) {
            _in_diff[s][ch].buf = iptr;
            _in_diff[s][ch].len = kInDiffLen[s][ch];
            _in_diff[s][ch].idx = 0;
            iptr += kInDiffLen[s][ch];
        }
    }

    // Wire 4 per-line stereo in-loop allpass diffusers in on-chip SRAM
    float* lptr = _loop_diff_sram;
    for (size_t i = 0; i < kNumTankLines; ++i) {
        for (size_t ch = 0; ch < 2; ++ch) {
            _loop_diff[i][ch].buf = lptr;
            _loop_diff[i][ch].len = kLoopDiffLen[i][ch];
            _loop_diff[i][ch].idx = 0;
            lptr += kLoopDiffLen[i][ch];
        }
    }

    _disintegrator.init(_sample_rate, seed_salt);
    set_damping_norm(0.70f);
    set_scale_and_size(1, 0.5f, true);
    clear();
}

void SmearEngine::clear()
{
    if (_buf[0] != nullptr) {
        for (size_t i = 0; i < kNumTankLines; ++i) {
            std::memset(_buf[i], 0, kMaxTankFrames * sizeof(StereoFrame));
        }
    }
    std::memset(_in_diff_sram, 0, sizeof(_in_diff_sram));
    std::memset(_loop_diff_sram, 0, sizeof(_loop_diff_sram));
    for (size_t s = 0; s < 4; ++s) {
        _in_diff[s][0].idx = 0;
        _in_diff[s][1].idx = 0;
    }
    for (size_t i = 0; i < kNumTankLines; ++i) {
        _loop_diff[i][0].idx = 0;
        _loop_diff[i][1].idx = 0;
        _pos_int[i] = 0;
        _pos_frac[i] = 0.0f;
        _last_int[i] = 0;
        _rms_decim[i] = 0;
    }
    _mod_max_smooth = 0.0f;
    _last_mod_inc = 0.0f;
    _phantom_mix = 0.0f;
    _phantom_vis = 1.0f;
    cancel_xfade();
    _bin_rms.fill(0.0f);
    _disintegrator.reset_tape();
}

void SmearEngine::cancel_xfade()
{
    _xfade_idx = 0;
    _xfade_rem = 0;
    _last_out = { 0.0f, 0.0f };
    _mod_primed = false;
    _reset_filters();
    _reset_all_acc();
}

StereoFrame SmearEngine::_read_line(const size_t i,
                                    const int32_t pos_int,
                                    const float pos_frac,
                                    const size_t len) const
{
    const StereoFrame* b = _buf[i];
    if (b == nullptr || len < 2) return { 0.0f, 0.0f };
    const int32_t sz = static_cast<int32_t>(len);
    const int32_t i0 = wrap_idx(pos_int, sz);
    const int32_t i1 = (i0 + 1 == sz) ? 0 : (i0 + 1);
    const StereoFrame& a = b[i0];
    const StereoFrame& c = b[i1];
    return {
        a.l + pos_frac * (c.l - a.l),
        a.r + pos_frac * (c.r - a.r)
    };
}

StereoFrame SmearEngine::_mix_output(const StereoFrame (&o)[kNumTankLines], const float vis23) const
{
    // Equal-power stereo spread across the 4 prime tank lines (norm = 1 / sqrt(2 + 2*vis^2))
    const float norm = (vis23 >= 0.999f)
                           ? 0.5f
                           : (1.0f / std::sqrt(2.0f + 2.0f * vis23 * vis23));
    const float sum_l = (o[0].l * 0.85f + o[1].l * 1.15f)
                      + (o[2].l * 1.15f + o[3].l * 0.85f) * vis23;
    const float sum_r = (o[0].r * 1.15f + o[1].r * 0.85f)
                      + (o[2].r * 0.85f + o[3].r * 1.15f) * vis23;
    return { sum_l * norm, sum_r * norm };
}

void SmearEngine::_capture_xfade()
{
    if (_buf[0] == nullptr) {
        _xfade_idx = 0;
        _xfade_rem = 0;
        return;
    }

    const bool overlapping = (_xfade_rem > 0);
    int32_t p_int[kNumTankLines];
    float   p_frac[kNumTankLines];
    size_t  old_len[kNumTankLines];
    float   m_ph[kNumTankLines];
    for (size_t i = 0; i < kNumTankLines; ++i) {
        p_int[i] = _pos_int[i];
        p_frac[i] = _pos_frac[i];
        old_len[i] = _len[i];
        m_ph[i] = _mod_phase[i];
    }

    const float old_step = _reverse ? -_speed : _speed;
    const float vis23 = _phantom_vis;
    const float mod_amp = _mod_max_smooth;
    const float mod_inc = _last_mod_inc;
    StereoFrame res { 0.0f, 0.0f };

    // Snapshot outgoing 5.3 ms modulated trajectory into immutable SRAM before _len/_pos change or write-behind runs
    for (int32_t k = 0; k < kXfadeSamples; ++k) {
        StereoFrame o[kNumTankLines];
        for (size_t i = 0; i < kNumTankLines; ++i) {
            m_ph[i] += mod_inc * kModRatios[i];
            if (m_ph[i] >= 1.0f) m_ph[i] -= 1.0f;

            if (mod_amp > 0.05f) {
                const float off = tri_unipolar(m_ph[i]) * mod_amp;
                int32_t mi = p_int[i];
                float mf = p_frac[i];
                advance_phase(mi, mf, _reverse ? -off : off, static_cast<int32_t>(old_len[i]));
                o[i] = _read_line(i, mi, mf, old_len[i]);
            }
            else {
                o[i] = _read_line(i, p_int[i], p_frac[i], old_len[i]);
            }
            advance_phase(p_int[i], p_frac[i], old_step, static_cast<int32_t>(old_len[i]));
        }
        const StereoFrame s = _mix_output(o, vis23);
        if (k == 0 && overlapping) {
            res.l = std::clamp(_last_out.l - s.l, -3.0f, 3.0f);
            res.r = std::clamp(_last_out.r - s.r, -3.0f, 3.0f);
        }
        _xfade_buf[k] = { s.l + res.l, s.r + res.r };
    }

    _xfade_idx = 0;
    _xfade_rem = kXfadeSamples;
}

void SmearEngine::set_scale_and_size(const uint8_t scale_idx, const float size_val, const bool hard)
{
    const uint8_t d = static_cast<uint8_t>(_ref) < kDecksCount ? static_cast<uint8_t>(_ref) : 0;
    const uint8_t s = scale_idx < 3 ? scale_idx : 1;
    const float sz = clamp01(size_val);
    const float mult = kScaleMult[s] * (0.50f * std::pow(3.0f, sz));
    const float sr_scale = _sample_rate * (1.0f / 48000.0f);

    size_t new_len[kNumTankLines];
    bool any_wrap = false;
    bool any_diff = false;
    const int32_t tap_margin = static_cast<int32_t>(_mod_max_smooth) + 2;
    for (size_t i = 0; i < kNumTankLines; ++i) {
        const float raw = static_cast<float>(kBaseTankLen[d][i]) * mult * sr_scale;
        new_len[i] = std::clamp<size_t>(static_cast<size_t>(raw), kMinTankFrames, kMaxTankFrames);
        if (new_len[i] != _len[i]) {
            any_diff = true;
            const int32_t min_len = static_cast<int32_t>(std::min(_len[i], new_len[i]));
            const bool head_wraps = (_pos_int[i] >= static_cast<int32_t>(new_len[i]))
                                 || (_pos_int[i] >= min_len - 1);
            const bool mod_wraps = _reverse
                                       ? (_pos_int[i] <= tap_margin)
                                       : (_pos_int[i] + tap_margin >= min_len);
            if (head_wraps || mod_wraps) any_wrap = true;
        }
    }

    if (!any_diff && !hard) return;

    if (!hard && any_wrap) {
        _capture_xfade();
    }

    for (size_t i = 0; i < kNumTankLines; ++i) {
        _len[i] = new_len[i];
        _inv_len[i] = 1.0f / static_cast<float>(_len[i]);
        if (hard || _pos_int[i] >= static_cast<int32_t>(_len[i])) {
            _pos_int[i] = wrap_idx(_pos_int[i], static_cast<int32_t>(_len[i]));
            _last_int[i] = _pos_int[i];
            _reset_acc(i);
        }
    }

    if (hard) {
        cancel_xfade();
    }
}

void SmearEngine::set_speed(const float speed)
{
    _speed = std::clamp(speed, 0.125f, 3.0f);
}

void SmearEngine::set_reverse(const bool rev, const bool hard)
{
    if (rev == _reverse) {
        if (hard) cancel_xfade();
        return;
    }
    if (hard) {
        cancel_xfade();
    }
    else {
        _capture_xfade();
        _reset_all_acc();
    }
    _reverse = rev;
}

void SmearEngine::set_damping_norm(const float norm)
{
    _damping_norm = clamp01(norm);
    // Exponential 1-pole HF damping inside tank feedback: ~1.1 kHz (0.0) -> wide-open ~18 kHz (1.0)
    const float fc = 1100.0f * std::pow(16.5f, _damping_norm);
    const float w = 6.2831853f * fc / _sample_rate;
    _damp_alpha = std::clamp(w / (1.0f + w), 0.08f, 0.96f);
}

void SmearEngine::inject_wav_burst(const StereoFrame* src, const size_t frames)
{
    if (_buf[0] == nullptr || src == nullptr || frames < 16) return;

    // Clear input diffuser state before & after so no stale ringing leaks into tank
    std::memset(_in_diff_sram, 0, sizeof(_in_diff_sram));
    for (size_t s = 0; s < 4; ++s) {
        _in_diff[s][0].idx = 0;
        _in_diff[s][1].idx = 0;
    }

    // Inject a smooth Hann-windowed burst (~0.4 s) + 2048-frame diffuser flush with smooth fade-out
    const size_t burst = std::min<size_t>(frames, static_cast<size_t>(_sample_rate * 0.40f));
    static constexpr size_t kFlushFrames = 2048;
    static constexpr size_t kFadeFrames  = 1024;
    const size_t total = burst + kFlushFrames;
    const float inv_b = 1.0f / static_cast<float>(burst);
    const float inv_f = 1.0f / static_cast<float>(kFadeFrames);

    for (size_t n = 0; n < total; ++n) {
        float xl = 0.0f;
        float xr = 0.0f;
        if (n < burst) {
            const float win = 0.5f - 0.5f * std::cos(6.2831853f * static_cast<float>(n) * inv_b);
            xl = src[n].l * win * 0.65f;
            xr = src[n].r * win * 0.65f;
        }
        for (size_t s = 0; s < 4; ++s) {
            xl = _in_diff[s][0].process(xl, 0.55f);
            xr = _in_diff[s][1].process(xr, 0.55f);
        }
        float out_win = 1.0f;
        if (n >= total - kFadeFrames) {
            const float t = static_cast<float>(total - 1 - n) * inv_f;
            out_win = 0.5f - 0.5f * std::cos(3.14159265f * t);
        }
        const float dl = xl * 0.5f * out_win;
        const float dr = xr * 0.5f * out_win;
        for (size_t i = 0; i < kNumTankLines; ++i) {
            const size_t idx = n % _len[i];
            _buf[i][idx].l = soft_guard(_buf[i][idx].l + dl);
            _buf[i][idx].r = soft_guard(_buf[i][idx].r + dr);
        }
    }

    std::memset(_in_diff_sram, 0, sizeof(_in_diff_sram));
    for (size_t s = 0; s < 4; ++s) {
        _in_diff[s][0].idx = 0;
        _in_diff[s][1].idx = 0;
    }
    _disintegrator.reset_tape();
}

void SmearEngine::_write_line_frame(const size_t i,
                                    const int32_t idx,
                                    const StereoFrame& fb_in,
                                    const StereoFrame& feed_in,
                                    const float fb_gain,
                                    const float erase_mult,
                                    const float rec_heal,
                                    const float rate_scale,
                                    const bool erode_line,
                                    const bool drive_only)
{
    const int32_t size = static_cast<int32_t>(_len[i]);
    const int32_t i0 = wrap_idx(idx, size);

    // 1. Feedback HF damping (Alt+Pitch) + gentle 30 Hz DC blocker
    const float raw_l = fb_in.l * fb_gain * erase_mult;
    const float raw_r = fb_in.r * fb_gain * erase_mult;
    _damp_lp_l[i] += _damp_alpha * (raw_l - _damp_lp_l[i]);
    _damp_lp_r[i] += _damp_alpha * (raw_r - _damp_lp_r[i]);

    const float hp_l = _damp_lp_l[i] - _hp_x_l[i] + kHpR * _hp_y_l[i];
    _hp_x_l[i] = _damp_lp_l[i];
    _hp_y_l[i] = hp_l;

    const float hp_r = _damp_lp_r[i] - _hp_x_r[i] + kHpR * _hp_y_r[i];
    _hp_x_r[i] = _damp_lp_r[i];
    _hp_y_r[i] = hp_r;

    const float out_l = (std::fabs(hp_l) < kSilenceFloor) ? 0.0f : soft_guard(hp_l);
    const float out_r = (std::fabs(hp_r) < kSilenceFloor) ? 0.0f : soft_guard(hp_r);
    _buf[i][i0] = { out_l, out_r };

    const size_t map_off = i * 64;
    // 2. Spatial-Modal Tape Oxide Disintegration on this tank line's 64-bin oxide quadrant
    if (erode_line && _disintegrator.is_active()) {
        _disintegrator.erode_frame(_buf[i], _len[i], i0, 1.0f, rate_scale, drive_only, map_off, 64);
    }

    // 3. Inject newly diffused input (dry * rec_gate + melt_in) and re-magnetize local oxide health
    const bool has_feed = (std::fabs(feed_in.l) > kSignalEps || std::fabs(feed_in.r) > kSignalEps);
    if (has_feed || rec_heal > 0.001f) {
        _buf[i][i0].l = soft_guard(_buf[i][i0].l + feed_in.l);
        _buf[i][i0].r = soft_guard(_buf[i][i0].r + feed_in.r);
        if (rec_heal > 0.001f) {
            _disintegrator.restore_health_at(_len[i], i0, has_feed ? rec_heal : (rec_heal * 0.25f), map_off, 64);
        }
    }
    else if (erase_mult < 0.01f) {
        _disintegrator.restore_health_at(_len[i], i0, 1.0f, map_off, 64);
    }

    // Update 32-bin LED cloud energy map (8 bins per tank line, per-line write decimation avoids sub-1x phase-lock)
    if ((++_rms_decim[i] & 7u) == 0u) {
        const size_t local_b = std::min<size_t>(7, static_cast<size_t>(static_cast<float>(i0) * _inv_len[i] * 8.0f));
        const size_t bin = i * 8 + local_b;
        const float mag = 0.5f * (std::fabs(_buf[i][i0].l) + std::fabs(_buf[i][i0].r));
        _bin_rms[bin] += 0.04f * (mag - _bin_rms[bin]);
    }
}

StereoFrame SmearEngine::process(const StereoFrame& dry_in,
                                 const float rec_gate,
                                 const StereoFrame& melt_in,
                                 const float fb_gain,
                                 const float erase_mult,
                                 const float blur_norm,
                                 const float drift_unipolar,
                                 const float mod_depth_norm,
                                 const float mod_rate_norm,
                                 const uint8_t grit_mode_u8,
                                 const bool frozen)
{
    if (_buf[0] == nullptr) {
        _last_out = { 0.0f, 0.0f };
        return { 0.0f, 0.0f };
    }

    const float blur = clamp01(blur_norm);
    const bool is_phantom = (grit_mode_u8 == 2u);
    const bool is_sync    = (grit_mode_u8 == 1u);
    const bool drive_only = (grit_mode_u8 == 3u);

    // Smooth 4 ms PhantomBleed topology & visibility crossfades
    const float target_ph = is_phantom ? 1.0f : 0.0f;
    if (_phantom_mix < target_ph) _phantom_mix = std::fmin(1.0f, _phantom_mix + kFastModeXfadeStep);
    else if (_phantom_mix > target_ph) _phantom_mix = std::fmax(0.0f, _phantom_mix - kFastModeXfadeStep);

    const float target_vis = is_phantom ? 0.0f : 1.0f;
    if (_phantom_vis < target_vis) _phantom_vis = std::fmin(1.0f, _phantom_vis + kFastModeXfadeStep);
    else if (_phantom_vis > target_vis) _phantom_vis = std::fmax(0.0f, _phantom_vis - kFastModeXfadeStep);

    // 1. Input diffusion (4-stage stereo prime allpass cascade in SRAM)
    float in_l = frozen ? 0.0f : (dry_in.l * rec_gate + melt_in.l);
    float in_r = frozen ? 0.0f : (dry_in.r * rec_gate + melt_in.r);
    const float g_in = 0.15f + 0.55f * blur;
    for (size_t s = 0; s < 4; ++s) {
        in_l = _in_diff[s][0].process(in_l, g_in);
        in_r = _in_diff[s][1].process(in_r, g_in);
    }
    // Split unity-energy input across 4 tank lines (* 0.5f so 4 * 0.5^2 = 1.0)
    const StereoFrame feed { soft_guard(in_l) * 0.5f, soft_guard(in_r) * 0.5f };

    // 2. Advance internal tank modulation LFOs (Cycle = rate, Glow = smoothed depth)
    const float mod_hz = 0.08f + 1.35f * clamp01(mod_rate_norm);
    const float base_inc = mod_hz / _sample_rate;
    _last_mod_inc = base_inc;
    const float depth = clamp01(mod_depth_norm);
    // Above 75% Glow, expand ahead-of-head shimmer excursion smoothly up to ~4 ms
    const float target_mod_samp = (depth <= 0.75f)
                                      ? (16.0f * (depth / 0.75f))
                                      : (16.0f + 140.0f * ((depth - 0.75f) * 4.0f));
    if (!_mod_primed) {
        _mod_max_smooth = target_mod_samp;
        _mod_primed = true;
    }
    else {
        _mod_max_smooth += kModSlew * (target_mod_samp - _mod_max_smooth);
    }
    const float mod_max_samp = _mod_max_smooth;

    // 3. Read feedback taps (exact unmodulated) and modulated output taps (strictly ahead of write head)
    StereoFrame r[kNumTankLines];
    StereoFrame o[kNumTankLines];
    for (size_t i = 0; i < kNumTankLines; ++i) {
        r[i] = _read_line(i, _pos_int[i], _pos_frac[i], _len[i]);
        o[i] = r[i];

        _mod_phase[i] += base_inc * kModRatios[i];
        if (_mod_phase[i] >= 1.0f) _mod_phase[i] -= 1.0f;

        if (mod_max_samp > 0.05f) {
            const float off = tri_unipolar(_mod_phase[i]) * mod_max_samp;
            int32_t mi = _pos_int[i];
            float mf = _pos_frac[i];
            advance_phase(mi, mf, _reverse ? -off : off, static_cast<int32_t>(_len[i]));
            o[i] = _read_line(i, mi, mf, _len[i]);
        }
    }

    // 4. Render stereo wet output + immutable 5.3 ms snapshot crossfade
    StereoFrame out_curr = _mix_output(o, _phantom_vis);
    if (_xfade_rem > 0) {
        const float t = 1.0f - static_cast<float>(_xfade_rem) * (1.0f / static_cast<float>(kXfadeSamples));
        const float w_new = t * t * (3.0f - 2.0f * t);
        const float w_old = 1.0f - w_new;
        const StereoFrame& old_s = _xfade_buf[_xfade_idx++];
        out_curr.l = out_curr.l * w_new + old_s.l * w_old;
        out_curr.r = out_curr.r * w_new + old_s.r * w_old;
        --_xfade_rem;
    }
    _last_out = out_curr;

    // 5. Compute strictly unitary 4x4 Givens-Hadamard mixing (or 2+2 PhantomBleed ghost tank)
    const BlurMatrix::Coeff kb = BlurMatrix::coeff(blur);
    StereoFrame fb[kNumTankLines];
    if (_phantom_mix <= 0.0f) {
        BlurMatrix::mix4_cs(kb, kb, kb, r[0], r[1], r[2], r[3], fb[0], fb[1], fb[2], fb[3]);
    }
    else {
        // PhantomBleed: Lines 0-1 are foreground (eroding); Lines 2-3 are buried pristine ghost tank
        StereoFrame fg0, fg1, bg2, bg3;
        BlurMatrix::mix2_cs(kb, r[0], r[1], fg0, fg1);
        BlurMatrix::mix2_cs(kb, r[2], r[3], bg2, bg3);
        const float bleed = blur * (0.12f + 0.88f * clamp01(drift_unipolar)) * 0.55f;
        const float keep = std::sqrt(std::fmax(0.0f, 1.0f - bleed * bleed));
        const StereoFrame p0 { fg0.l * keep + bg2.l * bleed, fg0.r * keep + bg2.r * bleed };
        const StereoFrame p1 { fg1.l * keep + bg3.l * bleed, fg1.r * keep + bg3.r * bleed };

        if (_phantom_mix >= 1.0f) {
            fb[0] = p0; fb[1] = p1; fb[2] = bg2; fb[3] = bg3;
        }
        else {
            StereoFrame n0, n1, n2, n3;
            BlurMatrix::mix4_cs(kb, kb, kb, r[0], r[1], r[2], r[3], n0, n1, n2, n3);
            const float m = _phantom_mix;
            const float im = 1.0f - m;
            fb[0] = { n0.l * im + p0.l * m, n0.r * im + p0.r * m };
            fb[1] = { n1.l * im + p1.l * m, n1.r * im + p1.r * m };
            fb[2] = { n2.l * im + bg2.l * m, n2.r * im + bg2.r * m };
            fb[3] = { n3.l * im + bg3.l * m, n3.r * im + bg3.r * m };
        }
    }

    // 6. Per-line in-loop stereo allpass smear (continuous per-pass temporal diffusion, |H| == 1)
    if (!frozen) {
        const float g_loop = 0.12f + 0.46f * blur;
        for (size_t i = 0; i < kNumTankLines; ++i) {
            fb[i].l = _loop_diff[i][0].process(fb[i].l, g_loop);
            fb[i].r = _loop_diff[i][1].process(fb[i].r, g_loop);
        }
    }

    // 7. Advance all 4 tank playheads and write-behind strictly behind next read bracket [next_int, next_int+1]
    const float step = _reverse ? -_speed : _speed;
    const float melt_mag = std::fmax(std::fabs(melt_in.l), std::fabs(melt_in.r));
    const float rec_heal = std::fmax(rec_gate, clamp01(melt_mag * 2.0f));
    const float inv_l0 = _inv_len[0];

    for (size_t i = 0; i < kNumTankLines; ++i) {
        const int32_t size = static_cast<int32_t>(_len[i]);
        int32_t next_int = _pos_int[i];
        float next_frac = _pos_frac[i];
        advance_phase(next_int, next_frac, step, size);

        if (frozen) {
            _pos_int[i] = next_int;
            _pos_frac[i] = next_frac;
            _last_int[i] = next_int;
            _reset_acc(i);
            continue;
        }

        int32_t delta = _reverse ? (_last_int[i] - next_int) : (next_int - _last_int[i]);
        if (delta < 0) delta += size;

        // In PhantomBleed, Lines 2 & 3 stay pristine underground (muted from erosion, receive 35% of live feed)
        const bool erode_line = !(is_phantom && i >= 2);
        const float rate_scale = is_sync ? (static_cast<float>(_len[i]) * inv_l0) : 1.0f;
        const StereoFrame line_feed = (is_phantom && i >= 2)
                                          ? StereoFrame { feed.l * 0.35f, feed.r * 0.35f }
                                          : feed;

        if (_acc_count[i] == 0 && delta == 1) {
            int32_t wr_idx = _reverse ? (_last_int[i] + 1) : _last_int[i];
            if (wr_idx >= size) wr_idx -= size;
            _write_line_frame(i, wr_idx, fb[i], line_feed, fb_gain, erase_mult, rec_heal, rate_scale, erode_line, drive_only);
        }
        else if (delta >= 0 && delta <= kMaxWriteStep) {
            _acc_fb[i].l += fb[i].l;
            _acc_fb[i].r += fb[i].r;
            _acc_feed[i].l += line_feed.l;
            _acc_feed[i].r += line_feed.r;
            _acc_heal[i] += rec_heal;
            _acc_erase[i] += erase_mult;
            ++_acc_count[i];

            if (delta > 0) {
                const float inv_n = (_acc_count[i] == 1) ? 1.0f : (1.0f / static_cast<float>(_acc_count[i]));
                const StereoFrame avg_fb   { _acc_fb[i].l * inv_n, _acc_fb[i].r * inv_n };
                const StereoFrame avg_feed { _acc_feed[i].l * inv_n, _acc_feed[i].r * inv_n };
                const float avg_heal = _acc_heal[i] * inv_n;
                const float avg_er   = _acc_erase[i] * inv_n;

                for (int32_t s = 0; s < delta; ++s) {
                    int32_t k = _reverse ? (_last_int[i] + 1 - s) : (_last_int[i] + s);
                    if (k >= size) k -= size;
                    else if (k < 0) k += size;
                    _write_line_frame(i, k, avg_fb, avg_feed, fb_gain, avg_er, avg_heal, rate_scale, erode_line, drive_only);
                }
                _reset_acc(i);
            }
        }
        else {
            _reset_acc(i);
        }

        _pos_int[i] = next_int;
        _pos_frac[i] = next_frac;
        _last_int[i] = next_int;
    }

    return out_curr;
}

float SmearEngine::norm_phase(const size_t line_idx) const
{
    if (line_idx >= kNumTankLines || _len[line_idx] == 0) return 0.0f;
    return (static_cast<float>(_pos_int[line_idx]) + _pos_frac[line_idx]) * _inv_len[line_idx];
}

float SmearEngine::mean_rms() const
{
    float sum = 0.0f;
    for (float v : _bin_rms) sum += v;
    return sum * (1.0f / static_cast<float>(kRingBins));
}
