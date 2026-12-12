#include "diag.h"

#if defined(COSMOS_DIAG) && defined(__ARM_ARCH)

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <daisy.h>
#include "cosmos/cosmos_core.h"
#include "cosmos/fast_math.h"

using namespace daisy;

namespace {

// Stored at 0x38800800 (2 KB into 4 KB BACKUP_SRAM) so libDaisy's daisy::boot_info at 0x38800000 is untouched.
static constexpr uint32_t kCrashMagic = 0xC050F00Du;
static constexpr uintptr_t kCrashRecordAddr = 0x38800800u;

struct CrashRecord {
    uint32_t magic;
    uint32_t fault_type; // 1=Hard, 2=MemManage, 3=Bus, 4=Usage
    uint32_t r0, r1, r2, r3, r12, lr, pc, psr;
    uint32_t cfsr, hfsr, dfsr, afsr, mmfar, bfar;
    uint32_t stage;
    uint32_t last_tot_cyc;
};

static inline volatile CrashRecord* crash_record()
{
    return reinterpret_cast<volatile CrashRecord*>(kCrashRecordAddr);
}

static UsbHandle s_usb;
static bool      s_usb_inited = false;
static bool      s_has_saved_crash = false;
static CrashRecord s_saved_crash {};

static volatile uint32_t s_stage = 0;

// Per-250ms-window audio telemetry accumulated in Audio ISR, snapshotted & printed in main()
static volatile uint32_t s_blk_count = 0;
static volatile uint32_t s_min_tot   = 0xFFFFFFFFu;
static volatile uint32_t s_max_tot   = 0;
static volatile uint64_t s_sum_tot   = 0;
static volatile uint64_t s_sum_ctrl  = 0;
static volatile uint64_t s_sum_cos   = 0;
static volatile uint64_t s_sum_reel  = 0;
static volatile uint64_t s_sum_sm_a  = 0;
static volatile uint64_t s_sum_sm_b  = 0;
static volatile uint64_t s_sum_er_a  = 0;
static volatile uint64_t s_sum_er_b  = 0;
static volatile uint64_t s_sum_out   = 0;
static volatile uint32_t s_last_tot  = 0;
static volatile uint32_t s_overrun_cnt = 0;
static volatile uint32_t s_over100_cnt = 0;
static volatile uint32_t s_yield_cnt   = 0;

// Overload snapshot captured the instant any audio block crosses 820,000 cycles (~85.4% of 960k budget)
static constexpr uint32_t kOverloadCycThresh = 820000u;
static constexpr uint32_t kBudgetCycles      = 960000u; // 480 MHz * 96 / 48000 = 2.0 ms
#ifdef COSMOS_BENCH
// In automated benchmark mode, only yield if blocks approach 98% so true un-yielded peaks are measured cleanly
static constexpr uint32_t kYieldCycThresh    = 940000u;
#else
static constexpr uint32_t kYieldCycThresh    = kOverloadCycThresh;
#endif
static volatile uint32_t s_high_streak = 0;
static volatile uint32_t s_yield_phase = 0;
static volatile bool     s_ov_pending  = false;
static spotykach::diag::BlockProfile s_ov_snap {};
static spotykach::diag::BlockProfile s_max_snap {};

static volatile uint32_t s_tim5_ticks  = 0;
static uint32_t          s_main_loops  = 0;
static uint32_t          s_last_report_ms = 0;
static uint32_t          s_last_crash_print_ms = 0;

// Tiny non-blocking ring buffer of text events from UI/main
static constexpr size_t kEvtSlots = 8;
static constexpr size_t kEvtLen   = 96;
static char   s_evt_buf[kEvtSlots][kEvtLen];
static size_t s_evt_head = 0;
static size_t s_evt_tail = 0;

static void usb_write_nonblock(const char* s, const size_t len)
{
    if (!s_usb_inited || len == 0) return;
    // Non-blocking: drops cleanly if no serial terminal is connected or host is busy
    (void)s_usb.TransmitExternal(reinterpret_cast<uint8_t*>(const_cast<char*>(s)), len);
}

static void usb_printf(const char* fmt, ...)
{
    char buf[220];
    va_list va;
    va_start(va, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, va);
    va_end(va);
    if (n > 0) {
        const size_t len = (static_cast<size_t>(n) < sizeof(buf)) ? static_cast<size_t>(n) : (sizeof(buf) - 1);
        usb_write_nonblock(buf, len);
    }
}

#ifndef COSMOS_BENCH
static const char* mode_tag(const spotykach::CosmosDeck::EngineMode m)
{
    switch (m) {
        case spotykach::CosmosDeck::EngineMode::Cosmos: return "Cos";
        case spotykach::CosmosDeck::EngineMode::Reel:   return "Rel";
        case spotykach::CosmosDeck::EngineMode::Smear:  return "Smr";
    }
    return "?";
}

static const char* grit_tag(const spotykach::CosmosDeck::GritMode m)
{
    switch (m) {
        case spotykach::CosmosDeck::GritMode::Strata:       return "Str";
        case spotykach::CosmosDeck::GritMode::SyncAge:      return "Syn";
        case spotykach::CosmosDeck::GritMode::PhantomBleed: return "PhB";
        case spotykach::CosmosDeck::GritMode::TapeDrive:    return "Drv";
    }
    return "?";
}

static const char* couple_tag(const spotykach::CosmosCore::CouplingMode c)
{
    switch (c) {
        case spotykach::CosmosCore::CouplingMode::Independent:  return "Ind";
        case spotykach::CosmosCore::CouplingMode::Coupled4Line: return "Cpl";
        case spotykach::CosmosCore::CouplingMode::Palimpsest:   return "Pal";
    }
    return "?";
}
#endif // !COSMOS_BENCH

static const char* fault_name(const uint32_t t)
{
    switch (t) {
        case 1: return "HardFault";
        case 2: return "MemManage";
        case 3: return "BusFault";
        case 4: return "UsageFault";
        default: return "Unknown";
    }
}

extern "C" void cosmos_diag_capture_fault(uint32_t* sp, uint32_t fault_type)
{
    volatile CrashRecord* cr = crash_record();
    cr->magic        = kCrashMagic;
    cr->fault_type   = fault_type;
    cr->r0           = sp[0];
    cr->r1           = sp[1];
    cr->r2           = sp[2];
    cr->r3           = sp[3];
    cr->r12          = sp[4];
    cr->lr           = sp[5];
    cr->pc           = sp[6];
    cr->psr          = sp[7];
    cr->cfsr         = SCB->CFSR;
    cr->hfsr         = SCB->HFSR;
    cr->dfsr         = SCB->DFSR;
    cr->afsr         = SCB->AFSR;
    cr->mmfar        = SCB->MMFAR;
    cr->bfar         = SCB->BFAR;
    cr->stage        = s_stage;
    cr->last_tot_cyc = s_last_tot;
    __DSB();
    // Cleanly reboot so USB serial prints the saved crash dump immediately on boot
    NVIC_SystemReset();
    while (1) {}
}

} // namespace

