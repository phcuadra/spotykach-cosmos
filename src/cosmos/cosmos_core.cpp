#include "cosmos_core.h"
#include "fast_math.h"
#include <algorithm>
#include <cmath>

using namespace spotykach;

namespace {

inline float clamp01(const float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

inline float soft_limit(const float x)
{
    // Smooth cubic/rational limiter keeping output cleanly bounded in [-1, 1]
    const float ax = std::fabs(x);
    if (ax <= 0.75f) return x;
    const float excess = ax - 0.75f;
    const float limited = 0.75f + 0.25f * (excess / (0.25f + excess));
    return x < 0.0f ? -limited : limited;
}

} // namespace

CosmosCore::CosmosCore():
_coupling       { CouplingMode::Independent },
_xfade_norm     { 0.5f },
_xfade_mod      { 0.0f },
_palimpsest_vca { 0.0f },
_frozen         { false }
{}

void CosmosCore::init(const Params& p)
{
    const float sr = p.sample_rate > 1000.0f ? p.sample_rate : kSampleRate;
    _xfade_smooth.init(sr);
    _palimpsest_smooth.init(sr);

    for (uint8_t d = 0; d < kDecksCount; ++d) {
        CosmosDeck::Params dp{};
        dp.ref = static_cast<DeckRef>(d);
        dp.sample_rate = sr;
        dp.line0_buf = p.line_bufs[d * 2];
        dp.line1_buf = p.line_bufs[d * 2 + 1];
        dp.line_capacity = p.line_capacity;
        dp.hall_buf = p.hall_bufs[d];
        _decks[d].init(dp);
    }
}

void CosmosCore::set_crossfade(const float norm)
{
    _xfade_norm = clamp01(norm);
}

void CosmosCore::set_crossfade_mod(const float bipolar)
{
    _xfade_mod = std::fabs(bipolar) < 0.01f ? 0.0f : bipolar;
}

void CosmosCore::process(const float* const* in, float** out, const size_t size)
{
    auto& deck_a = _decks[0];
    auto& deck_b = _decks[1];

    // Precompute strictly unitary BlurMatrix rotation coefficients once per audio block
    const float ba = deck_a.effective_blur();
    const float bb = deck_b.effective_blur();
    const float bc = 0.5f * (ba + bb);
    const BlurMatrix::Coeff ka = BlurMatrix::coeff(ba);
    const BlurMatrix::Coeff kb = BlurMatrix::coeff(bb);
    const BlurMatrix::Coeff kc = (_coupling == CouplingMode::Coupled4Line)
                                     ? BlurMatrix::coeff(bc)
                                     : BlurMatrix::Coeff { 1.0f, 0.0f };
    const float xf_target = clamp01(_xfade_norm + _xfade_mod);

    for (size_t i = 0; i < size; ++i) {
        const StereoFrame dry { in[0][i], in[1][i] };

        // 1. Read all 4 stereo drifting lines (unmodulated feedback taps + optional ahead-of-head shimmer taps)
        StereoFrame a0, a1, b0, b1;
        StereoFrame sh_a0, sh_a1, sh_b0, sh_b1;
        deck_a.read_lines(a0, a1, sh_a0, sh_a1);
        deck_b.read_lines(b0, b1, sh_b0, sh_b1);

        // 2. Compute Blur cross-feedback routing (always from exact unmodulated taps so loop length never collapses)
        StereoFrame fb_a0, fb_a1, fb_b0, fb_b1;
        if (_coupling == CouplingMode::Coupled4Line) {
            if (deck_b.is_muted()) {
                // Cross-deck Phantom Donor: muted Deck B silently bleeds into Deck A via Blur x Drift
                deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
                deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
                const float bleed = bc * (0.15f + 0.85f * deck_b.drift_visual()) * 0.50f;
                const float keep = std::sqrt(std::fmax(0.0f, 1.0f - bleed * bleed));
                fb_a0.l = fb_a0.l * keep + b0.l * bleed;
                fb_a0.r = fb_a0.r * keep + b0.r * bleed;
                fb_a1.l = fb_a1.l * keep + b1.l * bleed;
                fb_a1.r = fb_a1.r * keep + b1.r * bleed;
            }
            else {
                // Strictly unitary 4x4 Givens-Hadamard butterfly across all 4 lines
                BlurMatrix::mix4_cs(ka, kb, kc, a0, a1, b0, b1, fb_a0, fb_a1, fb_b0, fb_b1);
            }
        }
        else {
            deck_a.route_internal_blur_cs(ka, a0, a1, fb_a0, fb_a1);
            deck_b.route_internal_blur_cs(kb, b0, b1, fb_b0, fb_b1);
        }

        // 3. Advance playheads and write feedback + destructive Disintegration + live recording
        deck_a.write_lines(fb_a0, fb_a1, dry, _frozen);
        deck_b.write_lines(fb_b0, fb_b1, dry, _frozen);

        // 4. Render post-loop per-deck stereo outputs (Drift pan + shimmer tap, SupCom comp, Flux Hall/Filter)
        const StereoFrame out_a = deck_a.render_output(sh_a0, sh_a1, dry);
        const StereoFrame out_b = deck_b.render_output(sh_b0, sh_b1, dry);

        // 5. Master crossfade or Palimpsest Oxide-Gate VCA mix
        const float xf = _xfade_smooth.process(xf_target);
        StereoFrame mix { 0.0f, 0.0f };

        if (_coupling == CouplingMode::Palimpsest) {
            // Deck A's oxide shedding opens smooth VCA windows into Deck B:
            //   xf = 0.0 -> Active Flake-Gate (Deck B breathes with Deck A's active shedding)
            //   xf = 0.5 -> Combined Flake-Gate + Cumulative Crater-Reveal
            //   xf = 1.0 -> Pure Cumulative Crater-Reveal (Deck B permanently replaces eroded A)
            const float flake_sig = clamp01(deck_a.active_flake() * 1.45f);
            const float wear_raw  = clamp01(deck_a.cumulative_wear());
            // Mild concave boost so 35-70% erosion opens rich, unmistakable reveal windows
            const float crater_sig = clamp01(std::sqrt(wear_raw) * 1.10f);

            float target_vca = 0.0f;
            if (xf <= 0.5f) {
                const float t = xf * 2.0f; // 0 = pure flake-gate, 1 = blend
                target_vca = flake_sig * (1.0f - 0.5f * t) + crater_sig * (0.5f * t);
            }
            else {
                const float t = (xf - 0.5f) * 2.0f; // 0 = blend, 1 = pure crater-reveal
                target_vca = flake_sig * (0.5f * (1.0f - t)) + crater_sig * (0.5f + 0.5f * t);
            }
            const float vca = _palimpsest_smooth.process(clamp01(target_vca));
            _palimpsest_vca = vca;

            mix.l = out_a.l + out_b.l * vca;
            mix.r = out_a.r + out_b.r * vca;
        }
        else {
            _palimpsest_vca = _palimpsest_smooth.process(0.0f);
            // Equal-power stereo crossfade between Deck A and Deck B (zero libm sinf/cosf)
            float gb = 0.0f, ga = 1.0f;
            fast_sincos_qturn(xf, gb, ga);
            mix.l = out_a.l * ga + out_b.l * gb;
            mix.r = out_a.r * ga + out_b.r * gb;
        }

        out[0][i] = soft_limit(mix.l);
        out[1][i] = soft_limit(mix.r);
    }
}
