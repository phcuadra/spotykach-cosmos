#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "nocopy.h"
#include "stereo_frame.h"

namespace spotykach {

/**
 * GiantHall: Cosmos-inspired vast atmospheric hall reverb.
 *
 * Topology:
 *   - 4-stage stereo prime-length input allpass diffuser (turns transients into mist)
 *   - 4-line prime-length stereo FDN tank (100-213 ms base lines) coupled via
 *     normalized 4x4 Hadamard matrix, with per-line HF damping and subtle LFO modulation
 *
 * Uses a single contiguous float buffer from SDRAM (~262,144 floats = 1 MB per deck).
 */
class GiantHall {
public:
    // Prime diffuser lengths (L and R slightly offset for stereo decorrelation)
    static constexpr size_t kDiffLen[4][2] = {
        { 149, 157 },
        { 211, 223 },
        { 353, 367 },
        { 521, 541 }
    };

    // Dense Lexicon-style prime tank lines (~47 ms, 61 ms, 76 ms, 94 ms @ 48 kHz)
    // Eliminates slapback delay-tap artifacts and fits both decks in on-chip RAM_D2CACHE (zero SDRAM traffic)
    static constexpr size_t kTankLen[4] = { 2267, 2909, 3671, 4517 };
    static constexpr size_t kTankModPad = 64;

    static constexpr size_t kDiffTotalFloats =
        (149 + 157 + 211 + 223 + 353 + 367 + 521 + 541); // 2,522 floats (~10 KB in internal SRAM)

    static constexpr size_t kTankTotalFloats =
        ((2267 + 2909 + 3671 + 4517) + 4 * kTankModPad) * 2; // 27,240 floats (~106.4 KB/deck in RAM_D2CACHE)

    static constexpr size_t kRequiredFloats = kTankTotalFloats;

    GiantHall();
    ~GiantHall() = default;

    void init(const float sample_rate, float* tank_buf);
    void clear();

    void set_decay(const float norm);   // Pitch knob: 0..1 (short room -> giant hall)
    void set_damping(const float norm); // Pos knob:   0..1 (bright shimmer -> dark cavern)
    void set_mix(const float norm);     // Mix knob:   0..1

    float decay() const { return _decay_norm; }
    float damping() const { return _damp_norm; }
    float mix() const { return _mix_norm; }
    bool  is_awake() const { return _awake; }

    void process(StereoFrame& inout, const float gate);
    void process_block(StereoFrame* inout, const float* gates, const size_t n);

private:
    NOCOPY(GiantHall)

    void _apply();

    struct Allpass {
        float* buf { nullptr };
        size_t len { 1 };
        size_t idx { 0 };
        float process(const float in, const float g)
        {
            const float d = buf[idx];
            const float v = in + g * d;
            buf[idx] = v;
            if (++idx >= len) idx = 0;
            return d - g * v;
        }
    };

    struct TankLine {
        float* buf { nullptr };
        float  base_len_f { 1.0f };
        float  buf_len_f { 1.0f };
        size_t buf_len { 1 };
        size_t wr { 0 };
        float lp { 0.0f };
        float dc_x { 0.0f };
        float dc_y { 0.0f };
    };

    float _sample_rate;
    float _decay_norm;
    float _damp_norm;
    float _mix_norm;

    float _fb_gain;
    float _damp_coef;
    float _lfo_phase[4];
    float _lfo_inc[4];
    float _tail_env;
    float _dry_dip;
    bool  _awake;

    float    _diff_sram[kDiffTotalFloats];
    Allpass  _diff[4][2];
    TankLine _tank[4][2];
    float*   _raw_buf;
};

} // namespace spotykach
