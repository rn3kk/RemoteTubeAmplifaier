#!/usr/bin/env python3
"""Compile real IG2 coordinator functions extracted from the firmware against deterministic host mocks."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "esp32-backend/esp32-backend.ino"


def extract_function(source, name):
    match = re.search(r"(?m)^\s*(?:bool|void)\s+(?:IRAM_ATTR\s+)?" +
                      re.escape(name) + r"\s*\([^;]*?\)\s*\{", source)
    if not match:
        raise RuntimeError("missing production function: " + name)
    opening = source.find("{", match.start(), match.end())
    depth = 0
    i = opening
    state = "code"
    while i < len(source):
        ch, nxt = source[i], source[i + 1] if i + 1 < len(source) else ""
        if state == "code":
            if ch == chr(34): state = "string"
            elif ch == chr(39): state = "char"
            elif ch == "/" and nxt == "/": state = "line"
            elif ch == "/" and nxt == "*": state = "block"; i += 1
            elif ch == "{": depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return source[match.start():i + 1]
        elif state == "string":
            if ch == chr(92): i += 1
            elif ch == chr(34): state = "code"
        elif state == "char":
            if ch == chr(92): i += 1
            elif ch == chr(39): state = "code"
        elif state == "line":
            if ch == "\n": state = "code"
        elif state == "block":
            if ch == "*" and nxt == "/": state = "code"; i += 1
        i += 1
    raise RuntimeError("unclosed production function: " + name)


source = SOURCE.read_text(encoding="utf-8")
names = ["releasePttCommand", "criticalProtectionISR", "screenCalibrationTimerISR", "pttReleasedForResetLocked", "setRelay",
         "setScreenCalibrationPending", "loadMeasurementCalibration", "screenCalibrationProtectionClear", "screenCalibrationRunning",
         "releaseScreenCalibrationPtt", "finishScreenCalibration", "updateScreenCalibration", "recoverScreenCalibration",
         "handleScreenCalibration"]
functions = "\n\n".join(extract_function(source, name) for name in names)

prefix = r"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "ScreenCalibration.h"
#include "CheckedPreferences.h"
#define IRAM_ATTR
#define BIT(x) (1u << (x))
#define LOW 0
#define HIGH 1

typedef int gptimer_handle_t;
struct gptimer_alarm_event_data_t {};
struct portMUX_TYPE { int unused; };
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
#define portENTER_CRITICAL_ISR(mux) ((void)(mux))
#define portEXIT_CRITICAL_ISR(mux) ((void)(mux))
portMUX_TYPE protectionMux = {};

uint64_t nowUs = 0;
int64_t esp_timer_get_time() { return static_cast<int64_t>(nowUs); }
uint32_t mockMillis = 0;
uint32_t millis() { return mockMillis; }

struct GpioBank {
  struct Reg { uint64_t *mask; int offset; bool clear;
    Reg &operator=(uint32_t bits) {
      uint64_t shifted = static_cast<uint64_t>(bits) << offset;
      if (clear) *mask &= ~shifted; else *mask |= shifted;
      return *this;
    }
  };
  struct InReg { uint32_t val = 0; } in1, status1;
  uint32_t in = 0, status = 0;
  uint64_t output = 0;
  Reg out_w1ts{&output, 0, false}, out_w1tc{&output, 0, true};
  struct Nested { Reg val; };
  Nested out1_w1ts{{&output, 32, false}}, out1_w1tc{{&output, 32, true}};
} GPIO;
void setPin(int pin, int level) {
  const uint32_t b = BIT(pin >= 32 ? pin - 32 : pin);
  if (pin < 32) { if (level == LOW) GPIO.in &= ~b; else GPIO.in |= b; }
  else { if (level == LOW) GPIO.in1.val &= ~b; else GPIO.in1.val |= b; }
}
int digitalRead(int pin) {
  const uint32_t b = BIT(pin >= 32 ? pin - 32 : pin);
  return pin < 32 ? ((GPIO.in & b) ? HIGH : LOW) : ((GPIO.in1.val & b) ? HIGH : LOW);
}
void digitalWrite(int pin, int level) {
  const uint64_t b = uint64_t(1) << pin;
  if (level == HIGH) GPIO.output |= b; else GPIO.output &= ~b;
}

const int RELAY_ACTIVE_LEVEL=LOW, RELAY_PTT_AVAILABLE_PIN=15, RELAY_3000V_TO_TUBE_PIN=42;
const int INA_CRITICAL_PIN=16, PTT_MONITOR_PIN=17;
const uint32_t POWER_HISTORY_ON=1, POWER_HISTORY_COOLING=2;
const uint8_t PROTECTION_CAUSE_CRITICAL_GPIO=1;
bool protectionInterruptsReady=true, protectionLatched=false, criticalUnknown=false;
volatile uint64_t firstTripUs=0;
volatile uint8_t protectionIsrReasons=0, pendingProtectionIsrReasons=0;
volatile uint32_t protectionGeneration=0;
uint16_t criticalCauses=0;
uint32_t screenCalibrationGeneration=0;
bool restoringHvAfterReset=false;
bool pttMonitorReady=true, powerHistoryStorageOk=true, powerHistoryValid=true;
uint32_t powerHistoryFlags=POWER_HISTORY_ON|POWER_HISTORY_COOLING;
volatile bool pttCommandActive=false, pttCommandStarted=false, pttCommandEnded=false;
volatile uint64_t pttCommandEndUs=0;
volatile bool screenCalibrationTx=false, screenCalibrationTimedOut=false, screenCalibrationInputInterrupted=false;
volatile uint64_t screenCalibrationDeadlineUs=0, screenCalibrationTimerHeartbeatUs=1;
bool screenCalibrationStorageFault=false, screenCalibrationTimerReady=true, screenCalibrationRetryAvailable=false;
ScreenCalibration screenCalibration;

enum AmpState { AMP_OFF, AMP_SOFTSTART, AMP_WARMUP, AMP_READY, AMP_COOLING };
AmpState ampState=AMP_READY;
bool relayHv=true, relayPttAvailable=false;

struct String {
  std::string value;
  String() = default;
  String(const char *s): value(s) {}
  bool operator==(const char *s) const { return value == s; }
  bool operator!=(const char *s) const { return value != s; }
  size_t length() const { return value.size(); }
};
struct MockServer {
  String action, noRf;
  String arg(const char *key) const { return std::strcmp(key,"action")==0 ? action : noRf; }
} command;
int sendErrors=0, sendStates=0;
void sendError(int, const char *) { ++sendErrors; }
void sendState() { ++sendStates; }
void updatePttCooling() {}
bool storePowerHistory(uint32_t) { return true; }

struct MeasurementValue { float value=10; uint32_t sampledAt=0; bool valid=true; };
struct MockMeasurements {
  MeasurementValue a, s;
  bool limitReady=true, transaction=false, tempFail=false, workingFail=false, readFail=false;
  bool commitOk=true;
  int tempCalls=0, workCalls=0, commitCalls=0, rollbackCalls=0, statusCalls=0, rawCalls=0;
  uint16_t status=1;
  float raw=31.0f, committedIdle=0;
  MeasurementValue anode() const { return a; }
  MeasurementValue screenRaw() const { return s; }
  bool anodeLimitReady() const { return limitReady; }
  bool calibrationTransactionPending() const { return transaction; }
  const char *setTemporaryScreenLimit() { ++tempCalls; transaction=true; return tempFail ? "i2c" : nullptr; }
  const char *setWorkingScreenLimit(float) { ++workCalls; transaction=true; return workingFail ? "readback" : nullptr; }
  bool commitScreenCalibration(float idle) { ++commitCalls; if (!commitOk) return false; committedIdle=idle; transaction=false; return true; }
  const char *rollbackScreenCalibration() { ++rollbackCalls; transaction=false; return nullptr; }
  const char *readCalibrationStatus(uint16_t &out) { ++statusCalls; if (readFail) return "sensor"; out=status; return nullptr; }
  const char *readCalibrationScreen(float &out) { ++rawCalls; if (readFail) return "sensor"; out=raw; return nullptr; }
  void setCalibration(float, float, bool, float) {}
} measurements;
namespace ProtectionTask {
bool permit = true;
bool permitsLocked(bool) { return permit; }
void wakeFromISR() {}
}

namespace ProtectionTask {
const char *setTemporaryScreenLimit() { return measurements.setTemporaryScreenLimit(); }
const char *setWorkingScreenLimit(float idle) { return measurements.setWorkingScreenLimit(idle); }
bool commitScreenCalibration(float idle) { return measurements.commitScreenCalibration(idle); }
const char *rollbackScreenCalibration() { return measurements.rollbackScreenCalibration(); }
const char *readCalibrationStatus(uint16_t &s) { return measurements.readCalibrationStatus(s); }
const char *readCalibrationScreen(float &v) { return measurements.readCalibrationScreen(v); }
}

struct MeasurementCalibration { float anodeOffset=0, screenOffset=0, gridOffset=0, powerOffset=0, screenIdle=0; uint32_t idleValid=0; };
MeasurementCalibration measurementCalibration;
MeasurementCalibration screenCalibrationRecovery;
bool screenCalibrationRecoveryAvailable=false;
bool validMeasurementCalibration(const MeasurementCalibration &c) { return std::isfinite(c.screenIdle) && c.screenIdle >= 0; }

struct MockPreferences {
  std::map<std::string, std::vector<unsigned char>> entries;
  bool failWrite=false, mismatchRead=false;
  void (*onMeasureWrite)() = nullptr;
  size_t putBytes(const char *key, const void *data, size_t size) {
    if (failWrite) return 0;
    const unsigned char *p=static_cast<const unsigned char *>(data);
    entries[key]=std::vector<unsigned char>(p,p+size);
    if (std::strcmp(key,"measurecal")==0 && onMeasureWrite) { void (*fn)()=onMeasureWrite; onMeasureWrite=nullptr; fn(); }
    return size;
  }
  size_t getBytesLength(const char *key) { return entries.count(key) ? entries[key].size() : 0; }
  size_t getBytes(const char *key, void *data, size_t size) {
    if (!entries.count(key) || entries[key].size()!=size) return 0;
    std::memcpy(data, entries[key].data(), size);
    if (mismatchRead) static_cast<unsigned char *>(data)[0] ^= 1;
    return size;
  }
} prefs;

void releasePttCommand();
void criticalProtectionISR(void *);
bool screenCalibrationTimerISR(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *);
bool setRelay(int,bool);
bool setScreenCalibrationPending(bool);
void loadMeasurementCalibration();
bool screenCalibrationProtectionClear(uint32_t);
bool screenCalibrationRunning();
void releaseScreenCalibrationPtt();
void finishScreenCalibration();
void updateScreenCalibration();
void recoverScreenCalibration();
void handleScreenCalibration();
void updateCriticalProtection() { if (protectionIsrReasons || pendingProtectionIsrReasons) protectionLatched=true; }
"""

