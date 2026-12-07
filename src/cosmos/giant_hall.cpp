#include "giant_hall.h"
#include "fast_math.h"
#include <cmath>
#include <cstring>

using namespace spotykach;

constexpr size_t GiantHall::kDiffLen[4][2];
constexpr size_t GiantHall::kTankLen[4];

namespace {
inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float soft_sat(float x)
{
    if (x > 1.5f) x = 1.5f;
    else if (x < -1.5f) x = -1.5f;
    return x * (1.0f - 0.066f * x * x);
}
static constexpr float kLfoHz[4] = { 0.13f, 0.19f, 0.23f, 0.31f };
}

GiantHall::GiantHall():
_sample_rate { 48000.0f },
_decay_norm  { 0.65f },
_damp_norm   { 0.45f },
_mix_norm    { 0.45f },
_fb_gain     { 0.88f },
_damp_coef   { 0.40f },
_lfo_phase   { 0.0f, 0.27f, 0.59f, 0.83f },
_lfo_inc     { kLfoHz[0] / 48000.0f, kLfoHz[1] / 48000.0f, kLfoHz[2] / 48000.0f, kLfoHz[3] / 48000.0f },
_tail_env    { 0.0f },
_dry_dip     { 0.0f },
_awake       { false },
_raw_buf     { nullptr }
{}

void GiantHall::init(const float sample_rate, float* tank_buf)
{
    _sample_rate = sample_rate > 1000.0f ? sample_rate : 48000.0f;
    const float inv_sr = 1.0f / _sample_rate;
    for (size_t i = 0; i < 4; ++i) {
        _lfo_inc[i] = kLfoHz[i] * inv_sr;
    }
    _raw_buf = tank_buf;

    // Place 4-stage stereo input diffusers in internal SRAM
    float* dptr = _diff_sram;
    for (size_t s = 0; s < 4; ++s) {
        for (size_t ch = 0; ch < 2; ++ch) {
            _diff[s][ch].buf = dptr;
            _diff[s][ch].len = kDiffLen[s][ch];
            _diff[s][ch].idx = 0;
            dptr += kDiffLen[s][ch];
        }
    }

    // Place 4-line stereo FDN tank in on-chip RAM_D2CACHE (zero external SDRAM traffic)
    float* tptr = tank_buf;
    for (size_t i = 0; i < 4; ++i) {
        const size_t blen = kTankLen[i] + kTankModPad;
        for (size_t ch = 0; ch < 2; ++ch) {
            _tank[i][ch].buf = tptr;
            _tank[i][ch].base_len_f = static_cast<float>(kTankLen[i]);
            _tank[i][ch].buf_len_f = static_cast<float>(blen);
            _tank[i][ch].buf_len = blen;
            _tank[i][ch].wr = 0;
            _tank[i][ch].lp = 0.0f;
            _tank[i][ch].dc_x = 0.0f;
            _tank[i][ch].dc_y = 0.0f;
            tptr += blen;
        }
    }

    clear();
    _apply();
}

void GiantHall::clear()
{
    std::memset(_diff_sram, 0, sizeof(_diff_sram));
    if (_raw_buf != nullptr) {
        std::memset(_raw_buf, 0, kTankTotalFloats * sizeof(float));
    }
    for (size_t i = 0; i < 4; ++i) {
        for (size_t ch = 0; ch < 2; ++ch) {
            _tank[i][ch].lp = 0.0f;
            _tank[i][ch].dc_x = 0.0f;
            _tank[i][ch].dc_y = 0.0f;
        }
    }
    _tail_env = 0.0f;
    _dry_dip = 0.0f;
    _awake = false;
}

void GiantHall::set_decay(const float norm)
{
    _decay_norm = clamp01(norm);
    _apply();
}

void GiantHall::set_damping(const float norm)
{
    _damp_norm = clamp01(norm);
    _apply();
}

void GiantHall::set_mix(const float norm)
{
    _mix_norm = clamp01(norm);
}

void GiantHall::_apply()
{
    // Musical decay curve calibrated for 47-94 ms dense tank: 0.52 (room) -> 0.980 (vast shimmering hall)
    const float shaped = 1.0f - (1.0f - _decay_norm) * (1.0f - _decay_norm);
    _fb_gain = 0.52f + 0.460f * shaped;

    // 1-pole HF damping inside tank: 0.90 (bright) down to 0.08 (velvet dark)
    const float inv = 1.0f - _damp_norm;
    _damp_coef = 0.08f + 0.82f * (inv * inv);
}

