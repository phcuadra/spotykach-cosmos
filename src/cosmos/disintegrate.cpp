#include "disintegrate.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

using namespace spotykach;

namespace {

static constexpr float kMinActiveIntensity = 0.005f;
static constexpr float kSilenceFloor       = 1.0e-5f;
static constexpr float kCrackleGateFloor   = 0.0025f;

// Patch width spans ~16 ms (750 samples) at character=0 to ~1.33 s (64000 samples) at character=1
static constexpr float kMaxSpatialFreq = 1.0f / 750.0f;
static constexpr float kMinSpatialFreq = 1.0f / 64000.0f;

inline float fast_clamp(const float v, const float lo, const float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float smoothstep01(const float t)
{
    const float c = fast_clamp(t, 0.0f, 1.0f);
    return c * c * (3.0f - 2.0f * c);
}

inline float hash01(const int32_t n, const uint32_t seed)
{
    uint32_t h = static_cast<uint32_t>(n) * 0x9E3779B1u ^ seed;
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
}

inline float smooth_noise_1d(const float x, const uint32_t seed)
{
    int32_t i = static_cast<int32_t>(x);
    if (x < static_cast<float>(i)) --i;
    const float f = x - static_cast<float>(i);
    const float u = f * f * (3.0f - 2.0f * f);
    const float a = hash01(i, seed);
    const float b = hash01(i + 1, seed);
    return a + u * (b - a);
}

inline float eval_oxide_flake(const float pos, const float detail_phase, const uint32_t seed)
{
    const float coarse = smooth_noise_1d(pos, seed);
    const float fine   = smooth_noise_1d(pos * 2.73f + detail_phase, seed ^ 0xA53C9E47u);
    const float field  = 0.72f * coarse + 0.28f * fine;

    const float raw = fast_clamp((field - 0.51f) * 3.2f, 0.0f, 1.0f);
    return smoothstep01(raw);
}

inline float soft_clip_guard(const float x)
{
    if (x > 1.2f) return 1.2f;
    if (x < -1.2f) return -1.2f;
    return x;
}

// Division-free odd-symmetric tape saturation (~1/(1 + sat*x^2) within 2%, zero vdiv.f32)
inline float fast_tape_sat(const float x, const float sat)
{
    const float u = std::fmin(0.65f, sat * x * x);
    return x * (1.0f - u * (1.0f - 0.65f * u));
}

} // namespace

Disintegrate::Disintegrate():
_sample_rate            { 48000.0f },
_intensity              { 0.30f },
_character              { 0.45f },
_mix                    { 0.40f },
_gate                   { 0.0f },
_rate                   { 0.0f },
_spatial_freq           { 1.0f / 6900.0f },
_drift_inc              { 1.5e-6f },
_stereo_link            { 0.64f },
_drift_phase            { 0.0f },
_detail_phase           { 17.3f },
_dust_lp_l              { 0.0f },
_dust_lp_r              { 0.0f },
_activity               { 0.0f },
_active_flake           { 0.0f },
_health_sum             { static_cast<double>(kHealthBins) },
_rng_state              { 0x6D2B79F5u },
_tape_seed_l            { 0x1F83D9ABu },
_tape_seed_r            { 0x5BE0CD19u },
_cached_loop_len        { 0, 0, 0, 0 },
_cached_span            { 0, 0, 0, 0 },
_cached_bins_per_frame  { 0.0f, 0.0f, 0.0f, 0.0f },
_cached_flake_l         { 0.0f, 0.0f, 0.0f, 0.0f },
_cached_flake_r         { 0.0f, 0.0f, 0.0f, 0.0f },
_last_flake_idx         { -1000, -1000, -1000, -1000 },
_flake_decim            { 0, 4, 8, 12 },
_tank_map_decim         { 0 }
{
    _health.fill(1.0f);
    _flake_spark.fill(0.0f);
    _apply();
}

void Disintegrate::init(const float sample_rate, const uint32_t seed_salt)
{
    _sample_rate = sample_rate > 1000.0f ? sample_rate : 48000.0f;
    _rng_state = seed_salt ? seed_salt : 0x6D2B79F5u;
    reset_tape();
    _apply();
}

void Disintegrate::reset_tape()
{
    _tape_seed_l = _next_u32() | 1u;
    _tape_seed_r = _next_u32() | 1u;
    _drift_phase = 0.0f;
    _detail_phase = 17.3f;
    _dust_lp_l = 0.0f;
    _dust_lp_r = 0.0f;
    _activity = 0.0f;
    _active_flake = 0.0f;
    _health_sum = static_cast<double>(kHealthBins);
    _tank_map_decim = 0;
    for (size_t q = 0; q < 4; ++q) {
        _cached_flake_l[q] = 0.0f;
        _cached_flake_r[q] = 0.0f;
        _last_flake_idx[q] = -1000;
        _flake_decim[q] = static_cast<uint8_t>(q * 4u);
    }
    _health.fill(1.0f);
    _flake_spark.fill(0.0f);
}

void Disintegrate::decay_flake_sparks(const float factor)
{
    for (float& s : _flake_spark) {
        s *= factor;
        if (s < 0.004f) s = 0.0f;
    }
}

float Disintegrate::visual_flake_at(const float norm_pos, const size_t loop_len) const
{
    if (loop_len < 8) return 0.0f;
    int32_t fl = static_cast<int32_t>(norm_pos);
    if (norm_pos < static_cast<float>(fl)) --fl;
    const float p = norm_pos - static_cast<float>(fl);
    const float sample_pos = p * static_cast<float>(loop_len);
    const float pos = sample_pos * _spatial_freq + _drift_phase;
    return eval_oxide_flake(pos, _detail_phase, _tape_seed_l);
}

void Disintegrate::set_intensity(const float norm)
{
    _intensity = fast_clamp(norm, 0.0f, 1.0f);
    _apply();
}

void Disintegrate::set_character(const float norm)
{
    _character = fast_clamp(norm, 0.0f, 1.0f);
    for (size_t q = 0; q < 4; ++q) {
        _last_flake_idx[q] = -1000;
        _flake_decim[q] = static_cast<uint8_t>(q * 4u);
    }
    _apply();
}

void Disintegrate::set_mix(const float norm)
{
    _mix = fast_clamp(norm, 0.0f, 1.0f);
    _apply();
}

void Disintegrate::_apply()
{
    if (_intensity < kMinActiveIntensity) {
        _rate = 0.0f;
    }
    else {
        _rate = 0.14f * _intensity + 0.86f * (_intensity * _intensity);
    }

    const float log_ratio = std::log(kMinSpatialFreq / kMaxSpatialFreq);
    _spatial_freq = kMaxSpatialFreq * std::exp(_character * log_ratio);

    // Slow boundary creep keeps weak spots physically anchored over many passes
    _drift_inc = (0.008f + 0.037f * _rate) / _sample_rate;
    _stereo_link = 0.35f + 0.65f * _character;
}

uint32_t Disintegrate::_next_u32()
{
    uint32_t x = _rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    _rng_state = x ? x : 0x6D2B79F5u;
    return _rng_state;
}

float Disintegrate::_next_bipolar()
{
    return static_cast<float>(static_cast<int32_t>(_next_u32() >> 8)) * (1.0f / 8388608.0f) - 1.0f;
}

float Disintegrate::health_at(const float norm_pos) const
{
    int32_t fl = static_cast<int32_t>(norm_pos);
    if (norm_pos < static_cast<float>(fl)) --fl;
    const float p = norm_pos - static_cast<float>(fl);
    const float fidx = p * static_cast<float>(kHealthBins);
    const int32_t fi = static_cast<int32_t>(fidx);
    const size_t i0 = static_cast<size_t>(fi) & (kHealthBins - 1);
    const size_t i1 = (i0 + 1) & (kHealthBins - 1);
    const float frac = fidx - static_cast<float>(fi);
    return _health[i0] + frac * (_health[i1] - _health[i0]);
}

float Disintegrate::health_bin32(const size_t bin32) const
{
    if (bin32 >= kSparkBins) return 1.0f;
    const size_t base = bin32 << 3;
    float sum = 0.0f;
    for (size_t k = 0; k < 8; ++k) {
        sum += _health[base + k];
    }
    return sum * 0.125f;
}

float Disintegrate::mean_health() const
{
    return fast_clamp(static_cast<float>(_health_sum * (1.0 / static_cast<double>(kHealthBins))), 0.0f, 1.0f);
}

void Disintegrate::restore_health_at(const size_t loop_len,
                                     const int32_t idx,
                                     const float amount,
                                     const size_t map_offset,
                                     const size_t map_span)
{
    if (loop_len < 8 || amount <= 0.0001f || map_span == 0 || map_offset >= kHealthBins) return;
    const size_t eff_span = std::min(map_span, kHealthBins - map_offset);
    const size_t q = (map_offset >> 6) & 3u;
    if (loop_len != _cached_loop_len[q] || eff_span != _cached_span[q]) {
        _cached_loop_len[q] = loop_len;
        _cached_span[q] = eff_span;
        _cached_bins_per_frame[q] = static_cast<float>(eff_span) / static_cast<float>(loop_len);
        _last_flake_idx[q] = -1000;
        _flake_decim[q] = static_cast<uint8_t>(q * 4u);
    }
    const float bins_per_frame = _cached_bins_per_frame[q];

    const int32_t size = static_cast<int32_t>(loop_len);
    int32_t i0 = idx;
    if (i0 >= size) { i0 -= size; if (i0 >= size) i0 %= size; }
    else if (i0 < 0) { i0 += size; if (i0 < 0) { i0 %= size; if (i0 < 0) i0 += size; } }

    const size_t local_bin = std::min<size_t>(eff_span - 1, static_cast<size_t>(static_cast<float>(i0) * bins_per_frame));
    const size_t bin = map_offset + local_bin;
    if (bin < kHealthBins) {
        const float prev_h = _health[bin];
        if (prev_h < 1.0f) {
            const float c = fast_clamp(amount * 0.04f, 0.0f, 1.0f);
            const float next_h = prev_h + c * (1.0f - prev_h);
            _health[bin] = next_h;
            _health_sum += static_cast<double>(next_h) - static_cast<double>(prev_h);
        }
    }
}

void Disintegrate::erode_frame(StereoFrame* buf,
                               const size_t loop_len,
                               const int32_t idx,
                               const float weight,
                               const float rate_scale,
                               const bool drive_only,
                               const size_t map_offset,
                               const size_t map_span)
{
    if (buf == nullptr || loop_len < 8 || _rate <= 0.0f || map_span == 0 || map_offset >= kHealthBins) return;

    const float eff = fast_clamp(weight * _gate, 0.0f, 1.0f);
    if (eff <= 0.0001f) {
        _active_flake *= 0.998f;
        return;
    }

    const size_t eff_span = std::min(map_span, kHealthBins - map_offset);
    const size_t q = (map_offset >> 6) & 3u;
    if (loop_len != _cached_loop_len[q] || eff_span != _cached_span[q]) {
        _cached_loop_len[q] = loop_len;
        _cached_span[q] = eff_span;
        _cached_bins_per_frame[q] = static_cast<float>(eff_span) / static_cast<float>(loop_len);
        _last_flake_idx[q] = -1000;
        _flake_decim[q] = static_cast<uint8_t>(q * 4u);
    }
    const float bins_per_frame = _cached_bins_per_frame[q];

    const float eff_rate = fast_clamp(_rate * rate_scale, 0.0f, 1.5f);
    const int32_t size = static_cast<int32_t>(loop_len);
    int32_t i0 = idx;
    if (i0 >= size) { i0 -= size; if (i0 >= size) i0 %= size; }
    else if (i0 < 0) { i0 += size; if (i0 < 0) { i0 %= size; if (i0 < 0) i0 += size; } }

    const size_t local_bin = std::min<size_t>(eff_span - 1, static_cast<size_t>(static_cast<float>(i0) * bins_per_frame));
    const size_t bin = map_offset + local_bin;

    float xl = buf[i0].l;
    float xr = buf[i0].r;

    if (drive_only) {
        // Warm analog tape drive + gentle patina without deep oxide dropouts
        const int32_t im1 = (i0 == 0) ? (size - 1) : (i0 - 1);
        const int32_t ip1 = (i0 + 1 == size) ? 0 : (i0 + 1);
        const float kappa = fast_clamp(eff * eff_rate * (0.04f + 0.16f * _mix), 0.0f, 0.25f);
        xl += kappa * (0.5f * (buf[im1].l + buf[ip1].l) - xl);
        xr += kappa * (0.5f * (buf[im1].r + buf[ip1].r) - xr);

        const float sat = eff * eff_rate * (0.25f + 0.75f * _mix) * 0.65f;
        xl = fast_tape_sat(xl, sat);
        xr = fast_tape_sat(xr, sat);

        buf[i0].l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
        buf[i0].r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
        const size_t sbin = bin >> 3;
        if (sbin < kSparkBins) {
            const float sp = eff * 0.45f;
            if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;
        }
        _last_flake_idx[q] = -1000;
        _flake_decim[q] = static_cast<uint8_t>(q * 4u);
        return;
    }

    // 1. Spatially persistent, C1-periodic oxide flaking field (staggered 16x decimation per quadrant;
    //    immediately re-evaluated on any spatial jump, loop-length change, or Grit mode switch)
    float flake_l = _cached_flake_l[q];
    float flake_r = _cached_flake_r[q];
    const bool invalid_last = (_last_flake_idx[q] < 0) || (_last_flake_idx[q] >= size);
    const int32_t idx_diff = invalid_last ? 0 : std::abs(i0 - _last_flake_idx[q]);
    const bool spatial_jump = invalid_last || ((idx_diff > 8) && (size - idx_diff > 8));
    const uint8_t decim = _flake_decim[q]++;
    if (spatial_jump || (decim & 15u) == 0u) {
        if (spatial_jump) _flake_decim[q] = static_cast<uint8_t>((q * 4u) + 1u);
        const float line_phase_salt = static_cast<float>(map_offset) * 0.213f;
        const float pos = static_cast<float>(i0) * _spatial_freq + _drift_phase + line_phase_salt;
        flake_l = eval_oxide_flake(pos, _detail_phase, _tape_seed_l);
        flake_r = eval_oxide_flake(pos, _detail_phase + 5.17f, _tape_seed_r);

        const int32_t seam_len = std::min<int32_t>(2048, size >> 2);
        const int32_t seam_start = size - seam_len;
        if (seam_len > 16 && i0 >= seam_start) {
            const float seam_t = smoothstep01(static_cast<float>(i0 - seam_start) / static_cast<float>(seam_len));
            const float wrapped_pos = static_cast<float>(i0 - size) * _spatial_freq + _drift_phase + line_phase_salt;
            const float wrap_l = eval_oxide_flake(wrapped_pos, _detail_phase, _tape_seed_l);
            const float wrap_r = eval_oxide_flake(wrapped_pos, _detail_phase + 5.17f, _tape_seed_r);
            flake_l += seam_t * (wrap_l - flake_l);
            flake_r += seam_t * (wrap_r - flake_r);
        }

        flake_r = flake_r + _stereo_link * (flake_l - flake_r);
        _cached_flake_l[q] = flake_l;
        _cached_flake_r[q] = flake_r;
    }
    _last_flake_idx[q] = i0;
    const float flake_avg = 0.5f * (flake_l + flake_r);

    const float span_scale = static_cast<float>(eff_span) * (1.0f / static_cast<float>(kHealthBins));
    _drift_phase += _drift_inc * eff * span_scale;
    if (_drift_phase >= 4096.0f) _drift_phase -= 4096.0f;
    _detail_phase += _drift_inc * 1.618f * eff * span_scale;
    if (_detail_phase >= 4096.0f) _detail_phase -= 4096.0f;

    _activity += (0.002f * span_scale) * (flake_avg - _activity);
    _active_flake += (0.0012f * span_scale) * (flake_avg * eff - _active_flake);

    // 2. Progressive High-Frequency Dulling (zero-phase convex stride-1 + stride-3 waveform diffusion)
    const int32_t im1 = (i0 == 0) ? (size - 1) : (i0 - 1);
    const int32_t ip1 = (i0 + 1 == size) ? 0 : (i0 + 1);
    int32_t im3 = i0 - 3;
    if (im3 < 0) im3 += size;
    int32_t ip3 = i0 + 3;
    if (ip3 >= size) ip3 -= size;

    const float wear_base = eff * (0.06f + 0.94f * eff_rate) * (0.08f + 0.92f * _mix);
    const float kappa_l = fast_clamp(wear_base * (0.75f + 1.45f * flake_l), 0.0f, 0.48f);
    const float kappa_r = fast_clamp(wear_base * (0.75f + 1.45f * flake_r), 0.0f, 0.48f);

    const float lap1_l = 0.5f * (buf[im1].l + buf[ip1].l) - xl;
    const float lap3_l = 0.5f * (buf[im3].l + buf[ip3].l) - xl;
    xl += kappa_l * (0.65f * lap1_l + 0.35f * lap3_l * _mix);

    const float lap1_r = 0.5f * (buf[im1].r + buf[ip1].r) - xr;
    const float lap3_r = 0.5f * (buf[im3].r + buf[ip3].r) - xr;
    xr += kappa_r * (0.65f * lap1_r + 0.35f * lap3_r * _mix);

    // 3. Oxide Dropouts / Flaking
    const float env_l = std::fabs(xl);
    const float env_r = std::fabs(xr);
    const float thin_l = 1.0f + 0.65f * (1.0f - fast_clamp(env_l * 6.67f, 0.0f, 1.0f));
    const float thin_r = 1.0f + 0.65f * (1.0f - fast_clamp(env_r * 6.67f, 0.0f, 1.0f));

    const float loss_l = fast_clamp(eff * eff_rate * (0.016f + 0.58f * flake_l * thin_l), 0.0f, 0.75f);
    const float loss_r = fast_clamp(eff * eff_rate * (0.016f + 0.58f * flake_r * thin_r), 0.0f, 0.75f);
    xl *= (1.0f - loss_l);
    xr *= (1.0f - loss_r);

    // Update cumulative 256-bin oxide health map & 32-bin live flaking spark map
    if (bin < kHealthBins) {
        const float loss_avg = 0.5f * (loss_l + loss_r);
        const float step_decay = loss_avg * (bins_per_frame < 1.0f ? bins_per_frame : 1.0f);
        const float prev_h = _health[bin];
        const float next_h = std::fmax(0.0f, prev_h * (1.0f - step_decay));
        _health[bin] = next_h;
        _health_sum += static_cast<double>(next_h) - static_cast<double>(prev_h);

        const size_t sbin = bin >> 3;
        const float sp = flake_avg * eff;
        if (sp > _flake_spark[sbin]) {
            _flake_spark[sbin] = sp;
        }
    }

    // 4. Subtle Odd-Symmetric Tape Compression / Saturation Warmth (zero DC, zero division)
    const float sat = eff * eff_rate * _mix * 0.24f;
    if (sat > 0.0f) {
        xl = fast_tape_sat(xl, sat);
        xr = fast_tape_sat(xr, sat);
    }

    // 5. Oxide Asperity Micro-Crackle (envelope-gated warm dust)
    if (_mix > 0.01f && (env_l > kCrackleGateFloor || env_r > kCrackleGateFloor)) {
        float imp_l = 0.0f;
        float imp_r = 0.0f;
        if ((_next_u32() & 0xFFu) == 0u) {
            imp_l = _next_bipolar();
            imp_r = _stereo_link * imp_l + (1.0f - _stereo_link) * _next_bipolar();
        }
        _dust_lp_l += 0.32f * (imp_l - _dust_lp_l);
        _dust_lp_r += 0.32f * (imp_r - _dust_lp_r);

        const float crackle_scale = eff * _mix * (0.30f + 0.70f * _intensity);
        if (env_l > kCrackleGateFloor) {
            xl += _dust_lp_l * crackle_scale * (0.012f + 0.045f * flake_l) * env_l;
        }
        if (env_r > kCrackleGateFloor) {
            xr += _dust_lp_r * crackle_scale * (0.012f + 0.045f * flake_r) * env_r;
        }
    }

    buf[i0].l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
    buf[i0].r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
}

void Disintegrate::erode_tank4(StereoFrame (&frames)[4],
                               StereoFrame (&wear_lp)[4],
                               const size_t (&lens)[4],
                               const int32_t (&idxs)[4],
                               const int32_t (&deltas)[4],
                               const float (&rate_scales)[4],
                               const uint8_t erode_mask,
                               const bool drive_only)
{
    if (_rate <= 0.0f || erode_mask == 0u) return;

    const float eff = fast_clamp(_gate, 0.0f, 1.0f);
    if (eff <= 0.0001f) {
        _active_flake *= 0.998f;
        for (size_t i = 0; i < 4; ++i) wear_lp[i] = frames[i];
        return;
    }

    const bool update_map = ((_tank_map_decim++ & 7u) == 0u);

    if (drive_only) {
        for (size_t i = 0; i < 4; ++i) {
            if ((erode_mask & (1u << i)) == 0u || lens[i] < 8) {
                wear_lp[i] = frames[i];
                continue;
            }
            const float eff_rate = fast_clamp(_rate * rate_scales[i], 0.0f, 1.5f);
            const float lp_a = 1.0f - fast_clamp(eff * eff_rate * (0.04f + 0.16f * _mix), 0.0f, 0.25f);
            wear_lp[i].l += lp_a * (frames[i].l - wear_lp[i].l);
            wear_lp[i].r += lp_a * (frames[i].r - wear_lp[i].r);
            const float sat = eff * eff_rate * (0.25f + 0.75f * _mix) * 0.65f;
            const float xl = fast_tape_sat(wear_lp[i].l, sat);
            const float xr = fast_tape_sat(wear_lp[i].r, sat);
            frames[i].l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
            frames[i].r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);

            if (update_map) {
                if (lens[i] != _cached_loop_len[i] || _cached_span[i] != 64u) {
                    _cached_loop_len[i] = lens[i];
                    _cached_span[i] = 64u;
                    _cached_bins_per_frame[i] = 64.0f / static_cast<float>(lens[i]);
                }
                const int32_t sz = static_cast<int32_t>(lens[i]);
                const int32_t i0 = (idxs[i] >= 0 && idxs[i] < sz) ? idxs[i] : 0;
                const size_t local_bin = std::min<size_t>(63u, static_cast<size_t>(static_cast<float>(i0) * _cached_bins_per_frame[i]));
                const size_t sbin = (i * 64u + local_bin) >> 3;
                if (sbin < kSparkBins) {
                    const float sp = eff * 0.45f;
                    if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;
                }
            }
            _last_flake_idx[i] = -1000;
            _flake_decim[i] = static_cast<uint8_t>(i * 4u);
        }
        return;
    }

