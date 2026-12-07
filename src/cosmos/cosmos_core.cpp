#include "cosmos_core.h"
#include "fast_math.h"
#include <algorithm>
#include <cmath>

using namespace spotykach;

namespace {

static constexpr float kSoftLimitKnee      = 0.75f;   // Soft limiter knee (-2.5 dBFS); asymptotically approaches 1.0
static constexpr float kSoftLimitMargin    = 1.0f - kSoftLimitKnee;
static constexpr float kCvDeadband         = 0.01f;   // 1% bipolar crossfade CV deadband
static constexpr float kHybridBleedMax     = 0.45f;   // Max Reel -> Cosmos coupled feedback bleed at Blur = 1.0
static constexpr float kHybridSmearBleedMax = 0.35f;  // Max Reel/Cosmos -> Smear coupled diffuser send at Blur = 1.0
static constexpr float kHybridBleedSlew    = 0.0014f; // ~15 ms 1-pole slew @ 48 kHz (zero start/stop tick)
static constexpr float kCoupleRampStep     = 1.0f / (0.0035f * kSampleRate); // 3.5 ms linear ramp (finishes inside 5 ms SD mute)
static constexpr float kFlakeVcaGain       = 1.45f;   // Boosts active shedding signal to reach full VCA opening
static constexpr float kCraterVcaGain      = 1.10f;   // Mild concave boost so 35-70% erosion opens wide windows

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

inline float soft_limit(const float x)
{
    // Smooth rational limiter keeping master output cleanly bounded in [-1, 1]
    const float ax = std::fabs(x);
    if (ax <= kSoftLimitKnee) return x;
    const float excess = ax - kSoftLimitKnee;
    const float limited = kSoftLimitKnee + kSoftLimitMargin * (excess / (kSoftLimitMargin + excess));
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
    if (!load_a) deck_a.apply_pending_controls();
    if (!load_b) deck_b.apply_pending_controls();

    const bool want_coupled = (_coupling == CouplingMode::Coupled4Line);
    const Mode want_a_mode  = deck_a.audio_engine_mode();
    const Mode want_b_mode  = deck_b.audio_engine_mode();
    // Hold Phantom Donor target steady while Deck B is load-muting/loading (only applies to Cosmos+Cosmos)
    const bool want_cos_cos = want_coupled && want_a_mode == Mode::Cosmos && want_b_mode == Mode::Cosmos;
    const bool want_b_donor = want_cos_cos
                                  ? ((!load_b && !muting_b) ? deck_b.is_muted() : _b_donor_mode)
                                  : false;

    // If an immediate=true mode jump or SD load removed the outgoing topology's audio source,
    // reset _couple_env to 0 so the new topology ramps smoothly up without reading stale silence.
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

    for (size_t i = 0; i < size; ++i) {
        const StereoFrame dry { in[0][i], in[1][i] };

        // 0. Step shared per-deck controls once per sample (drift, grit gate, feedback, erase smoothers)
        if (!load_a) deck_a.begin_sample(dry, _frozen);
        if (!load_b) deck_b.begin_sample(dry, _frozen);

        const bool cos_a   = !load_a && deck_a.needs_cosmos_audio();
        const bool cos_b   = !load_b && deck_b.needs_cosmos_audio();
        const bool reel_a  = !load_a && deck_a.needs_reel_audio();
        const bool reel_b  = !load_b && deck_b.needs_reel_audio();
        const bool smear_a = !load_a && deck_a.needs_smear_audio();
        const bool smear_b = !load_b && deck_b.needs_smear_audio();

        // 1. Read active Cosmos stereo drifting lines (feedback taps + ahead-of-head shimmer taps)
        StereoFrame a0{}, a1{}, b0{}, b1{};
        StereoFrame sh_a0{}, sh_a1{}, sh_b0{}, sh_b1{};
        if (cos_a) deck_a.read_lines(a0, a1, sh_a0, sh_a1);
        if (cos_b) deck_b.read_lines(b0, b1, sh_b0, sh_b1);
        const StereoFrame cos_a_wet = cos_a ? deck_a.render_cosmos_wet(sh_a0, sh_a1) : StereoFrame { 0.0f, 0.0f };
        const StereoFrame cos_b_wet = cos_b ? deck_b.render_cosmos_wet(sh_b0, sh_b1) : StereoFrame { 0.0f, 0.0f };

        // 2. Process active Reel stereo engines (ready before feedback/Smear routing for Melt-In & Hybrid Coupled)
        StereoFrame reel_a_wet{}, reel_b_wet{};
        if (reel_a) reel_a_wet = deck_a.process_reel(dry, _frozen);
        if (reel_b) reel_b_wet = deck_b.process_reel(dry, _frozen);

        // Smooth 3.5 ms cross-deck coupling envelope for SD WAV loads AND live routing switches
        // (Coupled4Line <-> Independent, Cosmos <-> Reel <-> Smear, and Alt+Play B Phantom Donor).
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

        // Smooth Hybrid Coupled bleed (~15 ms slew) using latched routing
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

        // 3. Process active Smear Reverb stereo engines (with Melt-In and Hybrid Coupled Reel/Cosmos -> Smear sends)
        StereoFrame smear_a_wet{}, smear_b_wet{};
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
            smear_a_wet = deck_a.process_smear(dry, cos_a_wet, reel_a_wet, coupled_a, _frozen);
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
            smear_b_wet = deck_b.process_smear(dry, cos_b_wet, reel_b_wet, coupled_b, _frozen);
        }

        // 4. Compute Blur cross-feedback routing for active Cosmos lines
        StereoFrame fb_a0{}, fb_a1{}, fb_b0{}, fb_b1{};
        if (_active_coupled && !load_a && !load_b) {
            if (_active_a_mode == Mode::Cosmos && _active_b_mode == Mode::Cosmos && cos_a && cos_b) {
                if (_b_donor_mode) {
                    // Cross-deck Phantom Donor: muted Deck B silently bleeds into Deck A via Blur x Drift
                    deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                    deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                    const float bleed = bc * (0.15f + 0.85f * deck_b.drift_visual()) * 0.50f * _couple_env;
                    const float keep = 1.0f - 0.5f * bleed * bleed; // Taylor sqrt(1 - b^2), exact < 0.002 for b <= 0.5
                    fb_a0.l = fb_a0.l * keep + b0.l * bleed;
                    fb_a0.r = fb_a0.r * keep + b0.r * bleed;
                    fb_a1.l = fb_a1.l * keep + b1.l * bleed;
                    fb_a1.r = fb_a1.r * keep + b1.r * bleed;
                }
                else {
                    // Stage 1: per-deck internal blur (honors GritMode::PhantomBleed so _couple_env == 0
                    // matches Independent / Palimpsest / Donor / Hybrid / SD-Load branches identically)
                    StereoFrame ta0{}, ta1{}, tb0{}, tb1{};
                    deck_a.route_internal_blur_cs(ka, a0, a1, ta0, ta1);
                    deck_b.route_internal_blur_cs(kb, b0, b1, tb0, tb1);

                    // Stage 2: strictly unitary cross-deck butterfly across Deck A & Deck B (fades via _couple_env)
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
            else if (_active_a_mode == Mode::Reel && _active_b_mode == Mode::Cosmos && reel_a && cos_b) {
                // Hybrid Coupled: active Reel A stereo output blooms smoothly into Cosmos B's drifting lines
                if (cos_a) deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                const float b = _hybrid_bleed_ab * _couple_env;
                if (b > 1e-4f) {
                    const float keep = 1.0f - 0.5f * b * b; // Energy-preserving Taylor sqrt(1 - b^2), zero per-sample sqrt
                    fb_b0.l = fb_b0.l * keep + reel_a_wet.l * b;
                    fb_b0.r = fb_b0.r * keep + reel_a_wet.r * b;
                    fb_b1.l = fb_b1.l * keep + reel_a_wet.l * b;
                    fb_b1.r = fb_b1.r * keep + reel_a_wet.r * b;
                }
            }
            else if (_active_a_mode == Mode::Cosmos && _active_b_mode == Mode::Reel && cos_a && reel_b) {
                // Hybrid Coupled: active Reel B stereo output blooms smoothly into Cosmos A's drifting lines
                deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                if (cos_b) deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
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
                // Smear hybrid pairs, dual Reel, dual Smear, or fallback if a source ended mid-block
                if (cos_a) deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                if (cos_b) deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
            }
        }
        else {
            if (cos_a) deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
            if (cos_b) deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
        }

        // 5. Advance Cosmos playheads and write feedback + destructive Disintegration + live recording
        if (cos_a) deck_a.write_lines(fb_a0, fb_a1, dry, _frozen);
        if (cos_b) deck_b.write_lines(fb_b0, fb_b1, dry, _frozen);

        // 6. Render post-loop per-deck stereo outputs (3-way Mode crossfade, SupCom comp, shared Flux FX, Dry/Wet)
        //    While loading a WAV from SD card, keep live dry pass-through continuous so input never clicks.
        const float dry_a = 1.0f - deck_a.dry_wet_norm();
        const float dry_b = 1.0f - deck_b.dry_wet_norm();
        const StereoFrame out_a = load_a ? StereoFrame { dry.l * dry_a, dry.r * dry_a }
                                         : deck_a.render_deck_output(cos_a_wet, reel_a_wet, smear_a_wet, dry);
        const StereoFrame out_b = load_b ? StereoFrame { dry.l * dry_b, dry.r * dry_b }
                                         : deck_b.render_deck_output(cos_b_wet, reel_b_wet, smear_b_wet, dry);

        // 6. Master crossfade or Palimpsest Oxide-Gate VCA mix (3.5 ms click-free route transition)
        const float xf = _xfade_smooth.process(xf_target);
        const bool want_pal = (_coupling == CouplingMode::Palimpsest);
        const float target_pal = want_pal ? 1.0f : 0.0f;
        if (_palimpsest_mix < target_pal) {
            _palimpsest_mix = std::fmin(1.0f, _palimpsest_mix + kCoupleRampStep);
        }
        else if (_palimpsest_mix > target_pal) {
            _palimpsest_mix = std::fmax(0.0f, _palimpsest_mix - kCoupleRampStep);
        }

        StereoFrame mix { 0.0f, 0.0f };
        if (!want_pal && _palimpsest_mix <= 0.0f) {
            _palimpsest_vca = _palimpsest_smooth.process(0.0f);
            // Equal-power stereo crossfade between Deck A and Deck B (zero libm sinf/cosf)
            float gb = 0.0f, ga = 1.0f;
            fast_sincos_qturn(xf, gb, ga);
            mix.l = out_a.l * ga + out_b.l * gb;
            mix.r = out_a.r * ga + out_b.r * gb;
        }
        else {
            float target_vca = 0.0f;
            if (want_pal) {
                // Deck A's oxide shedding (Cosmos or Reel) opens smooth VCA windows into Deck B:
                //   xf = 0.0 -> Active Flake-Gate (Deck B breathes with Deck A's active shedding)
                //   xf = 0.5 -> Combined Flake-Gate + Cumulative Crater-Reveal
                //   xf = 1.0 -> Pure Cumulative Crater-Reveal (Deck B permanently replaces eroded A)
                // Guard against reading Deck A's line/reel telemetry while Deck A is loading a WAV from SD card.
                const float flake_sig  = load_a ? 0.0f : clamp01(deck_a.active_flake() * kFlakeVcaGain);
                const float wear_raw   = load_a ? 0.0f : clamp01(deck_a.cumulative_wear());
                const float crater_sig = clamp01(std::sqrt(wear_raw) * kCraterVcaGain);

                if (xf <= 0.5f) {
                    const float t = xf * 2.0f; // 0 = pure flake-gate, 1 = 50/50 blend
                    target_vca = flake_sig * (1.0f - 0.5f * t) + crater_sig * (0.5f * t);
                }
                else {
                    const float t = (xf - 0.5f) * 2.0f; // 0 = 50/50 blend, 1 = pure crater-reveal
                    target_vca = flake_sig * (0.5f * (1.0f - t)) + crater_sig * (0.5f + 0.5f * t);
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

        out[0][i] = soft_limit(mix.l);
        out[1][i] = soft_limit(mix.r);
    }
}
