// Only this task owns the I2C devices and the peak ring. The controller
// owns NVS and all enable commands. The ISR and worker can only inhibit.
namespace ProtectionTask {
constexpr uint8_t softwareTrip = 2;
constexpr uint32_t maxAgeMs = 500;
constexpr uint32_t commandTimeoutMs = 250;

struct Peaks {
  float data[ProtectionPeaks::ChannelCount] = {NAN, NAN, NAN, NAN};
  float power = NAN;
  float value(ProtectionPeaks::Channel ch) const { return data[ch]; }
  float watts() const { return power; }
};
struct Frame {
  Measurements sensors;
  Peaks peaks;
  uint32_t epoch = 0;
  uint32_t generation = 0;
  uint32_t publishedAt = 0;
  uint16_t causes = 0;
  bool unknown = false;
};

enum class Op { Configure, Scale, Temporary, Working, Commit, Rollback, Status, Screen };
struct Request {
  Op op;
  float value = 0;
  MeasurementCalibration calibration = {};
};
struct Reply {
  const char *error = nullptr;  // only static strings
  uint16_t status = 0;
  float raw = 0;
};
static_assert(std::is_trivially_copyable<Frame>::value &&
              std::is_trivially_copyable<Request>::value &&
              std::is_trivially_copyable<Reply>::value, "FreeRTOS queues copy by value");

QueueHandle_t requests = nullptr;
QueueHandle_t replies = nullptr;
QueueHandle_t frames = nullptr;
TaskHandle_t worker = nullptr;
Frame current;  // controller only
bool failed = false;

// Shared only under protectionMux. A successful reset advances the epoch.
// No queued command is needed to discard old peaks or causes.
uint32_t resetEpoch = 0;
bool anodeVerified = false;
bool txVerified = false;
bool samplesValid = false;
uint32_t anodeAt = 0;
uint32_t screenAt = 0;
uint32_t lastPublish = 0;

bool permitsLocked(bool hvOnly) {
  const uint32_t now = millis();
  if (failed || !anodeVerified || now - lastPublish > maxAgeMs) return false;
  if (hvOnly) return true;
  return samplesValid && now - anodeAt <= maxAgeMs && now - screenAt <= maxAgeMs &&
         (screenCalibrationTx || txVerified);
}

bool txReady() {
  portENTER_CRITICAL(&protectionMux);
  const bool ready = permitsLocked(false);
  portEXIT_CRITICAL(&protectionMux);
  return ready;
}

void IRAM_ATTR wakeFromISR() {
  if (!worker) return;
  BaseType_t wake = pdFALSE;
  vTaskNotifyGiveFromISR(worker, &wake);
  if (wake == pdTRUE) portYIELD_FROM_ISR();
}

void inhibitLocked(uint8_t reason) {
  GPIO.out_w1ts = BIT(RELAY_PTT_AVAILABLE_PIN);
  GPIO.out1_w1ts.val = BIT(RELAY_3000V_TO_TUBE_PIN - 32);
  releasePttCommand();
  if (!protectionIsrReasons) firstTripUs = esp_timer_get_time();
  protectionIsrReasons |= reason;
  pendingProtectionIsrReasons |= reason;
  ++protectionGeneration;
}

void failClosed() {
  portENTER_CRITICAL(&protectionMux);
  if (!failed) {
    failed = true;
    inhibitLocked(softwareTrip);
  }
  portEXIT_CRITICAL(&protectionMux);
  criticalUnknown = true;
  protectionLatched = true;
  relayHv = false;
  relayPttAvailable = false;
}

// Worker-private data. The startup values are copied before task creation.
Frame nextFrame;
Measurements &device = nextFrame.sensors;
ProtectionPeaks ring;
MeasurementCalibration offsets;
float scale = NAN;

void configure(const MeasurementCalibration &c) {
  offsets = c;
  device.setCalibration(c.anodeOffset, c.screenOffset, c.idleValid, c.screenIdle);
}

Reply execute(const Request &request) {
  Reply result;
  switch (request.op) {
    case Op::Configure: configure(request.calibration); break;
    case Op::Scale: scale = request.value; break;
    case Op::Temporary: result.error = device.setTemporaryScreenLimit(); break;
    case Op::Working: result.error = device.setWorkingScreenLimit(request.value); break;
    case Op::Commit:
      if (device.commitScreenCalibration(request.value)) {
        offsets.screenIdle = request.value;
        offsets.idleValid = 1;
      } else {
        result.error = "commit_failed";
      }
      break;
    case Op::Rollback: result.error = device.rollbackScreenCalibration(); break;
    case Op::Status: result.error = device.readCalibrationStatus(result.status); break;
    case Op::Screen: result.error = device.readCalibrationScreen(result.raw); break;
  }
  return result;
}

void collectEvents() {
  portENTER_CRITICAL(&protectionMux);
  const uint32_t epoch = resetEpoch;
  if ((GPIO.in & BIT(INA_CRITICAL_PIN)) == 0 &&
      !(protectionIsrReasons & PROTECTION_CAUSE_CRITICAL_GPIO))
    inhibitLocked(PROTECTION_CAUSE_CRITICAL_GPIO);
  const uint32_t observed = protectionGeneration;
  const bool readStatus = (protectionIsrReasons & PROTECTION_CAUSE_CRITICAL_GPIO) &&
                          nextFrame.generation != observed;
  portEXIT_CRITICAL(&protectionMux);

  if (nextFrame.epoch != epoch) {
    ring.clear();
    nextFrame.peaks = Peaks{};
    nextFrame.causes = 0;
    nextFrame.unknown = false;
    nextFrame.epoch = epoch;
  }
  // Never hold the GPIO lock during I2C. An interrupt during this read
  // has a newer generation and must be acknowledged on the next pass.
  if (readStatus && (!device.configured() || !device.readCriticalFlags()))
    nextFrame.unknown = true;
  const uint16_t flags = device.takeCriticalFlags();
  nextFrame.causes |= flags;
  nextFrame.generation = observed;
  portENTER_CRITICAL(&protectionMux);
  if (flags) {
    inhibitLocked(softwareTrip);
    // A flag consumed here does not require another clear-on-read access.
    // Never acknowledge an IRQ that arrived while the bus was busy.
    if (protectionGeneration == observed + 1u)
      nextFrame.generation = protectionGeneration;
  }
  const uint64_t trip = firstTripUs;
  const bool latched = protectionIsrReasons != 0;
  portEXIT_CRITICAL(&protectionMux);
  if (!latched || ring.frozen()) return;
  ring.freeze(trip ? trip : esp_timer_get_time(), scale);
  for (unsigned i = 0; i < ProtectionPeaks::ChannelCount; ++i)
    nextFrame.peaks.data[i] = ring.value(static_cast<ProtectionPeaks::Channel>(i));
  nextFrame.peaks.power = ring.watts();
}

void pollProtectionMeters() {
  const uint32_t now = millis();
  if (!device.update(now) || ring.frozen()) return;
  // Stamp completion, not the start of a potentially blocking I2C transfer.
  const uint64_t atUs = esp_timer_get_time();
  const MeasurementValue a = device.anode();
  const MeasurementValue s = device.screenRaw();
  const MeasurementValue g = device.grid();
  const MeasurementValue p = device.powerMicroamps();
  if (a.valid && a.sampledAt == now)
    ring.record(atUs, ProtectionPeaks::Anode, a.value + offsets.anodeOffset);
  if (s.valid && s.sampledAt == now && offsets.idleValid)
    ring.record(atUs, ProtectionPeaks::Screen,
                s.value + offsets.screenOffset - offsets.screenIdle);
  if (g.valid && g.sampledAt == now)
    ring.record(atUs, ProtectionPeaks::Grid, g.value + offsets.gridOffset);
  if (p.valid && p.sampledAt == now)
    ring.record(atUs, ProtectionPeaks::Power, p.value + offsets.powerOffset);
}

void publish() {
  const uint32_t now = millis();
  nextFrame.publishedAt = now;
  const MeasurementValue a = device.anode();
  const MeasurementValue s = device.screenRaw();
  portENTER_CRITICAL(&protectionMux);
  lastPublish = now;
  anodeVerified = device.anodeLimitReady();
  samplesValid = a.valid && s.valid;
  anodeAt = a.sampledAt;
  screenAt = s.sampledAt;
  txVerified = device.screenLimitReady() && !device.calibrationTransactionPending();
  if (pttCommandActive && !permitsLocked(false)) releasePttCommand();
  portEXIT_CRITICAL(&protectionMux);
  xQueueOverwrite(frames, &nextFrame);
}

void step() {
  collectEvents();
  pollProtectionMeters();
  collectEvents();
  Request request{};
  const bool received = xQueueReceive(requests, &request, 0) == pdTRUE;
  Reply reply;
  if (received) {
    reply = execute(request);
    collectEvents();
  }
  publish();
  if (received) xQueueOverwrite(replies, &reply);
}

void run(void *) {
  if (MEASUREMENTS_ENABLED) device.begin(measurementConfig);
  device.setCalibration(offsets.anodeOffset, offsets.screenOffset, offsets.idleValid, offsets.screenIdle);
  for (;;) {
    const uint32_t started = millis();
    step();
    const uint32_t elapsed = millis() - started;
    const uint32_t waitMs = elapsed < ProtectionPeaks::pollMs ? ProtectionPeaks::pollMs - elapsed : 1;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(waitMs));
  }
}

