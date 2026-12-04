#pragma once

#include <cstdint>
#include <cstdarg>
#include <algorithm>
#include <cmath>

#ifndef DSY_CLAMP
#define DSY_CLAMP(in, mn, mx) (std::min(std::max((in), (mn)), (mx)))
#endif
#define FLT_FMT(n) "%." #n "f"
#define FLT_VAR(n, x) (x)

namespace daisy {
enum LoggerTarget { LOGGER_INTERNAL = 0, LOGGER_EXTERNAL = 1, LOGGER_NONE = 2 };
template <LoggerTarget T = LOGGER_NONE>
struct Logger {
    static void Print(const char*, ...) {}
    static void PrintLine(const char*, ...) {}
    static void PrintLineV(const char*, va_list) {}
};
}
