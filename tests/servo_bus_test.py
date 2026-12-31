"""Compile the actual servo worker and controller against a clocked UART and queues."""
from pathlib import Path
import subprocess
import tempfile

base = Path(__file__).resolve().parents[1] / "esp32-backend"
source = (base / "esp32-backend.ino").read_text()


def part(start, stop):
    pos = source.index(start)
    return source[pos:source.index(stop, pos)]


prefix = r"""
#include "ControlLogic.h"
#include "SwitchLogic.h"
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <vector>
#include <string>
using String = std::string;
constexpr int LOW = 0;
uint32_t clockUs = 1000000;
uint32_t micros() { return clockUs; }
uint32_t millis() { return clockUs / 1000; }
void delay(unsigned ms) { clockUs += 1000 * ms; }
void vTaskDelay(unsigned ticks) { delay(ticks); }
uint8_t lowByte(int x) { return x & 255; }
uint8_t highByte(int x) { return (x >> 8) & 255; }
int digitalRead(int) { return LOW; }
void appLogPrintf(const char *, ...) {}
uint32_t pttOffSince = 0;
bool lfBoost = false, lfSwitching = false;
constexpr int RELAY_LF_BOOST_PIN = 40;
int lfWrites = 0;
void setRelay(int pin, bool on) {
  assert(pin == RELAY_LF_BOOST_PIN && on == lfBoost);
  ++lfWrites;
}
void updatePtt() {}
bool transceiverTransmitting() { return false; }
void startAmpPowerSequence() {}
ControlMode controlMode = ControlMode::Manual;
int currentFreqKhz = 0, currentSwitch = 0, currentCap = -1, currentVario = -1;
int autoAppliedFreqKhz = 0;
bool autoSwitchRecoveryPending = false;
enum { AMP_OFF, AMP_READY } ampState = AMP_OFF;
Point *findPoint(int) { return nullptr; }
struct Queue {
  std::deque<std::vector<unsigned char>> items;
  size_t size, capacity;
};
using QueueHandle_t = Queue *;
constexpr int pdTRUE = 1, pdPASS = 1, portMAX_DELAY = -1;
QueueHandle_t xQueueCreate(size_t count, size_t size) { return new Queue{{},size,count}; }
void vQueueDelete(Queue *q) { delete q; }
int xTaskCreatePinnedToCore(void (*)(void *), const char *, int, void *, int, void *, int) { return pdPASS; }
int xQueueSend(Queue *q, const void *value, int wait) {
  assert(wait == 0);
  if (q->items.size() == q->capacity) return 0;
  auto bytes = static_cast<const unsigned char *>(value);
  q->items.emplace_back(bytes, bytes + q->size);
  return pdTRUE;
}
int xQueueOverwrite(Queue *q, const void *value) {
  assert(q->items.empty());
  return xQueueSend(q, value, 0);
}
int xQueueReceive(Queue *q, void *out, int wait) {
  assert(wait == 0);
  if (q->items.empty()) return 0;
  memcpy(out, q->items.front().data(), q->size);
  q->items.pop_front();
  return pdTRUE;
}
"""
constants = (part("const uint8_t SERVO_ID_CAP", "// Один модуль") +
             part("const uint8_t SERVO_ID_SWITCH", "// При выключении анодное") +
             part("const uint32_t SERVO_POLL_MS", "\n") + "\n" +
             part("const uint8_t STS_INST_PING", "WebServer server") +
             part("enum SwitchOperation", "// Загрузка файлов") +
             part("int servoCapPos = -1;", "uint32_t lastServoPoll") +
             "uint32_t lastServoPoll = 0;\n")