// Controller side. A timed-out request is never retried or mistaken for
// the next request. Only a restart may recover a broken transport.
bool refresh() {
  if (failed) return false;
  if (!frames || xQueuePeek(frames, &current, 0) != pdTRUE ||
      millis() - current.publishedAt > maxAgeMs) {
    failClosed();
    return false;
  }
  if (current.epoch != resetEpoch) {
    current.causes = 0;
    current.unknown = false;
    current.peaks = Peaks{};
  }
  return true;
}

bool begin() {
  offsets = measurementCalibration;
  scale = powerScale;
  TaskHandle_t created = nullptr;
  requests = xQueueCreate(1, sizeof(Request));
  replies = xQueueCreate(1, sizeof(Reply));
  frames = xQueueCreate(1, sizeof(Frame));
  if (!requests || !replies || !frames ||
      xTaskCreatePinnedToCore(run, "protection", 6144, nullptr, 5, &created, 1) != pdPASS) {
    if (requests) vQueueDelete(requests);
    if (replies) vQueueDelete(replies);
    if (frames) vQueueDelete(frames);
    requests = replies = frames = nullptr;
    failClosed();
    return false;
  }
  portENTER_CRITICAL(&protectionMux);
  worker = created;
  portEXIT_CRITICAL(&protectionMux);
  if (!worker || xQueuePeek(frames, &current, pdMS_TO_TICKS(maxAgeMs)) != pdTRUE ||
      !current.sensors.configured()) {
    failClosed();
    return false;
  }
  return true;
}

