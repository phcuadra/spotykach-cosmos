#include "cosmos_core.h"
#include "fast_math.h"
#ifdef COSMOS_DIAG
#include "hw/diag.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstring>

using namespace spotykach;

namespace {

static constexpr float kSoftLimitKnee      = 0.75f;   // Soft limiter knee (-2.5 dBFS); exact C1 ceiling at 1.0
static constexpr float kSoftLimitSpan      = 0.50f;   // 2 * (1.0 - 0.75) for exact slope-1 -> slope-0 quadratic
static constexpr float kCvDeadband         = 0.01f;   // 1% bipolar crossfade CV deadband
static constexpr float kHybridBleedMax     = 0.45f;   // Max Reel -> Cosmos coupled feedback bleed at Blur = 1.0
static constexpr float kHybridSmearBleedMax = 0.35f;  // Max Reel/Cosmos -> Smear coupled diffuser send at Blur = 1.0
static constexpr float kHybridBleedSlew    = 0.0014f; // ~15 ms 1-pole slew @ 48 kHz (zero start/stop tick)
static constexpr float kCoupleRampStep     = 1.0f / (0.0035f * kSampleRate); // 3.5 ms linear ramp (finishes inside 5 ms SD mute)
static constexpr float kFlakeVcaGain       = 1.45f;   // Boosts active shedding signal to reach full VCA opening
static constexpr float kCraterVcaGain      = 1.10f;   // Mild concave boost so 35-70% erosion opens wide windows

#ifdef __ARM_ARCH
#define CORE_DTCM __attribute__((section(".dtcmram_bss"), aligned(32)))
#else
#define CORE_DTCM
#endif

// Block scratch in zero-wait-state DTCMRAM (~21.4 KB) so Deck A & Deck B never thrash L1 D-cache or SDRAM banks
struct CoreBlockScratch {
    StereoFrame dry[kAudioBlockSize];
    StereoFrame cos_a[kAudioBlockSize];
    StereoFrame cos_b[kAudioBlockSize];
    StereoFrame reel_a[kAudioBlockSize];
    StereoFrame reel_b[kAudioBlockSize];
    StereoFrame smear_a[kAudioBlockSize];
    StereoFrame smear_b[kAudioBlockSize];
    StereoFrame coupled_a[kAudioBlockSize];
    StereoFrame coupled_b[kAudioBlockSize];
    StereoFrame out_a[kAudioBlockSize];
    StereoFrame out_b[kAudioBlockSize];
    StereoFrame fb_a0[kAudioBlockSize];
    StereoFrame fb_a1[kAudioBlockSize];
    StereoFrame fb_b0[kAudioBlockSize];
    StereoFrame fb_b1[kAudioBlockSize];
    StereoFrame sh_a0[kAudioBlockSize];
    StereoFrame sh_a1[kAudioBlockSize];
    StereoFrame sh_b0[kAudioBlockSize];
    StereoFrame sh_b1[kAudioBlockSize];
    CosmosDeck::BlockCtrl ctrl_a;
    CosmosDeck::BlockCtrl ctrl_b;
};
static CoreBlockScratch CORE_DTCM s_core;

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// Division-free C1 quadratic soft ceiling: identity in [-0.75, 0.75], slope 1 -> 0 across [0.75, 1.25] -> ceiling 1.0
inline float soft_limit(const float x)
{
    const float ax = std::fabs(x);
    if (ax <= kSoftLimitKnee) return x;
    const float ex = ax - kSoftLimitKnee;
    const float limited = (ex >= kSoftLimitSpan) ? 1.0f : (kSoftLimitKnee + ex * (1.0f - ex));
    return x < 0.0f ? -limited : limited;
}

inline bool deck_mode_audio_ready(const CosmosDeck& deck, const CosmosDeck::EngineMode mode)
{
    switch (mode) {
        case CosmosDeck::EngineMode::Cosmos: return deck.needs_cosmos_audio();
        case CosmosDeck::EngineMode::Reel:   return deck.needs_reel_audio();
        case CosmosDeck::EngineMode::Smear:  return deck.needs_smear_audio();
    }
    return false;
}

} // namespace

