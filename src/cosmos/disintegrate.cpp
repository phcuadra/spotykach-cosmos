#include "disintegrate.h"
#include <algorithm>
#include <cmath>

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
    const float fl = std::floor(x);
    const int32_t i = static_cast<int32_t>(fl);
    const float f = x - fl;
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

} // namespace

Disintegrate::Disintegrate():
_sample_rate    { 48000.0f },
_intensity      { 0.30f },
_character      { 0.45f },
_mix            { 0.40f },
_gate           { 0.0f },
_rate           { 0.0f },
_spatial_freq   { 1.0f / 6900.0f },
_drift_inc      { 1.5e-6f },
_stereo_link    { 0.64f },
_drift_phase    { 0.0f },
_detail_phase   { 17.3f },
_dust_lp_l      { 0.0f },
_dust_lp_r      { 0.0f },
_activity       { 0.0f },
_active_flake   { 0.0f },
_rng_state              { 0x6D2B79F5u },
_tape_seed_l            { 0x1F83D9ABu },
_tape_seed_r            { 0x5BE0CD19u },
_cached_loop_len        { 0 },
_cached_bins_per_frame  { 0.0f }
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
    _health.fill(1.0f);
    _flake_spark.fill(0.0f);
}

void Disintegrate::decay_idle()
{
    // 0.998 per sample @ 48 kHz -> tau ~= 10.4 ms smooth release for Palimpsest Flake-Gate VCA
    static constexpr float kIdleTelemetryDecay = 0.998f;
    _active_flake *= kIdleTelemetryDecay;
    if (_active_flake < kSilenceFloor) _active_flake = 0.0f;
    _activity *= kIdleTelemetryDecay;
    if (_activity < kSilenceFloor) _activity = 0.0f;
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
    float p = norm_pos - std::floor(norm_pos);
    if (p < 0.0f) p += 1.0f;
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
    float p = norm_pos - std::floor(norm_pos);
    if (p < 0.0f) p += 1.0f;
    const float fidx = p * static_cast<float>(kHealthBins);
    const size_t i0 = static_cast<size_t>(fidx) & (kHealthBins - 1);
    const size_t i1 = (i0 + 1) & (kHealthBins - 1);
    const float frac = fidx - std::floor(fidx);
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
    float sum = 0.0f;
    for (float h : _health) sum += h;
    return sum * (1.0f / static_cast<float>(kHealthBins));
}

void Disintegrate::restore_health_at(const size_t loop_len,
                                     const int32_t idx,
                                     const float amount,
                                     const size_t map_offset,
                                     const size_t map_span)
{
    if (loop_len < 8 || amount <= 0.0001f || map_span == 0 || map_offset >= kHealthBins) return;
    const size_t eff_span = std::min(map_span, kHealthBins - map_offset);
    float bins_per_frame = 0.0f;
    if (eff_span == kHealthBins) {
        if (loop_len != _cached_loop_len) {
            _cached_loop_len = loop_len;
            _cached_bins_per_frame = static_cast<float>(kHealthBins) / static_cast<float>(loop_len);
        }
        bins_per_frame = _cached_bins_per_frame;
    }
    else {
        bins_per_frame = static_cast<float>(eff_span) / static_cast<float>(loop_len);
    }

    const int32_t size = static_cast<int32_t>(loop_len);
    int32_t i0 = idx;
    if (i0 >= size) { i0 -= size; if (i0 >= size) i0 %= size; }
    else if (i0 < 0) { i0 += size; if (i0 < 0) { i0 %= size; if (i0 < 0) i0 += size; } }

    const size_t local_bin = std::min<size_t>(eff_span - 1, static_cast<size_t>(static_cast<float>(i0) * bins_per_frame));
    const size_t bin = map_offset + local_bin;
    if (bin < kHealthBins) {
        const float c = fast_clamp(amount * 0.04f, 0.0f, 1.0f);
        _health[bin] += c * (1.0f - _health[bin]);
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
    float bins_per_frame = 0.0f;
    if (eff_span == kHealthBins) {
        if (loop_len != _cached_loop_len) {
            _cached_loop_len = loop_len;
            _cached_bins_per_frame = static_cast<float>(kHealthBins) / static_cast<float>(loop_len);
        }
        bins_per_frame = _cached_bins_per_frame;
    }
    else {
        bins_per_frame = static_cast<float>(eff_span) / static_cast<float>(loop_len);
    }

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
        xl = xl / (1.0f + sat * xl * xl);
        xr = xr / (1.0f + sat * xr * xr);

        buf[i0].l = (std::fabs(xl) < kSilenceFloor) ? 0.0f : soft_clip_guard(xl);
        buf[i0].r = (std::fabs(xr) < kSilenceFloor) ? 0.0f : soft_clip_guard(xr);
        const size_t sbin = bin >> 3;
        if (sbin < kSparkBins) {
            const float sp = eff * 0.45f;
            if (sp > _flake_spark[sbin]) _flake_spark[sbin] = sp;
        }
        // Flake telemetry is decayed centrally once per sample by CosmosDeck::begin_sample()
        return;
    }

    // 1. Spatially persistent, C1-periodic oxide flaking field
    const float line_phase_salt = static_cast<float>(map_offset) * 0.213f;
    const float pos = static_cast<float>(i0) * _spatial_freq + _drift_phase + line_phase_salt;
    float flake_l = eval_oxide_flake(pos, _detail_phase, _tape_seed_l);
    float flake_r = eval_oxide_flake(pos, _detail_phase + 5.17f, _tape_seed_r);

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
    const float flake_avg = 0.5f * (flake_l + flake_r);

    const float span_scale = static_cast<float>(eff_span) * (1.0f / static_cast<float>(kHealthBins));
    _drift_phase += _drift_inc * eff * span_scale;
    if (_drift_phase >= 4096.0f) _drift_phase -= 4096.0f;
    _detail_phase += _drift_inc * 1.618f * eff * span_scale;
    if (_detail_phase >= 4096.0f) _detail_phase -= 4096.0f;

    _activity += (0.002f * span_scale) * (flake_avg - _activity);
    // ~18 ms smooth active-flaking gate for Palimpsest Flake-Gate VCA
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
        // Each full pass over the bin scales _health[bin] by ~(1 - loss_avg)
        const float step_decay = loss_avg * (bins_per_frame < 1.0f ? bins_per_frame : 1.0f);
        _health[bin] = std::fmax(0.0f, _health[bin] * (1.0f - step_decay));

        const size_t sbin = bin >> 3;
        const float sp = flake_avg * eff;
        if (sp > _flake_spark[sbin]) {
            _flake_spark[sbin] = sp;
        }
    }

    // 4. Subtle Odd-Symmetric Tape Compression / Saturation Warmth (zero DC)
    const float sat = eff * eff_rate * _mix * 0.24f;
    if (sat > 0.0f) {
        xl = xl / (1.0f + sat * xl * xl);
        xr = xr / (1.0f + sat * xr * xr);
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
