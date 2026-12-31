#!/usr/bin/env python3
"""Extract and compile actual stage 03 production functions against host GPIO/INA mocks."""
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
names = ["releasePttCommand", "criticalProtectionISR", "pttMonitorISR",
         "initializeCriticalProtectionInterrupts", "pttReleasedForResetLocked", "setRelay",
         "updateCriticalProtection", "handleProtectionReset"]
functions = "\n\n".join(extract_function(source, name) for name in names)

prefix = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#define IRAM_ATTR
#define LOW 0
#define HIGH 1
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_INTR_FLAG_IRAM 1
#define GPIO_INTR_NEGEDGE 1
#define BIT(x) (1u << (x))
typedef int gpio_num_t;
typedef int esp_err_t;
typedef void (*gpio_isr_t)(void *);
struct portMUX_TYPE { int unused; };
#define portMUX_INITIALIZER_UNLOCKED {0}
portMUX_TYPE protectionMux = portMUX_INITIALIZER_UNLOCKED;
int criticalExitCount = 0, injectOnCriticalExit = 0, pressOnExit = 0;
gpio_isr_t registered16 = nullptr, registered43 = nullptr;
bool failInstall = false;
int failHandlerPin = -1;
int pinLevel[64] = {};
uint64_t outputHigh = 0, outputLowWrites = 0;
uint32_t mockNow = 100;
int currentCore = 1, protectionInterruptCore = -1;
struct GpioBank {
  struct Reg { uint64_t *mask; int offset; bool clear;
    Reg &operator=(uint32_t bits) {
      uint64_t shifted = static_cast<uint64_t>(bits) << offset;
      if (clear) { *mask &= ~shifted; outputLowWrites |= shifted; }
      else *mask |= shifted;
      return *this;
    }
  };
  struct InReg { uint32_t val = 0; } in1, status1;
  uint32_t in = 0, status = 0;
  Reg out_w1ts{&outputHigh,0,false}, out_w1tc{&outputHigh,0,true};
  struct Nested { Reg val; };
  Nested out1_w1ts{{&outputHigh,32,false}}, out1_w1tc{{&outputHigh,32,true}};
} GPIO;
void criticalProtectionISR(void *);
void criticalProtectionISR(void *);
void setPin(int pin, int level) {
  pinLevel[pin] = level;
  uint32_t bit = BIT(pin >= 32 ? pin - 32 : pin);
  if (pin < 32) { if (level == LOW) GPIO.in &= ~bit; else GPIO.in |= bit; }
  else { if (level == LOW) GPIO.in1.val &= ~bit; else GPIO.in1.val |= bit; }
}
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) do { (void)(mux); ++criticalExitCount; if (pressOnExit == criticalExitCount) setPin(PTT_MONITOR_PIN,LOW); if (injectOnCriticalExit == criticalExitCount) { setPin(16, LOW); GPIO.status |= BIT(16); criticalProtectionISR(nullptr); } } while (0)
#define portENTER_CRITICAL_ISR(mux) ((void)(mux))
#define portEXIT_CRITICAL_ISR(mux) ((void)(mux))
const int RELAY_ACTIVE_LEVEL = LOW, RELAY_PTT_AVAILABLE_PIN = 15;
const int RELAY_3000V_TO_TUBE_PIN = 42, INA_CRITICAL_PIN = 16;
const int PTT_MONITOR_PIN = 17;
const uint32_t POWER_HISTORY_ON = 1, POWER_HISTORY_COOLING = 2;
bool restoringHvAfterReset=false;
bool pttMonitorReady = true, powerHistoryStorageOk = true, powerHistoryValid = true;
volatile bool screenCalibrationTx=false, screenCalibrationTimedOut=false, screenCalibrationInputInterrupted=false;
volatile uint64_t screenCalibrationDeadlineUs=0;
bool screenCalibrationStorageFault=false;
uint32_t powerHistoryFlags = POWER_HISTORY_ON | POWER_HISTORY_COOLING;
volatile bool pttCommandActive = false, pttCommandStarted = false, pttCommandEnded = false;
volatile uint64_t pttCommandEndUs = 0;
int64_t esp_timer_get_time() { return static_cast<int64_t>(mockNow) * 1000; }
const uint8_t PROTECTION_CAUSE_CRITICAL_GPIO = 0x01;
const uint16_t PROTECTION_CAUSE_GPIO16 = 1u << 14;
bool protectionLatched = false, criticalUnknown = false, protectionInterruptsReady = false;
uint16_t criticalCauses = 0;
volatile uint64_t firstTripUs=0;
struct PeakMock { bool cleared=false; void clear(){cleared=true;} } protectionPeaks;
namespace ProtectionTask {
struct Frame { uint16_t causes=0; bool unknown=false; } current;
}

