// A silent bus and an invalid frame must not be treated alike when assigning an ID.
constexpr int STS_SILENT = -1;
constexpr int STS_INVALID = -2;

int stsTransfer(uint8_t id, uint8_t inst, const uint8_t *params, uint8_t paramsLen,
                bool wantReply = false, uint8_t *reply = nullptr, uint8_t replyMax = 0) {
  uint8_t packet[32];
  uint8_t n = 0;
  packet[n++] = 0xFF;
  packet[n++] = 0xFF;
  packet[n++] = id;
  packet[n++] = paramsLen + 2;  // инструкция + параметры + контрольная сумма
  packet[n++] = inst;
  for (uint8_t i = 0; i < paramsLen && n < sizeof(packet) - 1; i++)
    packet[n++] = params[i];
  uint8_t sum = 0;
  for (uint8_t i = 2; i < n; i++)
    sum += packet[i];
  packet[n++] = ~sum;

  // The protocol has no sequence number. Drain stale bytes and leave
  // another reply window before retrying the same address after a timeout.
  static int timedOutId = -1;
  static uint32_t timedOutAt = 0;
  if (id == timedOutId && millis() - timedOutAt < STS_REPLY_TIMEOUT_MS)
    delay(STS_REPLY_TIMEOUT_MS);
  timedOutId = -1;
  int stale = Serial1.available();
  while (stale-- > 0)
    Serial1.read();
  if (Serial1.write(packet, n) != n) return STS_INVALID;
  Serial1.flush();
  if (!wantReply) {
    delay(2);
    return 0;
  }

  uint8_t buf[64];
  unsigned got = 0;
  const uint32_t start = micros();
  while (micros() - start < STS_REPLY_TIMEOUT_MS * 1000u && got < sizeof(buf)) {
    const int c = Serial1.read();
    if (c < 0) {
      vTaskDelay(1);
      continue;
    }
    buf[got++] = static_cast<uint8_t>(c);
    const unsigned size = 6u + replyMax;
    if (got < size) continue;
    const uint8_t *frame = buf + got - size;
    if (frame[0] != 0xff || frame[1] != 0xff || frame[2] != id ||
        frame[3] != replyMax + 2 || frame[4] != 0)
      continue;
    uint8_t check = 0;
    for (unsigned i = 2; i < size; ++i) check += frame[i];
    if (check != 0xff) continue;
    if (reply) memcpy(reply, frame + 5, replyMax);
    return replyMax;
  }
  timedOutId = id;
  timedOutAt = millis();
  const bool echoOnly = got == n && memcmp(buf, packet, n) == 0;
  return got == 0 || echoOnly ? STS_SILENT : STS_INVALID;
}

bool stsWriteByte(uint8_t id, uint8_t reg, uint8_t value) {
  uint8_t params[2] = {reg, value};
  return stsTransfer(id, STS_INST_WRITE, params, sizeof(params)) == 0;
}

bool stsPing(uint8_t id) {
  return stsTransfer(id, STS_INST_PING, nullptr, 0, true) >= 0;
}

bool stsWriteWord(uint8_t id, uint8_t reg, int value) {
  uint8_t params[3] = {reg, lowByte(value), highByte(value)};
  return stsTransfer(id, STS_INST_WRITE, params, sizeof(params)) == 0;
}

// Два байта из регистра привода (0..65535) или -1, если он не ответил
int stsReadWord(uint8_t id, uint8_t reg) {
  uint8_t params[2] = {reg, 2};
  uint8_t data[2];
  if (stsTransfer(id, STS_INST_READ, params, sizeof(params), true, data, sizeof(data)) != 2)
    return -1;
  return data[0] | (data[1] << 8);
}

// Текущее положение привода или -1, если он не ответил
int stsReadPosition(uint8_t id) {
  return stsReadWord(id, STS_REG_POSITION);
}

