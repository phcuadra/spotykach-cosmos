#pragma once

#include <cstddef>
#include <cstdint>

namespace spotykach {

struct StereoFrame {
    float l;
    float r;
};

enum class DeckRef : uint8_t {
    A = 0,
    B = 1,
    Count = 2,
    None = 0xff
};

} // namespace spotykach