    // Advance spatial boundary creep once per sample for the 4-line tank
    _drift_phase += _drift_inc * eff;
    if (_drift_phase >= 4096.0f) _drift_phase -= 4096.0f;
    _detail_phase += _drift_inc * 1.618f * eff;
    if (_detail_phase >= 4096.0f) _detail_phase -= 4096.0f;

    float flake_sum = 0.0f;
    int active_count = 0;
    const float mix_wear = 0.08f + 0.92f * _mix;

    for (size_t i = 0; i < 4; ++i) {
        if ((erode_mask & (1u << i)) == 0u || lens[i] < 8) {
            wear_lp[i] = frames[i];
            continue;
        }

        if (lens[i] != _cached_loop_len[i] || _cached_span[i] != 64u) {
            _cached_loop_len[i] = lens[i];
            _cached_span[i] = 64u;
            _cached_bins_per_frame[i] = 64.0f / static_cast<float>(lens[i]);
            _last_flake_idx[i] = -1000;
            _flake_decim[i] = static_cast<uint8_t>(i * 4u);
        }

        const int32_t size = static_cast<int32_t>(lens[i]);
        const int32_t i0 = (idxs[i] >= 0 && idxs[i] < size) ? idxs[i] : 0;

        // Permanently staggered 16x decimation: quadrants 0..3 refresh 4 samples apart, never colliding
        float flake_l = _cached_flake_l[i];
        float flake_r = _cached_flake_r[i];
        const bool invalid_last = (_last_flake_idx[i] < 0) || (_last_flake_idx[i] >= size);
        const int32_t idx_diff = invalid_last ? 0 : std::abs(i0 - _last_flake_idx[i]);
        const bool spatial_jump = invalid_last || ((idx_diff > 8) && (size - idx_diff > 8));
        const uint8_t decim = _flake_decim[i]++;
        if (spatial_jump || (decim & 15u) == 0u) {
            if (spatial_jump) _flake_decim[i] = static_cast<uint8_t>((i * 4u) + 1u);
            const float line_phase_salt = static_cast<float>(i * 64u) * 0.213f;
            const float pos = static_cast<float>(i0) * _spatial_freq + _drift_phase + line_phase_salt;
            flake_l = eval_oxide_flake(pos, _detail_phase, _tape_seed_l);
            flake_r = eval_oxide_flake(pos, _detail_phase + 5.17f, _tape_seed_r);

            const int32_t seam_len = std::min<int32_t>(2048, size >> 2);
            const int32_t seam_start = size - seam_len;
            if (seam_len > 16 && i0 >= seam_start) {
                const float seam_t = smoothstep01(static_cast<float>(i0 - seam_start) / static_cast<float>(seam_len));
                const float wrapped_pos = static_cast<float>(i0 - size) * _spatial_freq + _drift_phase + line_phase_salt;
                const float wrap_l = eval_oxide_flake(wrapped_pos, _detail_phase, _tape_seed_l);
                const float wrap_r = eval_oxide_flake(wrapped_pos, _detail_phase + 5.17f, _tape_seed_r);
                flake_l += seam_t * (wrap_l - flake_l);
                flake_r += seam_t * (wrap_r - flake_r);
            }

            flake_r = flake_r + _stereo_link * (flake_l - flake_r);
            _cached_flake_l[i] = flake_l;
            _cached_flake_r[i] = flake_r;
        }
        _last_flake_idx[i] = i0;

        const float eff_rate = fast_clamp(_rate * rate_scales[i], 0.0f, 1.5f);
        const float wear_base = eff * (0.06f + 0.94f * eff_rate) * mix_wear;
        const float lp_al = 1.0f - fast_clamp(wear_base * (0.55f + 1.15f * flake_l), 0.0f, 0.58f);
        const float lp_ar = 1.0f - fast_clamp(wear_base * (0.55f + 1.15f * flake_r), 0.0f, 0.58f);

        wear_lp[i].l += lp_al * (frames[i].l - wear_lp[i].l);
        wear_lp[i].r += lp_ar * (frames[i].r - wear_lp[i].r);
        float xl = wear_lp[i].l;
        float xr = wear_lp[i].r;

        const float env_l = std::fabs(xl);
        const float env_r = std::fabs(xr);
        const float thin_l = 1.0f + 0.65f * (1.0f - fast_clamp(env_l * 6.67f, 0.0f, 1.0f));
        const float thin_r = 1.0f + 0.65f * (1.0f - fast_clamp(env_r * 6.67f, 0.0f, 1.0f));

        const float er_eff = eff * eff_rate;
        const float loss_l = fast_clamp(er_eff * (0.016f + 0.58f * flake_l * thin_l), 0.0f, 0.75f);
        const float loss_r = fast_clamp(er_eff * (0.016f + 0.58f * flake_r * thin_r), 0.0f, 0.75f);
        xl *= (1.0f - loss_l);
        xr *= (1.0f - loss_r);

        const float sat = er_eff * _mix * 0.24f;
        if (sat > 0.0f) {
            xl = fast_tape_sat(xl, sat);
            xr = fast_tape_sat(xr, sat);
        }

        frames[i].l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
        frames[i].r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);