uart = r"""
struct FakeUart {
  std::deque<uint8_t> bytes;
  std::vector<int> addresses;
  bool online[254]{};
  int pos[254]{};
  int badId = -1, wrongId = -1, errorId = -1;
  unsigned writes = 0, replyDelay = 0;
  uint32_t readyAt = 0;
  int available() { return clockUs >= readyAt ? int(bytes.size()) : 0; }
  int read() {
    if (!available()) return -1;
    int b = bytes.front();
    bytes.pop_front();
    return b;
  }
  void flush() {}
  size_t write(const uint8_t *p, size_t n) {
    assert(n == p[3] + 4u);
    uint8_t sum = 0;
    for (size_t i=2; i<n; ++i) sum += p[i];
    assert(sum == 255);
    const int id = p[2];
    addresses.push_back(id);
    readyAt = clockUs + replyDelay;
    bytes.insert(bytes.end(), p, p+n); // half duplex echo
    if (!online[id]) return n;
    if (p[4] == STS_INST_WRITE) {
      ++writes;
      if (p[5] == STS_REG_ID) {
        online[id] = false;
        online[p[6]] = true;
      }
      return n;
    }
    int len = p[4] == STS_INST_READ ? p[6] : 0;
    uint8_t rid = id == wrongId ? id + 1 : id;
    uint8_t error = id == errorId ? 4 : 0;
    bytes.insert(bytes.end(), {255,255,rid,uint8_t(len+2),error});
    sum = rid + len + 2 + error;
    if (len) {
      int value = p[5] == STS_REG_POSITION ? pos[id] : 0;
      bytes.push_back(lowByte(value));
      sum += lowByte(value);
      if (len == 2) {
        bytes.push_back(highByte(value));
        sum += highByte(value);
      }
    }
    bytes.push_back(uint8_t(~sum) ^ (id == badId ? 1 : 0));
    return n;
  }
} Serial1;
#include "ServoBus.inc"
"""
controller = (part("struct ServoTarget", "void moveServos") +
              part("void startRetune(", "// Перестройка КПЕ и вариометра в положения") +
              part("bool lfTarget =", "bool transceiverTransmitting()") +
              part("void checkRetune(", "// Сколько секунд") +
              '\n#include "SwitchControl.inc"\n' +
              part("void pollServos()", "const char *jsonBool") +
              part("int parseServoId(", "// Сервис: меняет ID"))
