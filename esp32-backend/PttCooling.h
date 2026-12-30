#pragma once

#include <stdint.h>

// Not thread-safe. The owning task must serialize events from the ISR;
// an event queue overflow must be reported with markUnknown().
class PttCooling {
public:
  static constexpr uint32_t durationMs = 240000;

  // History starts unknown. An inactive report alone cannot establish when
  // an earlier transmission ended; it remains unknown until a complete TX
  // cycle is observed, conservative cooling is started after confirmed
  // inactive input, or setNoTxHistory() establishes no prior TX.
  void setTxActive() {
    canEstablishNoHistory_ = false;
    state_ = State::Active;
  }

  void setTxInactive(uint32_t nowMs) {
    if (state_ == State::Active) {
      txEndMs_ = nowMs;
      state_ = State::Cooling;
    }
  }

  void markUnknown() {
    canEstablishNoHistory_ = false;
    state_ = State::Unknown;
  }

  // Call only after confirming the input is inactive. Only unknown history
  // can start conservative cooling; active or known states are unchanged.
  void beginConservativeCooling(uint32_t nowMs) {
    if (state_ == State::Unknown) {
      txEndMs_ = nowMs;
      state_ = State::Cooling;
    }
  }

  // Valid only initially, before any TX or loss of event trust, when the
  // caller knows there has been no prior TX. It cannot restore lost history.
  void setNoTxHistory() {
    if (state_ == State::Unknown && canEstablishNoHistory_) {
      canEstablishNoHistory_ = false;
      state_ = State::Cooled;
    }
  }

  // Call at least once within one full uint32_t clock cycle after TX ends.
  // Once expiry is observed it is latched, including across clock wraparound.
  uint32_t remainingMs(uint32_t nowMs) {
    if (state_ == State::Active || state_ == State::Unknown)
      return durationMs;
    if (state_ == State::Cooled)
      return 0;

    const uint32_t elapsed = nowMs - txEndMs_;
    // A rounded-up TX end may be one millisecond ahead of millis().
    if (elapsed == UINT32_MAX)
      return durationMs;
    if (elapsed >= durationMs) {
      state_ = State::Cooled;
      return 0;
    }
    return durationMs - elapsed;
  }

private:
  enum class State { Unknown, Active, Cooling, Cooled };
  State state_ = State::Unknown;
  uint32_t txEndMs_ = 0;
  bool canEstablishNoHistory_ = true;
};