namespace ProtectionTask {
bool failed = false, ready = true;
bool resetReadyLocked(uint32_t) { return ready; }
void resetPeaksLocked() { protectionPeaks.clear(); }
}

namespace ProtectionTask {
bool permit = true;
bool permitsLocked(bool) { return permit; }
void wakeFromISR() {}
}

volatile uint8_t protectionIsrReasons = 0, pendingProtectionIsrReasons = 0;
volatile uint32_t protectionGeneration = 0;
esp_err_t gpio_install_isr_service(int) { return failInstall ? ESP_FAIL : ESP_OK; }
esp_err_t gpio_set_intr_type(gpio_num_t,int) { return ESP_OK; }
esp_err_t gpio_isr_handler_add(gpio_num_t pin,gpio_isr_t isr,void *) {
  if (pin == failHandlerPin) return ESP_FAIL;
  if (pin == INA_CRITICAL_PIN) registered16 = isr;
  if (pin == 43) registered43 = isr;
  return ESP_OK;
}
esp_err_t gpio_isr_handler_remove(gpio_num_t pin) {
  if (pin == INA_CRITICAL_PIN) registered16 = nullptr;
  if (pin == 43) registered43 = nullptr;
  return ESP_OK;
}
esp_err_t gpio_intr_disable(gpio_num_t) { return ESP_OK; }
int gpio_get_level(gpio_num_t pin) { return pinLevel[pin]; }
int digitalRead(int pin) { return pinLevel[pin]; }
void digitalWrite(int pin, int level) {
  uint64_t bit = uint64_t(1) << pin;
  if (level == HIGH) outputHigh |= bit;
  else { outputHigh &= ~bit; outputLowWrites |= bit; }
}

