#pragma once

#include <cstddef>
#include <cstdint>
#include "nocopy.h"
#include "cosmos/stereo_frame.h"

namespace spotykach {

/**
 * BbdChorus: Warm dual-tap analog Bucket-Brigade Device (BBD) stereo chorus
 * (Juno-60 / Boss CE-2W / Dimension-D inspired) for Cosmos, Reel, and Smear modes.
 *
 * Topology:
 *   - 1024-frame stereo on-chip SRAM delay line (~21.3 ms @ 48 kHz, zero SDRAM traffic)
 *   - Anti-phase primary L/R LFO + slower quadrature secondary LFO (Dimension ensemble width)
 *   - Depth-linked BBD anti-aliasing 1-pole LPF + subtle bucket-brigade soft saturation & feedback
 *   - 0..100% dry/wet mix (50% = lush stereo chorus, 100% = pure tape/BBD pitch vibrato)
 */
class BbdChorus {
public:
    BbdChorus();
    ~BbdChorus() = default;

    void init(const float sample_rate);
    void reset();

    void set_params(const float rate_norm, const float depth_norm, const float mix_norm);

    float rate() const { return _rate_norm; }
    float depth() const { return _depth_norm; }
    float mix() const { return _mix_norm; }

    void process(float& inout_l, float& inout_r);
    void process_block(const StereoFrame* src, StereoFrame* dst, const size_t n);

private:
    NOCOPY(BbdChorus)

    static constexpr size_t kBufLen  = 1024;
    static constexpr size_t kBufMask = kBufLen - 1;

    float _sample_rate;
    float _rate_norm;
    float _depth_norm;
    float _mix_norm;

    // Audio-thread smoothed targets (eliminates zipper noise on rate/depth/mix sweeps)
    float _lfo_inc;
    float _depth_target;
    float _depth_smooth;
    float _mix_target;
    float _mix_smooth;
    float _lp_alpha;
    float _fb_gain;

    float _lfo1_phase;
    float _lfo2_phase;
    float _lp_l;
    float _lp_r;
    float _fb_l;
    float _fb_r;
    float _in_env;
    size_t _wr;

    StereoFrame _buf[kBufLen];
};

} // namespace spotykach
