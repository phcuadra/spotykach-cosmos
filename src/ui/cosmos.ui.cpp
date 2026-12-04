#include "cosmos.ui.h"
#include "dsp/lutsinosc.h"
#include <algorithm>
#include <cmath>
#include <functional>

using namespace spotykach;
using namespace infrasonic;
using namespace daisy;

namespace {

static constexpr uint32_t kWhite         = 0xFFFFFF;
static constexpr uint32_t kRed           = 0xFF2020;
static constexpr uint32_t kAmber         = 0xF7941D;
static constexpr uint32_t kGold          = 0xFFD524;
static constexpr uint32_t kIndigo        = 0x4E6BFF;
static constexpr uint32_t kViolet        = 0xB85CFF;
static constexpr uint32_t kCyan          = 0x1CE8D0; // Strata
static constexpr uint32_t kMint          = 0x48FF96; // Sync-Age
static constexpr uint32_t kPhantomViolet = 0xA66CFF; // Phantom Bleed
static constexpr uint32_t kWarmDrive     = 0xFFB830; // Tape Drive
static constexpr uint32_t kHallBlue      = 0x5CE1FF; // Giant Hall
static constexpr uint32_t kFilterLP      = 0x7F1EA6;
static constexpr uint32_t kFilterHP      = 0x29C745;

static constexpr std::array<uint32_t, kStorageTapeCount> kTapeColor = {
    0x0055FF, // Blue
    0x00FF44, // Green
    0xFF22EE, // Pink
    0xFF2222, // Red
    0x00FFEF, // Turquoise
    0xFFDE21  // Yellow
};

uint32_t deck_color(const DeckRef ref)
{
    return (ref == DeckRef::A) ? kAmber : kIndigo;
}

uint32_t deck_line2_color(const DeckRef ref)
{
    return (ref == DeckRef::A) ? kGold : kViolet;
}

uint32_t grit_mode_color(const CosmosDeck::GritMode m)
{
    switch (m) {
        case CosmosDeck::GritMode::Strata:       return kCyan;
        case CosmosDeck::GritMode::SyncAge:      return kMint;
        case CosmosDeck::GritMode::PhantomBleed: return kPhantomViolet;
        case CosmosDeck::GritMode::TapeDrive:    return kWarmDrive;
    }
    return kCyan;
}

uint32_t flux_mode_color(const CosmosDeck::FluxMode m, const float p1)
{
    if (m == CosmosDeck::FluxMode::GiantHall) return kHallBlue;
    return p1 < 0.5f ? kFilterLP : kFilterHP;
}

} // namespace

CosmosUI::CosmosUI(Hardware& hw, CosmosCore& core, Settings& settings, CosmosStorage& storage):
_hw             { hw },
_core           { core },
_settings       { settings },
_storage        { storage },
_calibrator     { Calibrator(hw, settings) },
_changing_id    { 0, 0 },
_cv_size_on     { true, true },
_cv_blur_on     { true, true },
_state          { State::launching },
_breathe_phase  { 0.0f },
_breathe_bright { 0.8f },
_tap_was_tapped { false }
{}

void CosmosUI::init()
{
    _hw.StartAdcs();
    _pot_monitor.Init(_ui_queue, _hw, 500, 0.005f, 0.002f);

    using namespace std::placeholders;
    _hw.SetOnTouch(std::bind(&CosmosUI::_on_pad_touch, this, _1));
    _hw.SetOnRelease(std::bind(&CosmosUI::_on_pad_release, this, _1));

    _speed_map.init();
    for (int i = 0; i < Hardware::LED_LAST; ++i) _led[i].init(i);
}

void CosmosUI::_init_values()
{
    for (size_t i = 0; i < kDecksCount; ++i) {
        const auto ref = static_cast<DeckRef>(i);
        auto& d = _core.deck(ref);
        _feedback[i].set(0.86f);
        _dry_wet[i].set(0.65f);
        _size[i].set(0.50f);
        _blur[i].set(0.25f);
        _pitch[i].set(0.50f);
        _line2_ratio[i].set(0.50f); // Unison
        _supcom[i].set(0.50f);      // Neutral
        _drift_rate[i].set(0.30f);
        _drift_depth[i].set(0.35f);

        _grit_rate[i].set(d.grit_rate());
        _grit_patch[i].set(d.grit_patch());
        _grit_wear[i].set(d.grit_wear());

        _flux_p1[i].set(d.flux_param1());
        _flux_p2[i].set(d.flux_param2());
        _flux_mix[i].set(d.flux_mix());
    }
}

