#pragma once

#include <array>
#include <cstdint>
#include "nocopy.h"
#include "hw/card.h"
#include "hw/cosmos.sdram.h"
#include "memory/slots.h"
#include "cosmos/cosmos_deck.h"

namespace spotykach {

/**
 * CosmosStorage: Streamlined SD-card WAV loader (load-only, no SD saving).
 *   - Tap + Play A/B opens the 6-tape x 6-slot browser on that deck's LED ring.
 *   - Play loads the WAV into Line 1 and auto-seeds a coprime golden-ratio Line 2.
 *   - Rev (or Alt + Play) loads a distinct WAV directly into Line 2 only!
 */
class CosmosDeckStorage {
public:
    struct Slot {
        bool is_empty { true };
    };

    enum class State : uint8_t {
        idle,
        selecting,
        muting,   // Waiting ~4 ms for deck SoftSwitch mute to reach silence before SDRAM lock
        loading,
        error
    };

    CosmosDeckStorage();
    ~CosmosDeckStorage() = default;

    void init(Card* card, CosmosDeck* deck);

    bool is_idle() const { return _state == State::idle; }
    bool is_selecting() const { return _state == State::selecting; }
    bool is_loading() const { return _state == State::muting || _state == State::loading; }
    State state() const { return _state; }
    float progress() const { return _state == State::loading ? _card->progress() : 0.0f; }

    void activate();
    void deactivate();
    void load(const bool line2_only);
    void cancel();
    void process();

    void next_tape();
    void previous_tape();
    uint8_t selected_tape_idx() const { return _tape_idx; }

    Slot slot_at(const uint8_t idx) const { return _slots[idx]; }
    bool can_load() const { return _slot_idx != kNone && !_slots[_slot_idx].is_empty; }
    uint8_t selected_slot_idx() const { return _slot_idx; }
    void select_slot_at(const uint8_t idx);

private:
    NOCOPY(CosmosDeckStorage)

    void _read_slots();

    static constexpr uint8_t kNone = 0xff;

    Card*       _card;
    CosmosDeck* _deck;
    daisy::StopwatchTimer _mute_timer;
    State       _state;
    uint8_t     _tape_idx;
    uint8_t     _slot_idx;
    bool        _load_line2_only;
    uint16_t    _dummy_cue_count;
    std::array<Slot, kStorageSlotCount> _slots;
};

class CosmosStorage {
public:
    CosmosStorage(): _opening_deck { DeckRef::None }, _counter { 0 } {}
    ~CosmosStorage() = default;

    void init(CosmosDeck& deck_a, CosmosDeck& deck_b);
    void activate(const DeckRef ref);
    void deactivate(const DeckRef ref);
    void load(const DeckRef ref, const bool line2_only = false);
    void cancel(const DeckRef ref);
    void process();

    CosmosDeckStorage& of(const DeckRef ref) { return _decks[static_cast<size_t>(ref)]; }
    const CosmosDeckStorage& of(const DeckRef ref) const { return _decks[static_cast<size_t>(ref)]; }

private:
    NOCOPY(CosmosStorage)

    bool _can_unmount() const;

    Card _card;
    std::array<CosmosDeckStorage, kDecksCount> _decks;
    daisy::StopwatchTimer _timer;
    DeckRef _opening_deck;
    uint8_t _counter;
};

} // namespace spotykach