int xPortGetCoreID() { return currentCore; }
uint32_t millis() { return mockNow; }
struct MeasurementValue { float value=0; bool valid=true; uint32_t sampledAt=100; };
struct MockMeasurements {
  uint16_t flags=0; bool enabled=true, readOk=true;
  bool configured() const { return enabled; }
  bool readCriticalFlags() { return readOk; }
  uint16_t takeCriticalFlags() { uint16_t v=flags; flags=0; return v; }
  MeasurementValue anode() const { return {}; }
  MeasurementValue screenRaw() const { return {}; }
  bool anodeLimitReady() const { return true; }
  bool screenLimitReady() const { return true; }
  bool calibrationTransactionPending() const { return false; }
} measurements;
struct MeasurementCalibration { float anodeOffset=0, screenOffset=0, screenIdle=0; uint32_t idleValid=0; };
MeasurementCalibration measurementCalibration;
enum AmpState { AMP_OFF, AMP_SOFTSTART, AMP_WARMUP, AMP_READY, AMP_COOLING };
AmpState ampState=AMP_READY;
bool relayHv=true, relayPttAvailable=true;
int sendErrorCount=0; std::string lastError; bool requestPttEnable=false;
void sendError(int,const char *m) { ++sendErrorCount; lastError=m; }
void sendState() {}
void appLogPrintf(const char *,...) {}
bool setRelay(int,bool);
void updatePtt() {
  if (requestPttEnable)
    relayPttAvailable = setRelay(RELAY_PTT_AVAILABLE_PIN,true);
}
"""

tests = r"""
static bool isOff(int p) { return (outputHigh & (uint64_t(1)<<p)) != 0; }
static void resetState() {
  protectionLatched=false; criticalCauses=0; criticalUnknown=false;
  protectionIsrReasons=0; pendingProtectionIsrReasons=0; protectionGeneration=0;
  protectionInterruptsReady=false; registered16=nullptr; registered43=nullptr;
  pttMonitorReady=true; powerHistoryStorageOk=true; powerHistoryValid=true;
  powerHistoryFlags=POWER_HISTORY_ON | POWER_HISTORY_COOLING;
  pttCommandActive=false; pttCommandStarted=false; pttCommandEnded=false;
  setPin(PTT_MONITOR_PIN,LOW);
  failInstall=false; failHandlerPin=-1; setPin(16,HIGH); setPin(43,HIGH);
  GPIO.status=0; GPIO.status1.val=0; outputHigh=0; outputLowWrites=0;
  criticalExitCount=0; injectOnCriticalExit=0; pressOnExit=0; sendErrorCount=0; lastError.clear();
  requestPttEnable=false; relayHv=true; relayPttAvailable=true;
  screenCalibrationTx=false; screenCalibrationTimedOut=false; screenCalibrationInputInterrupted=false;
  screenCalibrationDeadlineUs=0; screenCalibrationStorageFault=false;
  currentCore=1; protectionInterruptCore=-1;
  measurements.flags=0; measurements.enabled=true; measurements.readOk=true;
}
static void testActiveStartupAndFailure() {
  resetState(); setPin(16,LOW); setPin(43,LOW);
  assert(initializeCriticalProtectionInterrupts());
  assert(isOff(15) && isOff(42) && protectionLatched);
  assert(protectionIsrReasons==1);
  resetState(); failInstall=true;
  assert(!initializeCriticalProtectionInterrupts());
  assert(criticalUnknown && protectionLatched && !protectionInterruptsReady);
  assert(!setRelay(15,true) && !setRelay(42,true));
  assert(isOff(15) && isOff(42));
  resetState(); failHandlerPin=16;
  assert(!initializeCriticalProtectionInterrupts());
  assert(criticalUnknown && protectionLatched && !protectionInterruptsReady);
}
static void testRepeatedEventsAndCauses() {
  resetState(); assert(initializeCriticalProtectionInterrupts());
  assert(registered16 && !registered43);
  setPin(16,LOW); setPin(43,LOW);
  GPIO.status |= BIT(16); GPIO.status1.val |= BIT(11);
  mockNow=123; registered16(nullptr); mockNow=150; registered16(nullptr); registered16(nullptr);
  assert(firstTripUs==123000);
  assert(isOff(15) && isOff(42) && protectionGeneration==3);
  assert(protectionIsrReasons==1);
  updateCriticalProtection();
  assert((criticalCauses&(PROTECTION_CAUSE_GPIO16)) ==
         (PROTECTION_CAUSE_GPIO16));
  assert(pendingProtectionIsrReasons==0);
  setPin(16,HIGH); setPin(43,HIGH);
  GPIO.status=0; GPIO.status1.val=0;
  updateCriticalProtection();
  assert(protectionLatched && isOff(15) && isOff(42));
  assert((criticalCauses&(PROTECTION_CAUSE_GPIO16)) ==
         (PROTECTION_CAUSE_GPIO16));
}
static void testResetRaceCannotEnergize() {
  resetState(); assert(initializeCriticalProtectionInterrupts());
  setPin(PTT_MONITOR_PIN,HIGH);
  protectionLatched=true; relayHv=false;
  outputHigh |= (uint64_t(1)<<15)|(uint64_t(1)<<42);
  requestPttEnable=true;
  // init exits critical section once; reset snapshot is #2, clear is #3.
  // Inject a fresh protection event right after the final guarded clear.
  injectOnCriticalExit=3;
  handleProtectionReset();
  assert(isOff(15) && isOff(42) && outputLowWrites==0);
  assert((protectionIsrReasons&PROTECTION_CAUSE_CRITICAL_GPIO)!=0);
  assert(pendingProtectionIsrReasons!=0);
  assert(!relayHv && !relayPttAvailable);
  updateCriticalProtection();
  assert(protectionLatched && (criticalCauses&PROTECTION_CAUSE_GPIO16));
  assert(isOff(15) && isOff(42));
}
static void testPttRequestAndDurableMarker() {
  resetState(); assert(initializeCriticalProtectionInterrupts());
  setPin(43, LOW);
  GPIO.status1.val = BIT(11);
  updateCriticalProtection();
  assert(!registered43 && !protectionLatched && setRelay(42,true));
  ProtectionTask::permit=false;
  assert(!setRelay(42,true) && !setRelay(15,true));
  ProtectionTask::permit=true;
  powerHistoryFlags=POWER_HISTORY_ON;
  assert(!setRelay(15,true) && isOff(15));
  powerHistoryFlags=POWER_HISTORY_ON | POWER_HISTORY_COOLING;
  powerHistoryValid=false;
  assert(!setRelay(15,true) && isOff(15));
  powerHistoryValid=true;
  powerHistoryStorageOk=false;
  assert(!setRelay(15,true) && isOff(15));
  powerHistoryStorageOk=true;
  setPin(PTT_MONITOR_PIN,HIGH);
  assert(!setRelay(15,true) && isOff(15));
  setPin(PTT_MONITOR_PIN,LOW);
  assert(setRelay(15,true) && !isOff(15) && pttCommandActive);
  setPin(PTT_MONITOR_PIN,HIGH);
  pttMonitorISR(nullptr);
  assert(isOff(15) && !pttCommandActive && pttCommandEnded);
  setPin(PTT_MONITOR_PIN,LOW);
  assert(setRelay(15,true));
  criticalProtectionISR(nullptr);
  assert(isOff(15) && isOff(42) && !pttCommandActive);
  assert(!setRelay(15,true));
}
static void testPressBeforeHvRestore() {
  resetState(); assert(initializeCriticalProtectionInterrupts());
  setPin(PTT_MONITOR_PIN,HIGH);
  criticalProtectionISR(nullptr);
  updateCriticalProtection();
  protectionPeaks.cleared=false;
  pressOnExit=criticalExitCount+2;
  handleProtectionReset();
  assert(sendErrorCount==1 && protectionLatched && !protectionPeaks.cleared);
  assert(isOff(15) && isOff(42) && outputLowWrites==0);
}
static void testHeldPttReset() {
  resetState(); assert(initializeCriticalProtectionInterrupts());
  mockNow=100;
  assert(setRelay(15,true));
  criticalProtectionISR(nullptr);
  updateCriticalProtection();
  requestPttEnable=true;
  protectionPeaks.cleared=false;
  const auto trip=firstTripUs;
  handleProtectionReset();
  assert(sendErrorCount==1 && lastError.find("PTT")!=std::string::npos);
  assert(protectionLatched && isOff(15) && isOff(42) && !pttCommandActive);
  assert(!protectionPeaks.cleared && firstTripUs==trip);
  setPin(PTT_MONITOR_PIN,HIGH);
  pttMonitorISR(nullptr);
  handleProtectionReset();
  assert(sendErrorCount==1 && !protectionLatched && !isOff(42) && isOff(15));
  assert(protectionPeaks.cleared && !pttCommandActive);
  setPin(PTT_MONITOR_PIN,LOW);
  updatePtt();
  assert(pttCommandActive && !isOff(15));
}
static void testWrongCoreResetRejected() {
  resetState(); assert(initializeCriticalProtectionInterrupts());
  protectionLatched=true; currentCore++;
  handleProtectionReset();
  assert(sendErrorCount==1 && protectionLatched);
}
int main() {
  testActiveStartupAndFailure();
  testRepeatedEventsAndCauses();
  testResetRaceCannotEnergize();
  testPressBeforeHvRestore();
  testHeldPttReset();
  testWrongCoreResetRejected();
  testPttRequestAndDurableMarker();
  std::puts("Stage 03 dynamic protection tests passed");
}
"""
with tempfile.TemporaryDirectory(prefix="stage03-") as temp_dir:
    cpp = Path(temp_dir) / "protection_test.cpp"
    binary = Path(temp_dir) / "protection_test"
    cpp.write_text(prefix + "\n\n" + functions + "\n\n" + tests, encoding="utf-8")
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