void CosmosUI::calibrate(const bool recalibrate)
{
    _calibrator.init(recalibrate);
}

void CosmosUI::process()
{
    if (_state == State::launching) return;

    _hw.ProcessDigitalControls();
    _pot_monitor.Process();
    _hw.ProcessPads();
    _process_ui_queue();
    _process_switches();

    if (_state == State::init_values) {
        _init_values();
        _reset_changing_value_id();
        _state = State::ready;
    }

    _tap_hold.process();

    for (size_t i = 0; i < kDecksCount; ++i) {
        const auto ref = static_cast<DeckRef>(i);
        auto& d = _core.deck(ref);

        if (_feedback[i].apply())    d.set_feedback_norm(_feedback[i].value());
        if (_dry_wet[i].apply())     d.set_dry_wet_norm(_dry_wet[i].value());
        if (_size[i].apply())        d.set_size_norm(_size[i].value());
        if (_blur[i].apply())        d.set_blur_norm(_blur[i].value());
        if (_pitch[i].apply())       d.set_pitch_norm(_pitch[i].value());
        if (_line2_ratio[i].apply()) d.set_line2_interval_norm(_line2_ratio[i].value());
        if (_supcom[i].apply())      d.set_supcom_norm(_supcom[i].value());
        if (_drift_rate[i].apply())  d.set_drift_rate_norm(_drift_rate[i].value());
        if (_drift_depth[i].apply()) d.set_drift_depth_norm(_drift_depth[i].value());

        if (_grit_rate[i].apply())   d.set_grit_rate(_grit_rate[i].value());
        if (_grit_patch[i].apply())  d.set_grit_patch(_grit_patch[i].value());
        if (_grit_wear[i].apply())   d.set_grit_wear(_grit_wear[i].value());

        if (_flux_p1[i].apply())     d.set_flux_param1(_flux_p1[i].value());
        if (_flux_p2[i].apply())     d.set_flux_param2(_flux_p2[i].value());
        if (_flux_mix[i].apply())    d.set_flux_mix(_flux_mix[i].value());

        _draw_ring(ref);
        _draw_fx(ref);
        _draw_transport(ref);
    }

    if (!_tap_hold.passed() && !_touched.test(Alt) && _value_display_timeout.is_passed()) {
        _reset_changing_value_id();
    }
}

void CosmosUI::read_cv()
{
    auto& da = _core.deck(DeckRef::A);
    auto& db = _core.deck(DeckRef::B);

    const float mix_a = _calibrator.correct(Hardware::CV_MIX_A, _hw.GetControlVoltageValue(Hardware::CV_MIX_A));
    da.set_feedback_mod(mix_a);

    const float sp_a = _calibrator.correct(Hardware::CV_SIZE_POS_A, _hw.GetControlVoltageValue(Hardware::CV_SIZE_POS_A));
    da.set_size_mod(_cv_size_on[0] ? sp_a : 0.0f);
    da.set_blur_mod(_cv_blur_on[0] ? sp_a : 0.0f);

    const float voct_a = _calibrator.correctVOctA(_hw.GetControlVoltageValue(Hardware::CV_V_OCT_A));
    da.set_voct_mult(_speed_map.bipolar_pitch2speed(voct_a));

    const float mix_b = _calibrator.correct(Hardware::CV_MIX_B, _hw.GetControlVoltageValue(Hardware::CV_MIX_B));
    db.set_feedback_mod(mix_b);

    const float sp_b = _calibrator.correct(Hardware::CV_SIZE_POS_B, _hw.GetControlVoltageValue(Hardware::CV_SIZE_POS_B));
    db.set_size_mod(_cv_size_on[1] ? sp_b : 0.0f);
    db.set_blur_mod(_cv_blur_on[1] ? sp_b : 0.0f);

    const float voct_b = _calibrator.correctVOctB(_hw.GetControlVoltageValue(Hardware::CV_V_OCT_B));
    db.set_voct_mult(_speed_map.bipolar_pitch2speed(voct_b));

    const float xfade_cv = _calibrator.correct(Hardware::CV_CROSSFADE, _hw.GetControlVoltageValue(Hardware::CV_CROSSFADE));
    _core.set_crossfade_mod(xfade_cv);
}

void CosmosUI::process_midi()
{
    _hw.midi_uart.Listen();
    while (_hw.midi_uart.HasEvents()) {
        _handle_midi_event(_hw.midi_uart.PopEvent());
    }
    _hw.midi_usb.Listen();
    while (_hw.midi_usb.HasEvents()) {
        _handle_midi_event(_hw.midi_usb.PopEvent());
    }
}

