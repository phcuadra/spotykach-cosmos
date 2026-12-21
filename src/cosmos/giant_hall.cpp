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

#ifdef __ARM_ARCH
#define HALL_DTCM __attribute__((section(".dtcmram_bss"), aligned(32)))
#else
#define HALL_DTCM
#endif

namespace {
struct HallBlockScratch {
    float dl[96];
    float dr[96];
    float tap_l[4][96];
    float tap_r[4][96];
    float wr_l[4][96];
    float wr_r[4][96];
};
static HallBlockScratch HALL_DTCM s_hall_blk;
} // namespace

void GiantHall::init(const float sample_rate, float* tank_buf)
{
    std::memset(&s_hall_blk, 0, sizeof(s_hall_blk));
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

void GiantHall::process_block(StereoFrame* inout, const float* gates, const size_t count)
{
    if (_raw_buf == nullptr || count == 0) return;

    size_t off = 0;
    while (off < count) {
        const size_t n = (count - off) > 96u ? 96u : (count - off);
        StereoFrame* blk_io = inout + off;
        const float* blk_g  = (gates != nullptr) ? (gates + off) : nullptr;

        float max_send = 1.0f;
        if (blk_g != nullptr) {
            max_send = 0.0f;
            for (size_t k = 0; k < n; ++k) {
                const float g = clamp01(blk_g[k]);
                if (g > max_send) max_send = g;
            }
            if (max_send > 0.0001f) {
                _awake = true;
            }
            else if (!_awake) {
                off += n;
                continue;
            }
        }
        else {
            _awake = true;
        }

        // 1. Scale send input into DTCMRAM
        if (blk_g == nullptr) {
            for (size_t k = 0; k < n; ++k) {
                s_hall_blk.dl[k] = blk_io[k].l;
                s_hall_blk.dr[k] = blk_io[k].r;
            }
        }
        else {
            for (size_t k = 0; k < n; ++k) {
                const float s = clamp01(blk_g[k]);
                s_hall_blk.dl[k] = blk_io[k].l * s;
                s_hall_blk.dr[k] = blk_io[k].r * s;
            }
        }

        // 2. 4-stage stereo allpass input diffusion (stage-by-stage in registers, zero spills!)
        static constexpr float kDiffG[4] = { 0.65f, 0.62f, 0.58f, 0.54f };
        for (size_t s = 0; s < 4; ++s) {
            const float g = kDiffG[s];
            float* const bl = _diff[s][0].buf; const size_t ll = _diff[s][0].len; size_t il = _diff[s][0].idx;
            float* const br = _diff[s][1].buf; const size_t lr = _diff[s][1].len; size_t ir = _diff[s][1].idx;
            for (size_t k = 0; k < n; ++k) {
                const float dl = bl[il]; const float vl = s_hall_blk.dl[k] + g * dl; bl[il] = vl; if (++il >= ll) il = 0;
                s_hall_blk.dl[k] = dl - g * vl;
                const float dr = br[ir]; const float vr = s_hall_blk.dr[k] + g * dr; br[ir] = vr; if (++ir >= lr) ir = 0;
                s_hall_blk.dr[k] = dr - g * vr;
            }
            _diff[s][0].idx = il;
            _diff[s][1].idx = ir;
        }

        // 3. Line-by-line sequential tank reads (tank len >= 2267 >> 96, 100% independent of writes!)
        //    Running (idx, frac) eliminates all per-sample vcvt conversions & 96% of wrap branches!
        const float inv_n = 1.0f / static_cast<float>(n);
        const float damp_c = _damp_coef;
        for (size_t i = 0; i < 4; ++i) {
            const float ph0 = _lfo_phase[i];
            float ph1 = ph0 + _lfo_inc[i] * static_cast<float>(n);
            if (ph1 >= 1.0f) ph1 -= 1.0f;
            _lfo_phase[i] = ph1;

            const float mod0 = 7.0f * (fast_sin_turns(ph0) + 1.0f);
            const float mod1 = 7.0f * (fast_sin_turns(ph1) + 1.0f);
            const float mod_step = (mod1 - mod0) * inv_n;

            for (size_t ch = 0; ch < 2; ++ch) {
                TankLine& tl = _tank[i][ch];
                const float* const buf = tl.buf;
                const size_t blen = tl.buf_len;
                const float  blen_f = tl.buf_len_f;
                const float  base_f = tl.base_len_f;
                float  lp = tl.lp;
                float  dcx = tl.dc_x;
                float  dcy = tl.dc_y;
                float* const dst = (ch == 0) ? s_hall_blk.tap_l[i] : s_hall_blk.tap_r[i];

                const float d0 = base_f + (ch == 0 ? (mod0 + mod_step) : (14.0f - (mod0 + mod_step)));
                float rpos0 = static_cast<float>(tl.wr) - d0;
                if (rpos0 < 0.0f) rpos0 += blen_f;
                if (rpos0 >= blen_f) rpos0 -= blen_f;
                size_t idx = static_cast<size_t>(rpos0);
                float frac = 0.0f;
                if (idx >= blen) {
                    idx = 0;
                }
                else {
                    frac = rpos0 - static_cast<float>(idx);
                    if (frac < 0.0f) frac = 0.0f;
                    else if (frac >= 1.0f) frac = 0.0f;
                }
                const float df = (ch == 0) ? -mod_step : mod_step; // |df| < 0.005 -> crosses integer at most once per 96 samples

                if (idx >= 1u && (idx + n + 2u) < blen) {
                    // ~96% no-wrap fast path: zero vcvt, zero blen wrap branches!
                    for (size_t k = 0; k < n; ++k) {
                        const float a = buf[idx];
                        const float y = a + frac * (buf[idx + 1] - a);
                        lp += damp_c * (y - lp);
                        const float dco = lp - dcx + 0.997f * dcy;
                        dcx = lp;
                        dcy = dco;
                        dst[k] = dco;
                        ++idx;
                        frac += df;
                        if (frac >= 1.0f) { frac -= 1.0f; ++idx; }
                        else if (frac < 0.0f) { frac += 1.0f; --idx; }
                    }
                }
                else {
                    for (size_t k = 0; k < n; ++k) {
                        const size_t i1 = (idx + 1 >= blen) ? 0 : (idx + 1);
                        const float a = buf[idx];
                        const float y = a + frac * (buf[i1] - a);
                        lp += damp_c * (y - lp);
                        const float dco = lp - dcx + 0.997f * dcy;
                        dcx = lp;
                        dcy = dco;
                        dst[k] = dco;
                        if (++idx >= blen) idx = 0;
                        frac += df;
                        if (frac >= 1.0f) {
                            frac -= 1.0f;
                            if (++idx >= blen) idx = 0;
                        }
                        else if (frac < 0.0f) {
                            frac += 1.0f;
                            idx = (idx == 0) ? (blen - 1) : (idx - 1);
                        }
                    }
                }
                tl.lp = lp;
                tl.dc_x = dcx;
                tl.dc_y = dcy;
            }
        }

        // 4. Normalized 4x4 Hadamard feedback mixing + dry/wet stereo blend (100% in DTCMRAM!)
        const float fb = _fb_gain;
        const float wet_amt = _mix_norm;
        float dry_dip = _dry_dip;
        float tail_env = _tail_env;

        if (blk_g == nullptr && dry_dip >= 0.9999f) {
            // Steady-state ON fast path (constant gate=1, settled dry_dip=1)
            const float dry_amt = 1.0f - 0.5f * wet_amt;
            float max_mag = 0.0f;
            for (size_t k = 0; k < n; ++k) {
                const float tl0 = s_hall_blk.tap_l[0][k], tl1 = s_hall_blk.tap_l[1][k];
                const float tl2 = s_hall_blk.tap_l[2][k], tl3 = s_hall_blk.tap_l[3][k];
                const float al = tl0 + tl1, bl_ = tl0 - tl1, cl = tl2 + tl3, dl_ = tl2 - tl3;
                const float ml0 = 0.5f * (al + cl), ml1 = 0.5f * (bl_ + dl_);
                const float ml2 = 0.5f * (al - cl), ml3 = 0.5f * (bl_ - dl_);

                const float tr0 = s_hall_blk.tap_r[0][k], tr1 = s_hall_blk.tap_r[1][k];
                const float tr2 = s_hall_blk.tap_r[2][k], tr3 = s_hall_blk.tap_r[3][k];
                const float ar = tr0 + tr1, br_ = tr0 - tr1, cr = tr2 + tr3, dr_ = tr2 - tr3;
                const float mr0 = 0.5f * (ar + cr), mr1 = 0.5f * (br_ + dr_);
                const float mr2 = 0.5f * (ar - cr), mr3 = 0.5f * (br_ - dr_);

                const float il = s_hall_blk.dl[k] * 0.35f;
                const float ir = s_hall_blk.dr[k] * 0.35f;
                s_hall_blk.wr_l[0][k] = soft_sat(ml0 * fb + il);
                s_hall_blk.wr_l[1][k] = soft_sat(ml1 * fb - ir);
                s_hall_blk.wr_l[2][k] = soft_sat(ml2 * fb + il);
                s_hall_blk.wr_l[3][k] = soft_sat(ml3 * fb + ir);
                s_hall_blk.wr_r[0][k] = soft_sat(mr0 * fb + ir);
                s_hall_blk.wr_r[1][k] = soft_sat(mr1 * fb + il);
                s_hall_blk.wr_r[2][k] = soft_sat(mr2 * fb - ir);
                s_hall_blk.wr_r[3][k] = soft_sat(mr3 * fb + il);

                const float wet_l = 0.5f * (tl0 + tl1 - tl2 + tl3);
                const float wet_r = 0.5f * (tr0 - tr1 + tr2 + tr3);
                const float mag = std::fabs(wet_l) + std::fabs(wet_r) + std::fabs(blk_io[k].l) + std::fabs(blk_io[k].r);
                if (mag > max_mag) max_mag = mag;

                blk_io[k].l = blk_io[k].l * dry_amt + wet_l * wet_amt;
                blk_io[k].r = blk_io[k].r * dry_amt + wet_r * wet_amt;
            }
            const float dec = (n == 96u) ? 0.99044f : (1.0f - 0.0001f * static_cast<float>(n));
            tail_env = (max_mag > tail_env) ? max_mag : (tail_env * dec + max_mag * (1.0f - dec));
        }
        else if (max_send <= 0.0001f) {
            // Tail-only decay fast path (Flux off or switched to Filter/BbdChorus while GiantHall rings out)
            const float dip_dec = (n == 96u) ? 0.92605f : std::pow(0.9992f, static_cast<float>(n));
            const float dip_end = dry_dip * dip_dec;
            const float dip_step = (n > 1u) ? ((dip_end - dry_dip) / static_cast<float>(n - 1u)) : 0.0f;
            float cur_dip = dry_dip;
            float max_mag = 0.0f;
            for (size_t k = 0; k < n; ++k) {
                const float tl0 = s_hall_blk.tap_l[0][k], tl1 = s_hall_blk.tap_l[1][k];
                const float tl2 = s_hall_blk.tap_l[2][k], tl3 = s_hall_blk.tap_l[3][k];
                const float al = tl0 + tl1, bl_ = tl0 - tl1, cl = tl2 + tl3, dl_ = tl2 - tl3;
                const float ml0 = 0.5f * (al + cl), ml1 = 0.5f * (bl_ + dl_);
                const float ml2 = 0.5f * (al - cl), ml3 = 0.5f * (bl_ - dl_);

                const float tr0 = s_hall_blk.tap_r[0][k], tr1 = s_hall_blk.tap_r[1][k];
                const float tr2 = s_hall_blk.tap_r[2][k], tr3 = s_hall_blk.tap_r[3][k];
                const float ar = tr0 + tr1, br_ = tr0 - tr1, cr = tr2 + tr3, dr_ = tr2 - tr3;
                const float mr0 = 0.5f * (ar + cr), mr1 = 0.5f * (br_ + dr_);
                const float mr2 = 0.5f * (ar - cr), mr3 = 0.5f * (br_ - dr_);

                const float il = s_hall_blk.dl[k] * 0.35f;
                const float ir = s_hall_blk.dr[k] * 0.35f;
                s_hall_blk.wr_l[0][k] = soft_sat(ml0 * fb + il);
                s_hall_blk.wr_l[1][k] = soft_sat(ml1 * fb - ir);
                s_hall_blk.wr_l[2][k] = soft_sat(ml2 * fb + il);
                s_hall_blk.wr_l[3][k] = soft_sat(ml3 * fb + ir);
                s_hall_blk.wr_r[0][k] = soft_sat(mr0 * fb + ir);
                s_hall_blk.wr_r[1][k] = soft_sat(mr1 * fb + il);
                s_hall_blk.wr_r[2][k] = soft_sat(mr2 * fb - ir);
                s_hall_blk.wr_r[3][k] = soft_sat(mr3 * fb + il);

                const float wet_l = 0.5f * (tl0 + tl1 - tl2 + tl3);
                const float wet_r = 0.5f * (tr0 - tr1 + tr2 + tr3);
                const float mag = std::fabs(wet_l) + std::fabs(wet_r);
                if (mag > max_mag) max_mag = mag;

                const float dry_amt = 1.0f - 0.5f * wet_amt * cur_dip;
                cur_dip += dip_step;
                blk_io[k].l = blk_io[k].l * dry_amt + wet_l * wet_amt;
                blk_io[k].r = blk_io[k].r * dry_amt + wet_r * wet_amt;
            }
            dry_dip = dip_end;
            const float dec = (n == 96u) ? 0.99044f : (1.0f - 0.0001f * static_cast<float>(n));
            tail_env = (max_mag > tail_env) ? max_mag : (tail_env * dec + max_mag * (1.0f - dec));
        }
        else {
            for (size_t k = 0; k < n; ++k) {
                const float tl0 = s_hall_blk.tap_l[0][k], tl1 = s_hall_blk.tap_l[1][k];
                const float tl2 = s_hall_blk.tap_l[2][k], tl3 = s_hall_blk.tap_l[3][k];
                const float al = tl0 + tl1, bl_ = tl0 - tl1, cl = tl2 + tl3, dl_ = tl2 - tl3;
                const float ml0 = 0.5f * (al + cl), ml1 = 0.5f * (bl_ + dl_);
                const float ml2 = 0.5f * (al - cl), ml3 = 0.5f * (bl_ - dl_);

                const float tr0 = s_hall_blk.tap_r[0][k], tr1 = s_hall_blk.tap_r[1][k];
                const float tr2 = s_hall_blk.tap_r[2][k], tr3 = s_hall_blk.tap_r[3][k];
                const float ar = tr0 + tr1, br_ = tr0 - tr1, cr = tr2 + tr3, dr_ = tr2 - tr3;
                const float mr0 = 0.5f * (ar + cr), mr1 = 0.5f * (br_ + dr_);
                const float mr2 = 0.5f * (ar - cr), mr3 = 0.5f * (br_ - dr_);

                const float il = s_hall_blk.dl[k] * 0.35f;
                const float ir = s_hall_blk.dr[k] * 0.35f;
                s_hall_blk.wr_l[0][k] = soft_sat(ml0 * fb + il);
                s_hall_blk.wr_l[1][k] = soft_sat(ml1 * fb - ir);
                s_hall_blk.wr_l[2][k] = soft_sat(ml2 * fb + il);
                s_hall_blk.wr_l[3][k] = soft_sat(ml3 * fb + ir);
                s_hall_blk.wr_r[0][k] = soft_sat(mr0 * fb + ir);
                s_hall_blk.wr_r[1][k] = soft_sat(mr1 * fb + il);
                s_hall_blk.wr_r[2][k] = soft_sat(mr2 * fb - ir);
                s_hall_blk.wr_r[3][k] = soft_sat(mr3 * fb + il);

                const float wet_l = 0.5f * (tl0 + tl1 - tl2 + tl3);
                const float wet_r = 0.5f * (tr0 - tr1 + tr2 + tr3);

                const float send = (blk_g != nullptr) ? clamp01(blk_g[k]) : 1.0f;
                const float target_dip = (send > 0.0001f) ? 1.0f : 0.0f;
                dry_dip += 0.0008f * (target_dip - dry_dip);

                const float mag = std::fabs(wet_l) + std::fabs(wet_r) + std::fabs(blk_io[k].l * send) + std::fabs(blk_io[k].r * send);
                tail_env = (mag > tail_env) ? mag : (tail_env * 0.9999f + mag * 0.0001f);

                const float dry_amt = 1.0f - 0.5f * wet_amt * dry_dip;
                blk_io[k].l = blk_io[k].l * dry_amt + wet_l * wet_amt;
                blk_io[k].r = blk_io[k].r * dry_amt + wet_r * wet_amt;
            }
        }
        _dry_dip = dry_dip;
        _tail_env = tail_env;
        if (max_send <= 0.0001f && _tail_env < 1.0e-5f && _dry_dip < 1.0e-4f) {
            _dry_dip = 0.0f;
            _awake = false;
        }

        // 5. Line-by-line sequential tank writes (contiguous RAM_D2CACHE bursts!)
        for (size_t i = 0; i < 4; ++i) {
            for (size_t ch = 0; ch < 2; ++ch) {
                TankLine& tl = _tank[i][ch];
                float* const buf = tl.buf;
                const size_t blen = tl.buf_len;
                size_t wr = tl.wr;
                const float* const src = (ch == 0) ? s_hall_blk.wr_l[i] : s_hall_blk.wr_r[i];
                const size_t rem = blen - wr;
                if (rem >= n) {
                    std::memcpy(buf + wr, src, n * sizeof(float));
                    wr += n;
                    if (wr >= blen) wr = 0;
                }
                else {
                    std::memcpy(buf + wr, src, rem * sizeof(float));
                    std::memcpy(buf, src + rem, (n - rem) * sizeof(float));
                    wr = n - rem;
                }
                tl.wr = wr;
            }
        }

        off += n;
    }
}
