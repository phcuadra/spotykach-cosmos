#include "cosmos.ui.h"
#include "dsp/lutsinosc.h"
#ifdef COSMOS_DIAG
#include "hw/diag.h"
#endif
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
static constexpr uint32_t kCyan          = 0x1CE8D0; // UI accents (Blur / Pos / Palimpsest)
static constexpr uint32_t kStrataCoral   = 0xFF4D28; // Strata (Hot Coral-Orange)
static constexpr uint32_t kMint          = 0x48FF96; // Sync-Age
static constexpr uint32_t kPhantomViolet = 0xA66CFF; // Phantom Bleed
static constexpr uint32_t kWarmDrive     = 0xFFB830; // Tape Drive
static constexpr uint32_t kHallBlue      = 0x5CE1FF; // Giant Hall
static constexpr uint32_t kFilterLP      = 0x7F1EA6;
static constexpr uint32_t kFilterHP      = 0x29C745;
static constexpr uint32_t kChorusRose    = 0xFF3A7A; // BBD Stereo Chorus (Warm Rose/Coral)
static constexpr uint32_t kSmearAqua     = 0x28D4B8; // Smear Reverb cloud (Teal-Aqua mist)

static constexpr std::array<uint32_t, kStorageTapeCount> kTapeColor = {
    0x0055FF, // Blue
    0x00FF44, // Green
    0xFF22EE, // Pink
    0xFF2222, // Red
    0x00FFEF, // Turquoise
    0xFFDE21  // Yellow
};

uint32_t engine_mode_color(const CosmosDeck::EngineMode m)
{
    switch (m) {
        case CosmosDeck::EngineMode::Reel:   return kAmber;
        case CosmosDeck::EngineMode::Cosmos: return kIndigo;
        case CosmosDeck::EngineMode::Smear:  return kSmearAqua;
    }
    return kIndigo;
}

uint32_t grit_mode_color(const CosmosDeck::GritMode m)
{
    switch (m) {
        case CosmosDeck::GritMode::Strata:       return kStrataCoral;
        case CosmosDeck::GritMode::SyncAge:      return kMint;
        case CosmosDeck::GritMode::PhantomBleed: return kPhantomViolet;
        case CosmosDeck::GritMode::TapeDrive:    return kWarmDrive;
    }
    return kStrataCoral;
}

uint32_t flux_mode_color(const CosmosDeck::FluxMode m, const float p1)
{
    if (m == CosmosDeck::FluxMode::GiantHall) return kHallBlue;
    if (m == CosmosDeck::FluxMode::BbdChorus) return kChorusRose;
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
        _feedback[i].set(1.0f);
        _dry_wet[i].set(0.65f);
        _size[i].set(0.50f);
        _blur[i].set(0.25f);
        _pitch[i].set(0.50f);
        _line2_ratio[i].set(0.50f); // Unison
        _smear_damp[i].set(d.smear_damping_norm());
        _supcom[i].set(0.50f);      // Neutral
        _drift_rate[i].set(0.30f);
        _drift_depth[i].set(0.35f);

        _reel_pos[i].set(0.0f);     // Start of tape
        _reel_size[i].set(1.0f);    // Full tape window
        _reel_env[i].set(0.0f);     // Seamless wrap (no boundary fade)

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
        if (_smear_damp[i].apply())  d.set_smear_damping_norm(_smear_damp[i].value());
        if (_supcom[i].apply())      d.set_supcom_norm(_supcom[i].value());
        if (_drift_rate[i].apply())  d.set_drift_rate_norm(_drift_rate[i].value());
        if (_drift_depth[i].apply()) d.set_drift_depth_norm(_drift_depth[i].value());

        if (_reel_pos[i].apply())    d.set_reel_pos_norm(_reel_pos[i].value());
        if (_reel_size[i].apply())   d.set_reel_size_norm(_reel_size[i].value());
        if (_reel_env[i].apply())    d.set_reel_env_norm(_reel_env[i].value());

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
    if (da.is_reel_mode()) {
        da.set_size_mod(0.0f);
        da.set_blur_mod(0.0f);
        da.set_reel_size_mod(_cv_size_on[0] ? sp_a : 0.0f);
        da.set_reel_pos_mod(_cv_blur_on[0] ? sp_a : 0.0f);
    }
    else {
        da.set_reel_size_mod(0.0f);
        da.set_reel_pos_mod(0.0f);
        da.set_size_mod(_cv_size_on[0] ? sp_a : 0.0f);
        da.set_blur_mod(_cv_blur_on[0] ? sp_a : 0.0f);
    }

    const float voct_a = _calibrator.correctVOctA(_hw.GetControlVoltageValue(Hardware::CV_V_OCT_A));
    da.set_voct_mult(_speed_map.bipolar_pitch2speed(voct_a));

    const float mix_b = _calibrator.correct(Hardware::CV_MIX_B, _hw.GetControlVoltageValue(Hardware::CV_MIX_B));
    db.set_feedback_mod(mix_b);

    const float sp_b = _calibrator.correct(Hardware::CV_SIZE_POS_B, _hw.GetControlVoltageValue(Hardware::CV_SIZE_POS_B));
    if (db.is_reel_mode()) {
        db.set_size_mod(0.0f);
        db.set_blur_mod(0.0f);
        db.set_reel_size_mod(_cv_size_on[1] ? sp_b : 0.0f);
        db.set_reel_pos_mod(_cv_blur_on[1] ? sp_b : 0.0f);
    }
    else {
        db.set_reel_size_mod(0.0f);
        db.set_reel_pos_mod(0.0f);
        db.set_size_mod(_cv_size_on[1] ? sp_b : 0.0f);
        db.set_blur_mod(_cv_blur_on[1] ? sp_b : 0.0f);
    }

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
#if !defined(DEBUG) && !defined(COSMOS_DIAG)
    _hw.midi_usb.Listen();
    while (_hw.midi_usb.HasEvents()) {
        _handle_midi_event(_hw.midi_usb.PopEvent());
    }
#endif
}