void CosmosUI::_handle_midi_event(const MidiEvent& e)
{
    if (e.type != ControlChange) return;
    const auto cc = static_cast<CC>(e.data[0]);
    const float val = static_cast<float>(e.data[1]) / 127.0f;
    const size_t d = (e.channel == 1) ? 1 : 0; // Ch 1 -> Deck A, Ch 2 -> Deck B
    const auto ref = static_cast<DeckRef>(d);

    switch (cc) {
        case CC::CrossFade:  _core.set_crossfade(val); break;
        case CC::Freeze:     _core.set_freeze(val > 0.5f); break;
        case CC::Feedback:   _feedback[d].set(val); break;
        case CC::DryWet:     _dry_wet[d].set(val); break;
        case CC::Size:       _size[d].set(val); break;
        case CC::Blur:       _blur[d].set(val); break;
        case CC::Pitch:      _pitch[d].set(val); break;
        case CC::Line2Ratio: _line2_ratio[d].set(val); break;
        case CC::SupCom:     _supcom[d].set(val); break;
        case CC::DriftRate:  _drift_rate[d].set(val); break;
        case CC::DriftDepth: _drift_depth[d].set(val); break;
        case CC::GritOn:     _core.deck(ref).set_grit_on(val > 0.5f); break;
        case CC::GritRate:   _grit_rate[d].set(val); break;
        case CC::GritPatch:  _grit_patch[d].set(val); break;
        case CC::GritWear:   _grit_wear[d].set(val); break;
        case CC::FluxOn:     _core.deck(ref).set_flux_on(val > 0.5f); break;
        case CC::FluxParam1: _flux_p1[d].set(val); break;
        case CC::FluxParam2: _flux_p2[d].set(val); break;
        case CC::FluxMix:    _flux_mix[d].set(val); break;
        default: break;
    }
}

void CosmosUI::_process_ui_queue()
{
    const bool alt = _touched.test(Alt);
    const bool fx_a = _touched.test(GritA) || _touched.test(FluxA);
    const bool fx_b = _touched.test(GritB) || _touched.test(FluxB);
    int* ch_a = &_changing_id[0];
    int* ch_b = &_changing_id[1];

    while (!_ui_queue.IsQueueEmpty()) {
        auto ev = _ui_queue.GetAndRemoveNextEvent();
        if (ev.type != UiEventQueue::Event::EventType::potMoved) continue;
        const float val = ev.asPotMoved.newPosition;

        switch (ev.asPotMoved.id) {
            // DECK A
            case Hardware::CTRL_SOS_A:
                _flux_mix[0].process(val, _touched.test(FluxA), ch_a);
                _grit_wear[0].process(val, _touched.test(GritA), ch_a);
                _feedback[0].process(val, !fx_a && !alt, ch_a);
                _dry_wet[0].process(val, !fx_a && alt, ch_a);
                break;

            case Hardware::CTRL_SIZE_A:
                _size[0].process(val, !fx_a, ch_a);
                break;

            case Hardware::CTRL_POS_A:
                _flux_p2[0].process(val, _touched.test(FluxA), ch_a);
                _grit_patch[0].process(val, _touched.test(GritA), ch_a);
                _blur[0].process(val, !fx_a, ch_a);
                break;

            case Hardware::CTRL_PITCH_A:
                if (_storage.of(DeckRef::A).is_selecting()) {
                    _storage.of(DeckRef::A).select_slot_at(static_cast<uint8_t>(std::round(val * (kStorageSlotCount - 1))));
                    break;
                }
                _flux_p1[0].process(val, _touched.test(FluxA), ch_a);
                _grit_rate[0].process(val, _touched.test(GritA), ch_a);
                _pitch[0].process(val, !fx_a && !alt, ch_a);
                _line2_ratio[0].process(val, !fx_a && alt, ch_a, 0.08f);
                break;

            case Hardware::CTRL_ENV_A:
                _supcom[0].process(val, true, ch_a);
                break;

            case Hardware::CTRL_MODFREQ_A:
                _drift_rate[0].process(val, true, ch_a);
                break;

            case Hardware::CTRL_MOD_AMT_A:
                _drift_depth[0].process(val, true, ch_a);
                break;

            // DECK B
            case Hardware::CTRL_SOS_B:
                _flux_mix[1].process(val, _touched.test(FluxB), ch_b);
                _grit_wear[1].process(val, _touched.test(GritB), ch_b);
                _feedback[1].process(val, !fx_b && !alt, ch_b);
                _dry_wet[1].process(val, !fx_b && alt, ch_b);
                break;

            case Hardware::CTRL_SIZE_B:
                _size[1].process(val, !fx_b, ch_b);
                break;

            case Hardware::CTRL_POS_B:
                _flux_p2[1].process(val, _touched.test(FluxB), ch_b);
                _grit_patch[1].process(val, _touched.test(GritB), ch_b);
                _blur[1].process(val, !fx_b, ch_b);
                break;

            case Hardware::CTRL_PITCH_B:
                if (_storage.of(DeckRef::B).is_selecting()) {
                    _storage.of(DeckRef::B).select_slot_at(static_cast<uint8_t>(std::round(val * (kStorageSlotCount - 1))));
                    break;
                }
                _flux_p1[1].process(val, _touched.test(FluxB), ch_b);
                _grit_rate[1].process(val, _touched.test(GritB), ch_b);
                _pitch[1].process(val, !fx_b && !alt, ch_b);
                _line2_ratio[1].process(val, !fx_b && alt, ch_b, 0.08f);
                break;

            case Hardware::CTRL_ENV_B:
                _supcom[1].process(val, true, ch_b);
                break;

            case Hardware::CTRL_MODFREQ_B:
                _drift_rate[1].process(val, true, ch_b);
                break;

            case Hardware::CTRL_MOD_AMT_B:
                _drift_depth[1].process(val, true, ch_b);
                break;

            case Hardware::CTRL_CROSSFADE:
                _core.set_crossfade(val);
                break;

            default: break;
        }
        _value_display_timeout.start();
    }
}