CosmosCore::CosmosCore():
_coupling        { CouplingMode::Independent },
_xfade_norm      { 0.5f },
_xfade_mod       { 0.0f },
_palimpsest_vca  { 0.0f },
_hybrid_bleed_ab { 0.0f },
_hybrid_bleed_ba { 0.0f },
_couple_env      { 0.0f },
_palimpsest_mix  { 0.0f },
_active_coupled  { false },
_active_a_mode   { CosmosDeck::EngineMode::Cosmos },
_active_b_mode   { CosmosDeck::EngineMode::Cosmos },
_b_donor_mode    { false },
_frozen          { false }
{}

void CosmosCore::init(const Params& p)
{
    std::memset(&s_core, 0, sizeof(s_core));
    const float sr = p.sample_rate > 1000.0f ? p.sample_rate : kSampleRate;
    _xfade_smooth.init(sr);
    _palimpsest_smooth.init(sr);
    _hybrid_bleed_ab = 0.0f;
    _hybrid_bleed_ba = 0.0f;
    _couple_env = 0.0f;
    _palimpsest_mix = 0.0f;
    _active_coupled = false;
    _active_a_mode = CosmosDeck::EngineMode::Cosmos;
    _active_b_mode = CosmosDeck::EngineMode::Cosmos;
    _b_donor_mode = false;

    for (uint8_t d = 0; d < kDecksCount; ++d) {
        CosmosDeck::Params dp{};
        dp.ref = static_cast<DeckRef>(d);
        dp.sample_rate = sr;
        dp.line0_buf = p.line_bufs[d * 2];
        dp.line1_buf = p.line_bufs[d * 2 + 1];
        dp.line_capacity = p.line_capacity;
        dp.hall_buf = p.hall_bufs[d];
        dp.smear_buf = p.smear_bufs[d];
        _decks[d].init(dp);
    }
}

void CosmosCore::set_crossfade(const float norm)
{
    _xfade_norm = clamp01(norm);
}

void CosmosCore::set_crossfade_mod(const float bipolar)
{
    _xfade_mod = std::fabs(bipolar) < kCvDeadband ? 0.0f : bipolar;
}

