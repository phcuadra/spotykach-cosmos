#pragma once

#include <cstddef>
#include <cstdint>

namespace spotykach {

class CosmosCore;

namespace diag {

struct BlockProfile {
    uint32_t tot_cyc;
    uint32_t ctrl_cyc;
    uint32_t cos_cyc;
    uint32_t reel_cyc;
    uint32_t sm_a_cyc;
    uint32_t sm_b_cyc;
    uint32_t er_a_cyc;
    uint32_t er_b_cyc;
    uint32_t out_cyc;
};

#if defined(COSMOS_DIAG) && defined(__ARM_ARCH)

void init();
void tick_tim5();
void poll(const CosmosCore& core);
void poll_bench(CosmosCore& core);
void bench_fill_input(float* l, float* r, const size_t n);
void log_event(const char* fmt, ...);

// Per-block Audio ISR DWT cycle counter helpers
uint32_t now_cycles();
bool     should_yield_audio();
void     reset_block_stage_acc();
void     add_erode_cycles(const uint8_t deck_idx, const uint32_t cyc);
void     record_audio_block(const BlockProfile& p);
void     set_stage(const uint32_t stage_id);

// Current-block stage accumulators filled by CosmosCore::process() & SmearEngine::process()
extern volatile uint32_t g_cur_cos_cyc;
extern volatile uint32_t g_cur_reel_cyc;
extern volatile uint32_t g_cur_sm_a_cyc;
extern volatile uint32_t g_cur_sm_b_cyc;
extern volatile uint32_t g_cur_er_a_cyc;
extern volatile uint32_t g_cur_er_b_cyc;
extern volatile uint32_t g_cur_out_cyc;

#else

inline void     init() {}
inline void     tick_tim5() {}
inline void     poll(const CosmosCore&) {}
inline void     poll_bench(CosmosCore&) {}
inline void     bench_fill_input(float*, float*, const size_t) {}
inline void     log_event(const char*, ...) {}
inline uint32_t now_cycles() { return 0; }
inline bool     should_yield_audio() { return false; }
inline void     reset_block_stage_acc() {}
inline void     add_erode_cycles(const uint8_t, const uint32_t) {}
inline void     record_audio_block(const BlockProfile&) {}
inline void     set_stage(const uint32_t) {}

#endif

} // namespace diag
} // namespace spotykach