void CosmosUI::_handle_midi_event(const MidiEvent& e)
{
    if (e.type != ControlChange) return;
    const auto cc = static_cast<CC>(e.data[0]);
    const float val = static_cast<float>(e.data[1]) / 127.0f;
    const size_t d = (e.channel == 1) ? 1 : 0; // Ch 1 -> Deck A, Ch 2 -> Deck B
    const auto ref = static_cast<DeckRef>(d);

    const bool is_reel  = _core.deck(ref).is_reel_mode();
    const bool is_smear = _core.deck(ref).is_smear_mode();
    switch (cc) {
        case CC::CrossFade:  _core.set_crossfade(val); break;
        case CC::Freeze:     _core.set_freeze(val > 0.5f); break;
        case CC::Feedback:   _feedback[d].set(val); break;
        case CC::DryWet:     _dry_wet[d].set(val); break;
        case CC::Size:       (is_reel ? _reel_size[d] : _size[d]).set(val); break;
        case CC::Blur:       (is_reel ? _reel_pos[d]  : _blur[d]).set(val); break;
        case CC::Pitch:      _pitch[d].set(val); break;
        case CC::Line2Ratio: (is_smear ? _smear_damp[d] : _line2_ratio[d]).set(val); break;
        case CC::SupCom:     (is_reel ? _reel_env[d]  : _supcom[d]).set(val); break;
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
    const bool reel_a  = _core.deck(DeckRef::A).is_reel_mode();
    const bool reel_b  = _core.deck(DeckRef::B).is_reel_mode();
    const bool smear_a = _core.deck(DeckRef::A).is_smear_mode();
    const bool smear_b = _core.deck(DeckRef::B).is_smear_mode();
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
                _size[0].process(val, !fx_a && !reel_a, ch_a);
                _reel_size[0].process(val, !fx_a && reel_a, ch_a);
                break;

            case Hardware::CTRL_POS_A:
                _flux_p2[0].process(val, _touched.test(FluxA), ch_a);
                _grit_patch[0].process(val, _touched.test(GritA), ch_a);
                _blur[0].process(val, !fx_a && !reel_a, ch_a);
                _reel_pos[0].process(val, !fx_a && reel_a, ch_a);
                break;

            case Hardware::CTRL_PITCH_A:
                if (_storage.of(DeckRef::A).is_selecting()) {
                    _storage.of(DeckRef::A).select_slot_at(static_cast<uint8_t>(std::round(val * (kStorageSlotCount - 1))));
                    break;
                }
                _flux_p1[0].process(val, _touched.test(FluxA), ch_a);
                _grit_rate[0].process(val, _touched.test(GritA), ch_a);
                _pitch[0].process(val, !fx_a && !alt, ch_a);
                _line2_ratio[0].process(val, !fx_a && alt && !reel_a && !smear_a, ch_a, 0.08f);
                _smear_damp[0].process(val, !fx_a && alt && smear_a, ch_a);
                break;

            case Hardware::CTRL_ENV_A:
                _supcom[0].process(val, !reel_a, ch_a);
                _reel_env[0].process(val, reel_a, ch_a);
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
                _size[1].process(val, !fx_b && !reel_b, ch_b);
                _reel_size[1].process(val, !fx_b && reel_b, ch_b);
                break;

            case Hardware::CTRL_POS_B:
                _flux_p2[1].process(val, _touched.test(FluxB), ch_b);
                _grit_patch[1].process(val, _touched.test(GritB), ch_b);
                _blur[1].process(val, !fx_b && !reel_b, ch_b);
                _reel_pos[1].process(val, !fx_b && reel_b, ch_b);
                break;

            case Hardware::CTRL_PITCH_B:
                if (_storage.of(DeckRef::B).is_selecting()) {
                    _storage.of(DeckRef::B).select_slot_at(static_cast<uint8_t>(std::round(val * (kStorageSlotCount - 1))));
                    break;
                }
                _flux_p1[1].process(val, _touched.test(FluxB), ch_b);
                _grit_rate[1].process(val, _touched.test(GritB), ch_b);
                _pitch[1].process(val, !fx_b && !alt, ch_b);
                _line2_ratio[1].process(val, !fx_b && alt && !reel_b && !smear_b, ch_b, 0.08f);
                _smear_damp[1].process(val, !fx_b && alt && smear_b, ch_b);
                break;

            case Hardware::CTRL_ENV_B:
                _supcom[1].process(val, !reel_b, ch_b);
                _reel_env[1].process(val, reel_b, ch_b);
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

    // Center 3-way Route Switch (SR1 bits 2/3): Independent (Left) / Coupled 4-Line (Center) / Palimpsest (Right)
    if (sr1.test(2))      _core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
    else if (sr1.test(3)) _core.set_coupling(CosmosCore::CouplingMode::Independent);
    else                  _core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);

    auto& da = _core.deck(DeckRef::A);
    auto& db = _core.deck(DeckRef::B);

    // Debounce per-deck 3-way Mode switches (labeled Reel / Slice / Drift) by 20 ms so
    // mechanical contact bounce never double-triggers Reel <-> Cosmos <-> Smear transitions.
    //   Mode A: SR1 bit 7 = Up (Reel), neither = Center (Cosmos), SR1 bit 6 = Down (Smear)
    //   Mode B: SR2 bit 3 = Up (Reel), neither = Center (Cosmos), SR2 bit 2 = Down (Smear)
    using Mode  = CosmosDeck::EngineMode;
    using Scale = CosmosDeck::LengthScale;
    static constexpr uint32_t kModeDebounceMs  = 20;
    static constexpr uint32_t kScaleDebounceMs = 15;
    static Mode     mode_debounced[kDecksCount]  = { Mode::Cosmos, Mode::Cosmos };
    static Mode     mode_raw_prev[kDecksCount]   = { Mode::Cosmos, Mode::Cosmos };
    static uint32_t mode_change_ms[kDecksCount]  = { 0, 0 };
    static Scale    scale_debounced[kDecksCount] = { Scale::Medium, Scale::Medium };
    static Scale    scale_raw_prev[kDecksCount]  = { Scale::Medium, Scale::Medium };
    static uint32_t scale_change_ms[kDecksCount] = { 0, 0 };
    const uint32_t now = System::GetNow();

    const Mode raw_mode[kDecksCount] = {
        sr1.test(7) ? Mode::Reel : (sr1.test(6) ? Mode::Smear : Mode::Cosmos),
        sr2.test(3) ? Mode::Reel : (sr2.test(2) ? Mode::Smear : Mode::Cosmos)
    };

    // Per-deck 3-way Mod switches (Follow / Wave) control Length Scale (top-to-bottom: Short / Medium / Long):
    //   Mod A: SR1 bit 1 = Up/Follow (Short), neither = Center (Medium), SR1 bit 0 = Down/Square (Long)
    //   Mod B: SR2 bit 5 = Up/Follow (Short), neither = Center (Medium), SR2 bit 4 = Down/Saw (Long)
    const Scale raw_scale[kDecksCount] = {
        sr1.test(1) ? Scale::Short : (sr1.test(0) ? Scale::Long : Scale::Medium),
        sr2.test(5) ? Scale::Short : (sr2.test(4) ? Scale::Long : Scale::Medium)
    };

    if (_state == State::init_values) {
        for (size_t d = 0; d < kDecksCount; ++d) {
            mode_debounced[d]  = raw_mode[d];
            mode_raw_prev[d]   = raw_mode[d];
            mode_change_ms[d]  = now;
            scale_debounced[d] = raw_scale[d];
            scale_raw_prev[d]  = raw_scale[d];
            scale_change_ms[d] = now;
        }
        da.set_engine_mode(mode_debounced[0], true);
        db.set_engine_mode(mode_debounced[1], true);
        da.set_length_scale(scale_debounced[0]);
        db.set_length_scale(scale_debounced[1]);
    }
    else {
        for (size_t d = 0; d < kDecksCount; ++d) {
            if (raw_mode[d] != mode_raw_prev[d]) {
                mode_raw_prev[d] = raw_mode[d];
                mode_change_ms[d] = now;
            }
            else if (raw_mode[d] != mode_debounced[d] && (now - mode_change_ms[d]) >= kModeDebounceMs) {
                mode_debounced[d] = raw_mode[d];
                _core.deck(static_cast<DeckRef>(d)).set_engine_mode(mode_debounced[d], false);
            }

            if (raw_scale[d] != scale_raw_prev[d]) {
                scale_raw_prev[d] = raw_scale[d];
                scale_change_ms[d] = now;
            }
            else if (raw_scale[d] != scale_debounced[d] && (now - scale_change_ms[d]) >= kScaleDebounceMs) {
                scale_debounced[d] = raw_scale[d];
                _core.deck(static_cast<DeckRef>(d)).set_length_scale(scale_debounced[d]);
            }
        }
    }

    // Size/Pos CV A routing switch (SR1 bits 4/5: Up=Size, Center=Both, Down=Pos/Blur)
    _cv_blur_on[0] = sr1.test(5) || !sr1.test(4);
    _cv_size_on[0] = sr1.test(4) || !sr1.test(5);

    // Size/Pos CV B routing switch (SR2 bits 0/1: Up=Size, Center=Both, Down=Pos/Blur)
    _cv_blur_on[1] = sr2.test(1) || !sr2.test(0);
    _cv_size_on[1] = sr2.test(0) || !sr2.test(1);

    // Center Tap Push Switch (SR2 bit 6, debounced @ 250 Hz = 4 ms)
    static constexpr uint32_t kTapPollMs = 4;
    static bool is_tap = false;
    static uint32_t last_ms = 0;
    if (now - last_ms >= kTapPollMs) {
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
            _flux_p1[0].set(da.flux_param1(), false);
            _flux_p2[0].set(da.flux_param2(), false);
            _flux_mix[0].set(da.flux_mix(), false);
        }
        else if (_touched.test(FluxB)) {
            db.switch_flux_mode();
            _flux_p1[1].set(db.flux_param1(), false);
            _flux_p2[1].set(db.flux_param2(), false);
            _flux_mix[1].set(db.flux_mix(), false);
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

    // Ignore transport taps while deck is muting or streaming a WAV from SD card
    if (s.is_loading()) return;

    if (s.is_selecting()) {
        // Cosmos: Play loads Line 1 + seeds Line 2, Rev/Alt+Play loads Line 2 independently.
        // Reel & Smear: Play/Rev always loads Line 1 (and bursts into Smear tank when in Smear Mode).
        const bool line2_only = !d.is_reel_mode() && !d.is_smear_mode() && (is_rev || _touched.test(Alt));
        _storage.load(ref, line2_only);
        return;
    }

    if (is_rev) {
        d.toggle_reverse();
    }
    else if (d.is_reel_mode()) {
        // Reel Mode (Option 3A): Play = Play/Stop, Alt + Play = Arm/Stop Record & Overdub
        if (_touched.test(Alt)) {
            d.toggle_reel_record();
        }
        else {
            d.toggle_reel_play();
        }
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
#ifdef COSMOS_DIAG
            diag::log_event("Pad GritA DOWN (alt=%d on=%d)", alt ? 1 : 0, da.is_grit_on() ? 1 : 0);
#endif
            break;

        case P::FluxA:
            _touched.set(FluxA);
            if (alt) da.toggle_flux_lock();
            else da.set_flux_on(true);
#ifdef COSMOS_DIAG
            diag::log_event("Pad FluxA DOWN (alt=%d on=%d)", alt ? 1 : 0, da.is_flux_on() ? 1 : 0);
#endif
            break;

        case P::GritB:
            _touched.set(GritB);
            if (alt) db.toggle_grit_lock();
            else db.set_grit_on(true);
#ifdef COSMOS_DIAG
            diag::log_event("Pad GritB DOWN (alt=%d on=%d)", alt ? 1 : 0, db.is_grit_on() ? 1 : 0);
#endif
            break;

        case P::FluxB:
            _touched.set(FluxB);
            if (alt) db.toggle_flux_lock();
            else db.set_flux_on(true);
#ifdef COSMOS_DIAG
            diag::log_event("Pad FluxB DOWN (alt=%d on=%d)", alt ? 1 : 0, db.is_flux_on() ? 1 : 0);
#endif
            break;

        case P::SeqA:
            if (_storage.of(DeckRef::A).is_loading()) break;
            if (_storage.of(DeckRef::A).is_selecting()) {
                if (alt) _storage.of(DeckRef::A).previous_tape();
                else _storage.of(DeckRef::A).next_tape();
            }
            else if (alt) {
                da.set_clear_all_held(true);
            }
            else if (da.is_reel_mode()) {
                da.retrigger_reel();
            }
            else {
                da.set_erase_held(true);
            }
            break;

        case P::SeqB:
            if (_storage.of(DeckRef::B).is_loading()) break;
            if (_storage.of(DeckRef::B).is_selecting()) {
                if (alt) _storage.of(DeckRef::B).previous_tape();
                else _storage.of(DeckRef::B).next_tape();
            }
            else if (alt) {
                db.set_clear_all_held(true);
            }
            else if (db.is_reel_mode()) {
                db.retrigger_reel();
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

    // Drift visual on Cycle LEDs (matches each deck's active mode color)
    _hw.leds.Set(Hardware::LED_CYCLE_A, engine_mode_color(_core.deck(DeckRef::A).engine_mode()),
                 0.25f + 0.75f * _core.deck(DeckRef::A).drift_visual());
    _hw.leds.Set(Hardware::LED_CYCLE_B, engine_mode_color(_core.deck(DeckRef::B).engine_mode()),
                 0.25f + 0.75f * _core.deck(DeckRef::B).drift_visual());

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
    const uint32_t fcol = flux_mode_color(d.flux_mode(), d.flux_param1());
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
            if (!d.is_reel_mode() && !d.is_smear_mode()) {
                _led[rev_id].on(tc, 0.55f); // Rev loads Line 2 independently in Cosmos Mode
            }
        }
        return;
    }

    const uint32_t mode_col = engine_mode_color(d.engine_mode());
    if (d.is_reel_mode()) {
        if (d.reel().is_recording()) {
            _led[play_id].on(kRed, 0.95f);
        }
        else if (d.reel().is_playing()) {
            _led[play_id].on(mode_col, 0.85f);
        }
        else {
            // Stopped reel: dim breathing mode color
            _led[play_id].on(mode_col, 0.18f * _breathe_bright);
        }
    }
    else if (d.is_recording()) {
        _led[play_id].on(kRed, 0.95f);
    }
    else if (!d.is_muted()) {
        _led[play_id].on(mode_col, 0.75f);
    }
    else {
        // Muted while drifting underneath: dim breathing mode color
        _led[play_id].on(mode_col, 0.18f * _breathe_bright);
    }

    if (d.is_reverse()) {
        _led[rev_id].on(kGold, 0.95f);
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

    // FX parameter overlays when holding Flux (or actively turning a Grit knob)
    if (_touched.test(ref == DeckRef::A ? GritA : GritB)) {
        const uint32_t col = grit_mode_color(d.grit_mode());
        if (_is_changing(_grit_rate[i]) || _is_changing(_grit_patch[i]) || _is_changing(_grit_wear[i])) {
            _show_value(_grit_rate[i], ring, col, ValueDisplay::OnMove);
            _show_value(_grit_patch[i], ring, col, ValueDisplay::OnMove);
            _show_value(_grit_wear[i], ring, col, ValueDisplay::OnMove);
            ring.set_updated();
            return;
        }
        // Otherwise fall through so holding Grit shows the tape shedding & flaking live!
    }
    if (_touched.test(ref == DeckRef::A ? FluxA : FluxB)) {
        const uint32_t col = flux_mode_color(d.flux_mode(), d.flux_param1());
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

    // 3-layer RGB composited ring:
    //   Cosmos Mode: dual chasing comets over full-ring tape energy ribbon + oxide craters/sparks
    //   Reel Mode  : highlighted loop window arc [Pos, Pos+Size) + dim full-tape outline + single white comet
    static uint32_t anim_tick[kDecksCount] = { 0, 0 };
    const uint32_t tick = ++anim_tick[i];

    auto unpack_rgb = [](const uint32_t hex, float& r, float& g, float& b) {
        r = static_cast<float>((hex >> 16) & 0xFFu) * (1.0f / 255.0f);
        g = static_cast<float>((hex >> 8)  & 0xFFu) * (1.0f / 255.0f);
        b = static_cast<float>( hex        & 0xFFu) * (1.0f / 255.0f);
    };
    auto pack_rgb = [](float r, float g, float b) -> uint32_t {
        // Pre-lift linear RGB with sqrt to counter Ws2812's gamma=2.6 curve so mid/low levels
        // stay vivid in normal room light while keeping 0.0 craters pitch black.
        const uint32_t ri = static_cast<uint32_t>(std::sqrt(std::clamp(r, 0.0f, 1.0f)) * 255.0f);
        const uint32_t gi = static_cast<uint32_t>(std::sqrt(std::clamp(g, 0.0f, 1.0f)) * 255.0f);
        const uint32_t bi = static_cast<uint32_t>(std::sqrt(std::clamp(b, 0.0f, 1.0f)) * 255.0f);
        return (ri << 16) | (gi << 8) | bi;
    };
    auto comet_intensity = [](const float led_idx, const float head_norm, const bool rev) -> float {
        const float head_led = head_norm * 32.0f;
        float dist = led_idx - head_led;
        if (dist > 16.0f)  dist -= 32.0f;
        if (dist < -16.0f) dist += 32.0f;
        if (rev) dist = -dist;
        if (dist >= 0.0f) {
            return dist < 1.0f ? (1.0f - dist) : 0.0f;
        }
        const float behind = -dist;
        if (behind >= 2.8f) return 0.0f;
        const float t = 1.0f - behind * (1.0f / 2.8f);
        return t * t;
    };
    auto mist_node_intensity = [](const float led_idx, const float head_norm, const bool rev) -> float {
        const float head_led = head_norm * 32.0f;
        float dist = led_idx - head_led;
        if (dist > 16.0f)  dist -= 32.0f;
        if (dist < -16.0f) dist += 32.0f;
        if (rev) dist = -dist;
        // Soft wide Gaussian-like cloud mist node (radius ~3.5 LEDs)
        const float span = dist >= 0.0f ? 2.4f : 4.2f;
        const float ad = std::fabs(dist);
        if (ad >= span) return 0.0f;
        const float t = 1.0f - ad / span;
        return t * t * (3.0f - 2.0f * t);
    };

    const bool is_reel    = d.is_reel_mode();
    const bool is_smear   = d.is_smear_mode();
    const bool is_phantom = (d.grit_mode() == CosmosDeck::GritMode::PhantomBleed);
    const uint32_t base_col  = engine_mode_color(d.engine_mode());
    const uint32_t flake_col = grit_mode_color(d.grit_mode());
    const uint32_t head2_col = is_phantom ? kPhantomViolet : kGold;

    float base_r, base_g, base_b;
    float flk_r, flk_g, flk_b;
    float h2_r, h2_g, h2_b;
    unpack_rgb(base_col,  base_r, base_g, base_b);
    unpack_rgb(flake_col, flk_r,  flk_g,  flk_b);
    unpack_rgb(head2_col, h2_r,   h2_g,   h2_b);

    const float pal_boost = (_core.coupling() == CosmosCore::CouplingMode::Palimpsest && ref == DeckRef::B)
                                ? (0.20f + 0.80f * _core.palimpsest_vca())
                                : (is_reel ? (d.reel().is_playing() ? 1.0f : 0.38f)
                                           : (d.is_muted() ? 0.25f : 1.0f));

    const bool rev = d.is_reverse();
    const size_t len0 = is_smear ? d.smear().line_length(0) : d.line(0).length();

    auto& dis0   = _core.deck(ref).line(0).disintegrator();
    auto& dis1   = _core.deck(ref).line(1).disintegrator();
    auto& dis_sm = _core.deck(ref).smear().disintegrator();

    const float p0        = is_reel ? d.reel().norm_pos() : d.line(0).norm_pos();
    const float p1        = d.line(1).norm_pos();
    float smear_ph[SmearEngine::kNumTankLines] = { 0.0f, 0.25f, 0.50f, 0.75f };
    if (is_smear) {
        for (size_t k = 0; k < SmearEngine::kNumTankLines; ++k) {
            // Offset each tank line into its visual quadrant so the 4 mist nodes orbit across the full ring
            const float ph = d.smear().norm_phase(k) + 0.25f * static_cast<float>(k);
            smear_ph[k] = ph >= 1.0f ? (ph - 1.0f) : ph;
        }
    }
    const float win_start = d.reel().norm_win_start();
    const float win_size  = d.reel().norm_win_size();
    const bool  is_subwin = is_reel && (win_size < 0.995f);
    const float vis_win   = std::fmax(win_size, 1.0f / static_cast<float>(kRingBins));
    const bool  is_rec    = is_reel && d.reel().is_recording();

    // Ring rendering constants (tuned for Ws2812 gamma=2.6 after sqrt pre-lift)
    static constexpr float kInvBins          = 1.0f / static_cast<float>(kRingBins);
    static constexpr float kEnergyKnee       = 0.14f; // Soft-compression half-point for bin RMS energy
    static constexpr float kOutOfWinDim      = 0.14f; // Dimmed full-tape outline outside active Reel window
    static constexpr float kSparkDecay62Hz   = 0.88f; // ~180 ms ember afterglow @ 62.5 Hz TIM5 LED refresh
    static constexpr float kEdgeTickHalfW    = 0.8f * kInvBins;

    for (uint8_t b = 0; b < kRingBins; ++b) {
        const float bin_norm = (static_cast<float>(b) + 0.5f) * kInvBins;

        bool in_win  = true;
        bool on_edge = false;
        if (is_subwin) {
            float rel_bin = bin_norm - win_start;
            if (rel_bin < 0.0f) rel_bin += 1.0f;
            in_win  = (rel_bin <= vis_win);
            on_edge = (rel_bin < kInvBins) || (std::fabs(rel_bin - vis_win) < kEdgeTickHalfW);
        }
        const float win_scale = in_win ? 1.0f : kOutOfWinDim;

        const bool single_line = is_reel || is_phantom;
        const float rms = is_smear
                              ? d.smear().bin_rms(b)
                              : (single_line
                                     ? d.line(0).bin_rms(b)
                                     : (0.65f * d.line(0).bin_rms(b) + 0.35f * d.line(1).bin_rms(b)));
        const float energy = rms / (kEnergyKnee + rms);

        float health = 1.0f;
        if (is_smear) {
            health = dis_sm.health_bin32(b);
        }
        else {
            const float h0 = dis0.health_bin32(b);
            const float h1 = dis1.health_bin32(b);
            health = single_line ? h0 : std::fmin(h0, h1);
        }
        const float crater_mask = health * health;        // Quadratic contrast keeps eroded craters pitch black
        const float rim = 4.0f * health * (1.0f - health); // Peaks at 1.0 along crater edges (health = 0.5)

        // Playhead markers: Cosmos = dual comets, Reel = single white comet, Smear = 4 soft orbital mist nodes
        float c0 = 0.0f;
        float c1 = 0.0f;
        if (is_smear) {
            const float m0 = mist_node_intensity(static_cast<float>(b), smear_ph[0], rev);
            const float m1 = mist_node_intensity(static_cast<float>(b), smear_ph[1], rev);
            const float m2 = mist_node_intensity(static_cast<float>(b), smear_ph[2], rev);
            const float m3 = mist_node_intensity(static_cast<float>(b), smear_ph[3], rev);
            c0 = std::fmin(1.0f, 0.55f * (m0 + m1));
            c1 = std::fmin(1.0f, 0.55f * (m2 + m3)) * (is_phantom ? 0.55f : 0.85f);
        }
        else {
            c0 = comet_intensity(static_cast<float>(b), p0, rev);
            c1 = is_reel ? 0.0f : (comet_intensity(static_cast<float>(b), p1, rev) * (is_phantom ? 0.60f : 1.0f));
        }

        // Fast deterministic sparkle modulation (Knuth golden-ratio hash) so oxide flakes glint & detach
        uint32_t h = (static_cast<uint32_t>(b) * 0x9E3779B1u) ^ ((tick >> 1) * 0x85EBCA6Bu);
        h ^= h >> 15;
        const float sparkle = 0.55f + 0.45f * (static_cast<float>(h & 0xFFu) * (1.0f / 255.0f));

        // Oxide flaking sparks and glowing crater rims only appear while Grit is actively enabled
        // (plus ~180 ms ember decay); when Grit is off, rings stay pure mode color with dark craters.
        const bool grit_on = d.is_grit_on();
        const float live_spark = is_smear
                                     ? dis_sm.flake_spark(b)
                                     : (is_reel ? dis0.flake_spark(b)
                                                : std::fmax(dis0.flake_spark(b), 0.70f * dis1.flake_spark(b)));
        float active_flake = 0.0f;
        if (grit_on) {
            const float defect = is_smear
                                     ? dis_sm.visual_flake_at(bin_norm, len0)
                                     : dis0.visual_flake_at(bin_norm, len0);
            active_flake = defect * (0.28f + 0.45f * std::fmax(c0, c1)) * crater_mask;
        }
        const float rim_lvl   = grit_on ? (0.22f * rim) : 0.0f;
        const float spark_lvl = (active_flake + 1.15f * live_spark) * sparkle;
        const float flake_lvl = std::clamp(spark_lvl + rim_lvl, 0.0f, 1.0f) * win_scale * pal_boost;

        // Layer 1: Tape / cloud ribbon darkened into black craters where oxide shed
        const float buried_dim = (is_smear && is_phantom && b >= 16) ? 0.45f : 1.0f;
        const float tape_lvl = (0.25f + 0.57f * energy) * crater_mask * win_scale * buried_dim * pal_boost;
        float r  = base_r * tape_lvl;
        float g  = base_g * tape_lvl;
        float bl = base_b * tape_lvl;

        if (is_rec && in_win) {
            r += 0.28f * _breathe_bright; // Subtle breathing red glow inside active window while recording
        }
        if (on_edge) {
            r  += 0.35f * pal_boost;      // Crisp cyan-white ticks marking sliced Reel window boundaries
            g  += 0.50f * pal_boost;
            bl += 0.55f * pal_boost;
        }

        // Layer 2: Oxide flaking sparks (Grit mode color + white-hot core on heavy shedding)
        const float hot = live_spark * live_spark * 0.45f * sparkle * win_scale * pal_boost;
        r  += flk_r * flake_lvl + hot;
        g  += flk_g * flake_lvl + hot;
        bl += flk_b * flake_lvl + hot;

        // Layer 3: Playhead comets (Cosmos/Reel) or soft orbital mist nodes (Smear)
        const float head0 = c0 * (is_smear ? 0.75f : 1.18f) * pal_boost;
        const float head1 = c1 * (is_smear ? 0.70f : 1.10f) * pal_boost;
        r  += head0 + h2_r * head1;
        g  += head0 + h2_g * head1;
        bl += head0 + h2_b * head1;

        ring.set_point_hex_color(pack_rgb(r, g, bl));
        ring.set_point(b, 1.0f);
    }

    dis0.decay_flake_sparks(kSparkDecay62Hz);
    dis1.decay_flake_sparks(kSparkDecay62Hz);
    dis_sm.decay_flake_sparks(kSparkDecay62Hz);

    // Temporary knob overlays on move
    _show_value(_feedback[i], ring, base_col);
    _show_value(_dry_wet[i], ring, kWhite);
    if (is_reel) {
        _show_value(_reel_size[i], ring, base_col);
        _show_value(_reel_pos[i], ring, kCyan);
        _show_value(_reel_env[i], ring, kMint);
    }
    else if (is_smear) {
        _show_value(_size[i], ring, base_col);
        _show_value(_blur[i], ring, kCyan);
        _show_value(_smear_damp[i], ring, kHallBlue);
        _show_value(_supcom[i], ring, kMint);
    }
    else {
        _show_value(_size[i], ring, base_col);
        _show_value(_blur[i], ring, kCyan);
        _show_value(_line2_ratio[i], ring, head2_col);
        _show_value(_supcom[i], ring, kMint);
    }
    _show_value(_pitch[i], ring, kWhite);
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