// Cortex-M7 fault trampolines: extract active MSP/PSP stack frame and jump to cosmos_diag_capture_fault
extern "C" __attribute__((naked, used)) void cosmos_diag_hardfault_handler(void)
{
    __asm volatile(
        "tst lr, #4                \n"
        "ite eq                    \n"
        "mrseq r0, msp             \n"
        "mrsne r0, psp             \n"
        "movs r1, #1               \n"
        "b cosmos_diag_capture_fault \n"
    );
}

extern "C" __attribute__((naked)) void MemManage_Handler(void)
{
    __asm volatile(
        "tst lr, #4                \n"
        "ite eq                    \n"
        "mrseq r0, msp             \n"
        "mrsne r0, psp             \n"
        "movs r1, #2               \n"
        "b cosmos_diag_capture_fault \n"
    );
}

extern "C" __attribute__((naked)) void BusFault_Handler(void)
{
    __asm volatile(
        "tst lr, #4                \n"
        "ite eq                    \n"
        "mrseq r0, msp             \n"
        "mrsne r0, psp             \n"
        "movs r1, #3               \n"
        "b cosmos_diag_capture_fault \n"
    );
}

extern "C" __attribute__((naked)) void UsageFault_Handler(void)
{
    __asm volatile(
        "tst lr, #4                \n"
        "ite eq                    \n"
        "mrseq r0, msp             \n"
        "mrsne r0, psp             \n"
        "movs r1, #4               \n"
        "b cosmos_diag_capture_fault \n"
    );
}

namespace spotykach {
namespace diag {

volatile uint32_t g_cur_cos_cyc  = 0;
volatile uint32_t g_cur_reel_cyc = 0;
volatile uint32_t g_cur_sm_a_cyc = 0;
volatile uint32_t g_cur_sm_b_cyc = 0;
volatile uint32_t g_cur_er_a_cyc = 0;
volatile uint32_t g_cur_er_b_cyc = 0;
volatile uint32_t g_cur_out_cyc  = 0;

void init()
{
    // Enable Cortex-M7 DWT hardware cycle counter (480 MHz, 1 cycle = 2.083 ns)
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->LAR = 0xC5ACCE55u;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

    // Patch RAM vector table slot 3 (HardFault) directly so even escalated HardFaults log to BACKUP_SRAM
    volatile uint32_t* vtor = reinterpret_cast<volatile uint32_t*>(SCB->VTOR);
    vtor[3] = reinterpret_cast<uint32_t>(&cosmos_diag_hardfault_handler) | 1u;
    SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(SCB->VTOR), 32);
    __DSB();
    __ISB();

    // Enable dedicated MemManage, BusFault, UsageFault handlers
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk | SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk;

    // Check if a previous boot recorded a Cortex-M7 fault in BACKUP_SRAM
    volatile CrashRecord* cr = crash_record();
    if (cr->magic == kCrashMagic) {
        s_has_saved_crash = true;
        s_saved_crash.magic        = cr->magic;
        s_saved_crash.fault_type   = cr->fault_type;
        s_saved_crash.r0           = cr->r0;
        s_saved_crash.r1           = cr->r1;
        s_saved_crash.r2           = cr->r2;
        s_saved_crash.r3           = cr->r3;
        s_saved_crash.r12          = cr->r12;
        s_saved_crash.lr           = cr->lr;
        s_saved_crash.pc           = cr->pc;
        s_saved_crash.psr          = cr->psr;
        s_saved_crash.cfsr         = cr->cfsr;
        s_saved_crash.hfsr         = cr->hfsr;
        s_saved_crash.dfsr         = cr->dfsr;
        s_saved_crash.afsr         = cr->afsr;
        s_saved_crash.mmfar        = cr->mmfar;
        s_saved_crash.bfar         = cr->bfar;
        s_saved_crash.stage        = cr->stage;
        s_saved_crash.last_tot_cyc = cr->last_tot_cyc;
        cr->magic = 0; // Clear so we don't report stale faults across clean boots
        __DSB();
    }

