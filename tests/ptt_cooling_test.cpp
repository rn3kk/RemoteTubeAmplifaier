#include "../esp32-backend/PttCooling.h"

#include <assert.h>
#include <stdint.h>
#include <iostream>

int main() {
  PttCooling cooling;
  assert(cooling.remainingMs(0) == 240000);
  cooling.setTxInactive(300000);
  assert(cooling.remainingMs(400000) == 240000);
  cooling.setNoTxHistory();
  assert(cooling.remainingMs(400000) == 0);

  cooling.setTxActive();
  cooling.setNoTxHistory();
  assert(cooling.remainingMs(500000) == 240000);
  cooling.setTxInactive(500000);
  assert(cooling.remainingMs(530000) == 210000);
  assert(cooling.remainingMs(739999) == 1);
  cooling.setTxInactive(739999);
  assert(cooling.remainingMs(740000) == 0);
  assert(cooling.remainingMs(500000) == 0);

  cooling.setTxActive();
  assert(cooling.remainingMs(750000) == 240000);
  cooling.setTxInactive(750000);
  assert(cooling.remainingMs(760000) == 230000);
  cooling.setTxActive();
  assert(cooling.remainingMs(760000) == 240000);
  cooling.setTxInactive(770000);
  assert(cooling.remainingMs(800000) == 210000);
  assert(cooling.remainingMs(1010001) == 0);

  cooling.setTxActive();
  const uint32_t end = UINT32_MAX - 10000;
  cooling.setTxInactive(end);
  assert(cooling.remainingMs(end + uint32_t(30000)) == 210000);
  assert(cooling.remainingMs(end + uint32_t(239999)) == 1);
  assert(cooling.remainingMs(end + uint32_t(240000)) == 0);
  assert(cooling.remainingMs(end) == 0);

  cooling.markUnknown();
  assert(cooling.remainingMs(123) == 240000);
  cooling.beginConservativeCooling(UINT32_MAX - 10000);
  assert(cooling.remainingMs(uint32_t(19999)) == 210000);
  assert(cooling.remainingMs(uint32_t(229998)) == 1);
  assert(cooling.remainingMs(uint32_t(229999)) == 0);
  assert(cooling.remainingMs(UINT32_MAX - 10000) == 0);

  cooling.markUnknown();
  cooling.setTxActive();
  cooling.beginConservativeCooling(100);
  assert(cooling.remainingMs(400000) == 240000);
  cooling.markUnknown();
  cooling.beginConservativeCooling(500000);
  cooling.beginConservativeCooling(510000);
  assert(cooling.remainingMs(530000) == 210000);
  cooling.markUnknown();
  assert(cooling.remainingMs(900000) == 240000);
  cooling.setNoTxHistory();
  assert(cooling.remainingMs(900000) == 240000);
  cooling.beginConservativeCooling(900000);
  assert(cooling.remainingMs(900000) == 240000);
  cooling.setNoTxHistory();
  assert(cooling.remainingMs(1139999) == 1);
  assert(cooling.remainingMs(1140000) == 0);
  cooling.beginConservativeCooling(1140000);
  assert(cooling.remainingMs(1140000) == 0);

  // TX ends partway through a millisecond: rounded-up end is initially
  // ahead of millis(), including when that rounding crosses uint32_t wrap.
  const uint64_t endTimesUs[] = {100001ULL, uint64_t(UINT32_MAX) * 1000ULL + 1ULL};
  for (uint64_t endUs : endTimesUs) {
    PttCooling fractional;
    fractional.setTxActive();
    const uint32_t endMs = static_cast<uint32_t>(endUs / 1000ULL + (endUs % 1000ULL != 0));
    fractional.setTxInactive(endMs);
    assert(fractional.remainingMs(static_cast<uint32_t>(endUs / 1000ULL)) == 240000);
    assert(fractional.remainingMs(static_cast<uint32_t>((endUs + 239999999ULL) / 1000ULL)) > 0);
    assert(fractional.remainingMs(static_cast<uint32_t>((endUs + 240000000ULL) / 1000ULL)) > 0);
    assert(fractional.remainingMs(endMs + uint32_t(240000)) == 0);
  }

  PttCooling lostBeforeTx;
  lostBeforeTx.markUnknown();
  lostBeforeTx.setNoTxHistory();
  assert(lostBeforeTx.remainingMs(100) == 240000);
  lostBeforeTx.beginConservativeCooling(100);
  assert(lostBeforeTx.remainingMs(240099) == 1);
  assert(lostBeforeTx.remainingMs(240100) == 0);

  PttCooling txBeforeHistory;
  txBeforeHistory.setTxActive();
  txBeforeHistory.markUnknown();
  txBeforeHistory.setNoTxHistory();
  assert(txBeforeHistory.remainingMs(100) == 240000);

  std::cout << "PTT cooling tests passed\n";
}