void CosmosUI::_process_switches()
{
    std::bitset<8> sr1 = ~_hw.GetShiftRegState(0);
    std::bitset<8> sr2 = ~_hw.GetShiftRegState(1);

    // Center 3-way Route Switch: Independent (Left) / Coupled 4-Line (Center) / Palimpsest (Right)
    if (sr1.test(2))      _core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
    else if (sr1.test(3)) _core.set_coupling(CosmosCore::CouplingMode::Independent);
    else                  _core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);

    // Deck A 3-way Mode Switch: Short / Medium / Long
    auto& da = _core.deck(DeckRef::A);
    if (sr1.test(6))      da.set_length_scale(CosmosDeck::LengthScale::Long);
    else if (sr1.test(7)) da.set_length_scale(CosmosDeck::LengthScale::Short);
    else                  da.set_length_scale(CosmosDeck::LengthScale::Medium);

    // Size/Pos CV A routing switch
    _cv_blur_on[0] = sr1.test(5) || !sr1.test(4);
    _cv_size_on[0] = sr1.test(4) || !sr1.test(5);

    // Deck B 3-way Mode Switch: Short / Medium / Long
    auto& db = _core.deck(DeckRef::B);
    if (sr2.test(2))      db.set_length_scale(CosmosDeck::LengthScale::Long);
    else if (sr2.test(3)) db.set_length_scale(CosmosDeck::LengthScale::Short);
    else                  db.set_length_scale(CosmosDeck::LengthScale::Medium);

    // Size/Pos CV B routing switch
    _cv_blur_on[1] = sr2.test(1) || !sr2.test(0);
    _cv_size_on[1] = sr2.test(0) || !sr2.test(1);

    // Center Tap Push Switch (debounced @ 250 Hz)
    static bool is_tap = false;
    static uint32_t last_ms = 0;
    const uint32_t now = System::GetNow();
    if (now - last_ms >= 4) {
        last_ms = now;
        is_tap = sr2.test(6);
    }

    if (is_tap && !_tap_was_tapped) {
        if (_touched.test(GritA)) {
            da.switch_grit_mode();
        }
        else if (_touched.test(GritB)) {
            db.switch_grit_mode();
        }
        else if (_touched.test(FluxA)) {
            da.switch_flux_mode();
            _flux_p1[0].set(da.flux_param1());
            _flux_p2[0].set(da.flux_param2());
            _flux_mix[0].set(da.flux_mix());
        }
        else if (_touched.test(FluxB)) {
            db.switch_flux_mode();
            _flux_p1[1].set(db.flux_param1());
            _flux_p2[1].set(db.flux_param2());
            _flux_mix[1].set(db.flux_mix());
        }
        else if (!_tap_hold.is_holding()) {
            _tap_hold.begin();
        }
    }
    else if (!is_tap && _tap_was_tapped) {
        _reset_changing_value_id();
        _tap_hold.end();
    }
    _tap_was_tapped = is_tap;
}