        const float flake_avg = 0.5f * (flake_l + flake_r);
        flake_sum += flake_avg;
        ++active_count;

        // 8x decimated health/spark map update scaled by deltas[i] (accurate across 0.25x..3.0x varispeed)
        if (update_map) {
            const size_t local_bin = std::min<size_t>(63u, static_cast<size_t>(static_cast<float>(i0) * _cached_bins_per_frame[i]));
            const size_t bin = i * 64u + local_bin;
            const float loss_avg = 0.5f * (loss_l + loss_r);
            const float d_scale = 8.0f * static_cast<float>(deltas[i] > 1 ? deltas[i] : 1);
            const float step_decay = std::fmin(0.95f, loss_avg * _cached_bins_per_frame[i] * d_scale);
            const float prev_h = _health[bin];
            const float next_h = std::fmax(0.0f, prev_h * (1.0f - step_decay));
            _health[bin] = next_h;
            _health_sum += static_cast<double>(next_h) - static_cast<double>(prev_h);

            const size_t sbin = bin >> 3;
            const float sp = flake_avg * eff;
            if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;
        }
    }

    if (active_count > 0) {
        static constexpr float kInvActive[5] = { 0.0f, 1.0f, 0.5f, 1.0f / 3.0f, 0.25f };
        const float mean_flake = flake_sum * kInvActive[active_count];
        _activity += 0.002f * (mean_flake - _activity);
        _active_flake += 0.0012f * (mean_flake * eff - _active_flake);

        // Once-per-sample warm oxide dust micro-crackle injected into foreground tank line 0
        if (_mix > 0.01f && (erode_mask & 1u) != 0u) {
            const float env0_l = std::fabs(frames[0].l);
            const float env0_r = std::fabs(frames[0].r);
            if (env0_l > kCrackleGateFloor || env0_r > kCrackleGateFloor) {
                float imp_l = 0.0f;
                float imp_r = 0.0f;
                if ((_next_u32() & 0xFFu) == 0u) {
                    imp_l = _next_bipolar();
                    imp_r = _stereo_link * imp_l + (1.0f - _stereo_link) * _next_bipolar();
                }
                _dust_lp_l += 0.32f * (imp_l - _dust_lp_l);
                _dust_lp_r += 0.32f * (imp_r - _dust_lp_r);
                const float crackle_scale = eff * _mix * (0.30f + 0.70f * _intensity);
                if (env0_l > kCrackleGateFloor) {
                    frames[0].l = soft_clip_guard(frames[0].l + _dust_lp_l * crackle_scale * (0.012f + 0.045f * _cached_flake_l[0]) * env0_l);
                }
                if (env0_r > kCrackleGateFloor) {
                    frames[0].r = soft_clip_guard(frames[0].r + _dust_lp_r * crackle_scale * (0.012f + 0.045f * _cached_flake_r[0]) * env0_r);
                }
            }
        }
    }
}

