#include "app.h"

#include "common.h"
#include "hw/hardware.h"
#include "hw/cosmos.sdram.h"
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

    Hardware      _hw;
    CosmosCore    _core;
    Settings      _settings;
    CosmosStorage _storage;
    CosmosUI      _ui;
};

} // namespace spotykach

using namespace spotykach;

static AppImpl impl;

static int8_t leds_update_counter = 0;
static void T5Callback(void*)
{
    if (++leds_update_counter >= 4) {
        leds_update_counter = 0;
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

void AppImpl::Init()
{
#ifdef __ARM_ARCH
    // Enable FPU Flush-to-Zero (FZ) and Default-NaN (DN) to eliminate denormal stalls in decaying tails
    __set_FPSCR(__get_FPSCR() | (1u << 24) | (1u << 25));
#endif
    _hw.Init(kSampleRate, kAudioBlockSize);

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

    Log::StartLog(false);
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
        _ui.process_midi();
        _ui.process();
        _storage.process();
    }
}

void AppImpl::ProcessAudio(AudioHandle::InputBuffer in,
                           AudioHandle::OutputBuffer out,
                           size_t size)
{
    _hw.ProcessAnalogControls();
    _ui.read_cv();
    _core.process(in, out, size);
}

void Application::Init() { impl.Init(); }
void Application::Loop() { impl.Loop(); }
