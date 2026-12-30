#include "../esp32-backend/CheckedPreferences.h"
#include <cassert>
#include <cstdint>
#include <cstring>
struct MockPreferences {
  unsigned char bytes[24] = {};
  bool failWrite = false;
  bool shortWrite = false;
  bool badLength = false;
  bool shortRead = false;
  bool wrongRead = false;
  size_t putBytes(const char *, const void *data, size_t size) {
    std::memcpy(bytes, data, size);
    if (failWrite) return 0;
    return shortWrite ? size - 1 : size;
  }
  size_t getBytesLength(const char *) { return badLength ? 23 : 24; }
  size_t getBytes(const char *, void *data, size_t size) {
    std::memcpy(data, bytes, size);
    if (wrongRead) static_cast<unsigned char *>(data)[0] ^= 1;
    return shortRead ? size - 1 : size;
  }
};
struct Calibration { float anode, screen, grid, power, idle; uint32_t valid; };
int main() {
  MockPreferences p;
  Calibration c = {1, 2, 3, 4, 5, 1};
  assert(checkedPreferencesSave(p, "measurecal", c) == CheckedSaveResult::Ok);
  p.failWrite = true;
  assert(checkedPreferencesSave(p, "measurecal", c) == CheckedSaveResult::Uncertain);
  p.failWrite = false; p.shortWrite = true;
  assert(checkedPreferencesSave(p, "measurecal", c) == CheckedSaveResult::Uncertain);
  p.shortWrite = false; p.badLength = true;
  assert(checkedPreferencesSave(p, "measurecal", c) == CheckedSaveResult::Uncertain);
  p.badLength = false; p.shortRead = true;
  assert(checkedPreferencesSave(p, "measurecal", c) == CheckedSaveResult::Uncertain);
  p.shortRead = false; p.wrongRead = true;
  assert(checkedPreferencesSave(p, "measurecal", c) == CheckedSaveResult::Uncertain);
}
