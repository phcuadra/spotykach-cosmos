#include "drifting_line.h"
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace spotykach;

namespace {

inline float clamp_f(const float v, const float lo, const float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float soft_guard(const float x)
{
    if (x > 1.25f) return 1.25f;
    if (x < -1.25f) return -1.25f;
    return x;
}

inline size_t gcd_sz(size_t a, size_t b)
{
    while (b != 0) {
        size_t t = a % b;
        a = b;
        b = t;
    }
    return a;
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

inline void advance_phase(int32_t& pos_int, float& pos_frac, const float step, const int32_t len)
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

#ifdef __ARM_ARCH
#define LINE_DTCM __attribute__((section(".dtcmram_bss"), aligned(32)))
#else
#define LINE_DTCM
#endif

struct LineWriteScratch {
    StereoFrame wr_val[96];
    StereoFrame rec_val[96];
    float       rec_g[96];
    float       er_m[96];
    int32_t     wr_start[96];
    int32_t     wr_delta[96];
};
static LineWriteScratch LINE_DTCM s_line_wr;

} // namespace

DriftingLine::DriftingLine():
_buf            { nullptr },
_capacity       { 0 },
_len            { kMinLineFrames },
_target_len     { kMinLineFrames },
_inv_len        { 1.0f / static_cast<float>(kMinLineFrames) },
_bins_per_frame { static_cast<float>(kRingBins) / static_cast<float>(kMinLineFrames) },
_sample_rate    { 48000.0f },
_pos_int        { 0 },
_pos_frac       { 0.0f },
_last_int       { 0 },
_speed          { 1.0f },
_reverse        { false },
_last_micro_tap { 0.0f },
_last_fb_out    { 0.0f, 0.0f },
_last_sh_out    { 0.0f, 0.0f },
_xfade_idx      { 0 },
_xfade_rem      { 0 },
_xfade_fb       {},
_xfade_sh       {},
_acc_fb         { 0.0f, 0.0f },
_acc_rec        { 0.0f, 0.0f },
_acc_rec_gate   { 0.0f },
_acc_erase      { 0.0f },
_acc_count      { 0 },
_hp_x_l         { 0.0f },
_hp_y_l         { 0.0f },
_hp_x_r         { 0.0f },
_hp_y_r         { 0.0f },
_wear_lp        { 0.0f, 0.0f },
_rms_decim      { 0 }
{
    _bin_rms.fill(0.0f);
}

void DriftingLine::_reset_acc()
{
    _acc_fb = { 0.0f, 0.0f };
    _acc_rec = { 0.0f, 0.0f };
    _acc_rec_gate = 0.0f;
    _acc_erase = 0.0f;
    _acc_count = 0;
}

void DriftingLine::_update_len_cache()
{
    const float lf = (_len > 0) ? static_cast<float>(_len) : 1.0f;
    _inv_len = 1.0f / lf;
    _bins_per_frame = static_cast<float>(kRingBins) * _inv_len;
}

void DriftingLine::init(StereoFrame* buf, const size_t capacity, const float sample_rate, const uint32_t seed_salt)
{
    std::memset(&s_line_wr, 0, sizeof(s_line_wr));
    _buf = buf;
    _capacity = capacity;
    _sample_rate = sample_rate > 1000.0f ? sample_rate : 48000.0f;
    _len = std::min(capacity, static_cast<size_t>(48000 * 4));
    _target_len = _len;
    _update_len_cache();
    _disintegrator.init(_sample_rate, seed_salt);
    clear();
}

void DriftingLine::clear()
{
    if (_buf != nullptr && _capacity > 0) {
        std::memset(_buf, 0, _capacity * sizeof(StereoFrame));
    }
    _pos_int = 0;
    _pos_frac = 0.0f;
    _last_int = 0;
    _last_micro_tap = 0.0f;
    cancel_xfade();
    _rms_decim = 0;
    _bin_rms.fill(0.0f);
    _disintegrator.reset_tape();
}

void DriftingLine::_start_xfade()
{
    if (_buf == nullptr || _len < 2) {
        cancel_xfade();
        return;
    }

    const bool overlapping = (_xfade_rem > 0);
    int32_t p_int = _pos_int;
    float p_frac = _pos_frac;
    const size_t old_len = _len;
    const int32_t old_len_i = static_cast<int32_t>(old_len);
    const float old_step = _reverse ? -_speed : _speed;
    const bool has_shimmer = (_last_micro_tap > 0.001f);
    int32_t sh_int = p_int;
    float sh_frac = p_frac;
    if (has_shimmer) {
        const float old_ahead = _reverse ? -_last_micro_tap : _last_micro_tap;
        advance_phase(sh_int, sh_frac, old_ahead, old_len_i);
    }

    // Snapshot the outgoing 5.3 ms trajectory into immutable SRAM buffers BEFORE _len/_pos
    // change or write-behind mutates _buf, eliminating all outgoing/write-behind collisions.
    StereoFrame fb_res { 0.0f, 0.0f };
    StereoFrame sh_res { 0.0f, 0.0f };
    for (int32_t k = 0; k < kXfadeSamples; ++k) {
        const StereoFrame fb_s = _read_at(p_int, p_frac, old_len);
        const StereoFrame sh_s = has_shimmer ? _read_at(sh_int, sh_frac, old_len) : fb_s;
        if (k == 0 && overlapping) {
            // Exact C0 continuity when a new jump overlaps an active crossfade
            fb_res.l = std::clamp(_last_fb_out.l - fb_s.l, -3.0f, 3.0f);
            fb_res.r = std::clamp(_last_fb_out.r - fb_s.r, -3.0f, 3.0f);
            sh_res.l = std::clamp(_last_sh_out.l - sh_s.l, -3.0f, 3.0f);
            sh_res.r = std::clamp(_last_sh_out.r - sh_s.r, -3.0f, 3.0f);
        }
        _xfade_fb[k] = { fb_s.l + fb_res.l, fb_s.r + fb_res.r };
        _xfade_sh[k] = { sh_s.l + sh_res.l, sh_s.r + sh_res.r };
        advance_phase(p_int, p_frac, old_step, old_len_i);
        if (has_shimmer) {
            advance_phase(sh_int, sh_frac, old_step, old_len_i);
        }
    }

    _xfade_idx = 0;
    _xfade_rem = kXfadeSamples;
}

void DriftingLine::set_length(const size_t new_len, const bool hard)
{
    const size_t clamped = std::clamp(new_len, kMinLineFrames, _capacity);
    if (clamped == _target_len && !hard) return;

    _target_len = clamped;
    if (hard) {
        _len = clamped;
        _update_len_cache();
        _pos_int = wrap_idx(_pos_int, static_cast<int32_t>(_len));
        _last_int = _pos_int;
        cancel_xfade();
        return;
    }

    if (clamped != _len) {
        const bool will_wrap = (_pos_int >= static_cast<int32_t>(clamped));
        const int32_t tap_margin = (_last_micro_tap > 0.001f) ? (static_cast<int32_t>(_last_micro_tap) + 2) : 0;
        const int32_t min_len = static_cast<int32_t>(std::min(_len, clamped));
        const bool shimmer_wraps = (tap_margin > 0)
            && (_reverse ? (_pos_int <= tap_margin)
                         : (_pos_int + tap_margin >= min_len));
        if (will_wrap || shimmer_wraps) {
            _start_xfade();
        }
        _len = clamped;
        _update_len_cache();
        if (will_wrap) {
            _pos_int = wrap_idx(_pos_int, static_cast<int32_t>(_len));
            _last_int = _pos_int;
            _reset_acc();
        }
    }
}

void DriftingLine::set_speed(const float speed)
{
    _speed = clamp_f(speed, 0.125f, 3.0f);
}

void DriftingLine::set_reverse(const bool rev, const bool hard)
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
            _start_xfade();
        }
        _reset_acc();
    }
    _reverse = rev;
}

