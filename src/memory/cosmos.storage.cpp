#include "cosmos.storage.h"
#include <cstdio>

using namespace spotykach;

CosmosDeckStorage::CosmosDeckStorage():
_card            { nullptr },
_deck            { nullptr },
_state           { State::idle },
_tape_idx        { kNone },
_slot_idx        { kNone },
_load_line2_only { false },
_dummy_cue_count { 0 }
{}

void CosmosDeckStorage::init(Card* card, CosmosDeck* deck)
{
    _card = card;
    _deck = deck;
    _mute_timer.Init();
}

void CosmosDeckStorage::activate()
{
    if (_state != State::idle) return;
    if (_tape_idx == kNone) _tape_idx = 0;
    _state = State::selecting;
    _read_slots();
}

void CosmosDeckStorage::deactivate()
{
    _state = State::idle;
}

void CosmosDeckStorage::next_tape()
{
    _tape_idx = (_tape_idx + 1) % kStorageTapeCount;
    _read_slots();
}

void CosmosDeckStorage::previous_tape()
{
    _tape_idx = (_tape_idx == 0) ? (kStorageTapeCount - 1) : (_tape_idx - 1);
    _read_slots();
}

void CosmosDeckStorage::select_slot_at(const uint8_t idx)
{
    if (idx >= kStorageSlotCount) return;
    _slot_idx = idx;
}

void CosmosDeckStorage::_read_slots()
{
    if (_state != State::selecting || _card == nullptr) return;
    char path[24];
    for (uint8_t i = 0; i < kStorageSlotCount; ++i) {
        storage_slot_path(_tape_idx, i, ".wav", path);
        _slots[i].is_empty = !_card->file_exists(path);
    }
    if (_slot_idx == kNone || _slot_idx >= kStorageSlotCount) {
        _slot_idx = 0;
    }
}

void CosmosDeckStorage::load(const bool line2_only)
{
    if (!can_load() || _card == nullptr || _deck == nullptr) return;
    _load_line2_only = line2_only;
    // Fade deck output (4 ms) & cross-deck coupling (3.5 ms) smoothly before locking SDRAM
    _deck->set_load_muting(true);
    _deck->set_mute(true);
    _mute_timer.Restart();
    _state = State::muting;
}

void CosmosDeckStorage::cancel()
{
    if (_card != nullptr) _card->cancel();
    if (_deck != nullptr) {
        _deck->set_mute(false);
        _deck->set_load_muting(false);
        _deck->set_loading(false);
    }
    deactivate();
}

void CosmosDeckStorage::process()
{
    if (_card == nullptr || _deck == nullptr) return;

    if (_card->state() == Card::State::failed && _state == State::loading) {
        _deck->set_mute(false);
        _deck->set_load_muting(false);
        _deck->set_loading(false);
        _state = State::error;
        return;
    }

    switch (_state) {
        case State::idle:
        case State::selecting:
            return;

        case State::muting:
            // Wait for BOTH SoftSwitch mute (4 ms) AND >= 5 ms dwell so cross-deck coupling
            // (3.5 ms) always hits 0 before SDRAM locks, even if the deck was already muted.
            if (!_deck->is_output_silent() || !_mute_timer.HasPassedMs(5)) return;
            {
                auto& target_line = _deck->line(_load_line2_only ? 1 : 0);
                Card::AudioData ad{};
                ad.body = reinterpret_cast<uint8_t*>(target_line.raw());
                ad.body_size = target_line.capacity() * sizeof(StereoFrame);
                ad.root_dir = const_cast<char*>(storage_root_dir());
                ad.deck_dir = const_cast<char*>(_deck->ref() == DeckRef::A ? "A" : "B");
                ad.tape_dir = const_cast<char*>(storage_tape_name(_tape_idx));

                char name[12];
                std::snprintf(name, sizeof(name), "%s.wav", storage_slot_name(_slot_idx));
                ad.file_name = name;

                _dummy_cue_count = 0;
                ad.cue_points = CosmosSDRAM::pool().scratch_cues();
                ad.cue_count = &_dummy_cue_count;

                // Output & cross-deck coupling are smoothly silent; lock SDRAM exclusively while streaming WAV
                _deck->set_loading(true);
                _card->init_read_audio(ad);
                _state = State::loading;
            }
            return;

        case State::error:
            deactivate();
            return;

        case State::loading:
            if (_card->state() == Card::State::read_audio) {
                _card->read_audio();
            }
            else {
                if (_card->notify_finish_processing() && _card->size_audio() > 0) {
                    _deck->finalize_loaded_wav(_card->size_audio(), _load_line2_only);
                }
                else {
                    _deck->set_mute(false);
                    _deck->set_load_muting(false);
                    _deck->set_loading(false);
                }
                deactivate();
            }
            break;
    }
}

void CosmosStorage::init(CosmosDeck& deck_a, CosmosDeck& deck_b)
{
    _card.init(CosmosSDRAM::pool().card_buffer());
    _decks[0].init(&_card, &deck_a);
    _decks[1].init(&_card, &deck_b);
    _timer.Init();
}

void CosmosStorage::activate(const DeckRef ref)
{
    // Only one deck browser may use the shared SD Card at a time
    if (_opening_deck != DeckRef::None || !_decks[0].is_idle() || !_decks[1].is_idle()) return;
    _opening_deck = ref;
    _counter = 0;
    _timer.Restart();
}

void CosmosStorage::deactivate(const DeckRef ref)
{
    of(ref).deactivate();
}

void CosmosStorage::load(const DeckRef ref, const bool line2_only)
{
    if (!of(ref).is_selecting()
        || _decks[0].is_loading()
        || _decks[1].is_loading()
        || _card.state() != Card::State::idle) {
        return;
    }
    of(ref).load(line2_only);
}

void CosmosStorage::cancel(const DeckRef ref)
{
    of(ref).cancel();
}

bool CosmosStorage::_can_unmount() const
{
    return _opening_deck == DeckRef::None
        && (_card.state() == Card::State::idle || _card.state() == Card::State::failed)
        && _decks[0].is_idle()
        && _decks[1].is_idle();
}

void CosmosStorage::process()
{
    if (_opening_deck != DeckRef::None && _timer.HasPassedMs(200)) {
        if (_counter < 5) {
            if (_counter % 2 == 0) {
                _card.recognize();
            }
            else {
                if (_card.mount()) {
                    of(_opening_deck).activate();
                    _opening_deck = DeckRef::None;
                    return;
                }
                _card.unmount();
            }
            ++_counter;
        }
        else {
            _opening_deck = DeckRef::None;
        }
        return;
    }

    _decks[0].process();
    _decks[1].process();
    if (_can_unmount()) _card.unmount();
}
