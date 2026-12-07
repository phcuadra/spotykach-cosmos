#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "nocopy.h"
#include "config.h"
#include "stereo_frame.h"
#include "cosmos_deck.h"
#include "dsp/smooth.h"

namespace spotykach {

/**
 * CosmosCore: Top-level dual-deck Drifting Memory Station engine.
 *
 * Coupling Modes (Center 3-way Route Switch):
 *   - Independent  (Left):   Deck A & Deck B are two independent stereo drifting worlds
 *                            blended by Crossfader.
 *   - Coupled4Line (Center): Unified 4x4 unitary Givens-Hadamard Blur across A1, A2, B1, B2.
 *                            If Deck B is output-muted (Alt+Play B), Deck B acts as a
 *                            silent cross-deck Phantom donor into Deck A!
 *   - Palimpsest   (Right):  Deck A's oxide disintegration gates Deck B's output VCA:
 *                              * Crossfader [0.0 .. 0.5]: Active Flake-Gate (Deck B swells
 *                                during Deck A's active oxide-shedding patches)
 *                              * Crossfader [0.5 .. 1.0]: Cumulative Crater-Reveal (Deck B
 *                                permanently emerges wherever Deck A has eroded away)
 */
class CosmosCore {
public:
    enum class CouplingMode : uint8_t {
        Independent = 0,
        Coupled4Line = 1,
        Palimpsest = 2
    };

    struct Params {
        float sample_rate;
        StereoFrame* line_bufs[kTotalLines];
        size_t line_capacity;
        float* hall_bufs[kDecksCount];
        StereoFrame* smear_bufs[kDecksCount] = { nullptr, nullptr };
    };

    CosmosCore();
    ~CosmosCore() = default;

    void init(const Params& p);
    void process(const float* const* in, float** out, const size_t size);

    CosmosDeck& deck(const DeckRef ref) { return _decks[static_cast<size_t>(ref)]; }
    const CosmosDeck& deck(const DeckRef ref) const { return _decks[static_cast<size_t>(ref)]; }

    void set_coupling(const CouplingMode mode) { _coupling = mode; }
    CouplingMode coupling() const { return _coupling; }

    void set_crossfade(const float norm);
    void set_crossfade_mod(const float bipolar);
    float crossfade() const { return _xfade_norm; }

    void set_freeze(const bool frozen) { _frozen = frozen; }
    bool is_frozen() const { return _frozen; }

    // Live Palimpsest VCA level [0..1] for Deck B LED ring feedback
    float palimpsest_vca() const { return _palimpsest_vca; }

private:
    NOCOPY(CosmosCore)

    std::array<CosmosDeck, kDecksCount> _decks;
    OnePoleSmoother _xfade_smooth;
    OnePoleSmoother _palimpsest_smooth;

    CouplingMode _coupling;
    float _xfade_norm;
    float _xfade_mod;
    float _palimpsest_vca;
    float _hybrid_bleed_ab; // Smoothed [0..0.45] Deck A -> Deck B hybrid coupled bleed
    float _hybrid_bleed_ba; // Smoothed [0..0.45] Deck B -> Deck A hybrid coupled bleed
    float _couple_env;      // Smooth 3.5 ms [0..1] cross-deck coupling fade for SD loads & live routing switches
    float _palimpsest_mix;  // Smooth 3.5 ms [0 = Crossfade .. 1 = Palimpsest] master output blend
    bool  _active_coupled;  // Latched CouplingMode::Coupled4Line flag (committed at _couple_env == 0)
    CosmosDeck::EngineMode _active_a_mode; // Latched Deck A engine mode for cross-deck routing
    CosmosDeck::EngineMode _active_b_mode; // Latched Deck B engine mode for cross-deck routing
    bool  _b_donor_mode;    // Latched Deck B Phantom Donor flag (committed at _couple_env == 0)
    bool  _frozen;
};

} // namespace spotykach