void CosmosUI::_on_play_touch(const DeckRef ref, const bool is_rev)
{
    auto& s = _storage.of(ref);
    auto& d = _core.deck(ref);

    if (_tap_hold.passed()) {
        if (s.is_loading()) _storage.cancel(ref);
        else if (s.is_idle()) _storage.activate(ref);
        else if (s.is_selecting()) _storage.deactivate(ref);
        return;
    }

    if (s.is_selecting()) {
        // Play loads Line 1 + auto-seeds coprime Line 2; Rev or Alt+Play loads Line 2 independently!
        const bool line2_only = is_rev || _touched.test(Alt);
        _storage.load(ref, line2_only);
        return;
    }

    if (is_rev) {
        d.toggle_reverse();
    }
    else if (_touched.test(Alt)) {
        d.toggle_mute();
    }
    else {
        d.toggle_record();
    }
}

void CosmosUI::_on_pad_touch(Hardware::Pad pad)
{
    auto& da = _core.deck(DeckRef::A);
    auto& db = _core.deck(DeckRef::B);
    const bool alt = _touched.test(Alt);
    _reset_changing_value_id();

    using P = Hardware::Pad;
    switch (pad) {
        case P::PlayA: _on_play_touch(DeckRef::A, false); break;
        case P::RevA:  _on_play_touch(DeckRef::A, true); break;
        case P::PlayB: _on_play_touch(DeckRef::B, false); break;
        case P::RevB:  _on_play_touch(DeckRef::B, true); break;

        case P::GritA:
            _touched.set(GritA);
            if (alt) da.toggle_grit_lock();
            else da.set_grit_on(true);
            break;

        case P::FluxA:
            _touched.set(FluxA);
            if (alt) da.toggle_flux_lock();
            else da.set_flux_on(true);
            break;

        case P::GritB:
            _touched.set(GritB);
            if (alt) db.toggle_grit_lock();
            else db.set_grit_on(true);
            break;

        case P::FluxB:
            _touched.set(FluxB);
            if (alt) db.toggle_flux_lock();
            else db.set_flux_on(true);
            break;

        case P::SeqA:
            if (_storage.of(DeckRef::A).is_selecting()) {
                if (alt) _storage.of(DeckRef::A).previous_tape();
                else _storage.of(DeckRef::A).next_tape();
            }
            else if (alt) {
                da.set_clear_all_held(true);
            }
            else {
                da.set_erase_held(true);
            }
            break;

        case P::SeqB:
            if (_storage.of(DeckRef::B).is_selecting()) {
                if (alt) _storage.of(DeckRef::B).previous_tape();
                else _storage.of(DeckRef::B).next_tape();
            }
            else if (alt) {
                db.set_clear_all_held(true);
            }
            else {
                db.set_erase_held(true);
            }
            break;

        case P::Spot:
            _touched.set(Spot);
            if (_calibrator.phase() == Calibrator::Phase::calibrating) {
                _calibrator.collect();
            }
            else {
                _core.set_freeze(true);
            }
            break;

        case P::Alt:
            _touched.set(Alt);
            if (_touched.test(GritA)) da.toggle_grit_lock();
            if (_touched.test(FluxA)) da.toggle_flux_lock();
            if (_touched.test(GritB)) db.toggle_grit_lock();
            if (_touched.test(FluxB)) db.toggle_flux_lock();
            break;
    }
}

void CosmosUI::_on_pad_release(Hardware::Pad pad)
{
    using P = Hardware::Pad;
    switch (pad) {
        case P::GritA:
            _touched.reset(GritA);
            _core.deck(DeckRef::A).set_grit_on(false);
            _changing_id[0] = 0;
            break;
        case P::FluxA:
            _touched.reset(FluxA);
            _core.deck(DeckRef::A).set_flux_on(false);
            _changing_id[0] = 0;
            break;
        case P::GritB:
            _touched.reset(GritB);
            _core.deck(DeckRef::B).set_grit_on(false);
            _changing_id[1] = 0;
            break;
        case P::FluxB:
            _touched.reset(FluxB);
            _core.deck(DeckRef::B).set_flux_on(false);
            _changing_id[1] = 0;
            break;
        case P::SeqA:
            _core.deck(DeckRef::A).set_erase_held(false);
            _core.deck(DeckRef::A).set_clear_all_held(false);
            break;
        case P::SeqB:
            _core.deck(DeckRef::B).set_erase_held(false);
            _core.deck(DeckRef::B).set_clear_all_held(false);
            break;
        case P::Spot:
            _touched.reset(Spot);
            _core.set_freeze(false);
            break;
        case P::Alt:
            _touched.reset(Alt);
            _reset_changing_value_id();
            break;
        default: break;
    }
}