void DriftingLine::cancel_xfade()
{
    _xfade_idx = 0;
    _xfade_rem = 0;
    _last_fb_out = { 0.0f, 0.0f };
    _last_sh_out = { 0.0f, 0.0f };
    _hp_x_l = _hp_y_l = _hp_x_r = _hp_y_r = 0.0f;
    _wear_lp = { 0.0f, 0.0f };
    _reset_acc();
}

float DriftingLine::norm_pos() const
{
    if (_len == 0) return 0.0f;
    return (static_cast<float>(_pos_int) + _pos_frac) * _inv_len;
}

void DriftingLine::sync_pos_norm(const float norm)
{
    if (_len < 2) return;
    float p = norm - std::floor(norm);
    if (p < 0.0f) p += 1.0f;
    const float f = p * static_cast<float>(_len);
    const int32_t pi = wrap_idx(static_cast<int32_t>(f), static_cast<int32_t>(_len));
    _pos_int = pi;
    _pos_frac = f - static_cast<float>(static_cast<int32_t>(f));
    if (_pos_frac < 0.0f) _pos_frac = 0.0f;
    _last_int = pi;
    cancel_xfade();
    _reset_acc();
}

void DriftingLine::update_bin_rms_frame(const int32_t idx)
{
    if (_buf == nullptr || _len < 2) return;
    if ((++_rms_decim & 7u) != 0u) return;
    const int32_t i0 = wrap_idx(idx, static_cast<int32_t>(_len));
    const size_t bin = static_cast<size_t>(static_cast<float>(i0) * _bins_per_frame);
    if (bin < kRingBins) {
        const float mag = 0.5f * (std::fabs(_buf[i0].l) + std::fabs(_buf[i0].r));
        _bin_rms[bin] += 0.032f * (mag - _bin_rms[bin]);
    }
}

StereoFrame DriftingLine::_read_at(const int32_t pos_int, const float pos_frac, const size_t len) const
{
    if (_buf == nullptr || len < 2) return { 0.0f, 0.0f };

    const int32_t len_i = static_cast<int32_t>(len);
    const int32_t i0 = wrap_idx(pos_int, len_i);
    const int32_t i1 = (i0 + 1 == len_i) ? 0 : (i0 + 1);

    const StereoFrame& a = _buf[i0];
    const StereoFrame& b = _buf[i1];
    return {
        a.l + pos_frac * (b.l - a.l),
        a.r + pos_frac * (b.r - a.r)
    };
}

StereoFrame DriftingLine::read(const float micro_tap_offset)
{
    StereoFrame fb_out, shimmer_out;
    read_pair(micro_tap_offset, fb_out, shimmer_out);
    return shimmer_out;
}

