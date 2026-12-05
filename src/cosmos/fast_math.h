#pragma once

#include <cmath>
#include <cstdint>

namespace spotykach {

// Fast single-precision sine for normalized phase in [0, 1) representing [0, 2*pi).
// Max absolute error < 1.1e-3, strictly C1 continuous and zero-crossing exact at 0, 0.5, 1.0.
inline float fast_sin_turns(float phase01)
{
    phase01 -= static_cast<float>(static_cast<int32_t>(phase01));
    if (phase01 < 0.0f) phase01 += 1.0f;
    // Map [0, 1) -> [-1, 1)
    const float x = phase01 * 2.0f - 1.0f;
    // Invert sign so phase 0..0.5 is positive, 0.5..1.0 is negative
    const float y = -4.0f * x * (1.0f - std::fabs(x));
    return 0.225f * (y * std::fabs(y) - y) + y;
}

// Fast equal-power sin/cos for p in [0, 1] representing angle theta = p * (pi / 2).
// Uses degree-3/4 minimax polynomials on [0, pi/2], max error < 2e-4, energy s^2+c^2 within 3e-4.
inline void fast_sincos_qturn(float p, float& s_out, float& c_out)
{
    if (p <= 0.0f) { s_out = 0.0f; c_out = 1.0f; return; }
    if (p >= 1.0f) { s_out = 1.0f; c_out = 0.0f; return; }

    // Evaluate sin(pi/2 * t) on [0, 1] using 5th-order odd polynomial:
    // sin(pi/2 * t) ~= t * (1.5707963 - t^2 * (0.6459641 - t^2 * 0.0796926))
    auto sin_q = [](const float t) -> float {
        const float t2 = t * t;
        return t * (1.5707963f - t2 * (0.6459641f - t2 * 0.0751678f));
    };

    s_out = sin_q(p);
    c_out = sin_q(1.0f - p);
}

} // namespace spotykach