Reply call(const Request &request) {
  if (!failed && requests && worker && xQueueSend(requests, &request, 0) == pdTRUE) {
    xTaskNotifyGive(worker);
    Reply result;
    if (xQueueReceive(replies, &result, pdMS_TO_TICKS(commandTimeoutMs)) == pdTRUE &&
        refresh()) return result;
  }
  failClosed();
  return {"protection_unavailable"};
}

bool resetReadyLocked(uint32_t generation) {
  return !failed && current.epoch == resetEpoch && current.generation == generation &&
         millis() - current.publishedAt <= maxAgeMs && permitsLocked(true);
}

void resetPeaksLocked() {
  ++resetEpoch;
  current.peaks = Peaks{};
  current.causes = 0;
  current.unknown = false;
}

bool setCalibration(const MeasurementCalibration &c) {
  return !call({Op::Configure, 0, c}).error;
}
bool setScale(float value) {
  return !call({Op::Scale, value}).error;
}
const char *setTemporaryScreenLimit() { return call({Op::Temporary}).error; }
const char *setWorkingScreenLimit(float idle) { return call({Op::Working, idle}).error; }
bool commitScreenCalibration(float idle) { return !call({Op::Commit, idle}).error; }
const char *rollbackScreenCalibration() { return call({Op::Rollback}).error; }
const char *readCalibrationStatus(uint16_t &status) {
  const Reply r = call({Op::Status});
  status = r.status;
  return r.error;
}
const char *readCalibrationScreen(float &raw) {
  const Reply r = call({Op::Screen});
  raw = r.raw;
  return r.error;
}
}  // namespace ProtectionTask

const Measurements &measurements = ProtectionTask::current.sensors;
const ProtectionTask::Peaks &protectionPeaks = ProtectionTask::current.peaks;