void Disintegrate::erode_tank4_block(StereoFrame (&wr_val)[4][96],
                                     const int32_t (&wr_start)[4][96],
                                     const int32_t (&wr_delta)[4][96],
                                     StereoFrame (&wear_lp)[4],
                                     const size_t (&lens)[4],
                                     const float (&rate_scales)[4],
                                     const float eff_gate,
                                     const size_t n,
                                     const uint8_t erode_mask,
                                     const bool drive_only)
{
    if (n == 0 || _rate <= 0.0f || erode_mask == 0u) return;

    const float eff = fast_clamp(eff_gate, 0.0f, 1.0f);
    if (eff <= 0.0001f) {
        decay_idle_block(n);
        for (size_t i = 0; i < 4; ++i) {
            for (size_t k = n; k > 0; --k) {
                if (wr_delta[i][k - 1] > 0) {
                    wear_lp[i] = wr_val[i][k - 1];
                    break;
                }
            }
        }
        return;
    }

    if (drive_only) {
        for (size_t i = 0; i < 4; ++i) {
            if ((erode_mask & (1u << i)) == 0u || lens[i] < 8) {
                for (size_t k = n; k > 0; --k) {
                    if (wr_delta[i][k - 1] > 0) {
                        wear_lp[i] = wr_val[i][k - 1];
                        break;
                    }
                }
                continue;
            }
            const float eff_rate = fast_clamp(_rate * rate_scales[i], 0.0f, 1.5f);
            const float lp_a = 1.0f - fast_clamp(eff * eff_rate * (0.04f + 0.16f * _mix), 0.0f, 0.25f);
            const float sat = eff * eff_rate * (0.25f + 0.75f * _mix) * 0.65f;
            float wlp_l = wear_lp[i].l;
            float wlp_r = wear_lp[i].r;
            int32_t last_ws = -1;
            for (size_t k = 0; k < n; ++k) {
                if (wr_delta[i][k] <= 0) continue;
                last_ws = wr_start[i][k];
                StereoFrame& f = wr_val[i][k];
                wlp_l += lp_a * (f.l - wlp_l);
                wlp_r += lp_a * (f.r - wlp_r);
                const float xl = fast_tape_sat(wlp_l, sat);
                const float xr = fast_tape_sat(wlp_r, sat);
                f.l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
                f.r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
            }
            wear_lp[i] = { wlp_l, wlp_r };
            if (last_ws >= 0) {
                if (lens[i] != _cached_loop_len[i] || _cached_span[i] != 64u) {
                    _cached_loop_len[i] = lens[i];
                    _cached_span[i] = 64u;
                    _cached_bins_per_frame[i] = 64.0f / static_cast<float>(lens[i]);
                }
                const size_t local_bin = std::min<size_t>(63u, static_cast<size_t>(static_cast<float>(last_ws) * _cached_bins_per_frame[i]));
                const size_t sbin = (i * 64u + local_bin) >> 3;
                if (sbin < kSparkBins) {
                    const float sp = eff * 0.45f;
                    if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;
                }
            }
            _last_flake_idx[i] = -1000;
            _flake_decim[i] = static_cast<uint8_t>(i * 4u);
        }
        return;
    }

    // Advance spatial boundary creep once for the entire block
    const float nf = static_cast<float>(n);
    _drift_phase += _drift_inc * eff * nf;
    if (_drift_phase >= 4096.0f) _drift_phase -= 4096.0f;
    _detail_phase += _drift_inc * 1.618f * eff * nf;
    if (_detail_phase >= 4096.0f) _detail_phase -= 4096.0f;

    const float mix_wear = 0.08f + 0.92f * _mix;
    const float spatial_freq = _spatial_freq;
    const float drift_ph = _drift_phase;
    const float detail_ph = _detail_phase;
    const float stereo_link = _stereo_link;
    const uint32_t seed_l = _tape_seed_l;
    const uint32_t seed_r = _tape_seed_r;

    float flake_sum = 0.0f;
    int   active_count = 0;

    static constexpr size_t kSubChunk = 32; // ~0.67 ms oxide field & health-map sub-chunk

    for (size_t i = 0; i < 4; ++i) {
        if ((erode_mask & (1u << i)) == 0u || lens[i] < 8) {
            for (size_t k = n; k > 0; --k) {
                if (wr_delta[i][k - 1] > 0) {
                    wear_lp[i] = wr_val[i][k - 1];
                    break;
                }
            }
            continue;
        }

        if (lens[i] != _cached_loop_len[i] || _cached_span[i] != 64u) {
            _cached_loop_len[i] = lens[i];
            _cached_span[i] = 64u;
            _cached_bins_per_frame[i] = 64.0f / static_cast<float>(lens[i]);
            _last_flake_idx[i] = -1000;
            _flake_decim[i] = static_cast<uint8_t>(i * 4u);
        }

        const int32_t size = static_cast<int32_t>(lens[i]);
        const int32_t seam_len = std::min<int32_t>(2048, size >> 2);
        const int32_t seam_start = size - seam_len;
        const float inv_seam = (seam_len > 16) ? (1.0f / static_cast<float>(seam_len)) : 0.0f;
        const float line_phase_salt = static_cast<float>(i * 64u) * 0.213f;
        const float bins_pf = _cached_bins_per_frame[i];

        const float eff_rate = fast_clamp(_rate * rate_scales[i], 0.0f, 1.5f);
        const float er_eff   = eff * eff_rate;
        const float wear_base = eff * (0.06f + 0.94f * eff_rate) * mix_wear;
        const float sat      = er_eff * _mix * 0.24f;
        const bool  do_sat   = (sat > 0.0001f);

        float wlp_l = wear_lp[i].l;
        float wlp_r = wear_lp[i].r;
        float line_flake_acc = 0.0f;
        int   sub_count = 0;

        for (size_t s0 = 0; s0 < n; s0 += kSubChunk) {
            const size_t s1 = std::min<size_t>(n, s0 + kSubChunk);

            // Find first active write index in this sub-chunk and count total tank frames spanned
            int32_t rep_idx = -1;
            int32_t span_frames = 0;
            for (size_t k = s0; k < s1; ++k) {
                const int32_t d = wr_delta[i][k];
                if (d > 0) {
                    if (rep_idx < 0) rep_idx = wr_start[i][k];
                    span_frames += d;
                }
            }
            if (rep_idx < 0) continue;

            const int32_t i0 = (rep_idx >= 0 && rep_idx < size) ? rep_idx : 0;
            const float pos = static_cast<float>(i0) * spatial_freq + drift_ph + line_phase_salt;
            float flake_l = eval_oxide_flake(pos, detail_ph, seed_l);
            float flake_r = eval_oxide_flake(pos, detail_ph + 5.17f, seed_r);

            if (seam_len > 16 && i0 >= seam_start) {
                const float seam_t = smoothstep01(static_cast<float>(i0 - seam_start) * inv_seam);
                const float wrapped_pos = static_cast<float>(i0 - size) * spatial_freq + drift_ph + line_phase_salt;
                const float wrap_l = eval_oxide_flake(wrapped_pos, detail_ph, seed_l);
                const float wrap_r = eval_oxide_flake(wrapped_pos, detail_ph + 5.17f, seed_r);
                flake_l += seam_t * (wrap_l - flake_l);
                flake_r += seam_t * (wrap_r - flake_r);
            }
            flake_r = flake_r + stereo_link * (flake_l - flake_r);
            _cached_flake_l[i] = flake_l;
            _cached_flake_r[i] = flake_r;
            _last_flake_idx[i] = i0;

            const float lp_al = 1.0f - fast_clamp(wear_base * (0.55f + 1.15f * flake_l), 0.0f, 0.58f);
            const float lp_ar = 1.0f - fast_clamp(wear_base * (0.55f + 1.15f * flake_r), 0.0f, 0.58f);

            // Envelope-dependent oxide thinning evaluated once per 0.67 ms sub-chunk
            const float thin_l = 1.0f + 0.65f * (1.0f - fast_clamp(std::fabs(wlp_l) * 6.67f, 0.0f, 1.0f));
            const float thin_r = 1.0f + 0.65f * (1.0f - fast_clamp(std::fabs(wlp_r) * 6.67f, 0.0f, 1.0f));
            const float loss_l = fast_clamp(er_eff * (0.016f + 0.58f * flake_l * thin_l), 0.0f, 0.75f);
            const float loss_r = fast_clamp(er_eff * (0.016f + 0.58f * flake_r * thin_r), 0.0f, 0.75f);
            const float keep_l = 1.0f - loss_l;
            const float keep_r = 1.0f - loss_r;

            // Register-resident inner loop (all coefficients & LPF state live in FPU registers!)
            if (do_sat) {
                for (size_t k = s0; k < s1; ++k) {
                    if (wr_delta[i][k] <= 0) continue;
                    StereoFrame& f = wr_val[i][k];
                    wlp_l += lp_al * (f.l - wlp_l);
                    wlp_r += lp_ar * (f.r - wlp_r);
                    const float xl = fast_tape_sat(wlp_l * keep_l, sat);
                    const float xr = fast_tape_sat(wlp_r * keep_r, sat);
                    f.l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
                    f.r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
                }
            }
            else {
                for (size_t k = s0; k < s1; ++k) {
                    if (wr_delta[i][k] <= 0) continue;
                    StereoFrame& f = wr_val[i][k];
                    wlp_l += lp_al * (f.l - wlp_l);
                    wlp_r += lp_ar * (f.r - wlp_r);
                    const float xl = wlp_l * keep_l;
                    const float xr = wlp_r * keep_r;
                    f.l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
                    f.r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
                }
            }

            // Update 256-bin oxide health map & LED spark map once per sub-chunk (exact varispeed span scaling)
            const size_t local_bin = std::min<size_t>(63u, static_cast<size_t>(static_cast<float>(i0) * bins_pf));
            const size_t bin = i * 64u + local_bin;
            const float loss_avg = 0.5f * (loss_l + loss_r);
            const float step_decay = std::fmin(0.95f, loss_avg * bins_pf * static_cast<float>(span_frames));
            const float prev_h = _health[bin];
            const float next_h = std::fmax(0.0f, prev_h * (1.0f - step_decay));
            _health[bin] = next_h;
            _health_sum += static_cast<double>(next_h) - static_cast<double>(prev_h);

            const float flake_avg = 0.5f * (flake_l + flake_r);
            const size_t sbin = bin >> 3;
            const float sp = flake_avg * eff;
            if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;

            line_flake_acc += flake_avg;
            ++sub_count;
        }

        wear_lp[i] = { wlp_l, wlp_r };
        if (sub_count > 0) {
            static constexpr float kInvSub[4] = { 0.0f, 1.0f, 0.5f, 1.0f / 3.0f };
            flake_sum += line_flake_acc * kInvSub[sub_count <= 3 ? sub_count : 3];
            ++active_count;
        }
    }

    if (active_count > 0) {
        static constexpr float kInvActive[5] = { 0.0f, 1.0f, 0.5f, 1.0f / 3.0f, 0.25f };
        const float mean_flake = flake_sum * kInvActive[active_count];
        // Block-equivalent smoothing: 1 - (1 - 0.002)^n ~= 0.1748 @ n=96; 1 - (1 - 0.0012)^n ~= 0.1089 @ n=96
        const float a_act = (n == 96) ? 0.1748f : std::fmin(1.0f, 0.002f * nf);
        const float a_flk = (n == 96) ? 0.1089f : std::fmin(1.0f, 0.0012f * nf);
        _activity     += a_act * (mean_flake - _activity);
        _active_flake += a_flk * (mean_flake * eff - _active_flake);

        // Warm oxide dust micro-crackle injected into foreground tank line 0
        if (_mix > 0.01f && (erode_mask & 1u) != 0u) {
            const float crackle_scale = eff * _mix * (0.30f + 0.70f * _intensity);
            const float flk_gl = crackle_scale * (0.012f + 0.045f * _cached_flake_l[0]);
            const float flk_gr = crackle_scale * (0.012f + 0.045f * _cached_flake_r[0]);
            float dlp_l = _dust_lp_l;
            float dlp_r = _dust_lp_r;
            for (size_t k = 0; k < n; ++k) {
                if (wr_delta[0][k] <= 0) continue;
                StereoFrame& f0 = wr_val[0][k];
                const float env0_l = std::fabs(f0.l);
                const float env0_r = std::fabs(f0.r);
                if (env0_l > kCrackleGateFloor || env0_r > kCrackleGateFloor) {
                    float imp_l = 0.0f;
                    float imp_r = 0.0f;
                    if ((_next_u32() & 0xFFu) == 0u) {
                        imp_l = _next_bipolar();
                        imp_r = stereo_link * imp_l + (1.0f - stereo_link) * _next_bipolar();
                    }
                    dlp_l += 0.32f * (imp_l - dlp_l);
                    dlp_r += 0.32f * (imp_r - dlp_r);
                    if (env0_l > kCrackleGateFloor) f0.l = soft_clip_guard(f0.l + dlp_l * flk_gl * env0_l);
                    if (env0_r > kCrackleGateFloor) f0.r = soft_clip_guard(f0.r + dlp_r * flk_gr * env0_r);
                }
            }
            _dust_lp_l = dlp_l;
            _dust_lp_r = dlp_r;
        }
    }
}

