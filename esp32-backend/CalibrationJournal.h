#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// The storage adapter supplies read(slot, bytes, size) returning ReadResult and
// write(slot, bytes, size) returning bool. A failed write/read can have reached
// storage; callers must inhibit TX until a fresh load and hardware verification.
// Payload bytes are opaque: integration must validate their format and values.
class CalibrationJournal {
public:
  static constexpr size_t PayloadSize = 24;
  static constexpr size_t RecordSize = 40;
  enum class ReadResult { Ok, Missing, Error };
  enum class Result { Ok, Empty, StorageError, Corrupt, Uncertain };
  struct Value { uint8_t bytes[PayloadSize]; };

  template<class Storage>
  static Result load(Storage &storage, Value &value, uint32_t &generation) {
    Record records[2] = {};
    Result result = readRecords(storage, records);
    if (result != Result::Ok) return result;
    int selected = select(records);
    if (selected == -1) return Result::Empty;
    if (selected == -2) return Result::Corrupt;
    value = records[selected].value;
    generation = records[selected].generation;
    return Result::Ok;
  }

  template<class Storage>
  static Result save(Storage &storage, const Value &value) {
    Record records[2] = {};
    Result result = readRecords(storage, records);
    if (result != Result::Ok) return result;
    int current = select(records);
    if (current == -2) return Result::Corrupt;
    const int target = current < 0 ? 0 : 1 - current;
    const uint32_t generation = current < 0 ? 1u : records[current].generation + 1u;
    uint8_t encoded[RecordSize] = {};
    encode(value, generation, encoded);
    if (!storage.write(target, encoded, RecordSize)) return Result::Uncertain;
    uint8_t check[RecordSize] = {};
    if (storage.read(target, check, RecordSize) != ReadResult::Ok ||
        std::memcmp(encoded, check, RecordSize) != 0) return Result::Uncertain;
    return Result::Ok;
  }

private:
  struct Record { bool present = false; bool valid = false; uint32_t generation = 0; Value value = {}; };
  static uint32_t read32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
  }
  static void write32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(value >> (i * 8));
  }
  static uint32_t checksum(const uint8_t *data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
      crc ^= data[i];
      for (unsigned bit = 0; bit < 8; ++bit)
        crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
  }
  static void encode(const Value &value, uint32_t generation, uint8_t *data) {
    write32(data, 0x43414c31u);
    write32(data + 4, 1u);
    write32(data + 8, generation);
    std::memcpy(data + 12, value.bytes, PayloadSize);
    write32(data + 36, checksum(data, 36));
  }
  template<class Storage>
  static Result readRecords(Storage &storage, Record *records) {
    for (int i = 0; i < 2; ++i) {
      uint8_t data[RecordSize] = {};
      const ReadResult result = storage.read(i, data, RecordSize);
      if (result == ReadResult::Error) return Result::StorageError;
      if (result == ReadResult::Missing) continue;
      records[i].present = true;
      if (read32(data) != 0x43414c31u || read32(data + 4) != 1u ||
          read32(data + 36) != checksum(data, 36)) continue;
      records[i].valid = true;
      records[i].generation = read32(data + 8);
      std::memcpy(records[i].value.bytes, data + 12, PayloadSize);
    }
    return Result::Ok;
  }
  static int select(const Record *records) {
    if (!records[0].valid && !records[1].valid)
      return records[0].present || records[1].present ? -2 : -1;
    if (!records[0].valid) return 1;
    if (!records[1].valid) return 0;
    const uint32_t diff = records[1].generation - records[0].generation;
    if (diff == 0 || diff == 0x80000000u) return -2;
    return diff < 0x80000000u ? 1 : 0;
  }
};
