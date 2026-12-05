#pragma once

#include <cmath>
#include "stereo_frame.h"

namespace spotykach {

/**
 * Strictly unitary (energy-preserving) cross-feedback matrices for Cosmos Blur.
 *
 * - 2x2 Givens rotation R(theta): ||R(theta)||_2 == 1 for all theta in [0, pi/4].
 * - 4x4 Givens-Hadamard butterfly M(theta) = R(theta_cross) (x) R(theta_intra):
 *   strictly orthogonal (M^T M = I_4) for every angle pair, morphing smoothly from
 *   isolated self-feedback I_4 (blur=0) to a normalized signed Hadamard matrix (blur=1).
 */
struct BlurMatrix {
    static constexpr float kQuarterPi = 0.7853981633974483f;

    struct Coeff {
        float c;
        float s;
    };

    static inline Coeff coeff(const float blur)
    {
        const float b = blur < 0.0f ? 0.0f : (blur > 1.0f ? 1.0f : blur);
        const float theta = b * kQuarterPi;
        return { std::cos(theta), std::sin(theta) };
    }

    static inline void mix2_cs(const Coeff& k,
                               const StereoFrame& in0,
                               const StereoFrame& in1,
                               StereoFrame& out0,
                               StereoFrame& out1)
    {
        out0.l = k.c * in0.l - k.s * in1.l;
        out0.r = k.c * in0.r - k.s * in1.r;
        out1.l = k.s * in0.l + k.c * in1.l;
        out1.r = k.s * in0.r + k.c * in1.r;
    }

    static inline void mix2(const float blur,
                            const StereoFrame& in0,
                            const StereoFrame& in1,
                            StereoFrame& out0,
                            StereoFrame& out1)
    {
        mix2_cs(coeff(blur), in0, in1, out0, out1);
    }

    static inline void mix4_cs(const Coeff& ka,
                               const Coeff& kb,
                               const Coeff& kc,
                               const StereoFrame& a0,
                               const StereoFrame& a1,
                               const StereoFrame& b0,
                               const StereoFrame& b1,
                               StereoFrame& out_a0,
                               StereoFrame& out_a1,
                               StereoFrame& out_b0,
                               StereoFrame& out_b1)
    {
        StereoFrame ta0, ta1, tb0, tb1;
        mix2_cs(ka, a0, a1, ta0, ta1);
        mix2_cs(kb, b0, b1, tb0, tb1);

        // Stage 2 butterfly across Deck A and Deck B: strictly unitary
        mix2_cs(kc, ta0, tb0, out_a0, out_b0);
        mix2_cs(kc, ta1, tb1, out_a1, out_b1);
    }

    static inline void mix4(const float blur_a,
                            const float blur_b,
                            const float blur_cross,
                            const StereoFrame& a0,
                            const StereoFrame& a1,
                            const StereoFrame& b0,
                            const StereoFrame& b1,
                            StereoFrame& out_a0,
                            StereoFrame& out_a1,
                            StereoFrame& out_b0,
                            StereoFrame& out_b1)
    {
        mix4_cs(coeff(blur_a), coeff(blur_b), coeff(blur_cross),
                a0, a1, b0, b1, out_a0, out_a1, out_b0, out_b1);
    }
};

} // namespace spotykach