    // Initialize rear USB-C port as non-blocking USB CDC Serial console
    s_usb.Init(UsbHandle::FS_EXTERNAL);
    s_usb_inited = true;
    s_last_report_ms = System::GetNow();
    s_last_crash_print_ms = s_last_report_ms;

#ifdef COSMOS_BENCH
    usb_printf("\r\n=== Spotykach Cosmos BENCH-v8 15s Stress Suite (480MHz, budget=960k cyc / 2.0ms) ===\r\n");
#else
    usb_printf("\r\n=== Spotykach Cosmos DIAG-v8 BlockBatchCosmos (480MHz, budget=960k cyc / 2.0ms) ===\r\n");
#endif
}

uint32_t now_cycles()
{
    return DWT->CYCCNT;
}

void set_stage(const uint32_t stage_id)
{
    s_stage = stage_id;
}

void reset_block_stage_acc()
{
    g_cur_cos_cyc  = 0;
    g_cur_reel_cyc = 0;
    g_cur_sm_a_cyc = 0;
    g_cur_sm_b_cyc = 0;
    g_cur_er_a_cyc = 0;
    g_cur_er_b_cyc = 0;
    g_cur_out_cyc  = 0;
}

void add_erode_cycles(const uint8_t deck_idx, const uint32_t cyc)
{
    if (deck_idx == 0) g_cur_er_a_cyc += cyc;
    else               g_cur_er_b_cyc += cyc;
}

bool should_yield_audio()
{
    // If CPU exceeded kYieldCycThresh for 2+ consecutive blocks, yield 1 of every 4 blocks
    // so USB CDC + main() never lock up and immediately print the exact cycle breakdown.
    if (s_high_streak >= 2u) {
        if ((++s_yield_phase & 3u) == 0u) {
            ++s_yield_cnt;
            return true;
        }
    }
    return false;
}

void record_audio_block(const BlockProfile& p)
{
    s_last_tot = p.tot_cyc;
    ++s_blk_count;
    if (p.tot_cyc < s_min_tot) s_min_tot = p.tot_cyc;
    if (p.tot_cyc > s_max_tot) {
        s_max_tot  = p.tot_cyc;
        s_max_snap = p;
    }
    s_sum_tot  += p.tot_cyc;
    s_sum_ctrl += p.ctrl_cyc;
    s_sum_cos  += p.cos_cyc;
    s_sum_reel += p.reel_cyc;
    s_sum_sm_a += p.sm_a_cyc;
    s_sum_sm_b += p.sm_b_cyc;
    s_sum_er_a += p.er_a_cyc;
    s_sum_er_b += p.er_b_cyc;
    s_sum_out  += p.out_cyc;

    if (p.tot_cyc >= kOverloadCycThresh) {
        ++s_overrun_cnt;
        if (!s_ov_pending) {
            s_ov_snap = p;
            s_ov_pending = true;
        }
    }
    if (p.tot_cyc >= kBudgetCycles) {
        ++s_over100_cnt;
    }
    if (p.tot_cyc >= kYieldCycThresh) {
        ++s_high_streak;
    }
    else {
        s_high_streak = 0;
    }
}

void tick_tim5()
{
    ++s_tim5_ticks;
}

void log_event(const char* fmt, ...)
{
    const size_t next = (s_evt_head + 1u) % kEvtSlots;
    if (next == s_evt_tail) return; // Drop if queue full
    va_list va;
    va_start(va, fmt);
    vsnprintf(s_evt_buf[s_evt_head], kEvtLen, fmt, va);
    va_end(va);
    s_evt_head = next;
}

#ifndef COSMOS_BENCH

void poll_bench(CosmosCore&) {}
void bench_fill_input(float*, float*, const size_t) {}

void poll(const CosmosCore& core)
{
    ++s_main_loops;

    // Drain any queued UI events immediately
    while (s_evt_tail != s_evt_head) {
        usb_printf("[v8 EVT] %s\r\n", s_evt_buf[s_evt_tail]);
        s_evt_tail = (s_evt_tail + 1u) % kEvtSlots;
    }

    const uint32_t now = System::GetNow();

    // Repeat any saved crash report every 3 seconds for 30 seconds so you catch it after opening terminal
    if (s_has_saved_crash && (now - s_last_crash_print_ms) >= 3000u) {
        s_last_crash_print_ms = now;
        usb_printf("!!! [v8] PREV CRASH: %s PC=0x%08lX LR=0x%08lX CFSR=0x%08lX HFSR=0x%08lX BFAR=0x%08lX MMFAR=0x%08lX stg=%lu lastCyc=%lu\r\n",
                   fault_name(s_saved_crash.fault_type),
                   static_cast<unsigned long>(s_saved_crash.pc),
                   static_cast<unsigned long>(s_saved_crash.lr),
                   static_cast<unsigned long>(s_saved_crash.cfsr),
                   static_cast<unsigned long>(s_saved_crash.hfsr),
                   static_cast<unsigned long>(s_saved_crash.bfar),
                   static_cast<unsigned long>(s_saved_crash.mmfar),
                   static_cast<unsigned long>(s_saved_crash.stage),
                   static_cast<unsigned long>(s_saved_crash.last_tot_cyc));
        if (now > 30000u) s_has_saved_crash = false;
    }

    // Immediate overload print
    if (s_ov_pending) {
        __disable_irq();
        const BlockProfile ov = s_ov_snap;
        s_ov_pending = false;
        __enable_irq();
        const uint32_t pct10 = static_cast<uint32_t>((static_cast<uint64_t>(ov.tot_cyc) * 1000ull) / kBudgetCycles);
        usb_printf("!!! [v8] OVERLOAD %lu.%lu%% (%luk cyc) | ctl=%luk p1=%luk smA=%luk(er=%luk) smB=%luk(er=%luk) out=%luk\r\n",
                   static_cast<unsigned long>(pct10 / 10u),
                   static_cast<unsigned long>(pct10 % 10u),
                   static_cast<unsigned long>(ov.tot_cyc / 1000u),
                   static_cast<unsigned long>(ov.ctrl_cyc / 1000u),
                   static_cast<unsigned long>(ov.cos_cyc / 1000u),
                   static_cast<unsigned long>(ov.sm_a_cyc / 1000u),
                   static_cast<unsigned long>(ov.er_a_cyc / 1000u),
                   static_cast<unsigned long>(ov.sm_b_cyc / 1000u),
                   static_cast<unsigned long>(ov.er_b_cyc / 1000u),
                   static_cast<unsigned long>(ov.out_cyc / 1000u));
    }

    // Periodic 250 ms telemetry line
    const uint32_t elapsed = now - s_last_report_ms;
    if (elapsed < 250u) return;
    s_last_report_ms = now;

    __disable_irq();
    const uint32_t blks    = s_blk_count;
    const uint32_t max_tot = s_max_tot;
    const uint64_t sum_tot = s_sum_tot;
    const uint64_t sum_ctl = s_sum_ctrl;
    const uint64_t sum_cos = s_sum_cos;
    const uint64_t sum_sma = s_sum_sm_a;
    const uint64_t sum_smb = s_sum_sm_b;
    const uint64_t sum_era = s_sum_er_a;
    const uint64_t sum_erb = s_sum_er_b;
    const uint64_t sum_out = s_sum_out;
    const uint32_t ov_cnt  = s_overrun_cnt;
    const uint32_t yld_cnt = s_yield_cnt;
    const uint32_t led_cnt = s_tim5_ticks;
    s_blk_count   = 0;
    s_min_tot     = 0xFFFFFFFFu;
    s_max_tot     = 0;
    s_sum_tot     = 0;
    s_sum_ctrl    = 0;
    s_sum_cos     = 0;
    s_sum_reel    = 0;
    s_sum_sm_a    = 0;
    s_sum_sm_b    = 0;
    s_sum_er_a    = 0;
    s_sum_er_b    = 0;
    s_sum_out     = 0;
    s_overrun_cnt = 0;
    s_over100_cnt = 0;
    s_yield_cnt   = 0;
    s_tim5_ticks  = 0;
    __enable_irq();

    const uint32_t main_hz = (s_main_loops * 1000u) / (elapsed ? elapsed : 1u);
    const uint32_t led_hz  = (led_cnt * 1000u) / (elapsed ? elapsed : 1u);
    s_main_loops = 0;

    if (blks == 0u) {
        usb_printf("[v8 t=%lu.%lus] NO AUDIO BLOCKS! main=%luHz led=%luHz\r\n",
                   static_cast<unsigned long>(now / 1000u),
                   static_cast<unsigned long>((now % 1000u) / 100u),
                   static_cast<unsigned long>(main_hz),
                   static_cast<unsigned long>(led_hz));
        return;
    }

    const uint32_t avg_tot = static_cast<uint32_t>(sum_tot / blks);
    const uint32_t avg_pct = static_cast<uint32_t>((static_cast<uint64_t>(avg_tot) * 1000ull) / kBudgetCycles);
    const uint32_t max_pct = static_cast<uint32_t>((static_cast<uint64_t>(max_tot) * 1000ull) / kBudgetCycles);

    const auto& da = core.deck(DeckRef::A);
    const auto& db = core.deck(DeckRef::B);

    usb_printf("[v8 t=%lu.%lus] CPU=%lu.%lu%%(max %lu.%lu%%) | ctl=%luk p1=%luk smA=%luk(er=%luk) smB=%luk(er=%luk) out=%luk | A:%s[G:%d %s] B:%s[G:%d %s] %s | m=%luHz ov=%lu y=%lu\r\n",
               static_cast<unsigned long>(now / 1000u),
               static_cast<unsigned long>((now % 1000u) / 100u),
               static_cast<unsigned long>(avg_pct / 10u), static_cast<unsigned long>(avg_pct % 10u),
               static_cast<unsigned long>(max_pct / 10u), static_cast<unsigned long>(max_pct % 10u),
               static_cast<unsigned long>((sum_ctl / blks) / 1000u),
               static_cast<unsigned long>((sum_cos / blks) / 1000u),
               static_cast<unsigned long>((sum_sma / blks) / 1000u),
               static_cast<unsigned long>((sum_era / blks) / 1000u),
               static_cast<unsigned long>((sum_smb / blks) / 1000u),
               static_cast<unsigned long>((sum_erb / blks) / 1000u),
               static_cast<unsigned long>((sum_out / blks) / 1000u),
               mode_tag(da.engine_mode()), da.is_grit_on() ? 1 : 0, grit_tag(da.grit_mode()),
               mode_tag(db.engine_mode()), db.is_grit_on() ? 1 : 0, grit_tag(db.grit_mode()),
               couple_tag(core.coupling()),
               static_cast<unsigned long>(main_hz),
               static_cast<unsigned long>(ov_cnt),
               static_cast<unsigned long>(yld_cnt));
}

#else // COSMOS_BENCH

void poll(const CosmosCore&) {}

namespace {

static constexpr size_t   kNumBenchScenarios = 10;
static constexpr uint32_t kScenarioMs        = 1500u;

struct BenchResult {
    const char* name;
    uint16_t avg_pct10;
    uint16_t max_pct10;
    uint16_t pk_p1_k;
    uint16_t pk_sma_k;
    uint16_t pk_era_k;
    uint16_t pk_smb_k;
    uint16_t pk_erb_k;
    uint16_t pk_out_k;
    uint16_t ov85;
    uint16_t ov100;
    uint16_t yields;
};

static const char* const kBenchNames[kNumBenchScenarios] = {
    "S1  DualSmr 1x+Grit+Hall",
    "S2  DualSmr 2xRev+PhB+Hl",
    "S3  DualSmr Rev+SizeSpam",
    "S4  DualSmr FluxCycle   ",
    "S5  DualCos 2xRev+Cpl+Hl",
    "S6  DualCos Pal+PhB+G100",
    "S7  DualRel 2xRev+Grit  ",
    "S8  Hyb CosA+SmrB Cpl   ",
    "S9  DualMeltIn Cos->Smr ",
    "S10 Rapid3Way Both G100 "
};

enum class BenchState : uint8_t {
    BootWait = 0,
    BloomWarmup,
    Running,
    PrintingTable,
    RepeatWait
};

static BenchState  s_bench_state    = BenchState::BootWait;
static uint32_t    s_bench_t0       = 0;
static uint32_t    s_phase_t0       = 0;
static size_t      s_scen_idx       = 0;
static bool        s_scen_armed     = false;
static bool        s_scen_cleared   = false;
static uint32_t    s_last_act_a_ms  = 0;
static uint32_t    s_last_act_b_ms  = 0;
static uint32_t    s_act_step_a     = 0;
static uint32_t    s_act_step_b     = 0;
static uint8_t     s_print_line     = 0;
static uint32_t    s_last_print_ms  = 0;
static BenchResult s_results[kNumBenchScenarios] {};

// Audio-thread synthetic harmonic input generator (zero libm calls)
static float          s_osc_p0 = 0.0f;
static float          s_osc_p1 = 0.0f;
static float          s_osc_p2 = 0.0f;
static volatile float s_bench_in_amp = 0.18f;

static void reset_telemetry_window()
{
    __disable_irq();
    s_blk_count   = 0;
    s_min_tot     = 0xFFFFFFFFu;
    s_max_tot     = 0;
    s_max_snap    = BlockProfile {};
    s_sum_tot     = 0;
    s_sum_ctrl    = 0;
    s_sum_cos     = 0;
    s_sum_reel    = 0;
    s_sum_sm_a    = 0;
    s_sum_sm_b    = 0;
    s_sum_er_a    = 0;
    s_sum_er_b    = 0;
    s_sum_out     = 0;
    s_overrun_cnt = 0;
    s_over100_cnt = 0;
    s_yield_cnt   = 0;
    s_ov_pending  = false;
    s_high_streak = 0;
    __enable_irq();
}

static void seed_deck_for_bench(CosmosDeck& d, const bool is_b)
{
    // Lock SDRAM cleanly via the same safe handshake used by CosmosStorage WAV load
    d.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
    d.set_load_muting(true);
    const uint32_t t_wait = System::GetNow();
    while (!d.is_output_silent() && (System::GetNow() - t_wait) < 35u) {}
    d.set_loading(true);

    // Fill 2.0 s (96,000 stereo frames) with a rich 4-note stereo chord so Cosmos, Reel, and Smear
    // all operate on realistic non-zero audio (enabling bloom taps, crackle gates, SupCom & Hall tails)
    static constexpr size_t kSeedFrames = 96000u;
    StereoFrame* raw = d.line(0).raw();
    const float f0 = (is_b ? 146.83f : 110.00f) / kSampleRate;
    const float f1 = (is_b ? 220.00f : 164.81f) / kSampleRate;
    const float f2 = (is_b ? 293.66f : 220.00f) / kSampleRate;
    const float f3 = (is_b ? 369.99f : 261.63f) / kSampleRate;
    float p0 = 0.0f, p1 = 0.0f, p2 = 0.0f, p3 = 0.0f;
    for (size_t i = 0; i < kSeedFrames; ++i) {
        const float s0 = fast_sin_turns(p0);
        const float s1 = fast_sin_turns(p1);
        const float s2 = fast_sin_turns(p2);
        const float s3 = fast_sin_turns(p3);
        raw[i].l = 0.16f * (s0 + 0.7f * s1 + 0.5f * s2);
        raw[i].r = 0.16f * (s0 + 0.6f * s2 + 0.5f * s3);
        p0 += f0; if (p0 >= 1.0f) p0 -= 1.0f;
        p1 += f1; if (p1 >= 1.0f) p1 -= 1.0f;
        p2 += f2; if (p2 >= 1.0f) p2 -= 1.0f;
        p3 += f3; if (p3 >= 1.0f) p3 -= 1.0f;
    }
    // Copies coprime Line 2, syncs Reel, injects Hann-windowed burst into Smear tank, releases SDRAM lock
    d.finalize_loaded_wav(kSeedFrames, false);

    // Pre-configure all 3 Flux modes so switching Flux in S4 runs non-zero DSP in every mode
    d.set_flux_mode(CosmosDeck::FluxMode::Filter);
    d.set_flux_param1(0.42f);
    d.set_flux_param2(0.55f);
    d.set_flux_mix(0.85f);

    d.set_flux_mode(CosmosDeck::FluxMode::BbdChorus);
    d.set_flux_param1(0.55f);
    d.set_flux_param2(0.75f);
    d.set_flux_mix(0.75f);

    d.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
    d.set_flux_param1(0.80f);
    d.set_flux_param2(0.45f);
    d.set_flux_mix(0.65f);
    d.set_flux_on(true);

    // Worst-case active deck defaults
    d.set_length_scale(CosmosDeck::LengthScale::Medium);
    d.set_size_norm(0.55f);
    d.set_blur_norm(0.85f);
    d.set_feedback_norm(0.94f);
    d.set_dry_wet_norm(0.70f);
    d.set_pitch_norm(0.50f);
    d.set_voct_mult(1.0f);
    d.set_line2_interval_norm(1.0f);
    d.set_smear_damping_norm(0.65f);
    d.set_supcom_norm(0.80f);
    d.set_drift_rate_norm(0.70f);
    d.set_drift_depth_norm(1.00f); // Glow 100%
    d.set_grit_mode(CosmosDeck::GritMode::Strata);
    d.set_grit_rate(0.75f);
    d.set_grit_patch(0.60f);
    d.set_grit_wear(0.65f);
    d.set_grit_on(true);
    d.set_record(true);
    d.set_mute(false);
    d.set_reverse(false);
}

static void configure_scenario(CosmosCore& core, const size_t idx)
{
    auto& da = core.deck(DeckRef::A);
    auto& db = core.deck(DeckRef::B);

    core.set_crossfade(0.50f);
    core.set_crossfade_mod(0.0f);
    core.set_freeze(false);

    // Common worst-case baseline for both decks before scenario overrides
    for (int i = 0; i < 2; ++i) {
        auto& d = (i == 0) ? da : db;
        d.set_mute(false);
        d.set_record(true);
        d.set_blur_norm(0.85f);
        d.set_feedback_norm(0.94f);
        d.set_dry_wet_norm(0.70f);
        d.set_supcom_norm(0.80f);
        d.set_drift_rate_norm(0.70f);
        d.set_drift_depth_norm(1.00f); // Glow 100%
        d.set_grit_on(true);
        d.set_grit_mode(CosmosDeck::GritMode::Strata);
        d.set_flux_mode(CosmosDeck::FluxMode::GiantHall);
        d.set_flux_on(true);
        d.set_length_scale(CosmosDeck::LengthScale::Medium);
        d.set_size_norm(0.55f);
        d.set_reverse(false);
        d.set_pitch_norm(1.0f); // 2.0x varispeed worst-case unless overridden
    }

    switch (idx) {
        case 0: // S1: Dual Smear 1x + Grit Strata + GiantHall + Glow 100% + Palimpsest
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            da.set_pitch_norm(0.50f);
            db.set_pitch_norm(0.50f);
            break;

        case 1: // S2: Dual Smear 2x Reverse + A:Strata B:PhantomBleed + GiantHall + Glow 100%
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            da.set_reverse(true);
            db.set_reverse(true);
            db.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
            break;

        case 2: // S3: Dual Smear Reverse + Size/Scale spam every 180 ms
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            db.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
            break;

        case 3: // S4: Dual Smear Flux cycle (GiantHall -> Filter -> BbdChorus every 250 ms)
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            da.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            da.set_reverse(true);
            db.set_reverse(true);
            break;

        case 4: // S5: Dual Cosmos 2x Reverse + Coupled4Line + Strata Grit + GiantHall + Glow 100%
            core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
            da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            da.set_reverse(true);
            db.set_reverse(true);
            break;

        case 5: // S6: Dual Cosmos 2x + Palimpsest + PhantomBleed + GiantHall + Glow 100%
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            da.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
            db.set_grit_mode(CosmosDeck::GritMode::PhantomBleed);
            break;

        case 6: // S7: Dual Reel 2x Reverse + Playing + Recording + Grit + GiantHall + Glow 100%
            core.set_coupling(CosmosCore::CouplingMode::Independent);
            da.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Reel, true);
            da.set_reverse(true);
            db.set_reverse(true);
            da.set_reel_playing(true, true);
            db.set_reel_playing(true, true);
            da.set_reel_recording(true, true);
            db.set_reel_recording(true, true);
            break;

        case 7: // S8: Hybrid Deck A Cosmos 2x + Deck B Smear 2x + Coupled4Line + Dual Grit + Hall + Glow 100%
            core.set_coupling(CosmosCore::CouplingMode::Coupled4Line);
            da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            break;

        case 8: // S9: Dual Melt-In Cosmos -> Smear (2x, Glow 100%, Dual Grit, GiantHall)
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            break;

        case 9: // S10: Rapid 3-way mode cycling (Cosmos -> Reel -> Smear) on BOTH decks @ 60ms / 75ms
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, true);
            break;
    }
}

