#pragma once

#include <cmath>
#include <cstdint>

// Pure state machine. The caller owns GPIO, conversion status reads and timeouts.
class ScreenCalibration {
public:
  enum class State { Idle, Settling, Sampling, Release, Complete, Failed };
  enum class Error { None, Preconditions, Cancelled, Protection, Sensor, TooFewSamples };
  struct Preconditions {
    bool ready;
    bool noTx;
    bool noProtection;
    bool sensorsReady;
    bool noRfConfirmed;
    bool protectionLimitVerified;
  };

  bool start(const Preconditions &conditions, uint32_t commandAt, float instrumentOffset) {
    if (state_ == State::Settling || state_ == State::Sampling || state_ == State::Release)
      return false;
    if (!conditions.ready || !conditions.noTx || !conditions.noProtection ||
        !conditions.sensorsReady || !conditions.noRfConfirmed ||
        !conditions.protectionLimitVerified || !std::isfinite(instrumentOffset)) {
      state_ = State::Failed;
      error_ = Error::Preconditions;
      return false;
    }
    state_ = State::Settling;
    error_ = Error::None;
    startedAt_ = commandAt;
    offset_ = instrumentOffset;
    sum_ = 0;
    count_ = 0;
    fence_ = false;
    sampleGranted_ = false;
    awaitingClear_ = true;
    return true;
  }

  void tick(uint32_t now) {
    const uint32_t elapsed = now - startedAt_;
    if (state_ == State::Settling && elapsed >= 3000) {
      state_ = State::Sampling;
      fence_ = false;
      awaitingClear_ = true;
    }
    if (state_ == State::Sampling && elapsed >= 4000) {
      error_ = count_ >= 2 ? Error::None : Error::TooFewSamples;
      state_ = State::Release;
    }
  }

  // Call after an actual Mask/Enable read with CVRF=1. The caller must clear
  // CVRF after each shunt read and only submit the corresponding raw value.
  // The first completed cycle after that clear is a fence; the next is usable.
  // This deliberately skips conversions to prevent duplicate register reads.
  bool conversionReady(uint32_t now) {
    tick(now);
    if (state_ != State::Sampling || awaitingClear_ || sampleGranted_) return false;
    if (!fence_) {
      fence_ = true;
      return false;
    }
    fence_ = false;
    sampleGranted_ = true;
    return true;
  }

  // A successful read is accepted once for each conversionReady() grant.
  // The caller must call sample immediately for a granted conversion.
  bool sample(uint32_t now, float rawCurrent) {
    tick(now);
    if (state_ != State::Sampling || !sampleGranted_) return false;
    sampleGranted_ = false;
    awaitingClear_ = true;
    const double corrected = static_cast<double>(rawCurrent) + offset_;
    if (!std::isfinite(rawCurrent) || !std::isfinite(corrected)) {
      sensorError();
      return false;
    }
    sum_ += corrected;
    ++count_;
    return true;
  }

  // Called only after a successful status read clears CVRF; preserve CF first.
  void statusCleared() {
    if (state_ == State::Sampling && awaitingClear_) awaitingClear_ = false;
  }

  void cancel() { abort(Error::Cancelled); }
  void protection() { abort(Error::Protection); }
  void sensorError() { abort(Error::Sensor); }

  // Caller confirms the PTT command is OFF; this is not contact feedback.
  void confirmReleased() {
    if (state_ != State::Release) return;
    state_ = error_ == Error::None ? State::Complete : State::Failed;
  }

  State state() const { return state_; }
  Error error() const { return error_; }
  uint32_t sampleCount() const { return count_; }
  // Before committing, the caller must recheck the protection generation and
  // interlocks atomically with respect to its own commit/permit protocol. This
  // pure helper cannot guarantee that protection remains clear after release.
  bool result(float &idle) const {
    if (state_ != State::Complete) return false;
    idle = static_cast<float>(sum_ / count_);
    return std::isfinite(idle);
  }

private:
  void abort(Error error) {
    if (state_ != State::Settling && state_ != State::Sampling && state_ != State::Release) return;
    if (error_ != Error::Protection || error == Error::Protection) error_ = error;
    state_ = State::Release;
  }

  State state_ = State::Idle;
  Error error_ = Error::None;
  uint32_t startedAt_ = 0;
  uint32_t count_ = 0;
  float offset_ = 0;
  double sum_ = 0;
  bool fence_ = false;
  bool sampleGranted_ = false;
  bool awaitingClear_ = true;
};
