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
    // Division-free C1 quadratic BBD saturation: identity in [-0.6, 0.6], slope 1 -> 0 across [0.6, 1.7] -> ceiling 1.15
    const float ax = std::fabs(x);
    if (ax <= 0.6f) return x;
    const float ex = ax - 0.6f;
    const float y = (ex >= 1.1f) ? 1.15f : (0.6f + ex * (1.0f - (0.5f / 1.1f) * ex));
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

void BbdChorus::process_block(const StereoFrame* src, StereoFrame* dst, const size_t n)
{
    if (n == 0u) return;

    static constexpr float kParamSlew = 0.0035f;
    static constexpr float kMaxSrScale = static_cast<float>(kBufLen - 4) / 576.0f;
    const float nf = static_cast<float>(n);
    const float inv_nm1 = (n > 1u) ? (1.0f / static_cast<float>(n - 1u)) : 0.0f;

    // Block-rate depth & mix exponential slew endpoints (exact 1-pole step across n samples)
    const float blk_alpha = (n == 96u) ? 0.285799f : (1.0f - std::pow(1.0f - kParamSlew, nf));
    const float depth0 = _depth_smooth + kParamSlew * (_depth_target - _depth_smooth);
    const float depth1 = _depth_smooth + blk_alpha * (_depth_target - _depth_smooth);
    _depth_smooth = depth1;

    const float mix0 = _mix_smooth + kParamSlew * (_mix_target - _mix_smooth);
    const float mix1 = _mix_smooth + blk_alpha * (_mix_target - _mix_smooth);
    _mix_smooth = mix1;
    const float dmix = (mix1 - mix0) * inv_nm1;

    // Evaluate LFO endpoints ONCE per block (LFO <= 4.5 Hz moves < 0.009 turns in 2 ms -> linear chord < 1e-5 error!)
    const float inc1 = _lfo_inc;
    const float inc2 = _lfo_inc * 0.731f;
    float p1_first = _lfo1_phase + inc1;        if (p1_first >= 1.0f) p1_first -= 1.0f;
    float p2_first = _lfo2_phase + inc2;        if (p2_first >= 1.0f) p2_first -= 1.0f;
    float p1_end   = _lfo1_phase + inc1 * nf;   if (p1_end >= 1.0f) p1_end -= static_cast<float>(static_cast<int32_t>(p1_end));
    float p2_end   = _lfo2_phase + inc2 * nf;   if (p2_end >= 1.0f) p2_end -= static_cast<float>(static_cast<int32_t>(p2_end));
    _lfo1_phase = p1_end;
    _lfo2_phase = p2_end;

    const float sr_scale = std::fmin(_sample_rate * (1.0f / 48000.0f), kMaxSrScale);
    const float center = 326.0f * sr_scale;
    const float swing0 = (24.0f + 226.0f * depth0) * sr_scale;
    const float swing1 = (24.0f + 226.0f * depth1) * sr_scale;
    const float max_d  = static_cast<float>(kBufLen - 4);

    const float s1_0 = lfo_sine(p1_first), s2_0 = lfo_sine(p2_first), s2q_0 = lfo_sine(p2_first + 0.25f);
    const float s1_1 = lfo_sine(p1_end),   s2_1 = lfo_sine(p2_end),   s2q_1 = lfo_sine(p2_end + 0.25f);

    const float dl0 = std::clamp(center + swing0 * ( 0.72f * s1_0 + 0.28f * s2_0),  8.0f, max_d);
    const float dr0 = std::clamp(center + swing0 * (-0.72f * s1_0 + 0.28f * s2q_0), 8.0f, max_d);
    const float dl1 = std::clamp(center + swing1 * ( 0.72f * s1_1 + 0.28f * s2_1),  8.0f, max_d);
    const float dr1 = std::clamp(center + swing1 * (-0.72f * s1_1 + 0.28f * s2q_1), 8.0f, max_d);

    const float ddl = (dl1 - dl0) * inv_nm1;
    const float ddr = (dr1 - dr0) * inv_nm1;

    size_t di_l = static_cast<size_t>(dl0);
    float  fr_l = dl0 - static_cast<float>(di_l);
    size_t di_r = static_cast<size_t>(dr0);
    float  fr_r = dr0 - static_cast<float>(di_r);

    StereoFrame* const buf = _buf;
    size_t wr = _wr;
    float lp_l = _lp_l, lp_r = _lp_r;
    float fb_l = _fb_l, fb_r = _fb_r;
    float in_env = _in_env;
    const float wake_step = (in_env < 1.0f) ? (1.0f / (0.004f * _sample_rate)) : 0.0f;
    const float lp_a = _lp_alpha;
    const float fb_g = _fb_gain;
    float mix_w = mix0;

    for (size_t k = 0; k < n; ++k) {
        const float x_l = src[k].l;
        const float x_r = src[k].r;

        if (wake_step > 0.0f && in_env < 1.0f) {
            in_env = std::fmin(1.0f, in_env + wake_step);
        }

        buf[wr] = {
            bbd_soft_clip((x_l + fb_r * fb_g) * in_env),
            bbd_soft_clip((x_r + fb_l * fb_g) * in_env)
        };

        const size_t i0l = (wr - di_l) & kBufMask;
        const size_t i1l = (i0l - 1u) & kBufMask;
        const float raw_l = buf[i0l].l + fr_l * (buf[i1l].l - buf[i0l].l);

        const size_t i0r = (wr - di_r) & kBufMask;
        const size_t i1r = (i0r - 1u) & kBufMask;
        const float raw_r = buf[i0r].r + fr_r * (buf[i1r].r - buf[i0r].r);

        lp_l += lp_a * (raw_l - lp_l);
        lp_r += lp_a * (raw_r - lp_r);
        fb_l = lp_l;
        fb_r = lp_r;

        wr = (wr + 1u) & kBufMask;

        fr_l += ddl;
        if (fr_l >= 1.0f) { fr_l -= 1.0f; ++di_l; }
        else if (fr_l < 0.0f) { fr_l += 1.0f; --di_l; }

        fr_r += ddr;
        if (fr_r >= 1.0f) { fr_r -= 1.0f; ++di_r; }
        else if (fr_r < 0.0f) { fr_r += 1.0f; --di_r; }

        const float d = 1.0f - mix_w;
        dst[k] = {
            bbd_soft_clip(x_l * d + lp_l * mix_w),
            bbd_soft_clip(x_r * d + lp_r * mix_w)
        };
        mix_w += dmix;
    }

    _wr = wr;
    _lp_l = lp_l; _lp_r = lp_r;
    _fb_l = fb_l; _fb_r = fb_r;
    _in_env = in_env;
}
