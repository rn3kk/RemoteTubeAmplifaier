#pragma once
#include "Measurements.h"
#include "ProtectionPeaks.h"
#include <cassert>
#include <cstring>
#include <type_traits>
#include <vector>

MockWire Wire;
uint64_t clockUs = 0, firstTripUs = 0;
uint32_t millis() { return clockUs / 1000; }
uint64_t esp_timer_get_time() { return clockUs; }
int protectionMux = 0;
void portENTER_CRITICAL(int *) {}
void portEXIT_CRITICAL(int *) {}
bool protectionLatched = false, criticalUnknown = false;
bool pttCommandActive = false, screenCalibrationTx = false;
bool relayPttAvailable = false, relayHv = false;
uint32_t protectionGeneration = 0;
uint8_t protectionIsrReasons = 0, pendingProtectionIsrReasons = 0;
constexpr int INA_CRITICAL_PIN = 16, RELAY_PTT_AVAILABLE_PIN = 15, RELAY_3000V_TO_TUBE_PIN = 42;
constexpr uint8_t PROTECTION_CAUSE_CRITICAL_GPIO = 1;
constexpr bool MEASUREMENTS_ENABLED = true;
const MeasurementConfig measurementConfig = {1,2,0x41,0x40,1,2,3,0.05f,0.39f,20,470,1,1,1,1};
float powerScale = 10;
struct MeasurementCalibration {
  float anodeOffset = 1, gridOffset = 0, screenOffset = 2, powerOffset = 0;
  float screenIdle = 30;
  bool idleValid = true;
} measurementCalibration;

#define BIT(n) (1u << (n))
#define IRAM_ATTR
struct {
  unsigned in = ~0u, out_w1ts = 0;
  struct { unsigned val = 0; } out1_w1ts;
} GPIO;
void releasePttCommand() { pttCommandActive = false; }
using BaseType_t = int;
constexpr int pdTRUE = 1, pdPASS = 1, pdFALSE = 0;
struct Queue {
  std::vector<unsigned char> data;
  bool full = false;
};
using QueueHandle_t = Queue *;
using TaskHandle_t = void *;
bool startOk = true, serviced = true;
int wakeCount = 0;
uint32_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
void portYIELD_FROM_ISR() {}
void vTaskNotifyGiveFromISR(TaskHandle_t, BaseType_t *) { ++wakeCount; }
void ulTaskNotifyTake(int, uint32_t) { assert(false); }
Queue *xQueueCreate(int count, size_t size) {
  assert(count == 1);
  return new Queue{std::vector<unsigned char>(size)};
}
void vQueueDelete(Queue *q) { delete q; }
int xQueueOverwrite(Queue *q, const void *item) {
  std::memcpy(q->data.data(), item, q->data.size());
  q->full = true;
  return pdTRUE;
}
int xQueueSend(Queue *q, const void *item, int wait) {
  assert(wait == 0);
  return q->full ? pdFALSE : xQueueOverwrite(q, item);
}
int xQueuePeek(Queue *q, void *out, int) {
  if (!q->full) return pdFALSE;
  std::memcpy(out, q->data.data(), q->data.size());
  return pdTRUE;
}
int xQueueReceive(Queue *q, void *out, int wait) {
  if (!xQueuePeek(q, out, wait)) return pdFALSE;
  q->full = false;
  return pdTRUE;
}
int xTaskCreatePinnedToCore(void (*)(void *), const char *, int, void *, int, TaskHandle_t *, int);
void xTaskNotifyGive(TaskHandle_t);
#include "ProtectionTask.inc"

int xTaskCreatePinnedToCore(void (*)(void *), const char *, int, void *, int priority, TaskHandle_t *task, int core) {
  assert(priority == 5 && core == 1);
  if (!startOk) return pdFALSE;
  *task = &Wire;
  ProtectionTask::device.begin(measurementConfig);
  ProtectionTask::configure(ProtectionTask::offsets);
  ProtectionTask::step();
  return pdPASS;
}
void xTaskNotifyGive(TaskHandle_t task) {
  assert(task == &Wire);
  if (serviced) ProtectionTask::step();
}
void tick() {
  ProtectionTask::step();
  assert(ProtectionTask::refresh());
}
void shutdownWorker() {
  vQueueDelete(ProtectionTask::requests);
  vQueueDelete(ProtectionTask::replies);
  vQueueDelete(ProtectionTask::frames);
}
