#define private public
#include "../esp32-backend/CalibrationJournal.h"
#undef private
#include <cassert>
#include <cstring>
using J = CalibrationJournal;
struct Storage {
  uint8_t slots[2][J::RecordSize] = {};
  bool present[2] = {};
  bool failRead = false;
  bool failWrite = false;
  bool tear = false;
  bool failVerify = false;
  bool written = false;
  J::ReadResult read(int slot, uint8_t *data, size_t size) {
    if (failRead || (failVerify && written)) return J::ReadResult::Error;
    if (!present[slot]) return J::ReadResult::Missing;
    std::memcpy(data, slots[slot], size);
    return J::ReadResult::Ok;
  }
  bool write(int slot, const uint8_t *data, size_t size) {
    present[slot] = true;
    std::memcpy(slots[slot], data, tear ? size / 2 : size);
    written = true;
    return !failWrite;
  }
};
int main() {
  Storage storage;
  J::Value oldValue = {}, newValue = {}, result = {};
  oldValue.bytes[0] = 42; newValue.bytes[0] = 99;
  uint32_t generation = 0;
  assert(J::load(storage, result, generation) == J::Result::Empty);
  assert(J::save(storage, oldValue) == J::Result::Ok);
  assert(J::load(storage, result, generation) == J::Result::Ok && result.bytes[0] == 42 && generation == 1);
  storage.tear = true;
  assert(J::save(storage, newValue) == J::Result::Uncertain);
  storage.tear = false;
  assert(J::load(storage, result, generation) == J::Result::Ok && result.bytes[0] == 42);
  storage.failWrite = true;
  assert(J::save(storage, newValue) == J::Result::Uncertain);
  storage.failWrite = false;
  assert(J::load(storage, result, generation) == J::Result::Ok && result.bytes[0] == 99);
  storage.failRead = true;
  assert(J::save(storage, oldValue) == J::Result::StorageError);
  assert(J::load(storage, result, generation) == J::Result::StorageError);
  storage.failRead = false; storage.written = false; storage.failVerify = true;
  assert(J::save(storage, oldValue) == J::Result::Uncertain);
  storage.failVerify = false;
  assert(J::load(storage, result, generation) == J::Result::Ok && result.bytes[0] == 42);
  Storage wrapped;
  J::encode(oldValue, 0xffffffffu, wrapped.slots[0]);
  J::encode(newValue, 0u, wrapped.slots[1]);
  wrapped.present[0] = wrapped.present[1] = true;
  assert(J::load(wrapped, result, generation) == J::Result::Ok && generation == 0 && result.bytes[0] == 99);
  assert(J::save(wrapped, oldValue) == J::Result::Ok);
  assert(J::load(wrapped, result, generation) == J::Result::Ok && generation == 1 && result.bytes[0] == 42);
  Storage damaged;
  damaged.present[0] = true;
  assert(J::load(damaged, result, generation) == J::Result::Corrupt);
}
