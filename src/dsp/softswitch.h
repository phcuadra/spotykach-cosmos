#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include "hann.h"
#include "nocopy.h"

namespace spotykach {

/**
 * @brief
 * A four milliseconds micro ASR envelope. 
 * Usable for things like muting the sound preventing a click.
 */
class SoftSwitch {
public:
  SoftSwitch(): 
  _iterator { 0 },
  _kof { 1.f / 192.f },
  _out { 0.f },
  _stage { Stage::idle },
  _on { false }
  {}
  
  ~SoftSwitch() {}

  void init(const float sample_rate) {
    _kof = 1.f / (.004f * sample_rate); //4 ms
  }

  void set_on(const bool on, const bool immediate = false) {
    _on.store(on, std::memory_order_relaxed);
    if (immediate) {
      if (on) {
        _iterator = 191;
        _out = 1.f;
        _stage.store(Stage::hold, std::memory_order_release);
      }
      else {
        _iterator = 0;
        _out = 0.f;
        _stage.store(Stage::idle, std::memory_order_release);
      }
    }
  }

  bool is_on() const {
    return _on.load(std::memory_order_relaxed);
  }

  bool is_idle() const 
  {
    return _stage.load(std::memory_order_acquire) == Stage::idle;
  }

  bool is_settled_on() const
  {
    return _on.load(std::memory_order_relaxed)
        && (_stage.load(std::memory_order_relaxed) == Stage::hold);
  }

  bool is_settled_off() const
  {
    return !_on.load(std::memory_order_relaxed)
        && (_stage.load(std::memory_order_relaxed) == Stage::idle);
  }

  float process(const bool inverse = false) 
  {
    const bool on = _on.load(std::memory_order_relaxed);
    const Stage prev_st = _stage.load(std::memory_order_relaxed);
    Stage st = prev_st;
    switch (st) {
      case Stage::idle:
        _out = 0;
        _iterator = 0;
        if (on) st = Stage::rise;
        break;

      case Stage::rise:
        if (!on) {
          st = Stage::fall;
          break;
        }
        _out = bleeptools::Hann::win().point(_iterator * _kof);
        if (++_iterator >= 191) st = Stage::hold;
        break;

      case Stage::hold:
        _out = 1.f;
        _iterator = 191;
        if (!on) st = Stage::fall;
        break;

      case Stage::fall:
        if (on) {
          st = Stage::rise;
          break;
        }
        _out = bleeptools::Hann::win().point(_iterator * _kof);
        if (--_iterator <= 0) st = Stage::idle;
        break;
    }
    if (st != prev_st) {
      _stage.store(st, std::memory_order_release);
    }
    return std::clamp(inverse ? 1.f - _out : _out, 0.f, 1.f);
  }

private:
  NOCOPY(SoftSwitch)

  enum class Stage : uint8_t {
    idle,
    rise,
    hold,
    fall
  };

    int32_t _iterator;
    float _kof;
    float _out;
    std::atomic<Stage> _stage;
    std::atomic<bool> _on;
};

};
