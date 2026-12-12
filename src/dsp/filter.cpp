#include "filter.h"
#include "common.h"
#include "cosmos/config.h"
#include <cmath>

using namespace spotykach;
using namespace infrasonic;
using namespace daisysp;

static constexpr float kLpfMinHz { 60.f };     // full cut
static constexpr float kLpfMaxHz { 20000.f };  // full open
static constexpr float kHpfMinHz { 20.f };     // full open
static constexpr float kHpfMaxHz { 4000.f };   // full cut

static constexpr float kFlatQ         { .70710678f }; // default, non-resonant response
static constexpr float kMaxQ          { 10.f };
static constexpr float kMaxResonance  { .9f };

Filter::Filter():
_cutoff_norm       { .5f },
_q_norm            { 0.f },
_is_lpf            { false },
_xfade_rem         { 0 },
_xfade_capture_res { false },
_res0              { 0.f },
_res1              { 0.f },
_last_wet0         { 0.f },
_last_wet1         { 0.f }
{}

void Filter::init(const float sample_rate)
{
    _lpf.Init(sample_rate);
    _hpf.Init(sample_rate);
    _lpf.SetParams(kLpfMaxHz, kFlatQ);
    _hpf.SetParams(kHpfMinHz, kFlatQ);
    _mix.SetStage(1.f);
    _is_lpf = (_cutoff_norm < .5f);
    _xfade_rem = 0;
    _xfade_capture_res = false;
    _res0 = _res1 = _last_wet0 = _last_wet1 = 0.f;
    _apply();
}

void Filter::reset()
{
    _lpf.Reset();
    _hpf.Reset();
    _xfade_rem = 0;
    _xfade_capture_res = false;
    _res0 = _res1 = _last_wet0 = _last_wet1 = 0.f;
}

void Filter::set_cutoff(const float norm)
{
    _cutoff_norm = fclamp(norm, 0.f, 1.f);
    _apply();
}

void Filter::set_q(const float norm)
{
    _q_norm = fclamp(norm, 0.f, kMaxResonance);
    _apply();
}

void Filter::set_params(const float cutoff_norm, const float q_norm, const float mix_norm)
{
    _cutoff_norm = fclamp(cutoff_norm, 0.f, 1.f);
    _q_norm = fclamp(q_norm, 0.f, kMaxResonance);
    _mix.SetStage(mix_norm);
    _apply();
}

void Filter::_apply()
{
    const bool lpf = (_cutoff_norm < .5f);
    if (lpf != _is_lpf) {
        // Clear frozen resonant state of newly entered branch and crossfade 4 ms from the
        // continuous outgoing branch so HPF -> LPF (~20 kHz TDF-II startup) is completely click-free.
        const bool overlapping = (_xfade_rem > 0);
        if (lpf) _lpf.Reset();
        else     _hpf.Reset();
        _is_lpf = lpf;
        _xfade_rem = kBranchXfadeSamples;
        _xfade_capture_res = overlapping;
        if (!overlapping) {
            _res0 = 0.f;
            _res1 = 0.f;
        }
    }

    const float q = fmap(_q_norm, kFlatQ, kMaxQ, Mapping::EXP);
    if (lpf) {
        _lpf.SetParams(fmap(_cutoff_norm * 2.f, kLpfMinHz, kLpfMaxHz, Mapping::LOG), q);
    }
    else {
        _hpf.SetParams(fmap((_cutoff_norm - .5f) * 2.f, kHpfMinHz, kHpfMaxHz, Mapping::LOG), q);
    }
}

void Filter::set_mix(const float norm)
{
    _mix.SetStage(norm);
}

void Filter::process(float& inout0, float& inout1)
{
    float wet0 = inout0;
    float wet1 = inout1;

    if (_is_lpf) {
        _lpf.ProcessStereo(wet0, wet1);
    }
    else {
        _hpf.ProcessStereo(wet0, wet1);
    }

    if (_xfade_rem > 0) {
        float old0 = inout0;
        float old1 = inout1;
        if (_is_lpf) {
            _hpf.ProcessStereo(old0, old1);
        }
        else {
            _lpf.ProcessStereo(old0, old1);
        }
        if (_xfade_capture_res) {
            _res0 = fclamp(_last_wet0 - old0, -32.f, 32.f);
            _res1 = fclamp(_last_wet1 - old1, -32.f, 32.f);
            _xfade_capture_res = false;
        }
        const float t = 1.f - static_cast<float>(_xfade_rem) * (1.f / static_cast<float>(kBranchXfadeSamples));
        const float w_new = t * t * (3.f - 2.f * t);
        const float w_old = 1.f - w_new;
        wet0 = wet0 * w_new + (old0 + _res0) * w_old;
        wet1 = wet1 * w_new + (old1 + _res1) * w_old;
        --_xfade_rem;
    }

    _last_wet0 = wet0;
    _last_wet1 = wet1;

    _mix.Process(inout0, inout1, wet0, wet1, inout0, inout1);
    inout0 = SoftLimit(inout0);
    inout1 = SoftLimit(inout1);
}

void Filter::process_block(const StereoFrame* src, StereoFrame* dst, const size_t n)
{
    if (n == 0u) return;

    // Fallback to per-sample path during rare 4 ms LPF <-> HPF noon-crossing crossfade or oversized blocks
    if (_xfade_rem > 0 || n > kAudioBlockSize) {
        for (size_t k = 0; k < n; ++k) {
            float l = src[k].l;
            float r = src[k].r;
            process(l, r);
            dst[k] = { l, r };
        }
        return;
    }

    StereoFrame wet[kAudioBlockSize];
    if (_is_lpf) {
        _lpf.ProcessStereoFrames(src, wet, n);
    }
    else {
        _hpf.ProcessStereoFrames(src, wet, n);
    }

    _last_wet0 = wet[n - 1u].l;
    _last_wet1 = wet[n - 1u].r;

    // Division-free C1 soft limiter matching SoftLimit's linear core [-0.85, 0.85] & ceiling ~1.35
    auto fast_limit = [](const float x) -> float {
        const float ax = std::fabs(x);
        if (ax <= 0.85f) return x;
        const float ex = ax - 0.85f;
        const float y = (ex >= 1.0f) ? 1.35f : (0.85f + ex * (1.0f - 0.5f * ex));
        return x < 0.0f ? -y : y;
    };

    const float stg = _mix.Stage();
    const float sq  = stg * stg;
    const float lhs = 1.0f - sq;
    const float rhs = 2.0f * stg - sq;

    for (size_t k = 0; k < n; ++k) {
        const float ol = src[k].l * lhs + wet[k].l * rhs;
        const float or_ = src[k].r * lhs + wet[k].r * rhs;
        dst[k] = { fast_limit(ol), fast_limit(or_) };
    }
}