// LEDs //////////////////////////////////////////////////////////
void CosmosUI::render_leds()
{
    _hw.leds.Clear();
    _draw_leds();
    _hw.leds.Show();
}

void CosmosUI::_draw_leds()
{
    if (_state == State::launching) {
        _draw_launching();
        return;
    }

    _breathe_led();

    _led[Hardware::LED_GRIT_A].set(_hw);
    _led[Hardware::LED_FLUX_A].set(_hw);
    _led[Hardware::LED_GRIT_B].set(_hw);
    _led[Hardware::LED_FLUX_B].set(_hw);

    _led[Hardware::LED_PLAY_A].set(_hw);
    _led[Hardware::LED_REV_A].set(_hw);
    _led[Hardware::LED_PLAY_B].set(_hw);
    _led[Hardware::LED_REV_B].set(_hw);

    _led[Hardware::LED_ALT_A].set(_hw);
    _led[Hardware::LED_ALT_B].set(_hw);

    // Drift visual on Cycle LEDs
    _hw.leds.Set(Hardware::LED_CYCLE_A, kAmber, 0.25f + 0.75f * _core.deck(DeckRef::A).drift_visual());
    _hw.leds.Set(Hardware::LED_CYCLE_B, kIndigo, 0.25f + 0.75f * _core.deck(DeckRef::B).drift_visual());

    // Crossfader LEDs (in Palimpsest mode, Fader B glows with live Palimpsest VCA!)
    if (_core.coupling() == CosmosCore::CouplingMode::Palimpsest) {
        _hw.leds.Set(Hardware::LED_FADER_A, kCyan, 0.7f);
        _hw.leds.Set(Hardware::LED_FADER_B, kViolet, 0.15f + 0.85f * _core.palimpsest_vca());
    }
    else {
        _hw.leds.Set(Hardware::LED_FADER_A, kWhite, 1.0f - _core.crossfade());
        _hw.leds.Set(Hardware::LED_FADER_B, kWhite, _core.crossfade());
    }

    // Center Coupling Mode LEDs
    switch (_core.coupling()) {
        case CosmosCore::CouplingMode::Independent:  _hw.leds.Set(Hardware::LED_MODE_LEFT, kWhite, 0.85f); break;
        case CosmosCore::CouplingMode::Coupled4Line: _hw.leds.Set(Hardware::LED_MODE_CENTER, kWhite, 0.85f); break;
        case CosmosCore::CouplingMode::Palimpsest:   _hw.leds.Set(Hardware::LED_MODE_RIGHT, kCyan, 0.95f); break;
    }

    // Spot Freeze LED
    if (_core.is_frozen()) {
        _hw.leds.Set(Hardware::LED_SPOTY_PAD, kHallBlue, 1.0f);
    }

    _ring[0].apply(_hw, Hardware::LED_RING_A);
    _ring[1].apply(_hw, Hardware::LED_RING_B);
}

void CosmosUI::_draw_launching()
{
    static float t = 0.0f;
    t += 0.008f;
    const float b = 0.5f * (1.0f - std::cos(std::min(t, 1.0f) * 3.14159265f));
    for (size_t i = 0; i < kDecksCount; ++i) {
        _ring[i].clear();
        _ring[i].set_hex_color(i == 0 ? kCyan : kViolet);
        _ring[i].set_brightness(b * 0.7f);
        _ring[i].set_segment(0.0f, std::min(t, 0.998f));
        _ring[i].set_updated();
        _ring[i].apply(_hw, i == 0 ? Hardware::LED_RING_A : Hardware::LED_RING_B);
    }
    if (t >= 1.2f) {
        _state = State::init_values;
    }
}

