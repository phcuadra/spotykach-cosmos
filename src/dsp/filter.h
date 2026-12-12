#pragma once

#include <cstddef>
#include "nocopy.h"
#include "biquad.h"
#include "xfade.h"
#include "cosmos/stereo_frame.h"

namespace spotykach {

class Filter {
public:
    Filter();
    ~Filter() = default;

    void init(const float sample_rate);
    void reset();

    float cutoff() const { return _cutoff_norm; }
    void set_cutoff(const float norm);

    float q() const { return _q_norm; }
    void set_q(const float norm);

    float mix() const { return _mix.Stage(); }
    void set_mix(const float norm);

    void set_params(const float cutoff_norm, const float q_norm, const float mix_norm);

    void process(float& inout0, float& inout1);
    void process_block(const StereoFrame* src, StereoFrame* dst, const size_t n);

private:
    NOCOPY(Filter)

    void _apply();

    static constexpr int32_t kBranchXfadeSamples = 192; // 4 ms @ 48 kHz

    infrasonic::LPF12   _lpf;
    infrasonic::HPF12   _hpf;
    XFade               _mix;

    float   _cutoff_norm;
    float   _q_norm;
    bool    _is_lpf;

    // 4 ms smoothstep branch crossfade on LPF <-> HPF noon crossings (with C0 overlap residual)
    int32_t _xfade_rem;
    bool    _xfade_capture_res;
    float   _res0;
    float   _res1;
    float   _last_wet0;
    float   _last_wet1;
};

};
