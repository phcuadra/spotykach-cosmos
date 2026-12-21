#include "app.h"

#include <cstring>
#include "common.h"
#include "hw/hardware.h"
#include "hw/cosmos.sdram.h"
#include "hw/diag.h"
#include "memory/settings.h"
#include "memory/cosmos.storage.h"
#include "cosmos/cosmos_core.h"
#include "ui/cosmos.ui.h"

using namespace daisy;
using namespace infrasonic;

namespace spotykach {

class AppImpl {
public:
    AppImpl():
    _ui { _hw, _core, _settings, _storage }
    {}
    ~AppImpl() = default;

    void Init();
    void Loop();

    CosmosCore& core() { return _core; }
    CosmosUI& ui() { return _ui; }

    void ProcessAudio(AudioHandle::InputBuffer in,
                      AudioHandle::OutputBuffer out,
                      size_t size);

private:
    NOCOPY(AppImpl)

    static constexpr uint32_t kBootMuteSamples = 2304; // 48 ms @ 48 kHz (lets codec HPF & switches settle)
    static constexpr uint32_t kBootFadeSamples = 1152; // 24 ms smoothstep fade-in
    static constexpr uint32_t kBootFadeEnd     = kBootMuteSamples + kBootFadeSamples;

    Hardware      _hw;
    CosmosCore    _core;
    Settings      _settings;
    CosmosStorage _storage;
    CosmosUI      _ui;
    uint32_t      _boot_samples { 0 };
};

} // namespace spotykach

using namespace spotykach;

static AppImpl impl;

static int8_t leds_update_counter = 0;
static void T5Callback(void*)
{
    if (++leds_update_counter >= 4) {
        leds_update_counter = 0;
        diag::tick_tim5();
        impl.ui().render_leds();
    }
}

static TimerHandle tim5_handle;
static void StartT5Callback(TimerHandle::PeriodElapsedCallback cb, uint32_t call_freq_hz)
{
    TimerHandle::Config timcfg;
    timcfg.periph     = TimerHandle::Config::Peripheral::TIM_5;
    timcfg.dir        = TimerHandle::Config::CounterDir::UP;
    timcfg.period     = System::GetPClk2Freq() / call_freq_hz;
    timcfg.enable_irq = true;
    tim5_handle.Init(timcfg);
    tim5_handle.SetCallback(cb);
    tim5_handle.Start();
}

// Output Deck A & Deck B chaotic drift envelopes on Spotykach's 2 DAC CV outputs!
static void DACCallback(uint16_t** out, size_t size)
{
    const float da = impl.core().deck(DeckRef::A).drift_visual();
    const float db = (impl.core().coupling() == CosmosCore::CouplingMode::Palimpsest)
                         ? impl.core().palimpsest_vca()
                         : impl.core().deck(DeckRef::B).drift_visual();
    const uint16_t a = __USAT(static_cast<int32_t>(da * 4095.0f), 12);
    const uint16_t b = __USAT(static_cast<int32_t>(db * 4095.0f), 12);
    for (size_t i = 0; i < size; ++i) {
        out[0][i] = a;
        out[1][i] = b;
    }
}

static void AudioCallback(AudioHandle::InputBuffer in,
                          AudioHandle::OutputBuffer out,
                          size_t size)
{
    impl.ProcessAudio(in, out, size);
}

#ifdef __ARM_ARCH
extern "C" {
    extern uint32_t _sdtcmram_bss;
    extern uint32_t _edtcmram_bss;
}
#endif

void AppImpl::Init()
{
#ifdef __ARM_ARCH
    // Zero .dtcmram_bss (marked NOLOAD in alt_sram.lds and not cleared by libDaisy startup)
    // so power-on STM32H7 D0TCM/D1TCM SRAM garbage (NaN/Inf) never leaks into DTCM scratch buffers.
    const size_t dtcm_bytes = reinterpret_cast<uintptr_t>(&_edtcmram_bss)
                            - reinterpret_cast<uintptr_t>(&_sdtcmram_bss);
    if (dtcm_bytes > 0) {
        std::memset(&_sdtcmram_bss, 0, dtcm_bytes);
    }

    // Enable FPU Flush-to-Zero (FZ) and Default-NaN (DN) in both FPSCR (Thread mode)
    // and FPU->FPDSCR (inherited automatically on Cortex-M7 exception entry into Audio ISR)
    __set_FPSCR(__get_FPSCR() | (1u << 24) | (1u << 25));
    FPU->FPDSCR |= (1u << 24) | (1u << 25);
    __DSB();
    __ISB();
#endif
    _hw.Init(kSampleRate, kAudioBlockSize);
    diag::init();

    auto& pool = CosmosSDRAM::pool();
    CosmosCore::Params cp{};
    cp.sample_rate = kSampleRate;
    for (size_t i = 0; i < kTotalLines; ++i) cp.line_bufs[i] = pool.line_buffer(i);
    cp.line_capacity = pool.line_capacity();
    for (size_t d = 0; d < kDecksCount; ++d) {
        cp.hall_bufs[d] = pool.hall_buffer(d);
        cp.smear_bufs[d] = pool.smear_buffer(d);
    }
    _core.init(cp);

    _ui.init();
    _storage.init(_core.deck(DeckRef::A), _core.deck(DeckRef::B));

#ifndef COSMOS_DIAG
    Log::StartLog(false);
#endif
    StartT5Callback(T5Callback, 250);
    _hw.StartDAC(DACCallback);

    auto& audio = _hw.seed.audio_handle;
    audio.SetSampleRate(SaiHandle::Config::SampleRate::SAI_48KHZ);
    audio.SetBlockSize(kAudioBlockSize);
    audio.Start(AudioCallback);

    _settings.init(_hw);
    _settings.read();
    _ui.calibrate(false);
}