checks = r"""
void complete(ServoOp op) {
  ServoJob job{};
  assert(xQueueReceive(ServoBus::requests, &job, 0));
  assert(job.op == op);
  ServoBus::processRequest(job);
}
int main() {
  assert(ServoBus::begin());
  assert(parseServoId("0")==0 && parseServoId("253")==253);
  assert(parseServoId("254")==-1 && parseServoId("abc")==-1 && parseServoId("")==-1);
  auto &u = Serial1;
  u.online[1]=u.online[2]=u.online[3]=true;
  u.pos[1]=321; u.pos[2]=777;
  serviceDrives();
  const auto before = micros();
  for (int i=0; i<100; ++i) serviceDrives();
  assert(micros()==before && u.addresses.empty() && ServoBus::requests->items.size()==1);
  complete(ServoOp::Poll);
  assert((u.addresses == std::vector<int>{1,2,3}));
  pttOffSince = millis();
  serviceDrives();
  assert(!switchMoving);
  delay(PTT_RELEASE_MS - 1);
  serviceDrives();
  assert(!switchMoving);
  delay(1);
  serviceDrives();
  assert(servoCapPos==321 && servoVarioPos==777 && switchMoving);
  complete(ServoOp::Prepare);
  serviceDrives();
  assert(switchHomeChecking && !switchHomeKnown);
  serviceDrives();
  delay(60);
  serviceDrives();
  complete(ServoOp::Feedback);
  serviceDrives();
  assert(switchHomeKnown && currentSwitch==1);
  startRetune(capRetune, 321);
  serviceDrives();
  complete(ServoOp::Target);
  serviceDrives();
  complete(ServoOp::Retune);
  startRetune(capRetune, 400);
  startRetune(capRetune, 321);
  serviceDrives();
  assert(capRetune.moving); // a pre-write reading cannot finish a new move
  complete(ServoOp::Target);
  serviceDrives();
  complete(ServoOp::Retune);
  serviceDrives();
  assert(!capRetune.moving && !capRetune.failed);
  assert(setSwitch(2));
  serviceDrives();
  complete(ServoOp::Prepare);
  serviceDrives();
  complete(ServoOp::Target);
  assert(switchMoving && currentSwitch==1);
  u.online[3]=false;
  delay(SWITCH_CHECK_MS);
  serviceDrives();
  complete(ServoOp::Feedback);
  serviceDrives();
  assert(servoSwitchPos==-1 && !switchHomeKnown && switchFailed);
  u.online[3]=true;
  delay(1000);
  serviceDrives();
  complete(ServoOp::Poll);
  serviceDrives();
  assert(!switchHomeKnown && switchMoving);
  complete(ServoOp::Prepare);
  switchShutdownReturnPending=true;
  serviceDrives();
  assert(!switchMoving && !switchHomeKnown && !ServoBus::busy);
  u.replyDelay=6000;
  assert(stsReadPosition(1)==-1);
  u.pos[1]=987;
  u.replyDelay=1000;
  assert(stsReadPosition(1)==987);
  u.replyDelay=0;
  u.badId=2;
  assert(stsReadPosition(2)==-1);
  u.badId=-1; u.wrongId=2;
  assert(stsReadPosition(2)==-1);
  u.wrongId=-1; u.errorId=2;
  assert(stsReadPosition(2)==-1);
  u.errorId=-1;
  assert(!stsPing(253)); // echo only
  int found = 0;
  for (int id=0; id<=STS_MAX_ID; ++id) {
    ServoJob scan{ServoOp::Probe,id};
    assert(xQueueSend(ServoBus::requests, &scan, 0));
    if (id==10) assert(ServoBus::submit({ServoOp::Poll}));
    complete(ServoOp::Probe);
    assert(xQueueReceive(ServoBus::serviceResults, &scan, 0));
    assert(scan.id == id);
    if (scan.status==ServoStatus::Ok) ++found;
    if (id==10) {
      complete(ServoOp::Poll);
      ServoJob poll{};
      assert(ServoBus::take(poll) && poll.op==ServoOp::Poll && poll.cap==987);
    }
  }
  assert(found==3);
  ServoJob probe{ServoOp::Probe, 2};
  performServoJob(probe);
  assert(probe.status==ServoStatus::Ok && probe.angle==777);
  const auto writes=u.writes;
  ServoJob occupied{ServoOp::ChangeId,1,2};
  performServoJob(occupied);
  assert(occupied.status==ServoStatus::Occupied && writes==u.writes);
  u.badId=2;
  ServoJob corrupt{ServoOp::ChangeId,1,2};
  performServoJob(corrupt);
  assert(corrupt.status==ServoStatus::Occupied && writes==u.writes);
  u.badId=-1;
  ServoJob change{ServoOp::ChangeId,1,4};
  performServoJob(change);
  assert(change.status==ServoStatus::Ok && u.online[4] && !u.online[1]);
  clockUs = 0xfffffff0u;
  setLfBoost(true);
  assert(lfSwitching && !lfBoost);
  clockUs += 29999;
  updateLfBoost();
  assert(!lfBoost && !lfWrites);
  ++clockUs;
  updateLfBoost();
  assert(lfBoost && !lfSwitching && lfWrites==1);
  vQueueDelete(ServoBus::requests);
  vQueueDelete(ServoBus::controlResults);
  vQueueDelete(ServoBus::serviceResults);
}
"""
with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / "servo"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(base),
                    "-x", "c++", "-", "-o", str(exe)], check=True, text=True,
                   input=prefix + constants + uart + controller + checks)
    subprocess.run([str(exe)], check=True)
