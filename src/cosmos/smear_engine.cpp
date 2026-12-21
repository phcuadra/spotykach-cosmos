#include "smear_engine.h"
#include "fast_math.h"
#ifdef COSMOS_DIAG
#include "hw/diag.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace spotykach;

namespace {

// Grand prime-second tank lengths (~0.57..1.73 s @ Medium, Size=0.5; up to ~3.95 s @ Long, Size=1.0)
// Distinct coprime bases ensure Deck A & B never phase-lock and never clamp together at max Long+Size.
static constexpr size_t kBaseTankLen[kDecksCount][SmearEngine::kNumTankLines] = {
    { 34613, 52127, 76603,  98779 }, // Deck A
    { 37813, 56921, 82939, 104729 }  // Deck B
};

static constexpr float kScaleMult[3] = { 0.45f, 1.00f, 1.45f }; // Short / Medium / Long
static constexpr float kModRatios[SmearEngine::kNumTankLines] = { 1.00f, 1.19f, 0.83f, 1.37f };

// Incommensurate golden/silver-ratio secondary tap fractions (never align rhythmically with primary taps)
static constexpr float kTap2Frac[SmearEngine::kNumTankLines]  = { 0.381966f, 0.618034f, 0.292893f, 0.707107f };
// Staggered bloom entry thresholds so the 4 secondary taps progressively wake up one after another
static constexpr float kTap2Start[SmearEngine::kNumTankLines] = { 0.05f, 0.20f, 0.40f, 0.55f };
static constexpr float kTap2InvWidth = 1.0f / 0.45f;

static constexpr float kFastModeXfadeStep = 1.0f / (0.004f * kSampleRate); // 4 ms
static constexpr float kModSlew = 0.0010f;  // ~21 ms 1-pole slew @ 48 kHz (zero Glow/Pos MIDI zipper noise)
static constexpr float kHpR = 0.996f;       // ~30 Hz 1-pole DC blocker @ 48 kHz
static constexpr float kSoftKnee = 0.85f;
static constexpr float kSoftSpan = 0.80f;   // Exact C1 quadratic soft ceiling at +/-1.25 (+1.9 dBFS), zero vdiv
static constexpr float kFeedGain = 0.65f;   // Tank injection scale (preserves headroom for multi-layer overdubs)
static constexpr float kOutputMakeup = 1.30f; // Read-only output makeup (+4.6 dB combined vs 0.5x/1.0x)
static constexpr float kSilenceFloor = 1e-12f;
static constexpr float kSignalEps = 0.002f;
static constexpr int32_t kMaxWriteStep = 8;

#ifdef __ARM_ARCH
#define SMEAR_DTCM __attribute__((section(".dtcmram_bss"), aligned(32)))
// Place both decks' allpass delay lines in zero-wait-state 128 KB DTCMRAM (zero L1 D-cache thrashing!)
static float SMEAR_DTCM s_arm_in_diff[kDecksCount][SmearEngine::kInDiffFloats];
static float SMEAR_DTCM s_arm_loop_diff[kDecksCount][SmearEngine::kLoopDiffFloats];
#else
#define SMEAR_DTCM
#endif

// Shared block scratch in zero-wait-state DTCMRAM (~23 KB; Deck A & B run sequentially so zero aliasing)
struct SmearBlockScratch {
    StereoFrame r_blk[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    StereoFrame o_blk[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    StereoFrame o2_blk[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    StereoFrame fb_blk[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    StereoFrame wr_val[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    StereoFrame feed_blk[SmearEngine::kMaxBlockSize];
    int32_t     pos_int_blk[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    int32_t     wr_start[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    int32_t     wr_delta[SmearEngine::kNumTankLines][SmearEngine::kMaxBlockSize];
    float       blur_blk[SmearEngine::kMaxBlockSize];
    float       mod_max_blk[SmearEngine::kMaxBlockSize];
};
static SmearBlockScratch SMEAR_DTCM s_blk;

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// Division-free C1 quadratic soft limiter: identity in [-0.85, 0.85], slope 1 -> 0 across [0.85, 1.65] -> ceiling 1.25
inline float soft_guard(const float x)
{
    const float ax = std::fabs(x);
    if (ax <= kSoftKnee) return x;
    const float ex = ax - kSoftKnee;
    const float y = (ex >= kSoftSpan) ? 1.25f : (kSoftKnee + ex * (1.0f - 0.625f * ex));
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

inline void split_step(const float delta, int32_t& istep, float& fstep)
{
    int32_t is = static_cast<int32_t>(delta);
    float fs = delta - static_cast<float>(is);
    if (fs < 0.0f) {
        fs += 1.0f;
        --is;
    }
    istep = is;
    fstep = fs;
}

inline bool span_no_wrap(const int32_t start, const int32_t istep, const int32_t count, const int32_t sz)
{
    const int32_t min_d = (istep < 0) ? istep : 0;
    const int32_t max_d = (istep + 1 > 0) ? (istep + 1) : 0;
    return (start + count * min_d >= 0) && (start + count * max_d + 1 < sz);
}

inline float tri_unipolar(const float phase01)
{
    // Branchless fast floor (eliminates libm floorf from inner audio loop)
    int32_t fl = static_cast<int32_t>(phase01);
    if (phase01 < static_cast<float>(fl)) --fl;
    const float p = phase01 - static_cast<float>(fl);
    return p < 0.5f ? (p * 2.0f) : (2.0f - p * 2.0f);
}

} // namespace

constexpr size_t SmearEngine::kInDiffLen[SmearEngine::kNumInDiffStages][2];
constexpr size_t SmearEngine::kLoopDiffLen[SmearEngine::kNumTankLines][2];

SmearEngine::SmearEngine():
_ref              { DeckRef::A },
_sample_rate      { kSampleRate },
_inv_sr           { 1.0f / kSampleRate },
_buf              { nullptr, nullptr, nullptr, nullptr },
_len              { kMinTankFrames, kMinTankFrames, kMinTankFrames, kMinTankFrames },
_inv_len          { 1.0f / kMinTankFrames, 1.0f / kMinTankFrames, 1.0f / kMinTankFrames, 1.0f / kMinTankFrames },
_pos_int          { 0, 0, 0, 0 },
_pos_frac         { 0.0f, 0.0f, 0.0f, 0.0f },
_last_int         { 0, 0, 0, 0 },
_tap2_off         { 550, 890, 421, 1018 },
_speed            { 1.0f },
_reverse          { false },
_damping_norm     { 0.70f },
_damp_alpha       { 0.72f },
_phantom_mix      { 0.0f },
_phantom_vis      { 1.0f },
_mod_phase        { 0.0f, 0.25f, 0.50f, 0.75f },
_mod_max_smooth   { 0.0f },
_blur_smooth      { 0.0f },
_last_mod_inc     { 0.0f },
_mod_primed       { false },
_scale_idx        { 1 },
_last_size_val    { 0.5f },
_pending_scale    { 1 },
_pending_size     { 0.5f },
_size_pending     { false },
_bloom_env        { 0.0f },
_in_env_fast      { 0.0f },
_in_env_slow      { 0.0f },
_tank_env         { 0.0f },
_cached_mix_norm  { 0.5f * kOutputMakeup },
_norm_decim       { 0 },
_heal_decim       { 0 },
_cached_blur      { -1.0f },
_cached_kb        { 1.0f, 0.0f },
_damp_lp_l        { 0.0f, 0.0f, 0.0f, 0.0f },
_damp_lp_r        { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_x_l           { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_y_l           { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_x_r           { 0.0f, 0.0f, 0.0f, 0.0f },
_hp_y_r           { 0.0f, 0.0f, 0.0f, 0.0f },
_wear_lp          {},
_acc_fb           {},
_acc_feed         {},
_acc_heal         { 0.0f, 0.0f, 0.0f, 0.0f },
_acc_erase        { 0.0f, 0.0f, 0.0f, 0.0f },
_acc_count        { 0, 0, 0, 0 },
_last_out         { 0.0f, 0.0f },
_xfade_idx        { 0 },
_xfade_rem        { 0 },
_xfade_buf        {},
#ifndef __ARM_ARCH
_in_diff_sram     {},
_loop_diff_sram   {},
#endif
_in_diff_base     { nullptr },
_loop_diff_base   { nullptr },
_rms_decim        { 0, 0, 0, 0 }
{
    _bin_rms.fill(0.0f);
}

void SmearEngine::_clear_in_diff()
{
    if (_in_diff_base != nullptr) {
        std::memset(_in_diff_base, 0, kInDiffFloats * sizeof(float));
    }
    for (size_t s = 0; s < kNumInDiffStages; ++s) {
        _in_diff[s][0].idx = 0;
        _in_diff[s][1].idx = 0;
    }
}

void SmearEngine::_clear_loop_diff()
{
    if (_loop_diff_base != nullptr) {
        std::memset(_loop_diff_base, 0, kLoopDiffFloats * sizeof(float));
    }
    for (size_t i = 0; i < kNumTankLines; ++i) {
        _loop_diff[i][0].idx = 0;
        _loop_diff[i][1].idx = 0;
    }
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
        _wear_lp[i] = { 0.0f, 0.0f };
    }
}

void SmearEngine::init(const DeckRef ref, StereoFrame* tank_buf, const float sample_rate, const uint32_t seed_salt)
{
    std::memset(&s_blk, 0, sizeof(s_blk));
    _ref = ref;
    _sample_rate = sample_rate > 1000.0f ? sample_rate : kSampleRate;
    _inv_sr = 1.0f / _sample_rate;

    if (tank_buf != nullptr) {
        for (size_t i = 0; i < kNumTankLines; ++i) {
            _buf[i] = tank_buf + i * kTankStride;
        }
    }
    else {
        for (size_t i = 0; i < kNumTankLines; ++i) _buf[i] = nullptr;
    }

#ifdef __ARM_ARCH
    const uint8_t d = static_cast<uint8_t>(_ref) < kDecksCount ? static_cast<uint8_t>(_ref) : 0;
    _in_diff_base   = s_arm_in_diff[d];
    _loop_diff_base = s_arm_loop_diff[d];
#else
    _in_diff_base   = _in_diff_sram;
    _loop_diff_base = _loop_diff_sram;
#endif

    // Wire 2-stage stereo input allpass diffuser
    float* iptr = _in_diff_base;
    for (size_t s = 0; s < kNumInDiffStages; ++s) {
        for (size_t ch = 0; ch < 2; ++ch) {
            _in_diff[s][ch].buf = iptr;
            _in_diff[s][ch].len = kInDiffLen[s][ch];
            _in_diff[s][ch].idx = 0;
            iptr += kInDiffLen[s][ch];
        }
    }

    // Wire per-line stereo in-loop allpass diffusers
    float* lptr = _loop_diff_base;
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
    _clear_in_diff();
    _clear_loop_diff();
    for (size_t i = 0; i < kNumTankLines; ++i) {
        _pos_int[i] = 0;
        _pos_frac[i] = 0.0f;
        _last_int[i] = 0;
        _rms_decim[i] = 0;
    }
    _mod_max_smooth = 0.0f;
    _blur_smooth = 0.0f;
    _last_mod_inc = 0.0f;
    _size_pending = false;
    _bloom_env = 0.0f;
    _in_env_fast = 0.0f;
    _in_env_slow = 0.0f;
    _tank_env = 0.0f;
    _cached_mix_norm = 0.5f * kOutputMakeup;
    _norm_decim = 0;
    _heal_decim = 0;
    _cached_blur = -1.0f;
    _cached_kb = { 1.0f, 0.0f };
    _phantom_mix = 0.0f;
    _phantom_vis = 1.0f;
    cancel_xfade();
    _bin_rms.fill(0.0f);
    _disintegrator.reset_tape();
}

void SmearEngine::cancel_xfade()
{
    if (_size_pending) {
        const uint8_t ps = _pending_scale;
        const float pz = _pending_size;
        _size_pending = false;
        set_scale_and_size(ps, pz, true);
        return;
    }
    _xfade_idx = 0;
    _xfade_rem = 0;
    _last_out = { 0.0f, 0.0f };
    _mod_primed = false;
    _norm_decim = 0;
    _reset_filters();
    _reset_all_acc();
}

inline StereoFrame SmearEngine::_read_line(const size_t i,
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

inline void SmearEngine::_compute_tap2_weights(const float bloom, const float scale, float (&w2)[kNumTankLines]) const
{
    for (size_t i = 0; i < kNumTankLines; ++i) {
        const float raw = (bloom - kTap2Start[i]) * kTap2InvWidth;
        if (raw <= 0.0f) {
            w2[i] = 0.0f;
        }
        else if (raw >= 1.0f) {
            w2[i] = scale;
        }
        else {
            w2[i] = (raw * raw * (3.0f - 2.0f * raw)) * scale;
        }
    }
}

inline float SmearEngine::_compute_mix_norm(const float vis23, const float (&w2)[kNumTankLines]) const
{
    const float w20 = w2[0];
    const float w21 = w2[1];
    const float w22 = w2[2] * vis23;
    const float w23 = w2[3] * vis23;
    const float v2 = vis23 * vis23;
    const float power = 2.0f + 2.0f * v2
                      + w20 * w20 + w21 * w21 + w22 * w22 + w23 * w23;
    const float base = (power <= 4.0001f && vis23 >= 0.999f) ? 0.5f : (1.0f / std::sqrt(power));
    return base * kOutputMakeup;
}

inline StereoFrame SmearEngine::_mix_output(const StereoFrame (&o)[kNumTankLines],
                                            const StereoFrame (&o2)[kNumTankLines],
                                            const float vis23,
                                            const float (&w2)[kNumTankLines],
                                            const float norm) const
{
    // Primary stereo spread across the 4 grand prime tank lines
    float sum_l = (o[0].l * 0.85f + o[1].l * 1.15f)
                + (o[2].l * 1.15f + o[3].l * 0.85f) * vis23;
    float sum_r = (o[0].r * 1.15f + o[1].r * 0.85f)
                + (o[2].r * 0.85f + o[3].r * 1.15f) * vis23;

    // Cross-panned progressive golden/silver-ratio secondary taps (L <-> R swapped for wide nebula bloom)
    const float w20 = w2[0];
    const float w21 = w2[1];
    const float w22 = w2[2] * vis23;
    const float w23 = w2[3] * vis23;

    sum_l += o2[0].r * (1.15f * w20) + o2[1].r * (0.85f * w21)
           + o2[2].r * (0.85f * w22) + o2[3].r * (1.15f * w23);
    sum_r += o2[0].l * (0.85f * w20) + o2[1].l * (1.15f * w21)
           + o2[2].l * (1.15f * w22) + o2[3].l * (0.85f * w23);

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
    float old_w2[kNumTankLines];
    _compute_tap2_weights(_bloom_env, 0.12f + 0.68f * _blur_smooth, old_w2);

    const bool  old_rev  = _reverse;
    const float old_step = old_rev ? -_speed : _speed;
    const float vis23    = _phantom_vis;
    const float old_norm = _compute_mix_norm(vis23, old_w2);
    const float mod_amp  = _mod_max_smooth;
    const float mod_inc  = _last_mod_inc;
    static constexpr float kInvXfade = 1.0f / static_cast<float>(kXfadeSamples);

    const float g1_l[kNumTankLines] = { 0.85f, 1.15f, 1.15f * vis23, 0.85f * vis23 };
    const float g1_r[kNumTankLines] = { 1.15f, 0.85f, 0.85f * vis23, 1.15f * vis23 };
    const float w2_eff[kNumTankLines] = { old_w2[0], old_w2[1], old_w2[2] * vis23, old_w2[3] * vis23 };
    const float g2_lr[kNumTankLines] = { 1.15f * w2_eff[0], 0.85f * w2_eff[1], 0.85f * w2_eff[2], 1.15f * w2_eff[3] };
    const float g2_rl[kNumTankLines] = { 0.85f * w2_eff[0], 1.15f * w2_eff[1], 1.15f * w2_eff[2], 0.85f * w2_eff[3] };

    std::memset(_xfade_buf, 0, sizeof(_xfade_buf));

    // Line-by-line sequential SDRAM reads (64 samples, linear mod ramp, zero per-sample vcvt/wrap_idx)
    int32_t base_istep = 0;
    float   base_fstep = 0.0f;
    split_step(old_step, base_istep, base_fstep);

    for (size_t i = 0; i < kNumTankLines; ++i) {
        const size_t  olen = _len[i];
        const int32_t sz   = static_cast<int32_t>(olen);
        const StereoFrame* const b = _buf[i];
        const float   m_step = mod_inc * kModRatios[i];

        // Pass 1: primary (modulated) tap trajectory for line i
        {
            int32_t pi = _pos_int[i];
            float   pf = _pos_frac[i];
            const float gl = g1_l[i];
            const float gr = g1_r[i];
            int32_t istep = base_istep;
            float   fstep = base_fstep;

            if (mod_amp > 0.05f) {
                const float mph0 = _mod_phase[i];
                float mph1 = mph0 + m_step * static_cast<float>(kXfadeSamples);
                if (mph1 >= 1.0f) mph1 -= 1.0f;
                const float off0 = tri_unipolar(mph0) * mod_amp;
                const float off1 = tri_unipolar(mph1) * mod_amp;
                const float off_step = (off1 - off0) * kInvXfade;
                const float eff_step = old_step + (old_rev ? -off_step : off_step);
                advance_phase(pi, pf, old_rev ? -off0 : off0, sz);
                split_step(eff_step, istep, fstep);
            }

            if (span_no_wrap(pi, istep, kXfadeSamples, sz)) {
                if (fstep == 0.0f && pf == 0.0f) {
                    for (int32_t k = 0; k < kXfadeSamples; ++k) {
                        const StereoFrame& a = b[pi];
                        _xfade_buf[k].l += a.l * gl;
                        _xfade_buf[k].r += a.r * gr;
                        pi += istep;
                    }
                }
                else {
                    for (int32_t k = 0; k < kXfadeSamples; ++k) {
                        const StereoFrame& a = b[pi];
                        const StereoFrame& c = b[pi + 1];
                        _xfade_buf[k].l += (a.l + pf * (c.l - a.l)) * gl;
                        _xfade_buf[k].r += (a.r + pf * (c.r - a.r)) * gr;
                        pf += fstep;
                        if (pf >= 1.0f) { pf -= 1.0f; ++pi; }
                        pi += istep;
                    }
                }
            }
            else {
                for (int32_t k = 0; k < kXfadeSamples; ++k) {
                    const int32_t i1 = (pi + 1 == sz) ? 0 : (pi + 1);
                    const StereoFrame& a = b[pi];
                    const StereoFrame& c = b[i1];
                    _xfade_buf[k].l += (a.l + pf * (c.l - a.l)) * gl;
                    _xfade_buf[k].r += (a.r + pf * (c.r - a.r)) * gr;
                    pf += fstep;
                    int32_t s = istep;
                    if (pf >= 1.0f) { pf -= 1.0f; ++s; }
                    pi += s;
                    if (pi >= sz) pi -= sz;
                    else if (pi < 0) pi += sz;
                }
            }
        }

        // Pass 2: secondary cross-panned tap trajectory for line i (only if audible)
        if (w2_eff[i] > 0.0f) {
            const int32_t t2_signed = old_rev ? -_tap2_off[i] : _tap2_off[i];
            int32_t ti = wrap_idx(_pos_int[i] + t2_signed, sz);
            float   tf = _pos_frac[i];
            const float glr = g2_lr[i];
            const float grl = g2_rl[i];

            if (span_no_wrap(ti, base_istep, kXfadeSamples, sz)) {
                if (base_fstep == 0.0f && tf == 0.0f) {
                    for (int32_t k = 0; k < kXfadeSamples; ++k) {
                        const StereoFrame& a = b[ti];
                        _xfade_buf[k].l += a.r * glr;
                        _xfade_buf[k].r += a.l * grl;
                        ti += base_istep;
                    }
                }
                else {
                    for (int32_t k = 0; k < kXfadeSamples; ++k) {
                        const StereoFrame& a = b[ti];
                        const StereoFrame& c = b[ti + 1];
                        _xfade_buf[k].l += (a.r + tf * (c.r - a.r)) * glr;
                        _xfade_buf[k].r += (a.l + tf * (c.l - a.l)) * grl;
                        tf += base_fstep;
                        if (tf >= 1.0f) { tf -= 1.0f; ++ti; }
                        ti += base_istep;
                    }
                }
            }
            else {
                for (int32_t k = 0; k < kXfadeSamples; ++k) {
                    const int32_t i1 = (ti + 1 == sz) ? 0 : (ti + 1);
                    const StereoFrame& a = b[ti];
                    const StereoFrame& c = b[i1];
                    _xfade_buf[k].l += (a.r + tf * (c.r - a.r)) * glr;
                    _xfade_buf[k].r += (a.l + tf * (c.l - a.l)) * grl;
                    tf += base_fstep;
                    int32_t s = base_istep;
                    if (tf >= 1.0f) { tf -= 1.0f; ++s; }
                    ti += s;
                    if (ti >= sz) ti -= sz;
                    else if (ti < 0) ti += sz;
                }
            }
        }
    }

    // Normalize and apply decaying overlap residual (zero DC walk on rapid double-reversals)
    StereoFrame res { 0.0f, 0.0f };
    if (overlapping) {
        const float s0_l = _xfade_buf[0].l * old_norm;
        const float s0_r = _xfade_buf[0].r * old_norm;
        res.l = std::clamp(_last_out.l - s0_l, -3.0f, 3.0f);
        res.r = std::clamp(_last_out.r - s0_r, -3.0f, 3.0f);
    }
    for (int32_t k = 0; k < kXfadeSamples; ++k) {
        const float res_decay = 1.0f - static_cast<float>(k) * kInvXfade;
        _xfade_buf[k].l = _xfade_buf[k].l * old_norm + res.l * res_decay;
        _xfade_buf[k].r = _xfade_buf[k].r * old_norm + res.r * res_decay;
    }

    _xfade_idx = 0;
    _xfade_rem = kXfadeSamples;
}

void SmearEngine::set_scale_and_size(const uint8_t scale_idx, const float size_val, const bool hard)
{
    const uint8_t d = static_cast<uint8_t>(_ref) < kDecksCount ? static_cast<uint8_t>(_ref) : 0;
    const uint8_t s = scale_idx < 3 ? scale_idx : 1;
    const float sz = clamp01(size_val);

    if (!hard) {
        // Ignore sub-0.2% ADC jitter when idle so continuous CV noise never spams crossfades
        if (s == _scale_idx && std::fabs(sz - _last_size_val) < 0.002f && !_size_pending) {
            return;
        }
        // Let any in-flight 5.3 ms crossfade complete cleanly before applying the next Size step
        if (_xfade_rem > 0) {
            _pending_scale = s;
            _pending_size = sz;
            _size_pending = true;
            return;
        }
    }

    _scale_idx = s;
    _last_size_val = sz;
    _size_pending = false;

    const float mult = kScaleMult[s] * (0.50f * std::pow(2.5f, sz));
    const float sr_scale = _sample_rate * (1.0f / 48000.0f);

    size_t  new_len[kNumTankLines];
    int32_t new_tap2[kNumTankLines];
    bool any_wrap = false;
    bool any_diff = false;
    const int32_t tap_margin = static_cast<int32_t>(_mod_max_smooth) + 3;
    const bool tap2_audible = (_bloom_env > kTap2Start[0]);

    for (size_t i = 0; i < kNumTankLines; ++i) {
        const float raw = static_cast<float>(kBaseTankLen[d][i]) * mult * sr_scale;
        new_len[i] = std::clamp<size_t>(static_cast<size_t>(raw), kMinTankFrames, kMaxTankFrames);
        const int32_t sz_i = static_cast<int32_t>(new_len[i]);
        // Margin >= 384 guarantees zero read/write overlap over a 96-sample block even at 3.0x varispeed (288 frames)
        new_tap2[i] = std::clamp<int32_t>(
            static_cast<int32_t>(kTap2Frac[i] * static_cast<float>(new_len[i])),
            384,
            sz_i - 384);

        if (new_len[i] != _len[i]) {
            any_diff = true;
            const int32_t min_len = static_cast<int32_t>(std::min(_len[i], new_len[i]));
            const bool head_wraps = (_pos_int[i] >= sz_i)
                                 || (_pos_int[i] >= min_len - 1);
            const bool mod_wraps = _reverse
                                       ? (_pos_int[i] <= tap_margin)
                                       : (_pos_int[i] + tap_margin >= min_len);
            if (head_wraps || mod_wraps || tap2_audible) any_wrap = true;
        }
    }

    if (!any_diff && !hard) return;

    if (!hard && any_wrap) {
        _capture_xfade();
    }

    for (size_t i = 0; i < kNumTankLines; ++i) {
        _len[i] = new_len[i];
        _inv_len[i] = 1.0f / static_cast<float>(_len[i]);
        _tap2_off[i] = new_tap2[i];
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
        if (!(_xfade_rem == kXfadeSamples && _xfade_idx == 0)) {
            _capture_xfade();
        }
        _reset_all_acc();
    }
    _reverse = rev;
}

void SmearEngine::set_damping_norm(const float norm)
{
    _damping_norm = clamp01(norm);
    // Exponential 1-pole HF damping inside tank feedback: ~1.1 kHz (0.0) -> wide-open ~18 kHz (1.0)
    const float fc = 1100.0f * std::pow(16.5f, _damping_norm);
    const float w = 6.2831853f * fc * _inv_sr;
    _damp_alpha = std::clamp(w / (1.0f + w), 0.08f, 0.96f);
}

void SmearEngine::inject_wav_burst(const StereoFrame* src, const size_t frames)
{
    if (_buf[0] == nullptr || src == nullptr || frames < 16) return;

    // Clear input diffuser state before & after so no stale ringing leaks into tank
    _clear_in_diff();

    // Inject a smooth Tukey-windowed burst (up to 1.65 s) + 2048-frame diffuser flush with smooth fade-out
    const size_t burst = std::min<size_t>(frames, static_cast<size_t>(_sample_rate * 1.65f));
    static constexpr size_t kFlushFrames = 2048;
    static constexpr size_t kFadeFrames  = 1024;
    const size_t total = burst + kFlushFrames;
    const size_t edge  = std::max<size_t>(1u, burst / 6u);
    const float inv_e  = 1.0f / static_cast<float>(edge);
    const float inv_f  = 1.0f / static_cast<float>(kFadeFrames);

    for (size_t n = 0; n < total; ++n) {
        float xl = 0.0f;
        float xr = 0.0f;
        if (n < burst) {
            float win = 1.0f;
            if (n < edge) {
                win = 0.5f - 0.5f * std::cos(3.14159265f * static_cast<float>(n) * inv_e);
            }
            else if (n >= burst - edge) {
                const float t = static_cast<float>(burst - 1 - n) * inv_e;
                win = 0.5f - 0.5f * std::cos(3.14159265f * t);
            }
            xl = src[n].l * win * 0.90f;
            xr = src[n].r * win * 0.90f;
        }
        for (size_t s = 0; s < kNumInDiffStages; ++s) {
            xl = _in_diff[s][0].process(xl, 0.35f);
            xr = _in_diff[s][1].process(xr, 0.35f);
        }
        float out_win = 1.0f;
        if (n >= total - kFadeFrames) {
            const float t = static_cast<float>(total - 1 - n) * inv_f;
            out_win = 0.5f - 0.5f * std::cos(3.14159265f * t);
        }
        const float dl = soft_guard(xl) * kFeedGain * out_win;
        const float dr = soft_guard(xr) * kFeedGain * out_win;
        for (size_t i = 0; i < kNumTankLines; ++i) {
            const size_t idx = n % _len[i];
            _buf[i][idx].l = soft_guard(_buf[i][idx].l + dl);
            _buf[i][idx].r = soft_guard(_buf[i][idx].r + dr);
        }
    }

    _clear_in_diff();
    // Start seeded burst spacious & poised to bloom progressively over time
    _bloom_env = 0.0f;
    _in_env_fast = 0.0f;
    _in_env_slow = 0.0f;
    _tank_env = 0.5f;
    _norm_decim = 0;
    _heal_decim = 0;
    _disintegrator.reset_tape();
}

void SmearEngine::process_block(const BlockIn& in, StereoFrame* out_buf, const size_t count)
{
    if (count == 0) return;
    if (_buf[0] == nullptr) {
        for (size_t k = 0; k < count; ++k) out_buf[k] = { 0.0f, 0.0f };
        _last_out = { 0.0f, 0.0f };
        return;
    }

    size_t off = 0;
    while (off < count) {
        const size_t n = std::min<size_t>(kMaxBlockSize, count - off);
        _process_chunk(in, off, out_buf + off, n);
        off += n;
    }
}

void SmearEngine::_process_chunk(const BlockIn& in, const size_t off, StereoFrame* out_buf, const size_t n)
{
    const float target_blur = clamp01(in.blur_norm);
    const float depth = clamp01(in.mod_depth_norm);
    // Above 75% Glow, expand ahead-of-head shimmer excursion smoothly up to ~4 ms
    const float target_mod_samp = (depth <= 0.75f)
                                      ? (16.0f * (depth * (1.0f / 0.75f)))
                                      : (16.0f + 140.0f * ((depth - 0.75f) * 4.0f));
    const bool just_primed = !_mod_primed;
    if (just_primed) {
        _mod_max_smooth = target_mod_samp;
        _blur_smooth = target_blur;
        _mod_primed = true;
    }

    // Apply any deferred Size/Scale update cleanly at block boundary once previous 5.3 ms xfade completes
    if (_size_pending && _xfade_rem == 0) {
        _size_pending = false;
        set_scale_and_size(_pending_scale, _pending_size, false);
    }

    const float mod_hz = 0.08f + 1.35f * clamp01(in.mod_rate_norm);
    const float base_inc = mod_hz * _inv_sr;
    _last_mod_inc = base_inc;

    // Precompute smooth blur & modulation amplitude across the block in zero-wait-state DTCMRAM
    const bool blur_steady = (!just_primed && std::fabs(target_blur - _blur_smooth) < 1e-4f);
    float max_mod_in_blk = 0.0f;
    if (blur_steady && std::fabs(target_mod_samp - _mod_max_smooth) < 1e-3f) {
        _blur_smooth = target_blur;
        _mod_max_smooth = target_mod_samp;
        max_mod_in_blk = _mod_max_smooth;
        for (size_t k = 0; k < n; ++k) {
            s_blk.blur_blk[k] = target_blur;
            s_blk.mod_max_blk[k] = _mod_max_smooth;
        }
    }
    else {
        for (size_t k = 0; k < n; ++k) {
            if (!just_primed || k > 0) {
                _mod_max_smooth += kModSlew * (target_mod_samp - _mod_max_smooth);
                if (std::fabs(target_blur - _blur_smooth) < 1e-5f) {
                    _blur_smooth = target_blur;
                }
                else {
                    _blur_smooth += kModSlew * (target_blur - _blur_smooth);
                }
            }
            s_blk.mod_max_blk[k] = _mod_max_smooth;
            s_blk.blur_blk[k] = _blur_smooth;
            if (_mod_max_smooth > max_mod_in_blk) max_mod_in_blk = _mod_max_smooth;
        }
    }
    const bool any_mod = (max_mod_in_blk > 0.05f);

    // Pre-check which secondary taps can become audible in this block
    const float max_bloom_est = _bloom_env + 0.002f;
    bool need_tap2[kNumTankLines];
    for (size_t i = 0; i < kNumTankLines; ++i) {
        need_tap2[i] = (max_bloom_est > kTap2Start[i]);
    }

    // -------------------------------------------------------------------------
    // PASS A: Line-by-line sequential SDRAM reads into DTCMRAM scratch
    //         Uses flat memcpy on 1.0x and zero-vcvt split_step no-wrap loops on varispeed!
    // -------------------------------------------------------------------------
    const float step = _reverse ? -_speed : _speed;
    const bool  rev  = _reverse;
    const bool  unit_speed = (_speed == 1.0f);
    int32_t base_istep = 0;
    float   base_fstep = 0.0f;
    split_step(step, base_istep, base_fstep);
    const int32_t ni = static_cast<int32_t>(n);
    const float   inv_nm1 = (n > 1u) ? (1.0f / static_cast<float>(n - 1u)) : 0.0f;

    int32_t end_pos_int[kNumTankLines];
    float   end_pos_frac[kNumTankLines];

    for (size_t i = 0; i < kNumTankLines; ++i) {
        const size_t  len_i = _len[i];
        const int32_t sz    = static_cast<int32_t>(len_i);
        const StereoFrame* const b = _buf[i];
        const int32_t pi0 = _pos_int[i];
        const float   pf0 = _pos_frac[i];
        int32_t pi = pi0;
        float   pf = pf0;
        const bool unit_int = unit_speed && (pf0 == 0.0f);

        // Sub-pass A1: primary unmodulated feedback tap reads
        if (unit_int && !rev) {
            const int32_t rem = sz - pi;
            if (static_cast<size_t>(rem) >= n) {
                std::memcpy(s_blk.r_blk[i], b + pi, n * sizeof(StereoFrame));
            }
            else {
                const size_t first = static_cast<size_t>(rem);
                std::memcpy(s_blk.r_blk[i], b + pi, first * sizeof(StereoFrame));
                std::memcpy(s_blk.r_blk[i] + first, b, (n - first) * sizeof(StereoFrame));
            }
            for (size_t k = 0; k < n; ++k) {
                s_blk.pos_int_blk[i][k] = pi;
                if (++pi >= sz) pi = 0;
            }
        }
        else if (unit_int && rev) {
            for (size_t k = 0; k < n; ++k) {
                s_blk.pos_int_blk[i][k] = pi;
                s_blk.r_blk[i][k] = b[pi];
                if (--pi < 0) pi = sz - 1;
            }
        }
        else if (span_no_wrap(pi, base_istep, ni, sz)) {
            if (base_fstep == 0.0f && pf == 0.0f) {
                for (size_t k = 0; k < n; ++k) {
                    s_blk.pos_int_blk[i][k] = pi;
                    s_blk.r_blk[i][k] = b[pi];
                    pi += base_istep;
                }
            }
            else {
                for (size_t k = 0; k < n; ++k) {
                    s_blk.pos_int_blk[i][k] = pi;
                    const StereoFrame& a = b[pi];
                    const StereoFrame& c = b[pi + 1];
                    s_blk.r_blk[i][k] = { a.l + pf * (c.l - a.l), a.r + pf * (c.r - a.r) };
                    pf += base_fstep;
                    if (pf >= 1.0f) { pf -= 1.0f; ++pi; }
                    pi += base_istep;
                }
            }
        }
        else {
            for (size_t k = 0; k < n; ++k) {
                s_blk.pos_int_blk[i][k] = pi;
                const int32_t i1 = (pi + 1 == sz) ? 0 : (pi + 1);
                const StereoFrame& a = b[pi];
                const StereoFrame& c = b[i1];
                s_blk.r_blk[i][k] = { a.l + pf * (c.l - a.l), a.r + pf * (c.r - a.r) };
                pf += base_fstep;
                int32_t s = base_istep;
                if (pf >= 1.0f) { pf -= 1.0f; ++s; }
                pi += s;
                if (pi >= sz) pi -= sz;
                else if (pi < 0) pi += sz;
            }
        }
        end_pos_int[i]  = pi;
        end_pos_frac[i] = pf;

        // Sub-pass A2: modulated primary output tap reads (linear block LFO ramp -> zero per-sample tri/vcvt/wrap!)
        const float mph0   = _mod_phase[i];
        const float m_step = base_inc * kModRatios[i];
        float mph_end = mph0 + m_step * static_cast<float>(n);
        if (mph_end >= 1.0f) mph_end -= static_cast<float>(static_cast<int32_t>(mph_end));
        _mod_phase[i] = mph_end;

        if (any_mod) {
            float mph_first = mph0 + m_step;
            if (mph_first >= 1.0f) mph_first -= 1.0f;
            const float off0 = tri_unipolar(mph_first) * s_blk.mod_max_blk[0];
            const float off1 = tri_unipolar(mph_end)   * s_blk.mod_max_blk[n - 1];
            const float off_step = (off1 - off0) * inv_nm1;
            const float eff_step = step + (rev ? -off_step : off_step);

            int32_t mi = pi0;
            float   mf = pf0;
            advance_phase(mi, mf, rev ? -off0 : off0, sz);

            int32_t m_istep = 0;
            float   m_fstep = 0.0f;
            split_step(eff_step, m_istep, m_fstep);

            if (span_no_wrap(mi, m_istep, ni, sz)) {
                for (size_t k = 0; k < n; ++k) {
                    const StereoFrame& a = b[mi];
                    const StereoFrame& c = b[mi + 1];
                    s_blk.o_blk[i][k] = { a.l + mf * (c.l - a.l), a.r + mf * (c.r - a.r) };
                    mf += m_fstep;
                    if (mf >= 1.0f) { mf -= 1.0f; ++mi; }
                    mi += m_istep;
                }
            }
            else {
                for (size_t k = 0; k < n; ++k) {
                    const int32_t m1 = (mi + 1 == sz) ? 0 : (mi + 1);
                    const StereoFrame& a = b[mi];
                    const StereoFrame& c = b[m1];
                    s_blk.o_blk[i][k] = { a.l + mf * (c.l - a.l), a.r + mf * (c.r - a.r) };
                    mf += m_fstep;
                    int32_t s = m_istep;
                    if (mf >= 1.0f) { mf -= 1.0f; ++s; }
                    mi += s;
                    if (mi >= sz) mi -= sz;
                    else if (mi < 0) mi += sz;
                }
            }
        }

        // Sub-pass A3: progressive golden/silver-ratio secondary tap reads (zero per-sample wrap_idx!)
        if (need_tap2[i]) {
            const int32_t t2_signed = rev ? -_tap2_off[i] : _tap2_off[i];
            int32_t t2i = wrap_idx(pi0 + t2_signed, sz);
            float   t2f = pf0;
            if (unit_int && !rev) {
                const int32_t rem = sz - t2i;
                if (static_cast<size_t>(rem) >= n) {
                    std::memcpy(s_blk.o2_blk[i], b + t2i, n * sizeof(StereoFrame));
                }
                else {
                    const size_t first = static_cast<size_t>(rem);
                    std::memcpy(s_blk.o2_blk[i], b + t2i, first * sizeof(StereoFrame));
                    std::memcpy(s_blk.o2_blk[i] + first, b, (n - first) * sizeof(StereoFrame));
                }
            }
            else if (unit_int && rev) {
                for (size_t k = 0; k < n; ++k) {
                    s_blk.o2_blk[i][k] = b[t2i];
                    if (--t2i < 0) t2i = sz - 1;
                }
            }
            else if (span_no_wrap(t2i, base_istep, ni, sz)) {
                if (base_fstep == 0.0f && t2f == 0.0f) {
                    for (size_t k = 0; k < n; ++k) {
                        s_blk.o2_blk[i][k] = b[t2i];
                        t2i += base_istep;
                    }
                }
                else {
                    for (size_t k = 0; k < n; ++k) {
                        const StereoFrame& a = b[t2i];
                        const StereoFrame& c = b[t2i + 1];
                        s_blk.o2_blk[i][k] = { a.l + t2f * (c.l - a.l), a.r + t2f * (c.r - a.r) };
                        t2f += base_fstep;
                        if (t2f >= 1.0f) { t2f -= 1.0f; ++t2i; }
                        t2i += base_istep;
                    }
                }
            }
            else {
                for (size_t k = 0; k < n; ++k) {
                    const int32_t t2n = (t2i + 1 == sz) ? 0 : (t2i + 1);
                    const StereoFrame& a = b[t2i];
                    const StereoFrame& c = b[t2n];
                    s_blk.o2_blk[i][k] = { a.l + t2f * (c.l - a.l), a.r + t2f * (c.r - a.r) };
                    t2f += base_fstep;
                    int32_t s = base_istep;
                    if (t2f >= 1.0f) { t2f -= 1.0f; ++s; }
                    t2i += s;
                    if (t2i >= sz) t2i -= sz;
                    else if (t2i < 0) t2i += sz;
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // PASS B: 5 Tiny Register-Resident Micro-Loops in DTCMRAM (ZERO SDRAM, ZERO spills!)
    // -------------------------------------------------------------------------
    const bool is_phantom = (in.grit_mode_u8 == 2u);
    const bool is_sync    = (in.grit_mode_u8 == 1u);
    const bool drive_only = (in.grit_mode_u8 == 3u);
    const bool frozen     = in.frozen;
    const float target_ph  = is_phantom ? 1.0f : 0.0f;
    const float target_vis = is_phantom ? 0.0f : 1.0f;
    const bool  ph_moving  = (_phantom_mix != target_ph);
    const bool  vis_moving = (_phantom_vis != target_vis);
    const float nf         = static_cast<float>(n);
    static constexpr float kInvXfade = 1.0f / static_cast<float>(kXfadeSamples);

    // Block-end blur & Givens-Hadamard coefficients (cached when steady)
    const float blur_blk_end = s_blk.blur_blk[n - 1];
    if (blur_blk_end != _cached_blur) {
        float s = 0.0f, c = 1.0f;
        fast_sincos_qturn(blur_blk_end * 0.5f, s, c);
        const float inv_n = 1.0f / std::sqrt(c * c + s * s);
        _cached_kb = { c * inv_n, s * inv_n };
        _cached_blur = blur_blk_end;
    }

    // --- Micro-loop B1: Quadratic Pos-gated 2-stage stereo input diffuser (in DTCMRAM) ---
    float in_peak_max = 0.0f;
    bool  any_feed_out = false;
    if (frozen) {
        std::memset(s_blk.feed_blk, 0, n * sizeof(StereoFrame));
    }
    else {
        const float g_in_const = 0.04f + 0.44f * (blur_blk_end * blur_blk_end);
        // Keep stage 0 & 1 allpass pointers/indices in local registers
        float* const b0l = _in_diff[0][0].buf; const size_t l0l = _in_diff[0][0].len; size_t i0l = _in_diff[0][0].idx;
        float* const b0r = _in_diff[0][1].buf; const size_t l0r = _in_diff[0][1].len; size_t i0r = _in_diff[0][1].idx;
        float* const b1l = _in_diff[1][0].buf; const size_t l1l = _in_diff[1][0].len; size_t i1l = _in_diff[1][0].idx;
        float* const b1r = _in_diff[1][1].buf; const size_t l1r = _in_diff[1][1].len; size_t i1r = _in_diff[1][1].idx;

        for (size_t k = 0; k < n; ++k) {
            const size_t src_k = off + k;
            const float rl = in.dry_in[src_k].l * in.rec_gate[src_k] + in.melt_in[src_k].l;
            const float rr = in.dry_in[src_k].r * in.rec_gate[src_k] + in.melt_in[src_k].r;
            const float pk = std::fmax(std::fabs(rl), std::fabs(rr));
            if (pk > in_peak_max) in_peak_max = pk;

            const float g = blur_steady ? g_in_const : (0.04f + 0.44f * s_blk.blur_blk[k] * s_blk.blur_blk[k]);

            const float d0l = b0l[i0l]; const float v0l = rl + g * d0l; b0l[i0l] = v0l; if (++i0l >= l0l) i0l = 0;
            const float y0l = d0l - g * v0l;
            const float d1l = b1l[i1l]; const float v1l = y0l + g * d1l; b1l[i1l] = v1l; if (++i1l >= l1l) i1l = 0;
            const float y1l = d1l - g * v1l;

            const float d0r = b0r[i0r]; const float v0r = rr + g * d0r; b0r[i0r] = v0r; if (++i0r >= l0r) i0r = 0;
            const float y0r = d0r - g * v0r;
            const float d1r = b1r[i1r]; const float v1r = y0r + g * d1r; b1r[i1r] = v1r; if (++i1r >= l1r) i1r = 0;
            const float y1r = d1r - g * v1r;

            if (std::fabs(y1l) > 1e-6f || std::fabs(y1r) > 1e-6f) any_feed_out = true;
            s_blk.feed_blk[k] = { soft_guard(y1l) * kFeedGain, soft_guard(y1r) * kFeedGain };
        }
        _in_diff[0][0].idx = i0l; _in_diff[0][1].idx = i0r;
        _in_diff[1][0].idx = i1l; _in_diff[1][1].idx = i1r;
    }

    // --- Micro-loop B2: Stereo wet output mix + immutable 5.3 ms xfade + r_peak ---
    const auto& src_o = any_mod ? s_blk.o_blk : s_blk.r_blk;
    float r_peak_max = 0.0f;

    if (blur_steady && !vis_moving) {
        float w2[kNumTankLines];
        _compute_tap2_weights(_bloom_env, 0.12f + 0.68f * blur_blk_end, w2);
        _cached_mix_norm = _compute_mix_norm(_phantom_vis, w2);

        const float norm  = _cached_mix_norm;
        const float vis23 = _phantom_vis;
        const float g1l0 = 0.85f * norm, g1l1 = 1.15f * norm, g1l2 = 1.15f * vis23 * norm, g1l3 = 0.85f * vis23 * norm;
        const float g1r0 = 1.15f * norm, g1r1 = 0.85f * norm, g1r2 = 0.85f * vis23 * norm, g1r3 = 1.15f * vis23 * norm;
        const float w20 = need_tap2[0] ? (w2[0] * norm) : 0.0f;
        const float w21 = need_tap2[1] ? (w2[1] * norm) : 0.0f;
        const float w22 = need_tap2[2] ? (w2[2] * vis23 * norm) : 0.0f;
        const float w23 = need_tap2[3] ? (w2[3] * vis23 * norm) : 0.0f;
        const bool any_w2 = (w20 > 0.0f || w21 > 0.0f || w22 > 0.0f || w23 > 0.0f);
        if (any_w2) {
            // Guarantee unwritten secondary tap scratch lanes are strictly 0.0f so NaN/Inf * 0.0f can never poison ol/or_
            for (size_t i = 0; i < kNumTankLines; ++i) {
                if (!need_tap2[i]) {
                    std::memset(s_blk.o2_blk[i], 0, n * sizeof(StereoFrame));
                }
            }
        }

        for (size_t k = 0; k < n; ++k) {
            float ol = src_o[0][k].l * g1l0 + src_o[1][k].l * g1l1 + src_o[2][k].l * g1l2 + src_o[3][k].l * g1l3;
            float or_ = src_o[0][k].r * g1r0 + src_o[1][k].r * g1r1 + src_o[2][k].r * g1r2 + src_o[3][k].r * g1r3;
            if (any_w2) {
                ol  += s_blk.o2_blk[0][k].r * (1.15f * w20) + s_blk.o2_blk[1][k].r * (0.85f * w21)
                     + s_blk.o2_blk[2][k].r * (0.85f * w22) + s_blk.o2_blk[3][k].r * (1.15f * w23);
                or_ += s_blk.o2_blk[0][k].l * (0.85f * w20) + s_blk.o2_blk[1][k].l * (1.15f * w21)
                     + s_blk.o2_blk[2][k].l * (1.15f * w22) + s_blk.o2_blk[3][k].l * (0.85f * w23);
            }
            if (_xfade_rem > 0) {
                const float t = 1.0f - static_cast<float>(_xfade_rem) * kInvXfade;
                const float w_new = t * t * (3.0f - 2.0f * t);
                const float w_old = 1.0f - w_new;
                const StereoFrame& old_s = _xfade_buf[_xfade_idx++];
                ol  = ol * w_new + old_s.l * w_old;
                or_ = or_ * w_new + old_s.r * w_old;
                --_xfade_rem;
            }
            out_buf[k] = { ol, or_ };
        }
    }
    else {
        for (size_t k = 0; k < n; ++k) {
            if (_phantom_vis < target_vis) _phantom_vis = std::fmin(1.0f, _phantom_vis + kFastModeXfadeStep);
            else if (_phantom_vis > target_vis) _phantom_vis = std::fmax(0.0f, _phantom_vis - kFastModeXfadeStep);

            float w2[kNumTankLines];
            _compute_tap2_weights(_bloom_env, 0.12f + 0.68f * s_blk.blur_blk[k], w2);
            _cached_mix_norm = _compute_mix_norm(_phantom_vis, w2);

            StereoFrame o[kNumTankLines];
            StereoFrame o2[kNumTankLines];
            for (size_t i = 0; i < kNumTankLines; ++i) {
                o[i] = src_o[i][k];
                o2[i] = (need_tap2[i] && w2[i] > 0.0f) ? s_blk.o2_blk[i][k] : StereoFrame { 0.0f, 0.0f };
            }
            StereoFrame out_curr = _mix_output(o, o2, _phantom_vis, w2, _cached_mix_norm);
            if (_xfade_rem > 0) {
                const float t = 1.0f - static_cast<float>(_xfade_rem) * kInvXfade;
                const float w_new = t * t * (3.0f - 2.0f * t);
                const float w_old = 1.0f - w_new;
                const StereoFrame& old_s = _xfade_buf[_xfade_idx++];
                out_curr.l = out_curr.l * w_new + old_s.l * w_old;
                out_curr.r = out_curr.r * w_new + old_s.r * w_old;
                --_xfade_rem;
            }
            out_buf[k] = out_curr;
        }
    }
    _last_out = out_buf[n - 1];

    // Block-rate progressive multi-tap bloom envelope (~5..14 s climb; 2 ms update = 2,500x finer than bloom tau!)
    if (!frozen) {
        // Sample tank peak every 4 frames alternating L/R (cheap, catches both channels)
        for (size_t k = 0; k < n; k += 4) {
            const bool chk_r = ((k & 4u) != 0u);
            const float p0 = chk_r
                                 ? std::fmax(std::fabs(s_blk.r_blk[0][k].r), std::fabs(s_blk.r_blk[1][k].r))
                                 : std::fmax(std::fabs(s_blk.r_blk[0][k].l), std::fabs(s_blk.r_blk[1][k].l));
            const float p1 = chk_r
                                 ? std::fmax(std::fabs(s_blk.r_blk[2][k].r), std::fabs(s_blk.r_blk[3][k].r))
                                 : std::fmax(std::fabs(s_blk.r_blk[2][k].l), std::fabs(s_blk.r_blk[3][k].l));
            const float pm = std::fmax(p0, p1);
            if (pm > r_peak_max) r_peak_max = pm;
        }
        const float fast_a = std::fmin(1.0f, 66.0f * _inv_sr * nf);
        const float slow_a = std::fmin(1.0f, 2.85f * _inv_sr * nf);
        _in_env_fast += fast_a * (in_peak_max - _in_env_fast);
        _in_env_slow += slow_a * (in_peak_max - _in_env_slow);

        const float act_peak = std::fmax(in_peak_max, r_peak_max);
        if (act_peak > _tank_env) {
            _tank_env += std::fmin(1.0f, 0.005f * nf) * (act_peak - _tank_env);
        }
        else {
            _tank_env += std::fmin(1.0f, 0.40f * _inv_sr * nf) * (act_peak - _tank_env);
        }

        const float onset = _in_env_fast - _in_env_slow * 1.15f;
        if (onset > 0.015f) {
            if (_bloom_env > 0.06f) {
                _bloom_env += std::fmin(1.0f, 2.5f * _inv_sr * nf) * (0.06f - _bloom_env);
            }
        }
        else if (_tank_env > 0.001f) {
            const float bloom_inc = (0.07f + 0.13f * blur_blk_end) * _inv_sr * nf;
            _bloom_env = std::fmin(1.0f, _bloom_env + bloom_inc);
        }
        else if (_bloom_env > 0.0f) {
            _bloom_env = std::fmax(0.0f, _bloom_env - 0.25f * _inv_sr * nf);
        }
    }

    // --- Micro-loop B3: Strictly unitary 4x4 Givens-Hadamard (or PhantomBleed) ---
    if (!frozen) {
        if (!ph_moving && _phantom_mix <= 0.0f && blur_steady) {
            const BlurMatrix::Coeff kb = _cached_kb;
            for (size_t k = 0; k < n; ++k) {
                BlurMatrix::mix4_cs(kb, kb, kb,
                                    s_blk.r_blk[0][k], s_blk.r_blk[1][k], s_blk.r_blk[2][k], s_blk.r_blk[3][k],
                                    s_blk.fb_blk[0][k], s_blk.fb_blk[1][k], s_blk.fb_blk[2][k], s_blk.fb_blk[3][k]);
            }
        }
        else {
            BlurMatrix::Coeff kb = _cached_kb;
            for (size_t k = 0; k < n; ++k) {
                const float blur = s_blk.blur_blk[k];
                if (!blur_steady) {
                    float s = 0.0f, c = 1.0f;
                    fast_sincos_qturn(blur * 0.5f, s, c);
                    const float inv_n = 1.0f / std::sqrt(c * c + s * s);
                    kb = { c * inv_n, s * inv_n };
                }
                if (_phantom_mix < target_ph) _phantom_mix = std::fmin(1.0f, _phantom_mix + kFastModeXfadeStep);
                else if (_phantom_mix > target_ph) _phantom_mix = std::fmax(0.0f, _phantom_mix - kFastModeXfadeStep);

                const StereoFrame& r0 = s_blk.r_blk[0][k];
                const StereoFrame& r1 = s_blk.r_blk[1][k];
                const StereoFrame& r2 = s_blk.r_blk[2][k];
                const StereoFrame& r3 = s_blk.r_blk[3][k];

                if (_phantom_mix <= 0.0f) {
                    BlurMatrix::mix4_cs(kb, kb, kb, r0, r1, r2, r3,
                                        s_blk.fb_blk[0][k], s_blk.fb_blk[1][k], s_blk.fb_blk[2][k], s_blk.fb_blk[3][k]);
                }
                else {
                    StereoFrame fg0, fg1, bg2, bg3;
                    BlurMatrix::mix2_cs(kb, r0, r1, fg0, fg1);
                    BlurMatrix::mix2_cs(kb, r2, r3, bg2, bg3);
                    const float bleed = blur * (0.12f + 0.88f * clamp01(in.drift_unipolar[off + k])) * 0.55f;
                    const float keep = 1.0f - 0.5f * bleed * bleed;
                    const StereoFrame p0 { fg0.l * keep + bg2.l * bleed, fg0.r * keep + bg2.r * bleed };
                    const StereoFrame p1 { fg1.l * keep + bg3.l * bleed, fg1.r * keep + bg3.r * bleed };

                    if (_phantom_mix >= 1.0f) {
                        s_blk.fb_blk[0][k] = p0; s_blk.fb_blk[1][k] = p1;
                        s_blk.fb_blk[2][k] = bg2; s_blk.fb_blk[3][k] = bg3;
                    }
                    else {
                        StereoFrame n0, n1, n2, n3;
                        BlurMatrix::mix4_cs(kb, kb, kb, r0, r1, r2, r3, n0, n1, n2, n3);
                        const float m = _phantom_mix;
                        const float im = 1.0f - m;
                        s_blk.fb_blk[0][k] = { n0.l * im + p0.l * m, n0.r * im + p0.r * m };
                        s_blk.fb_blk[1][k] = { n1.l * im + p1.l * m, n1.r * im + p1.r * m };
                        s_blk.fb_blk[2][k] = { n2.l * im + bg2.l * m, n2.r * im + bg2.r * m };
                        s_blk.fb_blk[3][k] = { n3.l * im + bg3.l * m, n3.r * im + bg3.r * m };
                    }
                }
            }
        }
    }

    // --- Micro-loop B4: Per-line in-loop allpass + damp LPF + DC blocker + write staging (100% in registers!) ---
    const float g_loop_const = 0.06f + 0.42f * blur_blk_end;
    const float damp_a = _damp_alpha;
    const float inv_l0 = _inv_len[0];
    float rate_scales[kNumTankLines];
    bool line_contiguous[kNumTankLines] = { false, false, false, false };
    uint8_t erode_mask = 0u;
    bool any_write = false;

    for (size_t i = 0; i < kNumTankLines; ++i) {
        const int32_t size = static_cast<int32_t>(_len[i]);
        rate_scales[i] = is_sync ? (static_cast<float>(_len[i]) * inv_l0) : 1.0f;

        if (frozen) {
            std::memset(s_blk.wr_delta[i], 0, n * sizeof(int32_t));
            _pos_int[i]  = end_pos_int[i];
            _pos_frac[i] = end_pos_frac[i];
            _last_int[i] = end_pos_int[i];
            _reset_acc(i);
            continue;
        }

        // Load per-line allpass + filter state into local CPU/FPU registers for all n samples!
        float* const apl_b = _loop_diff[i][0].buf; const size_t apl_len = _loop_diff[i][0].len; size_t apl_idx = _loop_diff[i][0].idx;
        float* const apr_b = _loop_diff[i][1].buf; const size_t apr_len = _loop_diff[i][1].len; size_t apr_idx = _loop_diff[i][1].idx;
        float dlp_l = _damp_lp_l[i], dlp_r = _damp_lp_r[i];
        float hpx_l = _hp_x_l[i],    hpy_l = _hp_y_l[i];
        float hpx_r = _hp_x_r[i],    hpy_r = _hp_y_r[i];

        const bool fast_ge1 = (_speed >= 1.0f) && (_acc_count[i] == 0) && (_last_int[i] == _pos_int[i]);
        if (fast_ge1) {
            const int32_t* const pblk = s_blk.pos_int_blk[i];
            const int32_t end_i = end_pos_int[i];
            for (size_t k = 0; k < n; ++k) {
                const float g = blur_steady ? g_loop_const : (0.06f + 0.42f * s_blk.blur_blk[k]);
                const float in_l = s_blk.fb_blk[i][k].l;
                const float in_r = s_blk.fb_blk[i][k].r;

                const float dl = apl_b[apl_idx]; const float vl = in_l + g * dl; apl_b[apl_idx] = vl; if (++apl_idx >= apl_len) apl_idx = 0;
                const float yl = dl - g * vl;
                const float dr = apr_b[apr_idx]; const float vr = in_r + g * dr; apr_b[apr_idx] = vr; if (++apr_idx >= apr_len) apr_idx = 0;
                const float yr = dr - g * vr;

                const float fbe = in.fb_gain[off + k] * in.erase_mult[off + k];
                dlp_l += damp_a * (yl * fbe - dlp_l);
                dlp_r += damp_a * (yr * fbe - dlp_r);
                const float hpl = dlp_l - hpx_l + kHpR * hpy_l; hpx_l = dlp_l; hpy_l = hpl;
                const float hpr = dlp_r - hpx_r + kHpR * hpy_r; hpx_r = dlp_r; hpy_r = hpr;

                s_blk.wr_val[i][k].l = (std::fabs(hpl) < kSilenceFloor) ? 0.0f : soft_guard(hpl);
                s_blk.wr_val[i][k].r = (std::fabs(hpr) < kSilenceFloor) ? 0.0f : soft_guard(hpr);

                const int32_t cur_i  = pblk[k];
                const int32_t next_i = (k + 1u < n) ? pblk[k + 1u] : end_i;
                int32_t delta = rev ? (cur_i - next_i) : (next_i - cur_i);
                if (delta < 0) delta += size;
                int32_t start_idx = rev ? (cur_i + 1) : cur_i;
                if (start_idx >= size) start_idx = 0;
                s_blk.wr_start[i][k] = start_idx;
                s_blk.wr_delta[i][k] = delta;
            }
            line_contiguous[i] = unit_speed && (_pos_frac[i] == 0.0f) && !rev;
            _pos_int[i]  = end_i;
            _pos_frac[i] = end_pos_frac[i];
            _last_int[i] = end_i;
            any_write = true;
            if (!(is_phantom && i >= 2)) erode_mask |= static_cast<uint8_t>(1u << i);
        }
        else {
            const int32_t* const pblk = s_blk.pos_int_blk[i];
            const int32_t end_i = end_pos_int[i];
            int32_t li = _last_int[i];
            for (size_t k = 0; k < n; ++k) {
                const float g = blur_steady ? g_loop_const : (0.06f + 0.42f * s_blk.blur_blk[k]);
                const float dl = apl_b[apl_idx]; const float vl = s_blk.fb_blk[i][k].l + g * dl; apl_b[apl_idx] = vl; if (++apl_idx >= apl_len) apl_idx = 0;
                const float yl = dl - g * vl;
                const float dr = apr_b[apr_idx]; const float vr = s_blk.fb_blk[i][k].r + g * dr; apr_b[apr_idx] = vr; if (++apr_idx >= apr_len) apr_idx = 0;
                const float yr = dr - g * vr;

                const int32_t next_int = (k + 1u < n) ? pblk[k + 1u] : end_i;
                int32_t delta = rev ? (li - next_int) : (next_int - li);
                if (delta < 0) delta += size;

                StereoFrame use_fb {};
                float use_erase = 1.0f;
                int32_t use_delta = 0;
                int32_t start_idx = 0;

                if (_acc_count[i] == 0 && delta == 1) {
                    use_fb = { yl, yr };
                    use_erase = in.erase_mult[off + k];
                    use_delta = 1;
                    start_idx = rev ? (li + 1) : li;
                    if (start_idx >= size) start_idx -= size;
                }
                else if (delta >= 0 && delta <= kMaxWriteStep) {
                    _acc_fb[i].l += yl;
                    _acc_fb[i].r += yr;
                    _acc_erase[i] += in.erase_mult[off + k];
                    ++_acc_count[i];
                    if (delta > 0) {
                        const float inv_c = (_acc_count[i] == 1) ? 1.0f : (1.0f / static_cast<float>(_acc_count[i]));
                        use_fb = { _acc_fb[i].l * inv_c, _acc_fb[i].r * inv_c };
                        use_erase = _acc_erase[i] * inv_c;
                        use_delta = delta;
                        start_idx = rev ? (li + 1) : li;
                        if (start_idx >= size) start_idx -= size;
                        _reset_acc(i);
                    }
                }
                else {
                    _reset_acc(i);
                }

                li = next_int;

                s_blk.wr_delta[i][k] = use_delta;
                if (use_delta > 0) {
                    const float fbe = in.fb_gain[off + k] * use_erase;
                    dlp_l += damp_a * (use_fb.l * fbe - dlp_l);
                    dlp_r += damp_a * (use_fb.r * fbe - dlp_r);
                    const float hpl = dlp_l - hpx_l + kHpR * hpy_l; hpx_l = dlp_l; hpy_l = hpl;
                    const float hpr = dlp_r - hpx_r + kHpR * hpy_r; hpx_r = dlp_r; hpy_r = hpr;

                    s_blk.wr_val[i][k].l = (std::fabs(hpl) < kSilenceFloor) ? 0.0f : soft_guard(hpl);
                    s_blk.wr_val[i][k].r = (std::fabs(hpr) < kSilenceFloor) ? 0.0f : soft_guard(hpr);
                    s_blk.wr_start[i][k] = start_idx;
                    any_write = true;
                    if (!(is_phantom && i >= 2)) erode_mask |= static_cast<uint8_t>(1u << i);
                }
            }
            _pos_int[i]  = end_i;
            _pos_frac[i] = end_pos_frac[i];
            _last_int[i] = li;
        }

        _loop_diff[i][0].idx = apl_idx;
        _loop_diff[i][1].idx = apr_idx;
        _damp_lp_l[i] = dlp_l; _damp_lp_r[i] = dlp_r;
        _hp_x_l[i] = hpx_l;    _hp_y_l[i] = hpy_l;
        _hp_x_r[i] = hpx_r;    _hp_y_r[i] = hpy_r;
    }

    // --- Micro-loop B5: Single-call Block-Batched Tape Oxide Disintegration + Feed Injection ---
    float eff_gate = _disintegrator.gate();
    if (in.grit_gate != nullptr) {
        eff_gate = 0.5f * (in.grit_gate[off] + in.grit_gate[off + n - 1]);
        _disintegrator.set_gate(in.grit_gate[off + n - 1]);
    }

    const bool grit_active_blk = any_write && (erode_mask != 0u)
                              && (eff_gate > 0.0001f) && (_disintegrator.intensity() >= 0.005f);
    if (grit_active_blk) {
#ifdef COSMOS_DIAG
        const uint32_t ter0 = diag::now_cycles();
#endif
        _disintegrator.erode_tank4_block(s_blk.wr_val, s_blk.wr_start, s_blk.wr_delta,
                                         _wear_lp, _len, rate_scales, eff_gate, n, erode_mask, drive_only);
#ifdef COSMOS_DIAG
        diag::add_erode_cycles(static_cast<uint8_t>(_ref), diag::now_cycles() - ter0);
#endif
    }
    else if (any_write) {
        for (size_t i = 0; i < kNumTankLines; ++i) {
            for (size_t k = n; k > 0; --k) {
                if (s_blk.wr_delta[i][k - 1] > 0) {
                    _wear_lp[i] = s_blk.wr_val[i][k - 1];
                    break;
                }
            }
        }
    }

    if (in.grit_gate != nullptr && (!grit_active_blk || frozen || drive_only || !in.smear_is_active_mode)) {
        _disintegrator.decay_idle_block(n);
    }

    // Add diffused feed into staged tank frames + block-rate oxide healing (zero cost when pristine 100%)
    if (any_write) {
        const bool need_heal_check = !_disintegrator.is_pristine();
        const float rec_blk   = std::fmax(in.rec_gate[off], in.rec_gate[off + n - 1]);
        const float erase_end = in.erase_mult[off + n - 1];
        const float heal_amt  = std::fmax(rec_blk, clamp01(in_peak_max * 2.0f));
        const bool  any_feed_blk = any_feed_out || (in_peak_max > 1e-5f) || (rec_blk > 0.001f);

        if (any_feed_blk) {
            for (size_t i = 0; i < kNumTankLines; ++i) {
                const float fscale = (is_phantom && i >= 2) ? 0.35f : 1.0f;
                for (size_t k = 0; k < n; ++k) {
                    if (s_blk.wr_delta[i][k] <= 0) continue;
                    s_blk.wr_val[i][k].l = soft_guard(s_blk.wr_val[i][k].l + s_blk.feed_blk[k].l * fscale);
                    s_blk.wr_val[i][k].r = soft_guard(s_blk.wr_val[i][k].r + s_blk.feed_blk[k].r * fscale);
                }
            }
        }

        if (need_heal_check && (heal_amt > 0.001f || erase_end < 0.01f)) {
            const float stride_scale = static_cast<float>(std::min<size_t>(n, 32u)) * 0.125f;
            const float amt = (erase_end < 0.01f) ? 25.0f
                              : std::fmin(25.0f, (in_peak_max > kSignalEps ? heal_amt : (heal_amt * 0.25f)) * stride_scale);
            for (size_t i = 0; i < kNumTankLines; ++i) {
                for (size_t k = 0; k < n; k += 32) {
                    if (s_blk.wr_delta[i][k] > 0) {
                        _disintegrator.restore_health_at(_len[i], s_blk.wr_start[i][k], amt, i * 64u, 64u);
                    }
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // PASS C: Line-by-line sequential SDRAM writes (flat memcpy burst on 1.0x!) + 32-bin LED RMS
    // -------------------------------------------------------------------------
    if (any_write) {
        for (size_t i = 0; i < kNumTankLines; ++i) {
            StereoFrame* const b = _buf[i];
            const int32_t size   = static_cast<int32_t>(_len[i]);
            const float inv_l8   = _inv_len[i] * 8.0f;
            const size_t bin_off = i * 8u;

            if (line_contiguous[i]) {
                const int32_t ws0 = s_blk.wr_start[i][0];
                const int32_t rem = size - ws0;
                if (static_cast<size_t>(rem) >= n) {
                    std::memcpy(b + ws0, s_blk.wr_val[i], n * sizeof(StereoFrame));
                }
                else {
                    const size_t first = static_cast<size_t>(rem);
                    std::memcpy(b + ws0, s_blk.wr_val[i], first * sizeof(StereoFrame));
                    std::memcpy(b, s_blk.wr_val[i] + first, (n - first) * sizeof(StereoFrame));
                }
                // Update LED cloud energy map (every 8 samples -> identical cadence)
                for (size_t k = 0; k < n; k += 8) {
                    const int32_t ws = s_blk.wr_start[i][k];
                    const size_t local_b = std::min<size_t>(7u, static_cast<size_t>(static_cast<float>(ws) * inv_l8));
                    const float mag = 0.5f * (std::fabs(s_blk.wr_val[i][k].l) + std::fabs(s_blk.wr_val[i][k].r));
                    _bin_rms[bin_off + local_b] += 0.04f * (mag - _bin_rms[bin_off + local_b]);
                }
            }
            else {
                for (size_t k = 0; k < n; ++k) {
                    const int32_t d = s_blk.wr_delta[i][k];
                    if (d <= 0) continue;
                    const int32_t ws = s_blk.wr_start[i][k];
                    const StereoFrame& fv = s_blk.wr_val[i][k];
                    if (d == 1) {
                        b[ws] = fv;
                    }
                    else if (d == 2) {
                        b[ws] = fv;
                        const int32_t w2 = rev ? ((ws == 0) ? (size - 1) : (ws - 1))
                                               : ((ws + 1 == size) ? 0 : (ws + 1));
                        b[w2] = fv;
                    }
                    else {
                        for (int32_t s = 0; s < d; ++s) {
                            int32_t idx = rev ? (ws - s) : (ws + s);
                            if (idx >= size) idx -= size;
                            else if (idx < 0) idx += size;
                            b[idx] = fv;
                        }
                    }
                    if ((++_rms_decim[i] & 7u) == 0u) {
                        const size_t local_b = std::min<size_t>(7u, static_cast<size_t>(static_cast<float>(ws) * inv_l8));
                        const float mag = 0.5f * (std::fabs(fv.l) + std::fabs(fv.r));
                        _bin_rms[bin_off + local_b] += 0.04f * (mag - _bin_rms[bin_off + local_b]);
                    }
                }
            }
        }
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
    BlockIn in {};
    in.dry_in = &dry_in;
    in.melt_in = &melt_in;
    in.rec_gate = &rec_gate;
    in.fb_gain = &fb_gain;
    in.erase_mult = &erase_mult;
    in.drift_unipolar = &drift_unipolar;
    in.grit_gate = nullptr;
    in.blur_norm = blur_norm;
    in.mod_depth_norm = mod_depth_norm;
    in.mod_rate_norm = mod_rate_norm;
    in.grit_mode_u8 = grit_mode_u8;
    in.frozen = frozen;
    in.smear_is_active_mode = true;

    StereoFrame out { 0.0f, 0.0f };
    process_block(in, &out, 1);
    return out;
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

#ifdef COSMOS_UNIT_TEST
void SmearEngine::poison_scratch_for_test(const uint32_t even_word, const uint32_t odd_word)
{
    uint32_t* raw = reinterpret_cast<uint32_t*>(&s_blk);
    const size_t nwords = sizeof(s_blk) / sizeof(uint32_t);
    for (size_t i = 0; i < nwords; ++i) {
        raw[i] = (i & 1u) ? odd_word : even_word;
    }
}
#endif