void DriftingLine::read_pair(const float micro_tap_offset, StereoFrame& fb_out, StereoFrame& shimmer_out)
{
    if (_buf == nullptr || _len < 2) {
        _last_fb_out = { 0.0f, 0.0f };
        _last_sh_out = { 0.0f, 0.0f };
        fb_out = { 0.0f, 0.0f };
        shimmer_out = { 0.0f, 0.0f };
        return;
    }

    _last_micro_tap = micro_tap_offset;

    // Feedback tap ALWAYS reads strictly at _pos (exact loop length, never crosses write head)
    StereoFrame fb_curr = _read_at(_pos_int, _pos_frac, _len);
    StereoFrame sh_curr = fb_curr;

    // Shimmer tap reads strictly AHEAD of the write head into already-recorded loop audio
    // (forward: +offset; reverse: -offset) so it never reads freshly written samples behind the head.
    if (micro_tap_offset > 0.001f) {
        int32_t read_int = _pos_int;
        float read_frac = _pos_frac;
        const float signed_ahead = _reverse ? -micro_tap_offset : micro_tap_offset;
        advance_phase(read_int, read_frac, signed_ahead, static_cast<int32_t>(_len));
        sh_curr = _read_at(read_int, read_frac, _len);
    }

    if (_xfade_rem > 0) {
        const float t = 1.0f - static_cast<float>(_xfade_rem) * (1.0f / static_cast<float>(kXfadeSamples));
        // C1 smoothstep curve (zero libm cosf)
        const float w_new = t * t * (3.0f - 2.0f * t);
        const float w_old = 1.0f - w_new;

        const StereoFrame& old_fb = _xfade_fb[_xfade_idx];
        const StereoFrame& old_sh = _xfade_sh[_xfade_idx];
        ++_xfade_idx;

        fb_curr.l = fb_curr.l * w_new + old_fb.l * w_old;
        fb_curr.r = fb_curr.r * w_new + old_fb.r * w_old;
        sh_curr.l = sh_curr.l * w_new + old_sh.l * w_old;
        sh_curr.r = sh_curr.r * w_new + old_sh.r * w_old;

        --_xfade_rem;
    }

    _last_fb_out = fb_curr;
    _last_sh_out = sh_curr;
    fb_out = fb_curr;
    shimmer_out = sh_curr;
}

void DriftingLine::read_block_frozen(const float* micro_tap, StereoFrame* sh_out, const size_t n)
{
    if (n == 0) return;
    if (_buf == nullptr || _len < 8) {
        std::memset(sh_out, 0, n * sizeof(StereoFrame));
        _last_fb_out = { 0.0f, 0.0f };
        _last_sh_out = { 0.0f, 0.0f };
        return;
    }

    const int32_t sz = static_cast<int32_t>(_len);
    const StereoFrame* const b = _buf;
    int32_t pi = _pos_int;
    float   pf = _pos_frac;
    const bool rev = _reverse;
    const float step = rev ? -_speed : _speed;

    bool any_tap = false;
    if (micro_tap != nullptr) {
        if (micro_tap[0] > 0.001f || micro_tap[n - 1] > 0.001f) any_tap = true;
        _last_micro_tap = micro_tap[n - 1];
    }
    else {
        _last_micro_tap = 0.0f;
    }

    // Fast path: 1.0x forward integer-phase with no shimmer & no active xfade -> flat memcpy SDRAM burst!
    if (_speed == 1.0f && !rev && pf == 0.0f && !any_tap && _xfade_rem == 0) {
        const int32_t rem = sz - pi;
        if (static_cast<size_t>(rem) >= n) {
            std::memcpy(sh_out, b + pi, n * sizeof(StereoFrame));
            pi += static_cast<int32_t>(n);
            if (pi >= sz) pi -= sz;
        }
        else {
            const size_t first = static_cast<size_t>(rem);
            std::memcpy(sh_out, b + pi, first * sizeof(StereoFrame));
            std::memcpy(sh_out + first, b, (n - first) * sizeof(StereoFrame));
            pi = static_cast<int32_t>(n - first);
        }
        _pos_int  = pi;
        _last_int = pi;
        _reset_acc();
        _last_fb_out = sh_out[n - 1];
        _last_sh_out = sh_out[n - 1];
        return;
    }

    static constexpr float kInvXf = 1.0f / static_cast<float>(kXfadeSamples);
    StereoFrame last_fb { 0.0f, 0.0f };
    for (size_t k = 0; k < n; ++k) {
        const int32_t i1 = (pi + 1 == sz) ? 0 : (pi + 1);
        const StereoFrame& a = b[pi];
        const StereoFrame& c = b[i1];
        StereoFrame fb_curr { a.l + pf * (c.l - a.l), a.r + pf * (c.r - a.r) };
        StereoFrame sh_curr = fb_curr;

        const float tap = (micro_tap != nullptr) ? micro_tap[k] : 0.0f;
        if (tap > 0.001f) {
            int32_t ri = pi;
            float   rf = pf;
            advance_phase(ri, rf, rev ? -tap : tap, sz);
            const int32_t r1 = (ri + 1 == sz) ? 0 : (ri + 1);
            const StereoFrame& ra = b[ri];
            const StereoFrame& rc = b[r1];
            sh_curr = { ra.l + rf * (rc.l - ra.l), ra.r + rf * (rc.r - ra.r) };
        }

        if (_xfade_rem > 0) {
            const float t = 1.0f - static_cast<float>(_xfade_rem) * kInvXf;
            const float w_new = t * t * (3.0f - 2.0f * t);
            const float w_old = 1.0f - w_new;
            const StereoFrame& old_fb = _xfade_fb[_xfade_idx];
            const StereoFrame& old_sh = _xfade_sh[_xfade_idx];
            ++_xfade_idx;
            fb_curr = { fb_curr.l * w_new + old_fb.l * w_old, fb_curr.r * w_new + old_fb.r * w_old };
            sh_curr = { sh_curr.l * w_new + old_sh.l * w_old, sh_curr.r * w_new + old_sh.r * w_old };
            --_xfade_rem;
        }

        sh_out[k] = sh_curr;
        last_fb = fb_curr;
        advance_phase(pi, pf, step, sz);
    }

    _pos_int  = pi;
    _pos_frac = pf;
    _last_int = pi;
    _reset_acc();
    _last_fb_out = last_fb;
    _last_sh_out = sh_out[n - 1];
}