void CosmosUI::_draw_fx(const DeckRef ref)
{
    const size_t i = static_cast<size_t>(ref);
    const auto& d = _core.deck(ref);

    // Grit LED (with subtle oxide-flaking shimmer when disintegrating)
    const uint32_t gcol = grit_mode_color(d.grit_mode());
    float gbright = d.is_grit_on() ? 1.0f : 0.45f;
    if (d.is_grit_on() && d.grit_mode() != CosmosDeck::GritMode::TapeDrive) {
        const float act = std::min(1.0f, d.grit_activity() * 2.5f);
        gbright = 1.0f - 0.30f * act;
    }
    _led[ref == DeckRef::A ? Hardware::LED_GRIT_A : Hardware::LED_GRIT_B].on(gcol, gbright);

    // Flux LED
    const uint32_t fcol = flux_mode_color(d.flux_mode(), _flux_p1[i].in_value());
    const float fbright = d.is_flux_on() ? 1.0f : 0.45f;
    _led[ref == DeckRef::A ? Hardware::LED_FLUX_A : Hardware::LED_FLUX_B].on(fcol, fbright);
}

void CosmosUI::_draw_transport(const DeckRef ref)
{
    const auto& d = _core.deck(ref);
    const auto& s = _storage.of(ref);

    const auto play_id = (ref == DeckRef::A) ? Hardware::LED_PLAY_A : Hardware::LED_PLAY_B;
    const auto rev_id  = (ref == DeckRef::A) ? Hardware::LED_REV_A  : Hardware::LED_REV_B;
    const auto alt_id  = (ref == DeckRef::A) ? Hardware::LED_ALT_A  : Hardware::LED_ALT_B;

    _led[play_id].off();
    _led[rev_id].off();
    _led[alt_id].off();

    if (_touched.test(Alt)) _led[alt_id].on(kWhite, 0.9f);
    else if (d.is_erasing()) _led[alt_id].on(kRed, 0.8f);

    if (s.is_selecting()) {
        if (s.can_load()) {
            const uint32_t tc = kTapeColor[s.selected_tape_idx()];
            _led[play_id].on(tc, 1.0f);
            _led[rev_id].on(tc, 0.55f); // Rev loads Line 2 independently
        }
        return;
    }

    if (d.is_recording()) {
        _led[play_id].on(kRed, 0.95f);
    }
    else if (!d.is_muted()) {
        _led[play_id].on(deck_color(ref), 0.75f);
    }
    else {
        // Muted while drifting underneath: dim breathing deck color
        _led[play_id].on(deck_color(ref), 0.18f * _breathe_bright);
    }

    if (d.is_reverse()) {
        _led[rev_id].on(deck_line2_color(ref), 0.95f);
    }
}

void CosmosUI::_draw_ring(const DeckRef ref)
{
    const size_t i = static_cast<size_t>(ref);
    auto& ring = _ring[i];
    if (ring.is_updated()) return;

    const auto& d = _core.deck(ref);
    const auto& s = _storage.of(ref);
    ring.clear();

    if (s.is_selecting()) {
        _show_slots(ref);
        ring.set_updated();
        return;
    }
    if (s.is_loading()) {
        ring.set_hex_color(kTapeColor[s.selected_tape_idx()]);
        ring.set_brightness(0.75f);
        ring.set_segment(0.0f, s.progress());
        ring.set_updated();
        return;
    }

    // FX parameter overlays when holding Grit / Flux
    if (_touched.test(ref == DeckRef::A ? GritA : GritB)) {
        const uint32_t col = grit_mode_color(d.grit_mode());
        _show_value(_grit_rate[i], ring, col, ValueDisplay::Always);
        _show_value(_grit_patch[i], ring, col, ValueDisplay::OnMove);
        _show_value(_grit_wear[i], ring, col, ValueDisplay::OnMove);
        ring.set_updated();
        return;
    }
    if (_touched.test(ref == DeckRef::A ? FluxA : FluxB)) {
        const uint32_t col = flux_mode_color(d.flux_mode(), _flux_p1[i].in_value());
        if (d.flux_mode() == CosmosDeck::FluxMode::Filter) {
            _show_filter(ref);
            _show_value(_flux_p1[i], ring, col, ValueDisplay::OnMoveDiffOnly);
        }
        else {
            _show_value(_flux_p1[i], ring, col, ValueDisplay::Always);
        }
        _show_value(_flux_p2[i], ring, col, ValueDisplay::OnMove);
        _show_value(_flux_mix[i], ring, col, ValueDisplay::OnMove);
        ring.set_updated();
        return;
    }

    // Live 32-segment buffer memory map (bright where audio lives, dark where oxide craters / erase holes formed!)
    const uint32_t base_col = deck_color(ref);
    const float pal_boost = (_core.coupling() == CosmosCore::CouplingMode::Palimpsest && ref == DeckRef::B)
                                ? (0.20f + 0.80f * _core.palimpsest_vca())
                                : (d.is_muted() ? 0.25f : 1.0f);

    ring.set_point_hex_color(base_col);
    for (uint8_t b = 0; b < kRingBins; ++b) {
        const float rms = 0.65f * d.line(0).bin_rms(b) + 0.35f * d.line(1).bin_rms(b);
        const float bright = std::clamp(0.06f + rms * 3.8f, 0.06f, 0.72f) * pal_boost;
        ring.set_point(b, bright);
    }

    // Orbiting Playhead Comets: Line 1 (White) & Line 2 (Gold/Violet, dim in Phantom mode)
    ring.set_point_hex_color(kWhite);
    ring.add_point(d.line(0).norm_pos(), 0.95f * pal_boost);

    const bool is_phantom = (d.grit_mode() == CosmosDeck::GritMode::PhantomBleed);
    ring.set_point_hex_color(is_phantom ? kPhantomViolet : deck_line2_color(ref));
    ring.add_point(d.line(1).norm_pos(), (is_phantom ? 0.45f : 0.85f) * pal_boost);

    // Temporary knob overlays on move
    _show_value(_feedback[i], ring, base_col);
    _show_value(_dry_wet[i], ring, kWhite);
    _show_value(_size[i], ring, base_col);
    _show_value(_blur[i], ring, kCyan);
    _show_value(_pitch[i], ring, kWhite);
    _show_value(_line2_ratio[i], ring, deck_line2_color(ref));
    _show_value(_supcom[i], ring, kMint);
    _show_value(_drift_rate[i], ring, kViolet);
    _show_value(_drift_depth[i], ring, kViolet);

    ring.set_updated();
}

