#include "../esp32-backend/ProtectionPeaks.h"
#include <cassert>

int main() {
  using P = ProtectionPeaks;
  P peaks;
  const uint64_t trip = (1ULL << 32) * 1000 + 100;
  peaks.record(trip - 250001, P::Anode, 999);
  peaks.record(trip - 250000, P::Anode, 910);
  peaks.record(trip - 240000, P::Grid, -0.85f);
  peaks.record(trip - 200000, P::Grid, 0.8f);
  peaks.record(trip - 30000, P::Power, 98);
  peaks.record(trip - 20000, P::Anode, 150);
  peaks.record(trip - 10000, P::Screen, NAN);
  peaks.record(trip, P::Screen, 71);
  peaks.record(trip + 1, P::Screen, 105);
  peaks.freeze(trip, 10);
  peaks.record(trip + 10000, P::Anode, 1200);
  peaks.freeze(trip + 500000, 12);
  assert(peaks.frozen() && peaks.value(P::Anode) == 910);
  assert(peaks.value(P::Grid) == -0.85f);
  assert(peaks.value(P::Screen) == 71 && peaks.watts() == 980);
  peaks.clear();
  assert(!peaks.frozen());
  for (unsigned i = 0; i <= 100; ++i)
    peaks.record(5000ULL * i, P::Anode, 200 - i);
  peaks.freeze(500000, NAN);
  assert(peaks.value(P::Anode) == 150 && isnan(peaks.value(P::Grid)));
  assert(isnan(peaks.watts()));
  peaks.clear();
  peaks.freeze(0, 10);
  assert(isnan(peaks.value(P::Anode)));
}