void DriftingLine::read_block(const float* micro_tap, StereoFrame* fb_out, StereoFrame* sh_out, const size_t n)
{
    if (n == 0) return;
    if (_buf == nullptr || _len < 8) {
        std::memset(fb_out, 0, n * sizeof(StereoFrame));
        std::memset(sh_out, 0, n * sizeof(StereoFrame));
        _last_fb_out = { 0.0f, 0.0f };
        _last_sh_out = { 0.0f, 0.0f };
        return;
    }

    const int32_t sz = static_cast<int32_t>(_len);
    const StereoFrame* const b = _buf;
    const bool rev = _reverse;
    const float step = rev ? -_speed : _speed;
    const bool unit_int = (_speed == 1.0f) && (_pos_frac == 0.0f);

    bool any_tap = false;
    if (micro_tap != nullptr) {
        if (micro_tap[0] > 0.001f || micro_tap[n - 1] > 0.001f) any_tap = true;
        _last_micro_tap = micro_tap[n - 1];
    }
    else {
        _last_micro_tap = 0.0f;
    }

    // Sub-pass 1: primary feedback tap sequential SDRAM burst
    if (unit_int && !rev) {
        const int32_t pi = _pos_int;
        const int32_t rem = sz - pi;
        if (static_cast<size_t>(rem) >= n) {
            std::memcpy(fb_out, b + pi, n * sizeof(StereoFrame));
        }
        else {
            const size_t first = static_cast<size_t>(rem);
            std::memcpy(fb_out, b + pi, first * sizeof(StereoFrame));
            std::memcpy(fb_out + first, b, (n - first) * sizeof(StereoFrame));
        }
    }
    else if (unit_int && rev) {
        int32_t pi = _pos_int;
        for (size_t k = 0; k < n; ++k) {
            fb_out[k] = b[pi];
            if (--pi < 0) pi = sz - 1;
        }
    }
    else {
        int32_t pi = _pos_int;
        float   pf = _pos_frac;
        for (size_t k = 0; k < n; ++k) {
            const int32_t i1 = (pi + 1 == sz) ? 0 : (pi + 1);
            const StereoFrame& a = b[pi];
            const StereoFrame& c = b[i1];
            fb_out[k] = { a.l + pf * (c.l - a.l), a.r + pf * (c.r - a.r) };
            advance_phase(pi, pf, step, sz);
        }
    }

    // Sub-pass 2: optional shimmer micro-tap sequential SDRAM burst (same SDRAM row as Sub-pass 1!)
    if (!any_tap) {
        std::memcpy(sh_out, fb_out, n * sizeof(StereoFrame));
    }
    else {
        int32_t pi = _pos_int;
        float   pf = _pos_frac;
        for (size_t k = 0; k < n; ++k) {
            const float tap = micro_tap[k];
            if (tap > 0.001f) {
                int32_t ri = pi;
                float   rf = pf;
                advance_phase(ri, rf, rev ? -tap : tap, sz);
                const int32_t r1 = (ri + 1 == sz) ? 0 : (ri + 1);
                const StereoFrame& ra = b[ri];
                const StereoFrame& rc = b[r1];
                sh_out[k] = { ra.l + rf * (rc.l - ra.l), ra.r + rf * (rc.r - ra.r) };
            }
            else {
                sh_out[k] = fb_out[k];
            }
            advance_phase(pi, pf, step, sz);
        }
    }

    // Sub-pass 3: immutable smoothstep crossfade (if active, 100% in SRAM/DTCMRAM)
    if (_xfade_rem > 0) {
        static constexpr float kInvXf = 1.0f / static_cast<float>(kXfadeSamples);
        for (size_t k = 0; k < n && _xfade_rem > 0; ++k) {
            const float t = 1.0f - static_cast<float>(_xfade_rem) * kInvXf;
            const float w_new = t * t * (3.0f - 2.0f * t);
            const float w_old = 1.0f - w_new;
            const StereoFrame& old_fb = _xfade_fb[_xfade_idx];
            const StereoFrame& old_sh = _xfade_sh[_xfade_idx];
            ++_xfade_idx;
            fb_out[k] = { fb_out[k].l * w_new + old_fb.l * w_old, fb_out[k].r * w_new + old_fb.r * w_old };
            sh_out[k] = { sh_out[k].l * w_new + old_sh.l * w_old, sh_out[k].r * w_new + old_sh.r * w_old };
            --_xfade_rem;
        }
    }

    _last_fb_out = fb_out[n - 1];
    _last_sh_out = sh_out[n - 1];
}