void CosmosCore::process(const float* const* in, float** out, const size_t size)
{
    using Mode = CosmosDeck::EngineMode;
    auto& deck_a = _decks[0];
    auto& deck_b = _decks[1];

    const bool load_a = deck_a.is_loading();
    const bool load_b = deck_b.is_loading();
    const bool muting_a = deck_a.is_load_muting();
    const bool muting_b = deck_b.is_load_muting();
    const bool load_blocked = load_a || load_b || muting_a || muting_b;
#ifdef COSMOS_DIAG
    const uint32_t tap0 = diag::now_cycles();
    diag::set_stage(9);
#endif
    if (!load_a) deck_a.apply_pending_controls();
    if (!load_b) deck_b.apply_pending_controls();
#ifdef COSMOS_DIAG
    diag::g_cur_cos_cyc += (diag::now_cycles() - tap0);
#endif

    const bool want_coupled = (_coupling == CouplingMode::Coupled4Line);
    const Mode want_a_mode  = deck_a.audio_engine_mode();
    const Mode want_b_mode  = deck_b.audio_engine_mode();
    const bool want_cos_cos = want_coupled && want_a_mode == Mode::Cosmos && want_b_mode == Mode::Cosmos;
    const bool want_b_donor = want_cos_cos
                                  ? ((!load_b && !muting_b) ? deck_b.is_muted() : _b_donor_mode)
                                  : false;

    const bool active_pair_no_cross = (_active_a_mode == Mode::Reel  && _active_b_mode == Mode::Reel)
                                   || (_active_a_mode == Mode::Smear && _active_b_mode == Mode::Smear);
    const bool old_sources_valid = !load_a && !load_b
        && (!_active_coupled
            || active_pair_no_cross
            || (deck_mode_audio_ready(deck_a, _active_a_mode) && deck_mode_audio_ready(deck_b, _active_b_mode)));
    if (!old_sources_valid) {
        _couple_env = 0.0f;
    }

    // Precompute strictly unitary BlurMatrix rotation coefficients once per block
    const float ba = deck_a.effective_blur();
    const float bb = deck_b.effective_blur();
    const float bc = 0.5f * (ba + bb);
    const BlurMatrix::Coeff ka = BlurMatrix::coeff(ba);
    const BlurMatrix::Coeff kb = BlurMatrix::coeff(bb);
    const BlurMatrix::Coeff kc = (_active_coupled || want_coupled)
                                     ? BlurMatrix::coeff(bc)
                                     : BlurMatrix::Coeff { 1.0f, 0.0f };

    const float xf_target = clamp01(_xfade_norm + _xfade_mod);
    const float dry_a = 1.0f - deck_a.dry_wet_norm();
    const float dry_b = 1.0f - deck_b.dry_wet_norm();
    const bool  want_pal = (_coupling == CouplingMode::Palimpsest);
    const float target_pal = want_pal ? 1.0f : 0.0f;

    size_t off = 0;
    while (off < size) {
        const size_t n = std::min<size_t>(kAudioBlockSize, size - off);

        const bool cos_a   = !load_a && deck_a.needs_cosmos_audio();
        const bool cos_b   = !load_b && deck_b.needs_cosmos_audio();
        const bool reel_a  = !load_a && deck_a.needs_reel_audio();
        const bool reel_b  = !load_b && deck_b.needs_reel_audio();
        const bool smear_a = !load_a && deck_a.needs_smear_audio();
        const bool smear_b = !load_b && deck_b.needs_smear_audio();

        for (size_t k = 0; k < n; ++k) {
            s_core.dry[k] = { in[0][off + k], in[1][off + k] };
        }

        // ---------------------------------------------------------------------
        // PASS 1: Shared per-deck block controls + Cosmos / Reel + Hybrid coupling staging
        // ---------------------------------------------------------------------
#ifdef COSMOS_DIAG
        const uint32_t tp1 = diag::now_cycles();
        diag::set_stage(10);
#endif
        // Block-rate controls for BOTH decks across ALL modes (~5k/deck instead of ~95k/deck!)
        if (!load_a) deck_a.begin_block(s_core.dry, s_core.ctrl_a, n, _frozen, smear_a, cos_a, reel_a);
        if (!load_b) deck_b.begin_block(s_core.dry, s_core.ctrl_b, n, _frozen, smear_b, cos_b, reel_b);

        // Sequential zero-bounce SDRAM read for outgoing read-only Cosmos Melt-In / crossfades (10x faster!)
        const bool cos_a_fast_frozen = cos_a && (want_a_mode != Mode::Cosmos) && (!cos_b || !_active_coupled || _couple_env <= 0.0f);
        const bool cos_b_fast_frozen = cos_b && (want_b_mode != Mode::Cosmos) && (!cos_a || !_active_coupled || _couple_env <= 0.0f);
        if (cos_a_fast_frozen) {
            deck_a.process_cosmos_frozen_block(s_core.ctrl_a, s_core.cos_a, n);
        }
        else if (!cos_a) {
            std::memset(s_core.cos_a, 0, n * sizeof(StereoFrame));
        }
        if (cos_b_fast_frozen) {
            deck_b.process_cosmos_frozen_block(s_core.ctrl_b, s_core.cos_b, n);
        }
        else if (!cos_b) {
            std::memset(s_core.cos_b, 0, n * sizeof(StereoFrame));
        }

        const bool cos_a_loop = cos_a && !cos_a_fast_frozen;
        const bool cos_b_loop = cos_b && !cos_b_fast_frozen;
        const bool need_couple_loop = _active_coupled || want_coupled || (_couple_env > 0.0f);

        if (!cos_a_loop && !cos_b_loop && !reel_a && !reel_b && !need_couple_loop) {
            // Ultra-fast path: pure Dual Smear OR read-only Cosmos Melt-In (zero per-sample loop!)
            if (smear_a) std::memset(s_core.coupled_a, 0, n * sizeof(StereoFrame));
            if (smear_b) std::memset(s_core.coupled_b, 0, n * sizeof(StereoFrame));
            std::memset(s_core.reel_a, 0, n * sizeof(StereoFrame));
            std::memset(s_core.reel_b, 0, n * sizeof(StereoFrame));

            const bool routing_diff = (_active_coupled != want_coupled)
                                   || (_active_a_mode  != want_a_mode)
                                   || (_active_b_mode  != want_b_mode)
                                   || (_b_donor_mode   != want_b_donor);
            if (_couple_env <= 0.0f && !load_blocked && routing_diff) {
                _active_coupled = want_coupled;
                _active_a_mode  = want_a_mode;
                _active_b_mode  = want_b_mode;
                _b_donor_mode   = want_b_donor;
            }
            const float decay_b = (n == kAudioBlockSize) ? 0.8742f : (1.0f - kHybridBleedSlew * static_cast<float>(n));
            _hybrid_bleed_ab *= decay_b;
            _hybrid_bleed_ba *= decay_b;
        }
        else {
            if (!reel_a) std::memset(s_core.reel_a, 0, n * sizeof(StereoFrame));
            if (!reel_b) std::memset(s_core.reel_b, 0, n * sizeof(StereoFrame));

            // Sub-pass 1A: Line-by-line sequential SDRAM reads for active Cosmos decks (ZERO A0<->A1<->B0<->B1 bouncing!)
            if (cos_a_loop) {
                deck_a.read_lines_block(s_core.ctrl_a, s_core.fb_a0, s_core.fb_a1, s_core.sh_a0, s_core.sh_a1, n);
            }
            if (cos_b_loop) {
                deck_b.read_lines_block(s_core.ctrl_b, s_core.fb_b0, s_core.fb_b1, s_core.sh_b0, s_core.sh_b1, n);
            }

            // Sub-pass 1B: Pure DTCMRAM Cosmos wet mix, Reel processing, Coupling & Blur routing
            for (size_t k = 0; k < n; ++k) {
                const StereoFrame& dry = s_core.dry[k];

                // 1. Render Cosmos stereo wet from DTCMRAM buffers
                const StereoFrame a0 = cos_a_loop ? s_core.fb_a0[k] : StereoFrame { 0.0f, 0.0f };
                const StereoFrame a1 = cos_a_loop ? s_core.fb_a1[k] : StereoFrame { 0.0f, 0.0f };
                const StereoFrame b0 = cos_b_loop ? s_core.fb_b0[k] : StereoFrame { 0.0f, 0.0f };
                const StereoFrame b1 = cos_b_loop ? s_core.fb_b1[k] : StereoFrame { 0.0f, 0.0f };
                StereoFrame cos_a_wet = cos_a_fast_frozen ? s_core.cos_a[k] : StereoFrame { 0.0f, 0.0f };
                StereoFrame cos_b_wet = cos_b_fast_frozen ? s_core.cos_b[k] : StereoFrame { 0.0f, 0.0f };
                if (cos_a_loop) {
                    cos_a_wet = deck_a.render_cosmos_wet_pan(s_core.sh_a0[k], s_core.sh_a1[k],
                                                             s_core.ctrl_a.drift0_pan[k], s_core.ctrl_a.drift1_pan[k]);
                    s_core.cos_a[k] = cos_a_wet;
                }
                if (cos_b_loop) {
                    cos_b_wet = deck_b.render_cosmos_wet_pan(s_core.sh_b0[k], s_core.sh_b1[k],
                                                             s_core.ctrl_b.drift0_pan[k], s_core.ctrl_b.drift1_pan[k]);
                    s_core.cos_b[k] = cos_b_wet;
                }

                // 2. Process active Reel stereo engines
                StereoFrame reel_a_wet { 0.0f, 0.0f };
                StereoFrame reel_b_wet { 0.0f, 0.0f };
                if (reel_a) {
                    reel_a_wet = deck_a.process_reel_ctrl(dry, s_core.ctrl_a.fb[k], s_core.ctrl_a.erase[k],
                                                          s_core.ctrl_a.drift0_pan[k], s_core.ctrl_a.drift0_tap[k], _frozen);
                    s_core.reel_a[k] = reel_a_wet;
                }
                if (reel_b) {
                    reel_b_wet = deck_b.process_reel_ctrl(dry, s_core.ctrl_b.fb[k], s_core.ctrl_b.erase[k],
                                                          s_core.ctrl_b.drift0_pan[k], s_core.ctrl_b.drift0_tap[k], _frozen);
                    s_core.reel_b[k] = reel_b_wet;
                }

                // Smooth 3.5 ms cross-deck coupling envelope
                const bool routing_diff = (_active_coupled != want_coupled)
                                       || (_active_a_mode  != want_a_mode)
                                       || (_active_b_mode  != want_b_mode)
                                       || (_b_donor_mode   != want_b_donor);
                if (_couple_env <= 0.0f && !load_blocked && routing_diff) {
                    _active_coupled = want_coupled;
                    _active_a_mode  = want_a_mode;
                    _active_b_mode  = want_b_mode;
                    _b_donor_mode   = want_b_donor;
                }

                const bool still_diff = (_active_coupled != want_coupled)
                                     || (_active_a_mode  != want_a_mode)
                                     || (_active_b_mode  != want_b_mode)
                                     || (_b_donor_mode   != want_b_donor);
                const bool active_has_cross = _active_coupled
                                           && !(_active_a_mode == Mode::Reel  && _active_b_mode == Mode::Reel)
                                           && !(_active_a_mode == Mode::Smear && _active_b_mode == Mode::Smear);
                const float target_couple = (!load_blocked && !still_diff && active_has_cross) ? 1.0f : 0.0f;
                if (_couple_env < target_couple) {
                    _couple_env = std::fmin(1.0f, _couple_env + kCoupleRampStep);
                }
                else if (_couple_env > target_couple) {
                    _couple_env = std::fmax(0.0f, _couple_env - kCoupleRampStep);
                }

                float target_bleed_ab = 0.0f;
                float target_bleed_ba = 0.0f;
                if (_active_coupled && !load_a && !load_b) {
                    if (_active_a_mode == Mode::Reel && _active_b_mode == Mode::Cosmos && deck_a.reel().play_gate_active()) {
                        target_bleed_ab = bb * kHybridBleedMax;
                    }
                    else if (_active_a_mode == Mode::Reel && _active_b_mode == Mode::Smear && deck_a.reel().play_gate_active()) {
                        target_bleed_ab = bb * kHybridSmearBleedMax;
                    }
                    else if (_active_a_mode == Mode::Cosmos && _active_b_mode == Mode::Smear) {
                        target_bleed_ab = bb * kHybridSmearBleedMax;
                    }

                    if (_active_b_mode == Mode::Reel && _active_a_mode == Mode::Cosmos && deck_b.reel().play_gate_active()) {
                        target_bleed_ba = ba * kHybridBleedMax;
                    }
                    else if (_active_b_mode == Mode::Reel && _active_a_mode == Mode::Smear && deck_b.reel().play_gate_active()) {
                        target_bleed_ba = ba * kHybridSmearBleedMax;
                    }
                    else if (_active_b_mode == Mode::Cosmos && _active_a_mode == Mode::Smear) {
                        target_bleed_ba = ba * kHybridSmearBleedMax;
                    }
                }
                _hybrid_bleed_ab += kHybridBleedSlew * (target_bleed_ab - _hybrid_bleed_ab);
                _hybrid_bleed_ba += kHybridBleedSlew * (target_bleed_ba - _hybrid_bleed_ba);

                // Stage Hybrid Reel/Cosmos -> Smear sends for Pass 2 & Pass 3
                if (smear_a) {
                    StereoFrame coupled_a { 0.0f, 0.0f };
                    if (_active_coupled && !load_a && !load_b && _active_a_mode == Mode::Smear) {
                        const float b = _hybrid_bleed_ba * _couple_env;
                        if (b > 1e-4f) {
                            if (_active_b_mode == Mode::Reel && reel_b) {
                                coupled_a = { reel_b_wet.l * b, reel_b_wet.r * b };
                            }
                            else if (_active_b_mode == Mode::Cosmos && cos_b) {
                                coupled_a = { cos_b_wet.l * b, cos_b_wet.r * b };
                            }
                        }
                    }
                    s_core.coupled_a[k] = coupled_a;
                }
                if (smear_b) {
                    StereoFrame coupled_b { 0.0f, 0.0f };
                    if (_active_coupled && !load_a && !load_b && _active_b_mode == Mode::Smear) {
                        const float b = _hybrid_bleed_ab * _couple_env;
                        if (b > 1e-4f) {
                            if (_active_a_mode == Mode::Reel && reel_a) {
                                coupled_b = { reel_a_wet.l * b, reel_a_wet.r * b };
                            }
                            else if (_active_a_mode == Mode::Cosmos && cos_a) {
                                coupled_b = { cos_a_wet.l * b, cos_a_wet.r * b };
                            }
                        }
                    }
                    s_core.coupled_b[k] = coupled_b;
                }

                // 3. Compute Blur cross-feedback routing into DTCMRAM for Sub-pass 1C
                if (cos_a_loop || cos_b_loop) {
                    StereoFrame fb_a0{}, fb_a1{}, fb_b0{}, fb_b1{};
                    if (_active_coupled && !load_a && !load_b) {
                        if (_active_a_mode == Mode::Cosmos && _active_b_mode == Mode::Cosmos && cos_a_loop && cos_b_loop) {
                            if (_b_donor_mode) {
                                deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                                deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                                const float bleed = bc * (0.15f + 0.85f * s_core.ctrl_b.drift0_uni[k]) * 0.50f * _couple_env;
                                const float keep = 1.0f - 0.5f * bleed * bleed;
                                fb_a0.l = fb_a0.l * keep + b0.l * bleed;
                                fb_a0.r = fb_a0.r * keep + b0.r * bleed;
                                fb_a1.l = fb_a1.l * keep + b1.l * bleed;
                                fb_a1.r = fb_a1.r * keep + b1.r * bleed;
                            }
                            else {
                                StereoFrame ta0{}, ta1{}, tb0{}, tb1{};
                                deck_a.route_internal_blur_cs(ka, a0, a1, ta0, ta1);
                                deck_b.route_internal_blur_cs(kb, b0, b1, tb0, tb1);

                                BlurMatrix::Coeff kc_cur = kc;
                                if (_couple_env <= 0.0f) {
                                    kc_cur = { 1.0f, 0.0f };
                                }
                                else if (_couple_env < 1.0f) {
                                    fast_sincos_qturn(0.5f * bc * _couple_env, kc_cur.s, kc_cur.c);
                                }
                                BlurMatrix::mix2_cs(kc_cur, ta0, tb0, fb_a0, fb_b0);
                                BlurMatrix::mix2_cs(kc_cur, ta1, tb1, fb_a1, fb_b1);
                            }
                        }
                        else if (_active_a_mode == Mode::Reel && _active_b_mode == Mode::Cosmos && reel_a && cos_b_loop) {
                            if (cos_a_loop) deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                            deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                            const float b = _hybrid_bleed_ab * _couple_env;
                            if (b > 1e-4f) {
                                const float keep = 1.0f - 0.5f * b * b;
                                fb_b0.l = fb_b0.l * keep + reel_a_wet.l * b;
                                fb_b0.r = fb_b0.r * keep + reel_a_wet.r * b;
                                fb_b1.l = fb_b1.l * keep + reel_a_wet.l * b;
                                fb_b1.r = fb_b1.r * keep + reel_a_wet.r * b;
                            }
                        }
                        else if (_active_a_mode == Mode::Cosmos && _active_b_mode == Mode::Reel && cos_a_loop && reel_b) {
                            deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                            if (cos_b_loop) deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                            const float b = _hybrid_bleed_ba * _couple_env;
                            if (b > 1e-4f) {
                                const float keep = 1.0f - 0.5f * b * b;
                                fb_a0.l = fb_a0.l * keep + reel_b_wet.l * b;
                                fb_a0.r = fb_a0.r * keep + reel_b_wet.r * b;
                                fb_a1.l = fb_a1.l * keep + reel_b_wet.l * b;
                                fb_a1.r = fb_a1.r * keep + reel_b_wet.r * b;
                            }
                        }
                        else {
                            if (cos_a_loop) deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                            if (cos_b_loop) deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                        }
                    }
                    else {
                        if (cos_a_loop) deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                        if (cos_b_loop) deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                    }

                    if (cos_a_loop) { s_core.fb_a0[k] = fb_a0; s_core.fb_a1[k] = fb_a1; }
                    if (cos_b_loop) { s_core.fb_b0[k] = fb_b0; s_core.fb_b1[k] = fb_b1; }
                }
            }

            // Sub-pass 1C: Line-by-line sequential SDRAM writes + register-resident Disintegrate::erode_line_block()!
            if (cos_a_loop) {
                deck_a.write_lines_block(s_core.fb_a0, s_core.fb_a1, s_core.dry, s_core.ctrl_a, _frozen, n);
            }
            if (cos_b_loop) {
                deck_b.write_lines_block(s_core.fb_b0, s_core.fb_b1, s_core.dry, s_core.ctrl_b, _frozen, n);
            }
        }
#ifdef COSMOS_DIAG
        diag::g_cur_cos_cyc += (diag::now_cycles() - tp1);
#endif

        // ---------------------------------------------------------------------
        // PASS 2: Deck A Smear Reverb — full contiguous block (zero A<->B cache/SDRAM thrashing!)
        // ---------------------------------------------------------------------
        if (smear_a) {
#ifdef COSMOS_DIAG
            const uint32_t tsa = diag::now_cycles();
            diag::set_stage(12);
#endif
            deck_a.process_smear_block(s_core.dry, s_core.cos_a, s_core.reel_a, s_core.coupled_a,
                                       s_core.ctrl_a.rec, s_core.ctrl_a.fb, s_core.ctrl_a.erase,
                                       s_core.ctrl_a.drift0_uni, s_core.ctrl_a.grit_smear,
                                       s_core.smear_a, n, _frozen);
#ifdef COSMOS_DIAG
            diag::g_cur_sm_a_cyc += (diag::now_cycles() - tsa);
#endif
        }
        else {
            std::memset(s_core.smear_a, 0, n * sizeof(StereoFrame));
        }

        // ---------------------------------------------------------------------
        // PASS 3: Deck B Smear Reverb — full contiguous block
        // ---------------------------------------------------------------------
        if (smear_b) {
#ifdef COSMOS_DIAG
            const uint32_t tsb = diag::now_cycles();
            diag::set_stage(13);
#endif
            deck_b.process_smear_block(s_core.dry, s_core.cos_b, s_core.reel_b, s_core.coupled_b,
                                       s_core.ctrl_b.rec, s_core.ctrl_b.fb, s_core.ctrl_b.erase,
                                       s_core.ctrl_b.drift0_uni, s_core.ctrl_b.grit_smear,
                                       s_core.smear_b, n, _frozen);
#ifdef COSMOS_DIAG
            diag::g_cur_sm_b_cyc += (diag::now_cycles() - tsb);
#endif
        }
        else {
            std::memset(s_core.smear_b, 0, n * sizeof(StereoFrame));
        }

        // ---------------------------------------------------------------------
        // PASS 4: Per-deck output block rendering (L1-friendly) + Master Crossfade / Palimpsest
        // ---------------------------------------------------------------------
#ifdef COSMOS_DIAG
        const uint32_t to0 = diag::now_cycles();
        diag::set_stage(15);
#endif
        if (load_a) {
            for (size_t k = 0; k < n; ++k) {
                s_core.out_a[k] = { s_core.dry[k].l * dry_a, s_core.dry[k].r * dry_a };
            }
        }
        else {
            deck_a.render_deck_output_block(s_core.cos_a, s_core.reel_a, s_core.smear_a, s_core.dry, s_core.out_a, n);
        }

        if (load_b) {
            for (size_t k = 0; k < n; ++k) {
                s_core.out_b[k] = { s_core.dry[k].l * dry_b, s_core.dry[k].r * dry_b };
            }
        }
        else {
            deck_b.render_deck_output_block(s_core.cos_b, s_core.reel_b, s_core.smear_b, s_core.dry, s_core.out_b, n);
        }

        // Precompute Palimpsest telemetry once per 2 ms block (VCA smoother tau ~= 25 ms)
        float pal_flake_sig = 0.0f;
        float pal_crater_sig = 0.0f;
        if (want_pal && !load_a) {
            pal_flake_sig  = clamp01(deck_a.active_flake() * kFlakeVcaGain);
            const float wear_raw = clamp01(deck_a.cumulative_wear());
            pal_crater_sig = clamp01(std::sqrt(wear_raw) * kCraterVcaGain);
        }

        for (size_t k = 0; k < n; ++k) {
            const StereoFrame& out_a = s_core.out_a[k];
            const StereoFrame& out_b = s_core.out_b[k];

            const float xf = _xfade_smooth.process(xf_target);
            if (_palimpsest_mix < target_pal) {
                _palimpsest_mix = std::fmin(1.0f, _palimpsest_mix + kCoupleRampStep);
            }
            else if (_palimpsest_mix > target_pal) {
                _palimpsest_mix = std::fmax(0.0f, _palimpsest_mix - kCoupleRampStep);
            }

            StereoFrame mix { 0.0f, 0.0f };
            if (!want_pal && _palimpsest_mix <= 0.0f) {
                _palimpsest_vca = _palimpsest_smooth.process(0.0f);
                float gb = 0.0f, ga = 1.0f;
                fast_sincos_qturn(xf, gb, ga);
                mix.l = out_a.l * ga + out_b.l * gb;
                mix.r = out_a.r * ga + out_b.r * gb;
            }
            else {
                float target_vca = 0.0f;
                if (want_pal) {
                    if (xf <= 0.5f) {
                        const float t = xf * 2.0f;
                        target_vca = pal_flake_sig * (1.0f - 0.5f * t) + pal_crater_sig * (0.5f * t);
                    }
                    else {
                        const float t = (xf - 0.5f) * 2.0f;
                        target_vca = pal_flake_sig * (0.5f * (1.0f - t)) + pal_crater_sig * (0.5f + 0.5f * t);
                    }
                }
                const float vca = _palimpsest_smooth.process(clamp01(target_vca));
                _palimpsest_vca = vca;

                if (_palimpsest_mix >= 1.0f) {
                    mix.l = out_a.l + out_b.l * vca;
                    mix.r = out_a.r + out_b.r * vca;
                }
                else {
                    float gb_xf = 0.0f, ga_xf = 1.0f;
                    fast_sincos_qturn(xf, gb_xf, ga_xf);
                    const float ga = ga_xf + _palimpsest_mix * (1.0f - ga_xf);
                    const float gb = gb_xf + _palimpsest_mix * (vca - gb_xf);
                    mix.l = out_a.l * ga + out_b.l * gb;
                    mix.r = out_a.r * ga + out_b.r * gb;
                }
            }

            out[0][off + k] = soft_limit(mix.l);
            out[1][off + k] = soft_limit(mix.r);
        }
#ifdef COSMOS_DIAG
        diag::g_cur_out_cyc += (diag::now_cycles() - to0);
#endif
        off += n;
    }
}
