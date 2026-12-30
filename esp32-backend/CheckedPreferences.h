#pragma once
#include <cstddef>
#include <cstring>
#include <type_traits>

// A failed write or readback can leave either old or new data in storage.
// The caller must inhibit transmission until the stored value and protection
// limits are checked again. The caller validates the value before this call.
enum class CheckedSaveResult { Ok, Uncertain };

template<class Storage, class Value>
CheckedSaveResult checkedPreferencesSave(Storage &storage, const char *key, const Value &value) {
  static_assert(std::is_trivially_copyable<Value>::value, "value must be trivially copyable");
  if (storage.putBytes(key, &value, sizeof(value)) != sizeof(value))
    return CheckedSaveResult::Uncertain;
  if (storage.getBytesLength(key) != sizeof(value))
    return CheckedSaveResult::Uncertain;
  unsigned char actual[sizeof(value)] = {};
  if (storage.getBytes(key, actual, sizeof(actual)) != sizeof(actual) ||
      std::memcmp(actual, &value, sizeof(actual)) != 0)
    return CheckedSaveResult::Uncertain;
  return CheckedSaveResult::Ok;
}
