#pragma once
#include <stdint.h>
#include <math.h>

// One completed channel per poll. Only the protection task accesses the ring.
class ProtectionPeaks {
public:
  static constexpr uint32_t pollMs = 5;
  static constexpr uint32_t windowMs = 250;
  enum Channel { Anode, Screen, Grid, Power, ChannelCount };

  void record(uint64_t atUs, Channel channel, float value) {
    if (frozen_ || !isfinite(value)) return;
    samples_[next_] = {atUs, value, channel};
    next_ = (next_ + 1) % capacity;
    if (count_ < capacity) ++count_;
  }

  void freeze(uint64_t tripUs, float scale) {
    if (frozen_) return;
    frozen_ = true;
    scale_ = scale;
    for (unsigned i = 0; i < count_; ++i) {
      const Sample &sample = samples_[i];
      if (sample.atUs > tripUs || tripUs - sample.atUs > windowMs * 1000ULL) continue;
      float &peak = values_[sample.channel];
      const bool higher = sample.channel == Grid ?
          fabsf(sample.value) > fabsf(peak) : sample.value > peak;
      if (!isfinite(peak) || higher) peak = sample.value;
    }
  }

  bool frozen() const { return frozen_; }
  float value(Channel channel) const { return values_[channel]; }
  float watts() const { return values_[Power] * scale_; }

  void clear() {
    next_ = count_ = 0;
    frozen_ = false;
    scale_ = NAN;
    for (float &peak : values_) peak = NAN;
  }

private:
  struct Sample { uint64_t atUs; float value; Channel channel; };
  // Allow for millisecond rounding and a poll crossing the interrupt.
  static constexpr unsigned capacity = windowMs / pollMs + 3;
  Sample samples_[capacity] = {};
  unsigned next_ = 0, count_ = 0;
  bool frozen_ = false;
  float scale_ = NAN;
  float values_[ChannelCount] = {NAN, NAN, NAN, NAN};
};