void DriftingLine::write_block(const StereoFrame* fb_only,
                               const StereoFrame* rec_in,
                               const float* rec_gate,
                               const float* erase_mult,
                               const float disintegrate_rate_scale,
                               const bool drive_only,
                               const bool frozen,
                               const size_t n)
{
    if (n == 0 || _buf == nullptr || _len < 8) return;
    if (n > 96u) {
        size_t off = 0;
        while (off < n) {
            const size_t chunk = std::min<size_t>(96u, n - off);
            write_block(fb_only + off, rec_in + off, rec_gate + off, erase_mult + off,
                        disintegrate_rate_scale, drive_only, frozen, chunk);
            off += chunk;
        }
        return;
    }

    const int32_t size = static_cast<int32_t>(_len);
    const bool rev = _reverse;
    const float step = rev ? -_speed : _speed;

    if (frozen) {
        int32_t pi = _pos_int;
        float   pf = _pos_frac;
        for (size_t k = 0; k < n; ++k) {
            advance_phase(pi, pf, step, size);
        }
        _pos_int = pi;
        _pos_frac = pf;
        _last_int = pi;
        _reset_acc();
        return;
    }

    static constexpr float kHpR              = 0.996f;
    static constexpr float kTapeCeilK        = 0.06f;
    static constexpr float kRecGateEps       = 0.0005f;
    static constexpr float kSignalPresentEps = 0.002f;
    static constexpr float kSoftHealScale    = 0.35f;
    static constexpr float kClearEraseThresh = 0.05f;
    static constexpr int32_t kMaxStep        = 8;

    auto warm_ceil = [](const float x) {
        return x / (1.0f + kTapeCeilK * x * x);
    };

    // Pass 1: Feedback HPF + warm tape ceiling + write-index staging in DTCMRAM/registers
    float hpx_l = _hp_x_l, hpy_l = _hp_y_l;
    float hpx_r = _hp_x_r, hpy_r = _hp_y_r;
    bool any_write = false;
    bool any_rec   = false;
    bool any_clear = false;
    const bool fast_unit = (_speed == 1.0f) && (_pos_frac == 0.0f) && (_acc_count == 0);
    const bool line_contiguous = fast_unit && !rev;

    if (fast_unit) {
        int32_t pi = _pos_int;
        for (size_t k = 0; k < n; ++k) {
            const float em = erase_mult[k];
            const float rg = rec_gate[k];
            if (rg > kRecGateEps) any_rec = true;
            if (em < kClearEraseThresh) any_clear = true;

            const float fbl_raw = fb_only[k].l * em;
            const float fbr_raw = fb_only[k].r * em;
            const float fbl = fbl_raw - hpx_l + kHpR * hpy_l; hpx_l = fbl_raw; hpy_l = fbl;
            const float fbr = fbr_raw - hpx_r + kHpR * hpy_r; hpx_r = fbr_raw; hpy_r = fbr;

            s_line_wr.wr_val[k]  = { soft_guard(warm_ceil(fbl)), soft_guard(warm_ceil(fbr)) };
            s_line_wr.rec_val[k] = rec_in[k];
            s_line_wr.rec_g[k]   = rg;
            s_line_wr.er_m[k]    = em;

            int32_t wr_idx = rev ? (pi + 1) : pi;
            if (wr_idx >= size) wr_idx -= size;
            s_line_wr.wr_start[k] = wr_idx;
            s_line_wr.wr_delta[k] = 1;

            if (!rev) { if (++pi >= size) pi = 0; }
            else      { if (--pi < 0) pi = size - 1; }
        }
        _pos_int  = pi;
        _last_int = pi;
        any_write = true;
    }
    else {
        int32_t pi = _pos_int;
        float   pf = _pos_frac;
        int32_t li = _last_int;
        for (size_t k = 0; k < n; ++k) {
            int32_t next_int = pi;
            float   next_frac = pf;
            advance_phase(next_int, next_frac, step, size);

            int32_t delta = rev ? (li - next_int) : (next_int - li);
            if (delta < 0) delta += size;

            StereoFrame use_fb {};
            StereoFrame use_rec {};
            float use_rg = 0.0f;
            float use_em = 1.0f;
            int32_t use_delta = 0;
            int32_t wr_idx = 0;

            if (_acc_count == 0 && delta == 1) {
                use_fb  = fb_only[k];
                use_rec = rec_in[k];
                use_rg  = rec_gate[k];
                use_em  = erase_mult[k];
                use_delta = 1;
                wr_idx = rev ? (li + 1) : li;
                if (wr_idx >= size) wr_idx -= size;
            }
            else if (delta >= 0 && delta <= kMaxStep) {
                _acc_fb.l += fb_only[k].l;
                _acc_fb.r += fb_only[k].r;
                _acc_rec.l += rec_in[k].l;
                _acc_rec.r += rec_in[k].r;
                _acc_rec_gate += rec_gate[k];
                _acc_erase += erase_mult[k];
                ++_acc_count;
                if (delta > 0) {
                    const float inv_c = (_acc_count == 1) ? 1.0f : (1.0f / static_cast<float>(_acc_count));
                    use_fb  = { _acc_fb.l * inv_c, _acc_fb.r * inv_c };
                    use_rec = { _acc_rec.l * inv_c, _acc_rec.r * inv_c };
                    use_rg  = _acc_rec_gate * inv_c;
                    use_em  = _acc_erase * inv_c;
                    use_delta = delta;
                    wr_idx = rev ? (li + 1) : li;
                    if (wr_idx >= size) wr_idx -= size;
                    _reset_acc();
                }
            }
            else {
                _reset_acc();
            }

            pi = next_int;
            pf = next_frac;
            li = next_int;

            s_line_wr.wr_delta[k] = use_delta;
            if (use_delta > 0) {
                if (use_rg > kRecGateEps) any_rec = true;
                if (use_em < kClearEraseThresh) any_clear = true;

                const float fbl_raw = use_fb.l * use_em;
                const float fbr_raw = use_fb.r * use_em;
                const float fbl = fbl_raw - hpx_l + kHpR * hpy_l; hpx_l = fbl_raw; hpy_l = fbl;
                const float fbr = fbr_raw - hpx_r + kHpR * hpy_r; hpx_r = fbr_raw; hpy_r = fbr;

                s_line_wr.wr_val[k]   = { soft_guard(warm_ceil(fbl)), soft_guard(warm_ceil(fbr)) };
                s_line_wr.rec_val[k]  = use_rec;
                s_line_wr.rec_g[k]    = use_rg;
                s_line_wr.er_m[k]     = use_em;
                s_line_wr.wr_start[k] = wr_idx;
                any_write = true;
            }
        }
        _pos_int  = pi;
        _pos_frac = pf;
        _last_int = li;
    }

    _hp_x_l = hpx_l; _hp_y_l = hpy_l;
    _hp_x_r = hpx_r; _hp_y_r = hpy_r;

    if (!any_write) return;

    // Pass 2: Register-resident DTCMRAM oxide disintegration (ZERO SDRAM neighbor reads!)
    if (_disintegrator.is_active()) {
        _disintegrator.erode_line_block(s_line_wr.wr_val, s_line_wr.wr_start, s_line_wr.wr_delta,
                                        _wear_lp, _len, disintegrate_rate_scale, n, drive_only);
    }
    else {
        for (size_t k = n; k > 0; --k) {
            if (s_line_wr.wr_delta[k - 1] > 0) {
                _wear_lp = s_line_wr.wr_val[k - 1];
                break;
            }
        }
    }

    // Pass 3: Inject fresh live recording on top + heal oxide health (zero cost when not rec/clearing)
    if (any_rec || any_clear) {
        const bool need_heal = !_disintegrator.is_pristine();
        const float heal_stride = static_cast<float>(std::min<size_t>(n, 8u));
        for (size_t k = 0; k < n; ++k) {
            if (s_line_wr.wr_delta[k] <= 0) continue;
            const float rg = s_line_wr.rec_g[k];
            if (rg > kRecGateEps) {
                const float rl = s_line_wr.rec_val[k].l * rg;
                const float rr = s_line_wr.rec_val[k].r * rg;
                s_line_wr.wr_val[k].l = soft_guard(s_line_wr.wr_val[k].l + rl);
                s_line_wr.wr_val[k].r = soft_guard(s_line_wr.wr_val[k].r + rr);
                if (need_heal && ((k & 7u) == 0u)) {
                    const bool has_sig = (std::fabs(rl) > kSignalPresentEps || std::fabs(rr) > kSignalPresentEps);
                    const float amt = std::fmin(25.0f, (has_sig ? rg : (rg * kSoftHealScale)) * heal_stride);
                    _disintegrator.restore_health_at(_len, s_line_wr.wr_start[k], amt);
                }
            }
            else if (need_heal && s_line_wr.er_m[k] < kClearEraseThresh && ((k & 7u) == 0u)) {
                _disintegrator.restore_health_at(_len, s_line_wr.wr_start[k], 25.0f);
            }
        }
    }

    // Pass 4: Contiguous sequential SDRAM write burst (flat memcpy on 1.0x forward!) + 32-bin LED RMS
    StereoFrame* const b = _buf;
    const float bins_pf = _bins_per_frame;
    if (line_contiguous) {
        const int32_t ws0 = s_line_wr.wr_start[0];
        const int32_t rem = size - ws0;
        if (static_cast<size_t>(rem) >= n) {
            std::memcpy(b + ws0, s_line_wr.wr_val, n * sizeof(StereoFrame));
        }
        else {
            const size_t first = static_cast<size_t>(rem);
            std::memcpy(b + ws0, s_line_wr.wr_val, first * sizeof(StereoFrame));
            std::memcpy(b, s_line_wr.wr_val + first, (n - first) * sizeof(StereoFrame));
        }
        for (size_t k = 0; k < n; k += 8) {
            const size_t bin = static_cast<size_t>(static_cast<float>(s_line_wr.wr_start[k]) * bins_pf);
            if (bin < kRingBins) {
                const float mag = 0.5f * (std::fabs(s_line_wr.wr_val[k].l) + std::fabs(s_line_wr.wr_val[k].r));
                _bin_rms[bin] += 0.032f * (mag - _bin_rms[bin]);
            }
        }
    }
    else {
        for (size_t k = 0; k < n; ++k) {
            const int32_t d = s_line_wr.wr_delta[k];
            if (d <= 0) continue;
            const int32_t ws = s_line_wr.wr_start[k];
            const StereoFrame& fv = s_line_wr.wr_val[k];
            if (d == 1) {
                b[ws] = fv;
            }
            else {
                for (int32_t s = 0; s < d; ++s) {
                    int32_t idx = rev ? (ws - s) : (ws + s);
                    if (idx >= size) idx -= size;
                    else if (idx < 0) idx += size;
                    b[idx] = fv;
                }
            }
            if ((++_rms_decim & 7u) == 0u) {
                const size_t bin = static_cast<size_t>(static_cast<float>(ws) * bins_pf);
                if (bin < kRingBins) {
                    const float mag = 0.5f * (std::fabs(fv.l) + std::fabs(fv.r));
                    _bin_rms[bin] += 0.032f * (mag - _bin_rms[bin]);
                }
            }
        }
    }
}