void CosmosUI::_show_value(MValue& val, LEDRing& ring, const uint32_t color, const ValueDisplay disp)
{
    if (disp != ValueDisplay::Always && !_is_changing(val)) return;

    if (disp != ValueDisplay::OnMoveDiffOnly) {
        ring.clear();
        ring.set_brightness(0.65f);
        ring.set_hex_color(color);
        ring.set_segment(0.0f, std::clamp(val.value(), 0.0f, 0.998f));
    }

    if (val.is_tracking()) return;

    ring.set_brightness(_breathe_bright * 0.6f);
    ring.set_hex_color(kRed);
    const float start = std::min(val.value(), val.in_value());
    const float end   = std::max(val.value(), val.in_value());
    ring.set_segment(start, end);
    ring.add_point(val.in_value(), 0.95f);
}

void CosmosUI::_show_filter(const DeckRef ref)
{
    const size_t i = static_cast<size_t>(ref);
    auto& ring = _ring[i];
    const float val = _core.deck(ref).flux_param1();

    ring.set_brightness(0.25f);
    ring.set_hex_color(kFilterLP);
    ring.set_segment(0.0f, 0.5f);
    ring.set_hex_color(kFilterHP);
    ring.set_segment(0.5f, 0.998f);

    ring.set_brightness(0.65f);
    if (val < 0.5f) {
        ring.set_hex_color(kFilterLP);
        ring.set_segment(val, 0.5f);
    }
    else {
        ring.set_hex_color(kFilterHP);
        ring.set_segment(0.5f, val);
    }
}

void CosmosUI::_show_slots(const DeckRef ref)
{
    const auto& s = _storage.of(ref);
    auto& ring = _ring[static_cast<size_t>(ref)];
    uint8_t idx = 3;
    for (uint8_t i = 0; i < kStorageSlotCount; ++i) {
        const auto slot = s.slot_at(i);
        const bool sel = (i == s.selected_slot_idx());
        const float bright = sel ? (_breathe_bright * 0.85f) : (slot.is_empty ? 0.25f : 0.85f);
        ring.set_point_hex_color(sel ? kWhite : kTapeColor[s.selected_tape_idx()]);
        ring.set_point(idx, bright);
        ring.set_point(idx + 1, bright);
        idx += 5;
    }
}

void CosmosUI::_breathe_led()
{
    _breathe_phase += 0.0005f;
    if (_breathe_phase >= 1.0f) _breathe_phase = 0.0f;
    _breathe_bright = 0.7f + (LUT_Sin_Value_At(_breathe_phase * kLUTSinSize) + 1.0f) * 0.15f;
}

bool CosmosUI::_is_changing(const MValue& val) const
{
    return _changing_id[0] == val.id() || _changing_id[1] == val.id();
}

void CosmosUI::_reset_changing_value_id()
{
    _changing_id.fill(0);
}
