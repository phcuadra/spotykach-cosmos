#pragma once

#include <cmath>
#include "nocopy.h"
#include "stereo_frame.h"

namespace spotykach {

/**
 * SupCom: Bipolar SOMA Cosmos-style Suppressor / Upward Compressor.
 *
 * Knob position [0..1] (0.5 = neutral bypass):
 *   - [0.0 .. 0.5): Suppressor (Dynamic Overwrite). Incoming dry audio smoothly
 *     ducks the circulating feedback path so new notes carve space out of older loops.
 *   - (0.5 .. 1.0]: Upward Soft-Knee Leveler. Gently boosts quiet, decaying wet
 *     ghosts forward (+12 dB max, gated below -62 dBFS so pure silence stays silent).
 */
class SupCom {
public:
    SupCom():
    _sample_rate { 48000.0f },
    _amount      { 0.5f },
    _in_env      { 0.0f },
    _wet_env     { 0.0f },
    _att_coef    { 0.01f },
    _rel_coef    { 0.0001f },
    _wet_att     { 0.002f },
    _wet_rel     { 0.00008f }
    {}

    void init(const float sample_rate)
    {
        _sample_rate = sample_rate > 1000.0f ? sample_rate : 48000.0f;
        _in_env = 0.0f;
        _wet_env = 0.0f;
        _att_coef = 1.0f - std::exp(-1.0f / (0.006f * _sample_rate)); // 6 ms attack
        _rel_coef = 1.0f - std::exp(-1.0f / (0.380f * _sample_rate)); // 380 ms release
        _wet_att  = 1.0f - std::exp(-1.0f / (0.025f * _sample_rate)); // 25 ms wet env
        _wet_rel  = 1.0f - std::exp(-1.0f / (0.450f * _sample_rate)); // 450 ms wet env
    }

    void set_norm(const float norm)
    {
        _amount = norm < 0.0f ? 0.0f : (norm > 1.0f ? 1.0f : norm);
    }

    float norm() const { return _amount; }

    // Call per sample with live dry input; returns feedback multiplier in [0.12 .. 1.0]
    float process_suppressor(const StereoFrame& dry_in)
    {
        const float mag = std::fmax(std::fabs(dry_in.l), std::fabs(dry_in.r));
        const float c = (mag > _in_env) ? _att_coef : _rel_coef;
        _in_env += c * (mag - _in_env);

        if (_amount >= 0.48f) return 1.0f;

        const float sup = (0.48f - _amount) * (1.0f / 0.48f); // [0..1], max at full CCW
        const float thresh = 0.015f;
        if (_in_env <= thresh) return 1.0f;

        const float excess = (_in_env - thresh) * (2.5f + 6.0f * sup);
        const float duck = 1.0f / (1.0f + excess * sup);
        return duck < 0.12f ? 0.12f : duck;
    }

    // Call per sample on wet output; gently lifts decaying tails when knob > 0.52
    void process_compressor(StereoFrame& wet)
    {
        const float mag = std::fmax(std::fabs(wet.l), std::fabs(wet.r));
        const float c = (mag > _wet_env) ? _wet_att : _wet_rel;
        _wet_env += c * (mag - _wet_env);

        if (_amount <= 0.52f) return;

        const float comp = (_amount - 0.52f) * (1.0f / 0.48f); // [0..1], max at full CW

        // Noise gate floor (-62 dBFS) so pure silence stays dead silent
        static constexpr float kGateFloor = 0.0008f;
        static constexpr float kTargetLvl = 0.28f;
        if (_wet_env <= kGateFloor) return;

        // Smooth fade-in of upward lift above noise floor
        const float gate_t = (_wet_env - kGateFloor) * 250.0f;
        const float gate_fade = gate_t >= 1.0f ? 1.0f : gate_t * gate_t * (3.0f - 2.0f * gate_t);

        float gain = 1.0f;
        if (_wet_env < kTargetLvl) {
            const float desired = kTargetLvl / _wet_env;
            const float max_boost = 1.0f + 2.8f * comp; // up to ~+11.6 dB
            const float clamped = desired > max_boost ? max_boost : desired;
            gain = 1.0f + gate_fade * comp * (clamped - 1.0f) * 0.65f;
        }
        else {
            // Soft downward leveling on loud peaks (hardware vsqrt, zero libm powf)
            const float over = _wet_env * (1.0f / kTargetLvl);
            gain = 1.0f / std::sqrt(1.0f + (over - 1.0f) * 0.87f * comp);
        }

        wet.l *= gain;
        wet.r *= gain;
    }

private:
    NOCOPY(SupCom)

    float _sample_rate;
    float _amount;
    float _in_env;
    float _wet_env;
    float _att_coef;
    float _rel_coef;
    float _wet_att;
    float _wet_rel;
};

} // namespace spotykach