static void step_dynamic_scenario(CosmosCore& core, const size_t idx, const uint32_t elapsed_ms)
{
    auto& da = core.deck(DeckRef::A);
    auto& db = core.deck(DeckRef::B);

    if (idx == 2) {
        // S3: Toggle Reverse & cycle Scale/Size every 180 ms on both decks
        if (elapsed_ms - s_last_act_a_ms >= 180u) {
            s_last_act_a_ms = elapsed_ms;
            ++s_act_step_a;
            const auto sc = static_cast<CosmosDeck::LengthScale>(s_act_step_a % 3u);
            const float sz = (s_act_step_a & 1u) ? 0.80f : 0.20f;
            da.toggle_reverse();
            db.toggle_reverse();
            da.set_length_scale(sc);
            db.set_length_scale(sc);
            da.set_size_norm(sz);
            db.set_size_norm(sz);
        }
    }
    else if (idx == 3) {
        // S4: Cycle Flux (GiantHall -> Filter -> BbdChorus) every 250 ms while GiantHall tail decays
        if (elapsed_ms - s_last_act_a_ms >= 250u) {
            s_last_act_a_ms = elapsed_ms;
            ++s_act_step_a;
            const auto fm = static_cast<CosmosDeck::FluxMode>(s_act_step_a % 3u);
            da.set_flux_mode(fm);
            db.set_flux_mode(fm);
        }
    }
    else if (idx == 8) {
        // S9: Trigger two full 750 ms Dual Melt-In cascades (Cos -> Smr at 120 ms and 900 ms)
        if (s_act_step_a == 0u && elapsed_ms >= 120u) {
            s_act_step_a = 1u;
            da.set_engine_mode(CosmosDeck::EngineMode::Smear, false);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, false);
        }
        else if (s_act_step_a == 1u && elapsed_ms >= 840u) {
            s_act_step_a = 2u;
            da.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
            db.set_engine_mode(CosmosDeck::EngineMode::Cosmos, true);
        }
        else if (s_act_step_a == 2u && elapsed_ms >= 900u) {
            s_act_step_a = 3u;
            da.set_engine_mode(CosmosDeck::EngineMode::Smear, false);
            db.set_engine_mode(CosmosDeck::EngineMode::Smear, false);
        }
    }
    else if (idx == 9) {
        // S10: Rapid asynchronous 3-way cycling on both decks (60 ms on A, 75 ms on B)
        static constexpr CosmosDeck::EngineMode kCycle[3] = {
            CosmosDeck::EngineMode::Cosmos,
            CosmosDeck::EngineMode::Reel,
            CosmosDeck::EngineMode::Smear
        };
        if (elapsed_ms - s_last_act_a_ms >= 60u) {
            s_last_act_a_ms = elapsed_ms;
            ++s_act_step_a;
            const auto m = kCycle[s_act_step_a % 3u];
            da.set_engine_mode(m, false);
            if (m != CosmosDeck::EngineMode::Reel) da.set_record(true);
        }
        if (elapsed_ms - s_last_act_b_ms >= 75u) {
            s_last_act_b_ms = elapsed_ms;
            ++s_act_step_b;
            const auto m = kCycle[s_act_step_b % 3u];
            db.set_engine_mode(m, false);
            if (m != CosmosDeck::EngineMode::Reel) db.set_record(true);
        }
    }
}