tests = r"""
static void resetState() {
  nowUs=1000000; mockMillis=1000; GPIO.in=0; GPIO.in1.val=0; GPIO.status=0; GPIO.status1.val=0; GPIO.output=0;
  setPin(PTT_MONITOR_PIN,HIGH); setPin(INA_CRITICAL_PIN,HIGH);
  protectionInterruptsReady=true; protectionLatched=false; criticalUnknown=false; protectionIsrReasons=0; pendingProtectionIsrReasons=0; protectionGeneration=0;
  pttMonitorReady=true; powerHistoryStorageOk=true; powerHistoryValid=true; powerHistoryFlags=POWER_HISTORY_ON|POWER_HISTORY_COOLING;
  pttCommandActive=false; pttCommandStarted=false; pttCommandEnded=false; pttCommandEndUs=0;
  screenCalibrationTx=false; screenCalibrationTimedOut=false; screenCalibrationInputInterrupted=false; screenCalibrationDeadlineUs=0; screenCalibrationTimerHeartbeatUs=nowUs;
  screenCalibrationStorageFault=false; screenCalibrationTimerReady=true; screenCalibrationGeneration=0; screenCalibrationRecoveryAvailable=false; screenCalibrationRetryAvailable=false;
  screenCalibration=ScreenCalibration(); ampState=AMP_READY; relayHv=true; relayPttAvailable=false;
  command.action="start"; command.noRf="1"; sendErrors=0; sendStates=0; prefs=MockPreferences();
  measurements=MockMeasurements(); measurements.a={12,mockMillis,true}; measurements.s={31,mockMillis,true};
  measurementCalibration=MeasurementCalibration(); measurementCalibration.screenOffset=0.4f;
}
static bool pttOff() { return (GPIO.output & (uint64_t(1)<<RELAY_PTT_AVAILABLE_PIN)) != 0; }
static void startCalibration() { handleScreenCalibration(); assert(screenCalibrationRunning()); assert(screenCalibrationTx && pttCommandActive); assert(measurements.tempCalls>=1); }
static void addConversion(uint32_t at, float raw) { mockMillis=at; measurements.raw=raw; measurements.status=1; measurements.a.sampledAt=at; measurements.s.sampledAt=at; updateScreenCalibration(); }
static void testStartAndThreePlusOneSecondWindow() {
  resetState(); startCalibration();
  addConversion(3999,31.0f); assert(measurements.rawCalls==0);
  addConversion(4000,31.0f); assert(measurements.rawCalls==0); // first conversion is the CVRF fence at 3 s
  addConversion(4010,31.0f); assert(measurements.rawCalls==1);
  addConversion(4020,32.0f); assert(measurements.rawCalls==1);
  addConversion(4030,32.0f); assert(measurements.rawCalls==2);
  mockMillis=5000; measurements.a.sampledAt=5000; measurements.s.sampledAt=5000; updateScreenCalibration();
  assert(!screenCalibrationRunning() && !screenCalibrationTx && pttOff());
  assert(measurements.commitCalls==1 && std::fabs(measurements.committedIdle-31.9f)<0.01f);
  assert(measurements.workCalls==1 && !screenCalibrationStorageFault);
  assert(prefs.getBytesLength("screen_pending")==sizeof(uint32_t));
  uint32_t pending=9; assert(prefs.getBytes("screen_pending",&pending,sizeof(pending))==sizeof(pending) && pending==0);
}
static void testDuplicateStartAndCancel() {
  resetState(); startCalibration(); handleScreenCalibration(); assert(sendErrors==1 && measurements.tempCalls==1);
  mockMillis=1200; command.action="cancel"; handleScreenCalibration();
  assert(!screenCalibrationRunning() && !screenCalibrationTx && pttOff());
  assert(measurements.commitCalls==0 && measurements.rollbackCalls==1);
  uint32_t pending=9; assert(prefs.getBytes("screen_pending",&pending,sizeof(pending))==sizeof(pending) && pending==0);
}
static void testIndependentWatchdogTimeout() {
  resetState(); startCalibration();
  nowUs=screenCalibrationDeadlineUs; screenCalibrationTimerISR(0,nullptr,nullptr);
  assert(screenCalibrationTimedOut && !screenCalibrationTx && !pttCommandActive && pttOff());
  mockMillis=1300; updateScreenCalibration();
  assert(!screenCalibrationRunning() && !screenCalibrationTx && pttOff());
  assert(measurements.commitCalls==0 && measurements.rollbackCalls==1);
}
static void testNvsFailureBlocksAndSurvivesRestart() {
  resetState(); startCalibration();
  mockMillis=4000; addConversion(4000,31.0f); addConversion(4010,31.2f); addConversion(4020,31.2f); addConversion(4030,31.2f);
  prefs.failWrite=true; mockMillis=5000; measurements.a.sampledAt=5000; measurements.s.sampledAt=5000; updateScreenCalibration();
  assert(!screenCalibrationRunning() && !screenCalibrationTx && pttOff());
  assert(screenCalibrationStorageFault && measurements.commitCalls==0);
  // The earlier durable pending marker prevents a restart from trusting calibration.
  prefs.failWrite=false; loadMeasurementCalibration();
  assert(screenCalibrationStorageFault && measurementCalibration.idleValid==0);
}
static void injectCriticalIsr() { criticalProtectionISR(nullptr); }
static void testProtectionIsrDuringNvsWriteFailsClosed() {
  resetState(); startCalibration();
  mockMillis=4000; addConversion(4000,31.0f); addConversion(4010,31.2f); addConversion(4020,31.2f); addConversion(4030,31.2f);
  prefs.onMeasureWrite=injectCriticalIsr;
  mockMillis=5000; measurements.a.sampledAt=5000; measurements.s.sampledAt=5000; updateScreenCalibration();
  assert(protectionGeneration!=screenCalibrationGeneration);
  assert(screenCalibrationStorageFault && !screenCalibrationTx && pttOff());
  assert(measurements.commitCalls==1); // commit is detected as raced and then fail-closed marker is set
  uint32_t pending=0; assert(prefs.getBytes("screen_pending",&pending,sizeof(pending))==sizeof(pending) && pending==1);
  loadMeasurementCalibration();
  assert(screenCalibrationStorageFault && measurementCalibration.idleValid==0);
}

static void testFirstCalibrationPendingRetryStaysBlockedUntilSuccess() {
  resetState();
  uint32_t marker=1;
  assert(prefs.putBytes("screen_pending",&marker,sizeof(marker))==sizeof(marker));
  loadMeasurementCalibration();
  assert(screenCalibrationStorageFault && screenCalibrationRetryAvailable);
  command.action="start"; command.noRf="1";
  startCalibration();
  command.action="cancel"; handleScreenCalibration();
  assert(screenCalibrationStorageFault && screenCalibrationRetryAvailable);
  assert(measurements.rollbackCalls==1 && pttOff());
  marker=0; assert(prefs.getBytes("screen_pending",&marker,sizeof(marker))==sizeof(marker) && marker==1);
  command.action="start"; startCalibration();
  addConversion(4000,31.0f); addConversion(4010,31.0f);
  addConversion(4020,32.0f); addConversion(4030,32.0f);
  mockMillis=5000; measurements.a.sampledAt=5000; measurements.s.sampledAt=5000; updateScreenCalibration();
  assert(measurements.commitCalls==1 && !screenCalibrationStorageFault && !screenCalibrationRetryAvailable);
  marker=1; assert(prefs.getBytes("screen_pending",&marker,sizeof(marker))==sizeof(marker) && marker==0);
}
static void testSensorFailureDoesNotCommit() {
  resetState(); startCalibration();
  measurements.readFail=true; mockMillis=4000; updateScreenCalibration();
  assert(!screenCalibrationTx && pttOff());
  assert(measurements.commitCalls==0 && screenCalibrationStorageFault==false);
}
int main() {
  testStartAndThreePlusOneSecondWindow();
  testDuplicateStartAndCancel();
  testIndependentWatchdogTimeout();
  testNvsFailureBlocksAndSurvivesRestart();
  testProtectionIsrDuringNvsWriteFailsClosed();
  testSensorFailureDoesNotCommit();
  testFirstCalibrationPendingRetryStaysBlockedUntilSuccess();
}
"""

with tempfile.TemporaryDirectory(prefix="ig2-coordinator-") as temp_dir:
    cpp = Path(temp_dir) / "ig2_coordinator_test.cpp"
    binary = Path(temp_dir) / "ig2_coordinator_test"
    cpp.write_text(prefix + "\n\n" + functions + "\n\n" + tests, encoding="utf-8")
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "esp32-backend"), str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("IG2 coordinator host integration tests passed")
