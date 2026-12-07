#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include "dev/sdram.h"
#include "daisy_seed.h"
#include "nocopy.h"
#include "cosmos/config.h"
#include "cosmos/stereo_frame.h"
#include "cosmos/giant_hall.h"
#include "cosmos/smear_engine.h"
#include "card.h"

namespace spotykach {

class CosmosSDRAM {
public:
    static CosmosSDRAM& pool()
    {
        static CosmosSDRAM instance;
        return instance;
    }

    StereoFrame* line_buffer(const size_t idx) const;
    size_t line_capacity() const { return kMaxLineFrames; }

    float* hall_buffer(const size_t deck_idx) const;
    StereoFrame* smear_buffer(const size_t deck_idx) const;
    uint8_t* card_buffer() const;
    size_t* scratch_cues() const;

private:
    NOCOPY(CosmosSDRAM)

    CosmosSDRAM();
    ~CosmosSDRAM() = default;
};

} // namespace spotykach
