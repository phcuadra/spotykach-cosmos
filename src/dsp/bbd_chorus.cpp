#include "bbd_chorus.h"
#include "cosmos/fast_math.h"
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace spotykach;

namespace {

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

inline float bbd_soft_clip(const float x)
{
    // Warm odd-symmetric rational saturation (linear inside [-0.6, 0.6], gentle BBD headroom limit)
    const float ax = std::fabs(x);
    if (ax <= 0.6f) return x;
    const float ex = ax - 0.6f;
    const float y = 0.6f + 0.55f * (ex / (0.55f + ex));
    return x < 0.0f ? -y : y;
}

inline float lfo_sine(const float phase01)
{
    // Exact-period smooth sine approximation on phase in [0, 1) using fast quarter-turn helper
    const float p = phase01 - std::floor(phase01);
    float s = 0.0f, c = 1.0f;
    if (p < 0.25f) {
        fast_sincos_qturn(p * 4.0f, s, c);
        return s;
    }
    if (p < 0.50f) {
        fast_sincos_qturn((0.50f - p) * 4.0f, s, c);
        return s;
    }
    if (p < 0.75f) {
        fast_sincos_qturn((p - 0.50f) * 4.0f, s, c);
        return -s;
    }
    fast_sincos_qturn((1.0f - p) * 4.0f, s, c);
    return -s;
}

} // namespace

BbdChorus::BbdChorus():
_sample_rate  { 48000.0f },
_rate_norm    { 0.35f },
_depth_norm   { 0.55f },
_mix_norm     { 0.55f },
_lfo_inc      { 0.38f / 48000.0f },
_depth_target { 0.55f },
_depth_smooth { 0.55f },
_mix_target   { 0.55f },
_mix_smooth   { 0.55f },
_lp_alpha     { 0.55f },
_fb_gain      { 0.14f },
_lfo1_phase   { 0.0f },
_lfo2_phase   { 0.25f },
_lp_l         { 0.0f },
_lp_r         { 0.0f },
_fb_l         { 0.0f },
_fb_r         { 0.0f },
_in_env       { 0.0f },
_wr           { 0 },
_buf          {}
{}

void BbdChorus::init(const float sample_rate)
{
    _sample_rate = sample_rate > 1000.0f ? sample_rate : 48000.0f;
    reset();
    set_params(_rate_norm, _depth_norm, _mix_norm);
    _depth_smooth = _depth_target;
    _mix_smooth = _mix_target;
}

void BbdChorus::reset()
{
    std::memset(_buf, 0, sizeof(_buf));
    _lp_l = _lp_r = 0.0f;
    _fb_l = _fb_r = 0.0f;
    _in_env = 0.0f;
    _wr = 0;
}

void BbdChorus::set_params(const float rate_norm, const float depth_norm, const float mix_norm)
{
    _rate_norm  = clamp01(rate_norm);
    _depth_norm = clamp01(depth_norm);
    _mix_norm   = clamp01(mix_norm);

    // Exponential rate: 0.10 Hz (slow syrupy drift) .. 4.50 Hz (lush rotary vibrato)
    const float hz = 0.10f * std::pow(45.0f, _rate_norm);
    _lfo_inc = hz / _sample_rate;
    _depth_target = _depth_norm;
    _mix_target = _mix_norm;

    // Warm BBD anti-aliasing LPF: ~11 kHz at low depth -> ~4.8 kHz at max depth
    const float lp_hz = 11000.0f - 6200.0f * _depth_norm;
    const float w = 6.2831853f * lp_hz / _sample_rate;
    _lp_alpha = std::clamp(w / (1.0f + w), 0.15f, 0.85f);

    // Subtle BBD feedback shimmer (strictly <= 0.28 for warm ensemble resonance without ringing)
    _fb_gain = 0.28f * _depth_norm;
}

void BbdChorus::process(float& inout_l, float& inout_r)
{
    // Smooth depth & mix (~6 ms 1-pole slew @ 48 kHz)
    static constexpr float kParamSlew = 0.0035f;
    _depth_smooth += kParamSlew * (_depth_target - _depth_smooth);
    _mix_smooth   += kParamSlew * (_mix_target - _mix_smooth);

    // Advance primary & secondary (0.73x irrational-ratio) LFOs
    _lfo1_phase += _lfo_inc;
    if (_lfo1_phase >= 1.0f) _lfo1_phase -= 1.0f;
    _lfo2_phase += _lfo_inc * 0.731f;
    if (_lfo2_phase >= 1.0f) _lfo2_phase -= 1.0f;

    const float s1 = lfo_sine(_lfo1_phase);
    const float s2 = lfo_sine(_lfo2_phase);

    // Anti-phase stereo primary LFO + quadrature ensemble blend
    const float mod_l = 0.72f * s1 + 0.28f * s2;
    const float mod_r = -0.72f * s1 + 0.28f * lfo_sine(_lfo2_phase + 0.25f);

    // Delay center ~6.8 ms (326 samples @ 48k), swing 0.5 ms .. 5.2 ms (24 .. 250 samples)
    // Cap scale against kBufLen so sinusoidal LFO excursions never flat-top at high sample rates (>= 96 kHz)
    static constexpr float kMaxSrScale = static_cast<float>(kBufLen - 4) / 576.0f;
    const float sr_scale = std::fmin(_sample_rate * (1.0f / 48000.0f), kMaxSrScale);
    const float center = 326.0f * sr_scale;
    const float swing  = (24.0f + 226.0f * _depth_smooth) * sr_scale;

    const float d_l = std::clamp(center + swing * mod_l, 8.0f, static_cast<float>(kBufLen - 4));
    const float d_r = std::clamp(center + swing * mod_r, 8.0f, static_cast<float>(kBufLen - 4));

    // Smooth 4 ms input ramp after reset() prevents step-edge clicks when read tap crosses _buf[0]
    if (_in_env < 1.0f) {
        const float wake_step = 1.0f / (0.004f * _sample_rate);
        _in_env = std::fmin(1.0f, _in_env + wake_step);
    }

    // Write warm BBD input + gentle cross-feedback (adds analog stereo bloom)
    const float in_l = bbd_soft_clip((inout_l + _fb_r * _fb_gain) * _in_env);
    const float in_r = bbd_soft_clip((inout_r + _fb_l * _fb_gain) * _in_env);
    _buf[_wr] = { in_l, in_r };

    // Linearly interpolated fractional reads for L and R
    auto read_ch = [&](const float delay, const bool right) -> float {
        const size_t di = static_cast<size_t>(delay);
        const float frac = delay - static_cast<float>(di);
        const size_t i0 = (_wr - di) & kBufMask;
        const size_t i1 = (i0 - 1) & kBufMask;
        const float a = right ? _buf[i0].r : _buf[i0].l;
        const float b = right ? _buf[i1].r : _buf[i1].l;
        return a + frac * (b - a);
    };

    const float raw_l = read_ch(d_l, false);
    const float raw_r = read_ch(d_r, true);

    // BBD anti-aliasing 1-pole warmth filter
    _lp_l += _lp_alpha * (raw_l - _lp_l);
    _lp_r += _lp_alpha * (raw_r - _lp_r);
    _fb_l = _lp_l;
    _fb_r = _lp_r;

    _wr = (_wr + 1) & kBufMask;

    // Smooth dry/wet blend (0.5 = classic chorus, 1.0 = pure BBD vibrato)
    const float w = _mix_smooth;
    const float d = 1.0f - w;
    inout_l = bbd_soft_clip(inout_l * d + _lp_l * w);
    inout_r = bbd_soft_clip(inout_r * d + _lp_r * w);
}
