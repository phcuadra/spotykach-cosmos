#pragma once

#include <daisy_seed.h>
#include <array>
#include <bitset>
#include <cstdint>
#include "common.h"
#include "nocopy.h"
#include "hw/hardware.h"
#include "memory/settings.h"
#include "memory/cosmos.storage.h"
#include "cosmos/cosmos_core.h"
#include "ui/color.h"
#include "ui/led.ring.h"
#include "ui/mvalue.h"
#include "ui/hold.h"
#include "ui/speed.map.h"
#include "ui/calibrator.h"
#include "ui/time.iterval.h"

namespace spotykach {

class CosmosUI {
public:
    CosmosUI(Hardware& hw, CosmosCore& core, Settings& settings, CosmosStorage& storage);
    ~CosmosUI() = default;

    void init();
    void process();
    void read_cv();
    void process_midi();
    void render_leds();
    void calibrate(const bool recalibrate);

private:
    NOCOPY(CosmosUI)

    enum class State : uint8_t {
        launching,
        init_values,
        ready
    };

    enum Touched : uint8_t {
        Alt,
        GritA,
        FluxA,
        GritB,
        FluxB,
        Spot,
        TouchedCount
    };

    enum class ValueDisplay : uint8_t {
        Always,
        OnMove,
        OnMoveDiffOnly
    };

    void _init_values();
    void _process_ui_queue();
    void _process_switches();
    void _on_pad_touch(Hardware::Pad pad);
    void _on_pad_release(Hardware::Pad pad);
    void _on_play_touch(const DeckRef ref, const bool is_rev);

    void _draw_leds();
    void _draw_launching();
    void _draw_ring(const DeckRef ref);
    void _draw_fx(const DeckRef ref);
    void _draw_transport(const DeckRef ref);
    void _show_value(MValue& val, LEDRing& ring, const uint32_t color = 0xffffff, const ValueDisplay disp = ValueDisplay::OnMove);
    void _show_slots(const DeckRef ref);
    void _show_filter(const DeckRef ref);
    void _breathe_led();
    bool _is_changing(const MValue& val) const;
    void _reset_changing_value_id();

    void _handle_midi_event(const daisy::MidiEvent& e);

    struct LED {
        void init(const int id) { _id = static_cast<Hardware::LedId>(id); }
        void on(const uint32_t color, const float bright = 1.0f) { _color = color; _bright = bright; }
        void off() { _color = 0; _bright = 0.0f; }
        void set(Hardware& hw) const { hw.leds.Set(_id, _color, _bright); }

    private:
        Hardware::LedId _id { Hardware::LED_SPOTY_PAD };
        float _bright { 0.0f };
        uint32_t _color { 0 };
    };

    Hardware&      _hw;
    CosmosCore&    _core;
    Settings&      _settings;
    CosmosStorage& _storage;
    Calibrator     _calibrator;

    daisy::UiEventQueue _ui_queue;
    daisy::PotMonitor<Hardware, Hardware::kNumAnalogControls> _pot_monitor;

    std::array<LED, Hardware::LED_LAST> _led;
    std::array<LEDRing, kDecksCount>    _ring;
    std::array<int, kDecksCount>        _changing_id;

    Hold<150>  _tap_hold;
    TimeInterval<1000> _value_display_timeout;
    SpeedMap<60> _speed_map;

    // Per-deck MValues (soft pickup across Alt / Grit / Flux / Reel layers)
    std::array<MValue, kDecksCount> _feedback;
    std::array<MValue, kDecksCount> _dry_wet;
    std::array<MValue, kDecksCount> _size;
    std::array<MValue, kDecksCount> _blur;
    std::array<MValue, kDecksCount> _pitch;
    std::array<MValue, kDecksCount> _line2_ratio;
    std::array<MValue, kDecksCount> _smear_damp;
    std::array<MValue, kDecksCount> _supcom;
    std::array<MValue, kDecksCount> _drift_rate;
    std::array<MValue, kDecksCount> _drift_depth;

    std::array<MValue, kDecksCount> _reel_pos;
    std::array<MValue, kDecksCount> _reel_size;
    std::array<MValue, kDecksCount> _reel_env;

    std::array<MValue, kDecksCount> _grit_rate;
    std::array<MValue, kDecksCount> _grit_patch;
    std::array<MValue, kDecksCount> _grit_wear;

    std::array<MValue, kDecksCount> _flux_p1;
    std::array<MValue, kDecksCount> _flux_p2;
    std::array<MValue, kDecksCount> _flux_mix;

    std::array<bool, kDecksCount> _cv_size_on;
    std::array<bool, kDecksCount> _cv_blur_on;

    std::bitset<TouchedCount> _touched;
    State _state;
    float _breathe_phase;
    float _breathe_bright;
    bool  _tap_was_tapped;
};

} // namespace spotykach