void DriftingLine::_write_frame_at(const int32_t idx,
                                   const StereoFrame& fb_only,
                                   const StereoFrame& rec_in,
                                   const float rec_gate,
                                   const float erase_mult,
                                   const float disintegrate_rate_scale,
                                   const bool drive_only)
{
    const int32_t size = static_cast<int32_t>(_len);
    const int32_t i0 = wrap_idx(idx, size);

    // Gentle feedback DC / sub-mud 1-pole HPF (~30 Hz @ 48 kHz: R = 0.996) + soft peak guard
    static constexpr float kHpR = 0.996f;
    const float fbl_raw = fb_only.l * erase_mult;
    const float fbr_raw = fb_only.r * erase_mult;
    const float fbl = fbl_raw - _hp_x_l + kHpR * _hp_y_l;
    const float fbr = fbr_raw - _hp_x_r + kHpR * _hp_y_r;
    _hp_x_l = fbl_raw;
    _hp_y_l = fbl;
    _hp_x_r = fbr_raw;
    _hp_y_r = fbr;

    // Mild odd-symmetric tape ceiling (x / (1 + 0.06 x^2)) keeps 100% feedback warm and runaway-free
    static constexpr float kTapeCeilK = 0.06f;
    auto warm_ceil = [](const float x) {
        return x / (1.0f + kTapeCeilK * x * x);
    };

    // 1. Write recirculating + blurred feedback sample into vacated frame
    _buf[i0].l = soft_guard(warm_ceil(fbl));
    _buf[i0].r = soft_guard(warm_ceil(fbr));

    // 2. Apply destructive Basinski disintegration directly to the recirculating frame
    if (_disintegrator.is_active()) {
        _disintegrator.erode_frame(_buf, _len, i0, 1.0f, disintegrate_rate_scale, drive_only);
    }

    // 3. Inject fresh live recording on top (enters pristine on Pass 0, erodes on Pass 1+)
    static constexpr float kRecGateEps       = 0.0005f; // Active record-switch threshold
    static constexpr float kSignalPresentEps = 0.002f;  // ~-54 dBFS live signal presence threshold
    static constexpr float kSoftHealScale    = 0.35f;   // Gentle oxide healing on quiet passages
    static constexpr float kClearEraseThresh = 0.05f;   // Alt+Seq full-clear erase threshold
    if (rec_gate > kRecGateEps) {
        const float rl = rec_in.l * rec_gate;
        const float rr = rec_in.r * rec_gate;
        _buf[i0].l = soft_guard(_buf[i0].l + rl);
        _buf[i0].r = soft_guard(_buf[i0].r + rr);

        // Re-magnetize oxide health under the active record head (fast on signal, smooth even on soft passages)
        const bool has_sig = (std::fabs(rl) > kSignalPresentEps || std::fabs(rr) > kSignalPresentEps);
        _disintegrator.restore_health_at(_len, i0, has_sig ? rec_gate : (rec_gate * kSoftHealScale));
    }
    else if (erase_mult < kClearEraseThresh) {
        // Alt+Seq full clear restores fresh tape oxide health as the erase head sweeps the loop
        _disintegrator.restore_health_at(_len, i0, 1.0f);
    }

    // 4. Update 32-bin live RMS energy map for the LED ring (decimated 1:8, multiply-based bin)
    if ((++_rms_decim & 7u) == 0u) {
        const size_t bin = static_cast<size_t>(static_cast<float>(i0) * _bins_per_frame);
        if (bin < kRingBins) {
            static constexpr float kBinRmsAlpha = 0.032f; // ~5 ms smoothing @ 6 kHz decimated rate
            const float mag = 0.5f * (std::fabs(_buf[i0].l) + std::fabs(_buf[i0].r));
            _bin_rms[bin] += kBinRmsAlpha * (mag - _bin_rms[bin]);
        }
    }
}

