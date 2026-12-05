#pragma once

#include <cmath>
#include <cstdint>
#include "nocopy.h"
#include "fast_math.h"

namespace spotykach {

/**
 * ChaoticDrift: Asynchronous sine LFO whose frequency is smoothly wandered by a
 * deterministic chaotic logistic map (matching SOMA Cosmos's chaotic Drift architecture).
 *
 * Outputs:
 *   - pan()        in [-1, +1] for equal-power stereo panorama drift
 *   - unipolar()   in [0, 1]   for Phantom Line subsurface bleed swells
 *   - tap_offset() in samples  for optional Lexicon-style micro-tap shimmer above 75% Glow
 */
class ChaoticDrift {
public:
    ChaoticDrift():
    _sample_rate   { 48000.0f },
    _inv_sr        { 1.0f / 48000.0f },
    _rate_norm     { 0.30f },
    _depth_norm    { 0.35f },
    _phase         { 0.0f },
    _chaos_x       { 0.4137f },
    _chaos_prev    { 0.4137f },
    _chaos_next    { 0.7219f },
    _chaos_t       { 0.0f },
    _chaos_inc     { 1.0f / (48000.0f * 7.0f) },
    _base_freq_hz  { 0.06f },
    _pan           { 0.0f },
    _unipolar      { 0.5f },
    _tap_offset    { 0.0f }
    {}

    void init(const float sample_rate, const float seed_x, const float init_phase = 0.0f)
    {
        _sample_rate = sample_rate > 1000.0f ? sample_rate : 48000.0f;
        _inv_sr = 1.0f / _sample_rate;
        _chaos_x = (seed_x > 0.05f && seed_x < 0.95f) ? seed_x : 0.4137f;
        _chaos_prev = _chaos_x;
        _advance_logistic();
        _chaos_next = _chaos_x;
        _chaos_t = 0.0f;
        _phase = init_phase;
        _apply();
    }

    void set_rate(const float norm)
    {
        _rate_norm = norm < 0.0f ? 0.0f : (norm > 1.0f ? 1.0f : norm);
        _apply();
    }

    void set_depth(const float norm)
    {
        _depth_norm = norm < 0.0f ? 0.0f : (norm > 1.0f ? 1.0f : norm);
    }

    void process()
    {
        // Advance smooth cubically interpolated chaotic signal (0.01 - 0.08 Hz wander)
        _chaos_t += _chaos_inc;
        if (_chaos_t >= 1.0f) {
            _chaos_t -= 1.0f;
            _chaos_prev = _chaos_next;
            _advance_logistic();
            _chaos_next = _chaos_x;
        }
        const float u = _chaos_t * _chaos_t * (3.0f - 2.0f * _chaos_t);
        const float chaos = _chaos_prev + u * (_chaos_next - _chaos_prev); // [~0.1, ~0.98]

        // Frequency of pan LFO wanders smoothly between 0.45x and 1.85x base_freq
        const float freq = _base_freq_hz * (0.45f + 1.40f * chaos);
        _phase += freq * _inv_sr;
        if (_phase >= 1.0f) _phase -= 1.0f;

        // Fast continuous polynomial sine (zero libm calls in audio ISR)
        const float s = fast_sin_turns(_phase);
        _pan = s * _depth_norm;
        _unipolar = 0.5f * (s + 1.0f);

        // Strictly pitch-pure from 0..75% Glow; subtle +/-4.5 ms Lexicon micro-tap shimmer above 75%
        float target_tap = 0.0f;
        if (_depth_norm > 0.75f) {
            const float shimmer = (_depth_norm - 0.75f) * 4.0f; // [0..1]
            const float max_samp = 0.0045f * _sample_rate;       // ~216 samples @ 48k
            target_tap = shimmer * shimmer * max_samp * _unipolar;
        }
        // Smooth tap offset (~20 ms) to prevent zipper glitches when sweeping Glow across 75%
        _tap_offset += 0.001f * (target_tap - _tap_offset);
        if (_tap_offset < 1.0e-4f) _tap_offset = 0.0f;
    }

    float pan() const { return _pan; }               // [-1, +1]
    float unipolar() const { return _unipolar; }     // [0, 1]
    float tap_offset() const { return _tap_offset; } // [0, ~216] samples

private:
    NOCOPY(ChaoticDrift)

    void _advance_logistic()
    {
        // Chaotic regime r = 3.91 produces non-repeating bounded trajectories in (0.08, 0.98)
        _chaos_x = 3.91f * _chaos_x * (1.0f - _chaos_x);
        if (_chaos_x < 0.02f || _chaos_x > 0.99f) _chaos_x = 0.5319f;
    }

    void _apply()
    {
        // Base pan LFO rate: 0.015 Hz (~66s cycle) to 0.55 Hz (~1.8s cycle)
        const float r2 = _rate_norm * _rate_norm;
        _base_freq_hz = 0.015f + 0.535f * r2;
        // Chaos update period: ~28s down to ~3.5s
        const float chaos_hz = 0.035f + 0.25f * r2;
        _chaos_inc = chaos_hz * _inv_sr;
    }

    float _sample_rate;
    float _inv_sr;
    float _rate_norm;
    float _depth_norm;
    float _phase;
    float _chaos_x;
    float _chaos_prev;
    float _chaos_next;
    float _chaos_t;
    float _chaos_inc;
    float _base_freq_hz;

    float _pan;
    float _unipolar;
    float _tap_offset;
};

} // namespace spotykach