// Байт из регистра привода или -1, если он не ответил
int stsReadByte(uint8_t id, uint8_t reg) {
  uint8_t params[2] = {reg, 1};
  uint8_t data[1];
  if (stsTransfer(id, STS_INST_READ, params, sizeof(params), true, data, sizeof(data)) != 1)
    return -1;
  return data[0];
}

// Цель положения; в многооборотном режиме может быть отрицательной, знак передаётся 15-м битом
bool writeServoPosition(uint8_t id, int position, uint16_t speed) {
  int goal = abs(position) | (position < 0 ? 0x8000 : 0);
  uint8_t params[8] = {
    STS_REG_ACC,
    SERVO_ACC,
    lowByte(goal), highByte(goal),
    0, 0,  // время не задаём - движение по скорости
    lowByte(speed), highByte(speed),
  };
  return stsTransfer(id, STS_INST_WRITE, params, sizeof(params)) == 0;
}

int readSwitchPos() {
  const int raw = stsReadPosition(SERVO_ID_SWITCH);
  return raw < 0 ? -1 : raw % 4096;
}

bool ensureSwitchMultiTurn() {
  const int mode = stsReadByte(SERVO_ID_SWITCH, STS_REG_MODE);
  const int minAngle = stsReadWord(SERVO_ID_SWITCH, STS_REG_MIN_ANGLE);
  const int maxAngle = stsReadWord(SERVO_ID_SWITCH, STS_REG_MAX_ANGLE);
  if (mode < 0 || minAngle < 0 || maxAngle < 0)
    return false;
  if (mode == STS_MODE_POSITION && minAngle == 0 && maxAngle == 0)
    return true;

  if (!stsWriteByte(SERVO_ID_SWITCH, STS_REG_LOCK, 1)) return false;
  if (!stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_POSITION)) return false;
  if (!stsWriteWord(SERVO_ID_SWITCH, STS_REG_MIN_ANGLE, 0)) return false;
  if (!stsWriteWord(SERVO_ID_SWITCH, STS_REG_MAX_ANGLE, 0)) return false;
  return stsReadByte(SERVO_ID_SWITCH, STS_REG_MODE) == STS_MODE_POSITION &&
         stsReadWord(SERVO_ID_SWITCH, STS_REG_MIN_ANGLE) == 0 &&
         stsReadWord(SERVO_ID_SWITCH, STS_REG_MAX_ANGLE) == 0;
}

int resetSwitchCounterAtCurrentAngle() {
  if (!ensureSwitchMultiTurn() || stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0)
    return -1;
  int angle = readSwitchPos();
  if (angle < 0)
    return -1;

  if (!stsWriteByte(SERVO_ID_SWITCH, STS_REG_LOCK, 1)) return -1;
  if (!stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_STEP)) return -1;
  if (!stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_POSITION)) return -1;
  delay(5);
  if (stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0)
    return -1;
  angle = readSwitchPos();
  if (angle < 0)
    return -1;

  return angle;
}

enum class ServoOp { Poll, Retune, Target, Prepare, Feedback, Probe, ChangeId };
enum class ServoStatus { Ok, Missing, Occupied, Failed, Moving };
struct ServoJob {
  ServoOp op;
  int id = 0;
  int target = 0;
  int cap = -1;
  int vario = -1;
  int angle = -1;
  int moving = -1;
  ServoStatus status = ServoStatus::Ok;
  SwitchCommandType preparation = SWITCH_CMD_HOME;
  bool readCap = false;
  bool readVario = false;
};