void DriftingLine::advance_and_write(const StereoFrame& fb_only,
                                     const StereoFrame& rec_in,
                                     const float rec_gate,
                                     const float erase_mult,
                                     const float disintegrate_rate_scale,
                                     const bool drive_only,
                                     const bool frozen)
{
    if (_buf == nullptr || _len < 8) return;

    const int32_t size = static_cast<int32_t>(_len);
    const float step = _reverse ? -_speed : _speed;
    int32_t next_int = _pos_int;
    float next_frac = _pos_frac;
    advance_phase(next_int, next_frac, step, size);

    if (frozen) {
        _pos_int = next_int;
        _pos_frac = next_frac;
        _last_int = next_int;
        _reset_acc();
        return;
    }

    int32_t delta = 0;
    if (!_reverse) {
        delta = next_int - _last_int;
        if (delta < 0) delta += size;
    }
    else {
        delta = _last_int - next_int;
        if (delta < 0) delta += size;
    }

    static constexpr int32_t kMaxStep = 8;
    if (_acc_count == 0 && delta == 1) {
        // Common 1.0x fast path: write strictly behind next read bracket [next_int, next_int + 1]
        // (Forward: _last_int == next_int - 1; Reverse: _last_int + 1 == next_int + 2)
        int32_t wr_idx = _reverse ? (_last_int + 1) : _last_int;
        if (wr_idx >= size) wr_idx -= size;
        _write_frame_at(wr_idx, fb_only, rec_in, rec_gate, erase_mult, disintegrate_rate_scale, drive_only);
        _pos_int = next_int;
        _pos_frac = next_frac;
        _last_int = next_int;
        return;
    }

    // Accumulate samples when speed < 1.0x so every integer frame is written exactly once per pass
    _acc_fb.l += fb_only.l;
    _acc_fb.r += fb_only.r;
    _acc_rec.l += rec_in.l;
    _acc_rec.r += rec_in.r;
    _acc_rec_gate += rec_gate;
    _acc_erase += erase_mult;
    ++_acc_count;

    if (delta > 0 && delta <= kMaxStep) {
        const float inv_n = (_acc_count == 1) ? 1.0f : (1.0f / static_cast<float>(_acc_count));
        const StereoFrame avg_fb { _acc_fb.l * inv_n, _acc_fb.r * inv_n };
        const StereoFrame avg_rec { _acc_rec.l * inv_n, _acc_rec.r * inv_n };
        const float avg_rg = _acc_rec_gate * inv_n;
        const float avg_er = _acc_erase * inv_n;

        if (!_reverse) {
            for (int32_t s = 0; s < delta; ++s) {
                int32_t k = _last_int + s;
                if (k >= size) k -= size;
                _write_frame_at(k, avg_fb, avg_rec, avg_rg, avg_er, disintegrate_rate_scale, drive_only);
            }
        }
        else {
            // Write strictly behind reverse read bracket [next_int, next_int + 1]: indices (_last_int + 1) down to (next_int + 2)
            for (int32_t s = 0; s < delta; ++s) {
                int32_t k = _last_int + 1 - s;
                if (k >= size) k -= size;
                else if (k < 0) k += size;
                _write_frame_at(k, avg_fb, avg_rec, avg_rg, avg_er, disintegrate_rate_scale, drive_only);
            }
        }

        _reset_acc();
    }
    else if (delta > kMaxStep) {
        // Large jump (e.g., reset) — clear accumulator
        _reset_acc();
    }

    _pos_int = next_int;
    _pos_frac = next_frac;
    _last_int = next_int;
}

