#include "../esp32-backend/ScreenCalibration.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>

using C = ScreenCalibration;

static void takeSample(C &c, uint32_t at, float value) {
  c.statusCleared();
  assert(!c.conversionReady(at));
  assert(c.conversionReady(at + 1));
  assert(c.sample(at + 1, value));
  assert(!c.sample(at + 1, value));
}

int main() {
  C c;
  C::Preconditions ok = {true, true, true, true, true, true};
  C::Preconditions bad = ok;
  bad.noRfConfirmed = false;
  assert(!c.start(bad, 0, 0));
  assert(c.start(ok, 100, 0.4f));
  assert(!c.start(ok, 100, 0));
  c.tick(3099);
  assert(c.state() == C::State::Settling);
  c.tick(3100);
  assert(c.state() == C::State::Sampling);
  assert(!c.sample(3100, 31));
  takeSample(c, 3101, 31.0f);
  takeSample(c, 3400, 31.0f);
  c.tick(4099);
  assert(c.state() == C::State::Sampling);
  c.tick(4100);
  float idle = 0;
  assert(c.state() == C::State::Release && !c.result(idle));
  c.confirmReleased();
  assert(c.result(idle) && std::fabs(idle - 31.4f) < 0.001f);
  assert(c.start(ok, UINT32_MAX - 1000, 0));
  c.tick(1999);
  assert(c.state() == C::State::Sampling);
  takeSample(c, 2000, 10);
  takeSample(c, 2500, 12);
  c.tick(2999);
  assert(c.state() == C::State::Release);
  c.protection();
  c.cancel();
  c.confirmReleased();
  assert(!c.result(idle) && c.error() == C::Error::Protection);
  assert(c.start(ok, 0, 0));
  c.tick(4000);
  c.confirmReleased();
  assert(c.state() == C::State::Failed && c.error() == C::Error::TooFewSamples);
  assert(c.start(ok, 0, 0));
  c.cancel(); c.confirmReleased();
  assert(c.error() == C::Error::Cancelled && !c.result(idle));
  assert(c.start(ok, 0, 0));
  c.tick(3000);
  takeSample(c, 3001, 12);
  c.tick(4000);
  c.confirmReleased();
  assert(c.error() == C::Error::TooFewSamples && !c.result(idle));
  assert(c.start(ok, 0, 0));
  c.tick(3000);
  c.statusCleared();
  assert(!c.conversionReady(3001));
  assert(c.conversionReady(3002));
  assert(!c.sample(3002, std::numeric_limits<float>::quiet_NaN()));
  assert(c.state() == C::State::Release && c.error() == C::Error::Sensor);
  assert(!c.sample(3002, 12));
  c.confirmReleased();
  assert(c.start(ok, 0, 0));
}
