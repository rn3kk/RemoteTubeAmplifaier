#include "../esp32-backend/SwitchLogic.h"

#include <assert.h>
#include <iostream>

int main() {
  assert(shortestDelta5(1, 5) == -1);
  assert(shortestDelta5(5, 1) == 1);
  assert(shortestDelta5(1, 3) == 2);
  assert(shortestDelta5(3, 1) == -2);
  assert(shortestDelta5(2, 4) == 2);
  assert(shortestDelta5(4, 2) == -2);
  assert(shortestDelta5(1, 1) == 0);
  assert(shortestDelta5(0, 3) == 0);
  assert(shortestDelta5(1, 6) == 0);
  std::cout << "Switch logic tests passed\n";
}