void GiantHall::process(StereoFrame& inout, const float gate)
{
    if (_raw_buf == nullptr) return;

    const float send = clamp01(gate);
    if (send > 0.0001f) {
        _awake = true;
    }
    else if (!_awake) {
        return;
    }

    const float in_l = inout.l * send;
    const float in_r = inout.r * send;

    // 1. 4-stage stereo allpass input diffusion (dense smear prevents discrete delay-tap echoes)
    static constexpr float kDiffG[4] = { 0.65f, 0.62f, 0.58f, 0.54f };
    float dl = in_l;
    float dr = in_r;
    for (size_t s = 0; s < 4; ++s) {
        dl = _diff[s][0].process(dl, kDiffG[s]);
        dr = _diff[s][1].process(dr, kDiffG[s]);
    }

    // 2. Read 4 modulated stereo FDN tank lines (fast polynomial LFO, zero udiv/floorf)
    float tap_l[4];
    float tap_r[4];

    for (size_t i = 0; i < 4; ++i) {
        float ph = _lfo_phase[i] + _lfo_inc[i];
        if (ph >= 1.0f) ph -= 1.0f;
        _lfo_phase[i] = ph;
        const float mod = 7.0f * (fast_sin_turns(ph) + 1.0f);

        for (size_t ch = 0; ch < 2; ++ch) {
            TankLine& tl = _tank[i][ch];
            const float delay = tl.base_len_f + (ch == 0 ? mod : (14.0f - mod));
            float rpos = static_cast<float>(tl.wr) - delay;
            if (rpos < 0.0f) rpos += tl.buf_len_f;
            if (rpos >= tl.buf_len_f) rpos -= tl.buf_len_f;
            size_t i0 = static_cast<size_t>(rpos);
            float frac = 0.0f;
            if (i0 >= tl.buf_len) {
                i0 = 0;
            }
            else {
                frac = rpos - static_cast<float>(i0);
                if (frac < 0.0f) frac = 0.0f;
                else if (frac > 1.0f) frac = 1.0f;
            }
            const size_t i1 = (i0 + 1 >= tl.buf_len) ? 0 : (i0 + 1);
            const float a = tl.buf[i0];
            const float y = a + frac * (tl.buf[i1] - a);

            // Gentle HF damping + DC blocker inside tank
            tl.lp += _damp_coef * (y - tl.lp);
            const float dc_out = tl.lp - tl.dc_x + 0.997f * tl.dc_y;
            tl.dc_x = tl.lp;
            tl.dc_y = dc_out;
            if (ch == 0) tap_l[i] = dc_out;
            else         tap_r[i] = dc_out;
        }
    }

    // 3. Normalized 4x4 Hadamard feedback mixing (energy-preserving: factor 0.5)
    auto hadamard4 = [](const float x[4], float y[4]) {
        const float a = x[0] + x[1];
        const float b = x[0] - x[1];
        const float c = x[2] + x[3];
        const float d = x[2] - x[3];
        y[0] = 0.5f * (a + c);
        y[1] = 0.5f * (b + d);
        y[2] = 0.5f * (a - c);
        y[3] = 0.5f * (b - d);
    };

    float mix_l[4], mix_r[4];
    hadamard4(tap_l, mix_l);
    hadamard4(tap_r, mix_r);

    // 4. Write diffused input + Hadamard feedback back into tank lines (zero-div cubic soft_sat)
    const float inj_l[4] = { dl, -dr,  dl,  dr };
    const float inj_r[4] = { dr,  dl, -dr,  dl };
    for (size_t i = 0; i < 4; ++i) {
        TankLine& tl_l = _tank[i][0];
        TankLine& tl_r = _tank[i][1];
        tl_l.buf[tl_l.wr] = soft_sat(mix_l[i] * _fb_gain + inj_l[i] * 0.35f);
        tl_r.buf[tl_r.wr] = soft_sat(mix_r[i] * _fb_gain + inj_r[i] * 0.35f);
        if (++tl_l.wr >= tl_l.buf_len) tl_l.wr = 0;
        if (++tl_r.wr >= tl_r.buf_len) tl_r.wr = 0;
    }

    // 5. Sum tank taps to stereo wet and blend cleanly with click-free smoothed dry_amt
    const float wet_l = 0.5f * (tap_l[0] + tap_l[1] - tap_l[2] + tap_l[3]);
    const float wet_r = 0.5f * (tap_r[0] - tap_r[1] + tap_r[2] + tap_r[3]);

    // Smooth dry attenuation over ~25 ms so waking/sleeping Flux never produces a 1-sample step click
    const float target_dip = (send > 0.0001f) ? 1.0f : 0.0f;
    _dry_dip += 0.0008f * (target_dip - _dry_dip);

    // Track tail energy so GiantHall sleeps cleanly once fully decayed after Flux release
    const float mag = std::fabs(wet_l) + std::fabs(wet_r) + std::fabs(in_l) + std::fabs(in_r);
    _tail_env = (mag > _tail_env) ? mag : (_tail_env * 0.9999f + mag * 0.0001f);
    if (send <= 0.0001f && _tail_env < 1.0e-5f && _dry_dip < 1.0e-4f) {
        _dry_dip = 0.0f;
        _awake = false;
    }

    const float wet_amt = _mix_norm;
    const float dry_amt = 1.0f - 0.5f * wet_amt * _dry_dip;
    inout.l = inout.l * dry_amt + wet_l * wet_amt;
    inout.r = inout.r * dry_amt + wet_r * wet_amt;
}