// Called only by the UART task. No amplifier state or HTTP objects here.
void performServoJob(ServoJob &job) {
  switch (job.op) {
    case ServoOp::Poll:
      job.cap = stsReadPosition(SERVO_ID_CAP);
      job.vario = stsReadPosition(SERVO_ID_VARIO);
      job.angle = readSwitchPos();
      break;
    case ServoOp::Retune:
      if (job.readCap) job.cap = stsReadPosition(SERVO_ID_CAP);
      if (job.readVario) job.vario = stsReadPosition(SERVO_ID_VARIO);
      break;
    case ServoOp::Target:
      if (!writeServoPosition(job.id, job.target,
            job.id == SERVO_ID_SWITCH ? SWITCH_SERVO_SPEED : SERVO_SPEED))
        job.status = ServoStatus::Failed;
      break;
    case ServoOp::Prepare:
      if (job.preparation == SWITCH_CMD_HOME) {
        job.angle = readSwitchPos();
        job.moving = stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING);
        if (job.angle < 0 || job.moving < 0) {
          job.status = ServoStatus::Missing;
          break;
        }
        if (job.moving != 0) {
          job.status = ServoStatus::Moving;
          break;
        }
      }
      job.angle = resetSwitchCounterAtCurrentAngle();
      if (job.angle < 0) job.status = ServoStatus::Failed;
      break;
    case ServoOp::Feedback:
      job.moving = stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING);
      job.angle = readSwitchPos();
      break;
    case ServoOp::Probe:
      if (stsPing(job.id)) job.angle = stsReadPosition(job.id);
      else job.status = ServoStatus::Missing;
      break;
    case ServoOp::ChangeId:
      if (!stsPing(job.id)) {
        job.status = ServoStatus::Missing;
      } else if (stsTransfer(job.target, STS_INST_PING, nullptr, 0, true) != STS_SILENT ||
                 stsTransfer(job.target, STS_INST_PING, nullptr, 0, true) != STS_SILENT) {
        job.status = ServoStatus::Occupied;
      } else {
        const bool unlocked = stsWriteByte(job.id, STS_REG_LOCK, 0);
        const bool changed = unlocked && stsWriteByte(job.id, STS_REG_ID, job.target);
        const bool locked = stsWriteByte(changed ? job.target : job.id, STS_REG_LOCK, 1);
        if (!changed || !locked || !stsPing(job.target)) job.status = ServoStatus::Failed;
      }
      break;
  }
}

namespace ServoBus {
// One outstanding job per producer. A manual scan submits just one ID at a
// time so normal traffic can run between probes. All queue items are values.
QueueHandle_t requests = nullptr;
QueueHandle_t controlResults = nullptr;
QueueHandle_t serviceResults = nullptr;
bool busy = false;  // controller only

void processRequest(ServoJob &job) {
  performServoJob(job);
  const bool service = job.op == ServoOp::Probe || job.op == ServoOp::ChangeId;
  xQueueOverwrite(service ? serviceResults : controlResults, &job);
}

void run(void *) {
  ServoJob job{};
  for (;;) {
    if (xQueueReceive(requests, &job, portMAX_DELAY) == pdTRUE)
      processRequest(job);
  }
}

bool begin() {
  requests = xQueueCreate(2, sizeof(ServoJob));
  controlResults = xQueueCreate(1, sizeof(ServoJob));
  serviceResults = xQueueCreate(1, sizeof(ServoJob));
  if (requests && controlResults && serviceResults &&
      xTaskCreatePinnedToCore(run, "servo", 4096, nullptr, 1, nullptr, 1) == pdPASS)
    return true;
  if (requests) vQueueDelete(requests);
  if (controlResults) vQueueDelete(controlResults);
  if (serviceResults) vQueueDelete(serviceResults);
  requests = controlResults = serviceResults = nullptr;
  return false;
}

bool submit(const ServoJob &job) {
  if (busy || !requests || xQueueSend(requests, &job, 0) != pdTRUE) return false;
  busy = true;
  return true;
}

bool take(ServoJob &job) {
  if (!busy || xQueueReceive(controlResults, &job, 0) != pdTRUE) return false;
  busy = false;
  return true;
}

// Only the synchronous HTTP task waits for its own service response.
bool service(ServoJob &job) {
  return requests && xQueueSend(requests, &job, 0) == pdTRUE &&
         xQueueReceive(serviceResults, &job, portMAX_DELAY) == pdTRUE;
}
}  // namespace ServoBus
