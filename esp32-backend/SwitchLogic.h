#pragma once

inline int shortestDelta5(int from, int to) {
  if (from < 1 || from > 5 || to < 1 || to > 5)
    return 0;

  int delta = (to - from) % 5;
  if (delta > 2)
    delta -= 5;
  else if (delta < -2)
    delta += 5;
  return delta;
}