static const char* bench_verdict(const BenchResult& r)
{
    if (r.max_pct10 >= 1000u || r.yields > 0u) return "FAIL";
    if (r.max_pct10 >= 850u)                   return "WARN";
    return "PASS";
}

static void print_result_row(const BenchResult& r)
{
    usb_printf("%s | avg=%2u.%u%% max=%3u.%u%% | pk:p1=%3uk A=%3uk(%2u) B=%3uk(%2u) out=%3uk | ov=%u/%u %s\r\n",
               r.name,
               static_cast<unsigned>(r.avg_pct10 / 10u), static_cast<unsigned>(r.avg_pct10 % 10u),
               static_cast<unsigned>(r.max_pct10 / 10u), static_cast<unsigned>(r.max_pct10 % 10u),
               static_cast<unsigned>(r.pk_p1_k),
               static_cast<unsigned>(r.pk_sma_k), static_cast<unsigned>(r.pk_era_k),
               static_cast<unsigned>(r.pk_smb_k), static_cast<unsigned>(r.pk_erb_k),
               static_cast<unsigned>(r.pk_out_k),
               static_cast<unsigned>(r.ov85),
               static_cast<unsigned>(r.ov100),
               bench_verdict(r));
}

} // namespace

void bench_fill_input(float* l, float* r, const size_t n)
{
    const float amp = s_bench_in_amp;
    float p0 = s_osc_p0;
    float p1 = s_osc_p1;
    float p2 = s_osc_p2;
    static constexpr float df0 = 220.0f / kSampleRate;
    static constexpr float df1 = 329.63f / kSampleRate;
    static constexpr float df2 = 440.0f / kSampleRate;
    for (size_t i = 0; i < n; ++i) {
        const float s0 = fast_sin_turns(p0);
        const float s1 = fast_sin_turns(p1);
        const float s2 = fast_sin_turns(p2);
        l[i] = amp * (0.55f * s0 + 0.45f * s1);
        r[i] = amp * (0.55f * s0 + 0.45f * s2);
        p0 += df0; if (p0 >= 1.0f) p0 -= 1.0f;
        p1 += df1; if (p1 >= 1.0f) p1 -= 1.0f;
        p2 += df2; if (p2 >= 1.0f) p2 -= 1.0f;
    }
    s_osc_p0 = p0;
    s_osc_p1 = p1;
    s_osc_p2 = p2;
}