void Disintegrate::erode_line_block(StereoFrame* wr_val,
                                    const int32_t* wr_start,
                                    const int32_t* wr_delta,
                                    StereoFrame& wear_lp,
                                    const size_t loop_len,
                                    const float rate_scale,
                                    const size_t n,
                                    const bool drive_only)
{
    if (n == 0 || loop_len < 8 || _rate <= 0.0f) return;

    const float eff = fast_clamp(_gate, 0.0f, 1.0f);
    if (eff <= 0.0001f) {
        decay_idle_block(n);
        for (size_t k = n; k > 0; --k) {
            if (wr_delta[k - 1] > 0) {
                wear_lp = wr_val[k - 1];
                break;
            }
        }
        return;
    }

    if (loop_len != _cached_loop_len[0] || _cached_span[0] != kHealthBins) {
        _cached_loop_len[0] = loop_len;
        _cached_span[0] = kHealthBins;
        _cached_bins_per_frame[0] = static_cast<float>(kHealthBins) / static_cast<float>(loop_len);
        _last_flake_idx[0] = -1000;
        _flake_decim[0] = 0u;
    }
    const float bins_pf = _cached_bins_per_frame[0];
    const int32_t size = static_cast<int32_t>(loop_len);

    if (drive_only) {
        const float eff_rate = fast_clamp(_rate * rate_scale, 0.0f, 1.5f);
        const float lp_a = 1.0f - fast_clamp(eff * eff_rate * (0.04f + 0.16f * _mix), 0.0f, 0.25f);
        const float sat = eff * eff_rate * (0.25f + 0.75f * _mix) * 0.65f;
        float wlp_l = wear_lp.l;
        float wlp_r = wear_lp.r;
        int32_t last_ws = -1;
        for (size_t k = 0; k < n; ++k) {
            if (wr_delta[k] <= 0) continue;
            last_ws = wr_start[k];
            StereoFrame& f = wr_val[k];
            wlp_l += lp_a * (f.l - wlp_l);
            wlp_r += lp_a * (f.r - wlp_r);
            const float xl = fast_tape_sat(wlp_l, sat);
            const float xr = fast_tape_sat(wlp_r, sat);
            f.l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
            f.r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
        }
        wear_lp = { wlp_l, wlp_r };
        if (last_ws >= 0) {
            const size_t bin = std::min<size_t>(kHealthBins - 1u, static_cast<size_t>(static_cast<float>(last_ws) * bins_pf));
            const size_t sbin = bin >> 3;
            if (sbin < kSparkBins) {
                const float sp = eff * 0.45f;
                if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;
            }
        }
        _last_flake_idx[0] = -1000;
        _flake_decim[0] = 0u;
        return;
    }

    const float nf = static_cast<float>(n);
    _drift_phase += _drift_inc * eff * nf;
    if (_drift_phase >= 4096.0f) _drift_phase -= 4096.0f;
    _detail_phase += _drift_inc * 1.618f * eff * nf;
    if (_detail_phase >= 4096.0f) _detail_phase -= 4096.0f;

    const float spatial_freq = _spatial_freq;
    const float drift_ph     = _drift_phase;
    const float detail_ph    = _detail_phase;
    const float stereo_link  = _stereo_link;
    const uint32_t seed_l    = _tape_seed_l;
    const uint32_t seed_r    = _tape_seed_r;

    const int32_t seam_len   = std::min<int32_t>(2048, size >> 2);
    const int32_t seam_start = size - seam_len;
    const float   inv_seam   = (seam_len > 16) ? (1.0f / static_cast<float>(seam_len)) : 0.0f;

    const float eff_rate  = fast_clamp(_rate * rate_scale, 0.0f, 1.5f);
    const float er_eff    = eff * eff_rate;
    const float wear_base = eff * (0.06f + 0.94f * eff_rate) * (0.08f + 0.92f * _mix);
    const float sat       = er_eff * _mix * 0.24f;
    const bool  do_sat    = (sat > 0.0001f);

    float wlp_l = wear_lp.l;
    float wlp_r = wear_lp.r;
    float flake_acc = 0.0f;
    int   sub_count = 0;

    static constexpr size_t kSubChunk = 32;
    for (size_t s0 = 0; s0 < n; s0 += kSubChunk) {
        const size_t s1 = std::min<size_t>(n, s0 + kSubChunk);
        int32_t rep_idx = -1;
        int32_t span_frames = 0;
        for (size_t k = s0; k < s1; ++k) {
            const int32_t d = wr_delta[k];
            if (d > 0) {
                if (rep_idx < 0) rep_idx = wr_start[k];
                span_frames += d;
            }
        }
        if (rep_idx < 0) continue;

        const int32_t i0 = (rep_idx >= 0 && rep_idx < size) ? rep_idx : 0;
        const float pos = static_cast<float>(i0) * spatial_freq + drift_ph;
        float flake_l = eval_oxide_flake(pos, detail_ph, seed_l);
        float flake_r = eval_oxide_flake(pos, detail_ph + 5.17f, seed_r);

        if (seam_len > 16 && i0 >= seam_start) {
            const float seam_t = smoothstep01(static_cast<float>(i0 - seam_start) * inv_seam);
            const float wrapped_pos = static_cast<float>(i0 - size) * spatial_freq + drift_ph;
            const float wrap_l = eval_oxide_flake(wrapped_pos, detail_ph, seed_l);
            const float wrap_r = eval_oxide_flake(wrapped_pos, detail_ph + 5.17f, seed_r);
            flake_l += seam_t * (wrap_l - flake_l);
            flake_r += seam_t * (wrap_r - flake_r);
        }
        flake_r = flake_r + stereo_link * (flake_l - flake_r);
        _cached_flake_l[0] = flake_l;
        _cached_flake_r[0] = flake_r;
        _last_flake_idx[0] = i0;

        const float lp_al = 1.0f - fast_clamp(wear_base * (0.55f + 1.15f * flake_l), 0.0f, 0.58f);
        const float lp_ar = 1.0f - fast_clamp(wear_base * (0.55f + 1.15f * flake_r), 0.0f, 0.58f);

        const float thin_l = 1.0f + 0.65f * (1.0f - fast_clamp(std::fabs(wlp_l) * 6.67f, 0.0f, 1.0f));
        const float thin_r = 1.0f + 0.65f * (1.0f - fast_clamp(std::fabs(wlp_r) * 6.67f, 0.0f, 1.0f));
        const float loss_l = fast_clamp(er_eff * (0.016f + 0.58f * flake_l * thin_l), 0.0f, 0.75f);
        const float loss_r = fast_clamp(er_eff * (0.016f + 0.58f * flake_r * thin_r), 0.0f, 0.75f);
        const float keep_l = 1.0f - loss_l;
        const float keep_r = 1.0f - loss_r;

        if (do_sat) {
            for (size_t k = s0; k < s1; ++k) {
                if (wr_delta[k] <= 0) continue;
                StereoFrame& f = wr_val[k];
                wlp_l += lp_al * (f.l - wlp_l);
                wlp_r += lp_ar * (f.r - wlp_r);
                const float xl = fast_tape_sat(wlp_l * keep_l, sat);
                const float xr = fast_tape_sat(wlp_r * keep_r, sat);
                f.l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
                f.r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
            }
        }
        else {
            for (size_t k = s0; k < s1; ++k) {
                if (wr_delta[k] <= 0) continue;
                StereoFrame& f = wr_val[k];
                wlp_l += lp_al * (f.l - wlp_l);
                wlp_r += lp_ar * (f.r - wlp_r);
                const float xl = wlp_l * keep_l;
                const float xr = wlp_r * keep_r;
                f.l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
                f.r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
            }
        }

        const size_t bin = std::min<size_t>(kHealthBins - 1u, static_cast<size_t>(static_cast<float>(i0) * bins_pf));
        const float loss_avg = 0.5f * (loss_l + loss_r);
        const float step_decay = std::fmin(0.95f, loss_avg * bins_pf * static_cast<float>(span_frames));
        const float prev_h = _health[bin];
        const float next_h = std::fmax(0.0f, prev_h * (1.0f - step_decay));
        _health[bin] = next_h;
        _health_sum += static_cast<double>(next_h) - static_cast<double>(prev_h);

        const float flake_avg = 0.5f * (flake_l + flake_r);
        const size_t sbin = bin >> 3;
        const float sp = flake_avg * eff;
        if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;

        flake_acc += flake_avg;
        ++sub_count;
    }

    wear_lp = { wlp_l, wlp_r };

    if (sub_count > 0) {
        static constexpr float kInvSub[4] = { 0.0f, 1.0f, 0.5f, 1.0f / 3.0f };
        const float mean_flake = flake_acc * kInvSub[sub_count <= 3 ? sub_count : 3];
        const float a_act = (n == 96u) ? 0.1748f : std::fmin(1.0f, 0.002f * nf);
        const float a_flk = (n == 96u) ? 0.1089f : std::fmin(1.0f, 0.0012f * nf);
        _activity     += a_act * (mean_flake - _activity);
        _active_flake += a_flk * (mean_flake * eff - _active_flake);

        if (_mix > 0.01f) {
            const float crackle_scale = eff * _mix * (0.30f + 0.70f * _intensity);
            const float flk_gl = crackle_scale * (0.012f + 0.045f * _cached_flake_l[0]);
            const float flk_gr = crackle_scale * (0.012f + 0.045f * _cached_flake_r[0]);
            float dlp_l = _dust_lp_l;
            float dlp_r = _dust_lp_r;
            for (size_t k = 0; k < n; ++k) {
                if (wr_delta[k] <= 0) continue;
                StereoFrame& f = wr_val[k];
                const float env_l = std::fabs(f.l);
                const float env_r = std::fabs(f.r);
                if (env_l > kCrackleGateFloor || env_r > kCrackleGateFloor) {
                    float imp_l = 0.0f;
                    float imp_r = 0.0f;
                    if ((_next_u32() & 0xFFu) == 0u) {
                        imp_l = _next_bipolar();
                        imp_r = stereo_link * imp_l + (1.0f - stereo_link) * _next_bipolar();
                    }
                    dlp_l += 0.32f * (imp_l - dlp_l);
                    dlp_r += 0.32f * (imp_r - dlp_r);
                    if (env_l > kCrackleGateFloor) f.l = soft_clip_guard(f.l + dlp_l * flk_gl * env_l);
                    if (env_r > kCrackleGateFloor) f.r = soft_clip_guard(f.r + dlp_r * flk_gr * env_r);
                }
            }
            _dust_lp_l = dlp_l;
            _dust_lp_r = dlp_r;
        }
    }
}