void DriftingLine::finalize_loaded_wav(const size_t loaded_frames)
{
    if (_buf == nullptr || loaded_frames == 0) return;

    const size_t valid = std::min(loaded_frames, _capacity);
    const size_t len   = std::max(valid, kMinLineFrames);

    // Apply tiny 256-sample (~5 ms) de-click fade at actual WAV endpoints if not zero-crossing cut
    const size_t fade = std::min<size_t>(256, valid >> 3);
    for (size_t i = 0; i < fade; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(fade);
        const float w = 0.5f - 0.5f * std::cos(t * 3.14159265f);
        _buf[i].l *= w;
        _buf[i].r *= w;
        _buf[valid - 1 - i].l *= w;
        _buf[valid - 1 - i].r *= w;
    }

    // Zero everything past the actual WAV payload (both sub-100 ms padding and tail past len)
    if (valid < _capacity) {
        std::memset(_buf + valid, 0, (_capacity - valid) * sizeof(StereoFrame));
    }

    set_length(len, true);
    _pos_int = 0;
    _pos_frac = 0.0f;
    _last_int = 0;
    _last_micro_tap = 0.0f;
    cancel_xfade();
    _disintegrator.reset_tape();
    recompute_bin_rms();
}

void DriftingLine::seed_coprime_copy_from(const DriftingLine& src)
{
    if (_buf == nullptr || src.raw() == nullptr) return;
    const size_t l1 = src.length();
    if (l1 < kMinLineFrames) return;

    // Pick a golden-ratio partner length that fits inside _capacity and is strictly coprime to l1
    size_t l2 = (l1 * 138 / 100 <= _capacity)
                    ? static_cast<size_t>(static_cast<double>(l1) * 1.38196601125)
                    : static_cast<size_t>(static_cast<double>(l1) * 0.61803398875);
    l2 = std::clamp(l2, kMinLineFrames, _capacity);
    while (l2 > kMinLineFrames && gcd_sz(l1, l2) > 1) {
        --l2;
    }

    // Fill Line 2 by seamlessly tiling src[0..l1-1] with a 30ms Hann splice crossfade at the seam
    const StereoFrame* sbuf = src.raw();
    for (size_t i = 0; i < l2; ++i) {
        _buf[i] = sbuf[i % l1];
    }

    // Smooth raised-cosine fade-out at l2 tail so _buf[l2 - 1] == 0 meets _buf[0] == 0 seamlessly (C1 continuous)
    const size_t xfade = std::min<size_t>(720, std::min(l1, l2) >> 3); // up to 15 ms @ 48k
    for (size_t i = 0; i < xfade; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(xfade);
        const float w = 0.5f - 0.5f * std::cos(t * 3.14159265f);
        const size_t tail_idx = l2 - 1 - i;
        _buf[tail_idx].l *= w;
        _buf[tail_idx].r *= w;
    }

    if (l2 < _capacity) {
        std::memset(_buf + l2, 0, (_capacity - l2) * sizeof(StereoFrame));
    }

    set_length(l2, true);
    // Start Line 2 slightly phase-offset (~37% into its loop) so stereo drift is immediate
    const double start_p = static_cast<double>(l2) * 0.37;
    _pos_int = static_cast<int32_t>(start_p);
    _pos_frac = static_cast<float>(start_p - static_cast<double>(_pos_int));
    _last_int = _pos_int;
    _last_micro_tap = 0.0f;
    cancel_xfade();
    _disintegrator.reset_tape();
    recompute_bin_rms();
}

void DriftingLine::recompute_bin_rms()
{
    if (_buf == nullptr || _len < kRingBins) {
        _bin_rms.fill(0.0f);
        return;
    }
    const size_t stride = std::max<size_t>(1, _len / (kRingBins * 16));
    for (size_t b = 0; b < kRingBins; ++b) {
        const size_t start = (b * _len) / kRingBins;
        const size_t end   = ((b + 1) * _len) / kRingBins;
        float sum = 0.0f;
        size_t cnt = 0;
        for (size_t i = start; i < end; i += stride) {
            sum += 0.5f * (std::fabs(_buf[i].l) + std::fabs(_buf[i].r));
            ++cnt;
        }
        _bin_rms[b] = cnt > 0 ? (sum / static_cast<float>(cnt)) : 0.0f;
    }
}

float DriftingLine::mean_rms() const
{
    float sum = 0.0f;
    for (float v : _bin_rms) sum += v;
    return sum * (1.0f / static_cast<float>(kRingBins));
}