void AppImpl::Loop()
{
    while (true) {
        if (_hw.GetBootButtonHeldTime() >= 3000) {
            System::ResetToBootloader(System::BootloaderMode::DAISY_INFINITE_TIMEOUT);
        }
#ifdef COSMOS_BENCH
        diag::poll_bench(_core);
#else
        _ui.process_midi();
        _ui.process();
        _storage.process();
        diag::poll(_core);
#endif
    }
}

void AppImpl::ProcessAudio(AudioHandle::InputBuffer in,
                           AudioHandle::OutputBuffer out,
                           size_t size)
{
#ifdef COSMOS_DIAG
    if (diag::should_yield_audio()) {
        for (size_t i = 0; i < size; ++i) {
            out[0][i] = 0.0f;
            out[1][i] = 0.0f;
        }
        return;
    }
#ifdef COSMOS_BENCH
    static float bench_in_l[kAudioBlockSize];
    static float bench_in_r[kAudioBlockSize];
    const size_t n = size <= kAudioBlockSize ? size : kAudioBlockSize;
    diag::bench_fill_input(bench_in_l, bench_in_r, n);
    const float* bench_ptrs[2] = { bench_in_l, bench_in_r };
#endif
    const uint32_t t0 = diag::now_cycles();
    diag::reset_block_stage_acc();
    diag::set_stage(1);
    _hw.ProcessAnalogControls();
#ifndef COSMOS_BENCH
    _ui.read_cv();
#endif
    const uint32_t t1 = diag::now_cycles();
    diag::set_stage(2);
#ifdef COSMOS_BENCH
    _core.process(bench_ptrs, out, n);
#else
    _core.process(in, out, size);
#endif
    const uint32_t t2 = diag::now_cycles();
    diag::set_stage(0);
#ifdef COSMOS_BENCH
    // Keep physical audio outputs silent during automated worst-case stress benchmark (ear-safe!)
    for (size_t i = 0; i < size; ++i) {
        out[0][i] = 0.0f;
        out[1][i] = 0.0f;
    }
#endif
    diag::BlockProfile p {};
    p.tot_cyc  = t2 - t0;
    p.ctrl_cyc = t1 - t0;
    p.cos_cyc  = diag::g_cur_cos_cyc;
    p.reel_cyc = diag::g_cur_reel_cyc;
    p.sm_a_cyc = diag::g_cur_sm_a_cyc;
    p.sm_b_cyc = diag::g_cur_sm_b_cyc;
    p.er_a_cyc = diag::g_cur_er_a_cyc;
    p.er_b_cyc = diag::g_cur_er_b_cyc;
    p.out_cyc  = diag::g_cur_out_cyc;
    diag::record_audio_block(p);
#else
    _hw.ProcessAnalogControls();
    _ui.read_cv();
    _core.process(in, out, size);
#endif
    if (_boot_samples < kBootFadeEnd) {
        static constexpr float kInvBootFade = 1.0f / static_cast<float>(kBootFadeSamples);
        for (size_t i = 0; i < size; ++i) {
            float g = 1.0f;
            if (_boot_samples < kBootMuteSamples) {
                g = 0.0f;
            }
            else if (_boot_samples < kBootFadeEnd) {
                const float t = static_cast<float>(_boot_samples - kBootMuteSamples) * kInvBootFade;
                g = t * t * (3.0f - 2.0f * t);
            }
            out[0][i] *= g;
            out[1][i] *= g;
            if (_boot_samples < kBootFadeEnd) ++_boot_samples;
        }
    }
}

void Application::Init() { impl.Init(); }
void Application::Loop() { impl.Loop(); }