void poll_bench(CosmosCore& core)
{
    const uint32_t now = System::GetNow();
    if (s_bench_t0 == 0u) {
        s_bench_t0 = now;
        s_phase_t0 = now;
    }

    switch (s_bench_state) {
        case BenchState::BootWait:
            // If a prior boot crashed, report it at 2.5 s so it has its own USB-CDC slot before seeding
            if (s_has_saved_crash && (now - s_phase_t0) >= 2500u) {
                s_has_saved_crash = false;
                usb_printf("!!! [BENCH-v8] PREV CRASH: %s PC=0x%08lX LR=0x%08lX CFSR=0x%08lX stg=%lu\r\n",
                           fault_name(s_saved_crash.fault_type),
                           static_cast<unsigned long>(s_saved_crash.pc),
                           static_cast<unsigned long>(s_saved_crash.lr),
                           static_cast<unsigned long>(s_saved_crash.cfsr),
                           static_cast<unsigned long>(s_saved_crash.stage));
            }
            // Wait 3.0 s for USB-C CDC enumeration so initial progress lines are visible
            if ((now - s_phase_t0) < 3000u) return;
            usb_printf("\r\n=== [BENCH-v8] Seeding SDRAM buffers & warming Smear bloom (1.0s)... ===\r\n");
            seed_deck_for_bench(core.deck(DeckRef::A), false);
            seed_deck_for_bench(core.deck(DeckRef::B), true);
            core.set_coupling(CosmosCore::CouplingMode::Palimpsest);
            core.set_crossfade(0.50f);
            s_bench_in_amp = 0.22f;
            s_phase_t0 = System::GetNow();
            s_bench_state = BenchState::BloomWarmup;
            return;

        case BenchState::BloomWarmup:
            // Run 1.0 s in Dual Smear + Record so bloom_env climbs > 0.35 (all 4 secondary taps active)
            if ((now - s_phase_t0) < 1000u) return;
            s_bench_in_amp = 0.16f;
            s_scen_idx     = 0;
            s_scen_armed   = false;
            s_scen_cleared = false;
            s_bench_state  = BenchState::Running;
            usb_printf("=== [BENCH-v8] Running 10 worst-case scenarios (15.0s total)... ===\r\n");
            return;

        case BenchState::Running: {
            if (!s_scen_armed) {
                configure_scenario(core, s_scen_idx);
                s_phase_t0      = now;
                s_last_act_a_ms = 0;
                s_last_act_b_ms = 0;
                s_act_step_a    = 0;
                s_act_step_b    = 0;
                s_scen_armed    = true;
                s_scen_cleared  = false;
                reset_telemetry_window();
                return;
            }

            const uint32_t elapsed = now - s_phase_t0;
            // Transition-stress scenarios (S3, S4, S9, S10) use a short 15 ms settle; steady ones use 80 ms
            const bool is_dynamic = (s_scen_idx == 2 || s_scen_idx == 3 || s_scen_idx == 8 || s_scen_idx == 9);
            const uint32_t settle_ms = is_dynamic ? 15u : 80u;
            if (!s_scen_cleared && elapsed >= settle_ms) {
                reset_telemetry_window();
                s_scen_cleared = true;
            }

            if (is_dynamic) {
                step_dynamic_scenario(core, s_scen_idx, elapsed);
            }

            if (elapsed < kScenarioMs) return;

            // Snapshot this scenario's telemetry atomically
            __disable_irq();
            const uint32_t blks    = s_blk_count;
            const uint32_t max_tot = s_max_tot;
            const BlockProfile pk  = s_max_snap;
            const uint64_t sum_tot = s_sum_tot;
            const uint32_t ov85    = s_overrun_cnt;
            const uint32_t ov100   = s_over100_cnt;
            const uint32_t ylds    = s_yield_cnt;
            __enable_irq();

            BenchResult& r = s_results[s_scen_idx];
            r.name = kBenchNames[s_scen_idx];
            const uint32_t avg_tot = blks ? static_cast<uint32_t>(sum_tot / blks) : 0u;
            r.avg_pct10 = static_cast<uint16_t>((static_cast<uint64_t>(avg_tot) * 1000ull) / kBudgetCycles);
            r.max_pct10 = static_cast<uint16_t>((static_cast<uint64_t>(max_tot) * 1000ull) / kBudgetCycles);
            r.pk_p1_k   = static_cast<uint16_t>(pk.cos_cyc / 1000u);
            r.pk_sma_k  = static_cast<uint16_t>(pk.sm_a_cyc / 1000u);
            r.pk_era_k  = static_cast<uint16_t>(pk.er_a_cyc / 1000u);
            r.pk_smb_k  = static_cast<uint16_t>(pk.sm_b_cyc / 1000u);
            r.pk_erb_k  = static_cast<uint16_t>(pk.er_b_cyc / 1000u);
            r.pk_out_k  = static_cast<uint16_t>(pk.out_cyc / 1000u);
            r.ov85      = static_cast<uint16_t>(ov85 > 65535u ? 65535u : ov85);
            r.ov100     = static_cast<uint16_t>(ov100 > 65535u ? 65535u : ov100);
            r.yields    = static_cast<uint16_t>(ylds > 65535u ? 65535u : ylds);

            // Stream 1 live line per scenario (1.5 s apart, so USB-CDC never drops)
            print_result_row(r);

            ++s_scen_idx;
            s_scen_armed = false;
            if (s_scen_idx >= kNumBenchScenarios) {
                s_print_line    = 0;
                s_last_print_ms = now;
                s_bench_state   = BenchState::PrintingTable;
            }
            return;
        }

        case BenchState::PrintingTable:
            // Pace summary table to 1 line per 25 ms so non-blocking USB CDC never drops a packet
            if ((now - s_last_print_ms) < 25u) return;
            s_last_print_ms = now;

            if (s_print_line == 0u) {
                usb_printf("\r\n================ SPOTYKACH COSMOS BENCH-v8 SUMMARY (budget=960k cyc / 2.0ms) ================\r\n");
            }
            else if (s_print_line == 1u) {
                usb_printf("Scenario                 |   Avg       Peak   | Peak Block Breakdown (cycles)            | ov85/100\r\n");
            }
            else if (s_print_line >= 2u && s_print_line < 2u + kNumBenchScenarios) {
                print_result_row(s_results[s_print_line - 2u]);
            }
            else if (s_print_line == 2u + kNumBenchScenarios) {
                usb_printf("=============================================================================================\r\n");
            }
            else {
                uint32_t pass_n = 0, warn_n = 0, fail_n = 0;
                size_t worst_idx = 0;
                for (size_t i = 0; i < kNumBenchScenarios; ++i) {
                    const auto& r = s_results[i];
                    if (r.max_pct10 > s_results[worst_idx].max_pct10) worst_idx = i;
                    if (r.max_pct10 >= 1000u || r.yields > 0u) ++fail_n;
                    else if (r.max_pct10 >= 850u)              ++warn_n;
                    else                                       ++pass_n;
                }
                const auto& w = s_results[worst_idx];
                usb_printf("RESULT [BENCH-v8]: %lu/10 PASS, %lu WARN, %lu FAIL | Worst: %s (%u.%u%%) | Repeats in 5s\r\n",
                           static_cast<unsigned long>(pass_n),
                           static_cast<unsigned long>(warn_n),
                           static_cast<unsigned long>(fail_n),
                           w.name,
                           static_cast<unsigned>(w.max_pct10 / 10u),
                           static_cast<unsigned>(w.max_pct10 % 10u));
                s_phase_t0    = now;
                s_bench_state = BenchState::RepeatWait;
                return;
            }
            ++s_print_line;
            return;

        case BenchState::RepeatWait:
            // Repeat the full summary table every 5 seconds so late terminal connections never miss it
            if ((now - s_phase_t0) >= 5000u) {
                s_print_line    = 0;
                s_last_print_ms = now;
                s_bench_state   = BenchState::PrintingTable;
            }
            return;
    }
}

#endif // COSMOS_BENCH

} // namespace diag
} // namespace spotykach

#endif // defined(COSMOS_DIAG) && defined(__ARM_ARCH)
