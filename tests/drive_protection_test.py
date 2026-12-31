#!/usr/bin/env python3
"""Host tests of production stage-04 functions with hardware boundary mocks."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
INO = ROOT / "esp32-backend/esp32-backend.ino"
SWITCH = ROOT / "esp32-backend/SwitchControl.inc"

def extract_function(source, name):
    match = re.search(r"(?m)^\s*(?:bool|void|int|const char\s*\*)\s*" +
                      re.escape(name) + r"\s*\([^;]*?\)\s*\{", source)
    if not match:
        raise RuntimeError("missing production function: " + name)
    opening = source.find("{", match.start(), match.end())
    depth, state, i = 0, "code", opening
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

ino = INO.read_text(encoding="utf-8")
switch = SWITCH.read_text(encoding="utf-8")
names = ["startRetune", "retuneServos", "updateCriticalProtection",
         "updatePttCooling", "pttBlockReason", "updatePtt", "setAmpState", "ampPowerOff", "coolingSeconds"]
functions = [extract_function(ino, n) for n in names]
functions += [extract_function(switch, "enqueueSwitchCommand"),
              extract_function(switch, "cancelSwitchQueue")]

prefix = r"""
#include "PttCooling.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
using std::string;
const int LOW=0, HIGH=1;
namespace ProtectionTask {
bool failed=false, ready=true;
bool txReady() { return ready; }
struct Frame { uint16_t causes=0; bool unknown=false; } current;
}

const uint8_t PROTECTION_CAUSE_CRITICAL_GPIO=1;
const uint16_t PROTECTION_CAUSE_GPIO16=1u<<14;
volatile uint8_t protectionIsrReasons=0, pendingProtectionIsrReasons=0;
bool criticalUnknown=false; uint16_t criticalCauses=0;
const int TUNE_POS_MAX=2162, RELAY_PTT_AVAILABLE_PIN=15, RELAY_3000V_TO_TUBE_PIN=42;
const int RELAY_220V_TO_ANOD_PIN=41, RELAY_LF_BOOST_PIN=40, RELAY_POWER_PIN=39;
const int RELAY_SOFTSTART_PIN=38, SWITCH_QUEUE_CAPACITY=16, PTT_RELEASE_MS=30;
const uint32_t COOLDOWN_MS=240000;
const int INA_CRITICAL_PIN=16, PTT_MONITOR_PIN=17;
const uint32_t POWER_HISTORY_ON=1u, POWER_HISTORY_COOLING=2u;
#define BIT(pin) (uint32_t(1u) << (pin))
struct MockGpio { uint32_t in=0xffffffffu; } GPIO;
PttCooling pttCooling;
volatile bool pttCommandActive=false, pttCommandStarted=false, pttCommandEnded=false;
volatile uint64_t pttCommandEndUs=0;
bool pttMonitorReady=true, powerHistoryStorageOk=true, powerHistoryValid=true;
bool screenCalibrationStorageFault=false;
volatile bool screenCalibrationTx=false;
uint32_t powerHistoryFlags=POWER_HISTORY_ON | POWER_HISTORY_COOLING;
bool failPowerHistoryWrite=false; int durableWriteCount=0;
bool storePowerHistory(uint32_t flags) {
  ++durableWriteCount;
  if (!powerHistoryStorageOk || failPowerHistoryWrite) return false;
  powerHistoryFlags=flags; powerHistoryValid=true; return true;
}
uint32_t mockNow=100;
uint32_t millis() { return mockNow; }
int constrain(int value,int low,int high) { return value<low?low:(value>high?high:value); }
int pinLevel[64] = {};
int digitalRead(int pin) { return pinLevel[pin]; }
struct PortMux { int dummy; } protectionMux;
#define portENTER_CRITICAL(m) ((void)(m))
#define portEXIT_CRITICAL(m) ((void)(m))
enum class ControlMode { Manual, Automatic };
ControlMode controlMode=ControlMode::Manual;
enum AmpState { AMP_OFF, AMP_SOFTSTART, AMP_WARMUP, AMP_READY, AMP_COOLING };
AmpState ampState=AMP_READY;
uint32_t ampStateSince=0;
struct Retune { int id; const char *name; bool moving=false; bool failed=false; int target=0; };
Retune capRetune{1,"cap"}, varioRetune{2,"vario"};
int currentCap=0, currentVario=0;
uint32_t retuneStart=0, lastRetuneCheck=0;
struct ServoCall { int id; int target; };
std::vector<ServoCall> servoCalls;
void setServoPosition(int id,int target) { servoCalls.push_back({id,target}); }
uint32_t pttOffSince=0;
bool relayPttAvailable=true, relayHv=true, relayAnodePsu=true, relayPower=true;
void releasePttCommand() { pttCommandActive=false; pttCommandEnded=true; relayPttAvailable=false; }
bool relaySoftstart=true, lfBoost=true, protectionLatched=false;
bool switchShutdownReturnPending=false, switchHomePending=false, ampStartPending=false;
int switchQueueCount=0;
enum SwitchCommandType { SWITCH_CMD_POSITION, SWITCH_CMD_HOME, SWITCH_CMD_ZERO, SWITCH_CMD_NEXT, SWITCH_CMD_PREVIOUS };
struct SwitchCommand { SwitchCommandType type; int position; };
SwitchCommand switchQueue[SWITCH_QUEUE_CAPACITY];
void appLogPrintf(const char *, ...) {}
bool automaticBlockIsActive=false;
const char *automaticBlockReason() { return automaticBlockIsActive ? "automatic block" : nullptr; }
int servoCapPos=500, servoVarioPos=600, servoSwitchPos=100;
bool capFailed=false, varioFailed=false, lfSwitching=false;
int currentSwitch=1;
bool switchHomeFailed=false, switchHomeSearching=false, switchHomeChecking=false;
bool switchMoving=false, switchHomeKnown=true, switchFailed=false;
struct { bool idleValid=true; } measurementCalibration;
struct MockMeasurements {
  bool anodeReady=true, screenReady=true;
  bool screenLimitReady() const { return screenReady; }
  uint16_t flags=0;
  uint16_t takeCriticalFlags() { uint16_t result=flags; flags=0; return result; }
  bool configured() const { return true; }
  bool readCriticalFlags() { return true; }
  bool anodeLimitReady() const { return anodeReady; }
  bool calibrationTransactionPending() const { return false; }
} measurements;
bool setRelay(int pin,bool on) {
  if (pin==RELAY_PTT_AVAILABLE_PIN) {
    bool enabled=on && pttMonitorReady && (GPIO.in & BIT(PTT_MONITOR_PIN))==0 &&
      powerHistoryStorageOk && powerHistoryValid &&
      (powerHistoryFlags & (POWER_HISTORY_ON | POWER_HISTORY_COOLING)) ==
        (POWER_HISTORY_ON | POWER_HISTORY_COOLING);
    relayPttAvailable=enabled; pttCommandActive=enabled; return enabled;
  }
  if (pin==RELAY_3000V_TO_TUBE_PIN) relayHv=on;
  if (pin==RELAY_220V_TO_ANOD_PIN) relayAnodePsu=on;
  if (pin==RELAY_LF_BOOST_PIN) lfBoost=on;
  if (pin==RELAY_POWER_PIN) relayPower=on;
  if (pin==RELAY_SOFTSTART_PIN) relaySoftstart=on;
  return on;
}
void updatePtt();
void cancelSwitchQueue(const char *reason);
void setPin(int pin,int level) { pinLevel[pin]=level; if(pin==PTT_MONITOR_PIN) { if(level==LOW) GPIO.in &= ~BIT(pin); else GPIO.in |= BIT(pin); } }
"""
tests = r"""
static void resetHarness() {
  ProtectionTask::ready=true;
  ProtectionTask::failed=false;
  ProtectionTask::current={};
  mockNow=100; pinLevel[INA_CRITICAL_PIN]=HIGH;
  protectionLatched=false; protectionIsrReasons=0; pendingProtectionIsrReasons=0; criticalUnknown=false; criticalCauses=0; ampStartPending=false; relayPttAvailable=true; relayHv=true; relayAnodePsu=true;
  ampState=AMP_READY; ampStateSince=0; relayPower=true; relaySoftstart=true; lfBoost=true;
  capRetune.moving=false; capRetune.failed=false; varioRetune.moving=false; varioRetune.failed=false;
  servoCalls.clear(); switchQueueCount=0; switchHomePending=false; switchShutdownReturnPending=false;
  measurementCalibration.idleValid=true; measurements=MockMeasurements{};
  measurements.flags=0; pttOffSince=0;
  pttMonitorReady=true; powerHistoryStorageOk=true; powerHistoryValid=true;
  screenCalibrationStorageFault=false; screenCalibrationTx=false;
  powerHistoryFlags=POWER_HISTORY_ON | POWER_HISTORY_COOLING;
  failPowerHistoryWrite=false; durableWriteCount=0;
  pttCommandActive=false; pttCommandStarted=false; pttCommandEnded=false;
  pttCommandEndUs=0; pttCooling=PttCooling();
  setPin(PTT_MONITOR_PIN,HIGH);
}
static void tripProtection() {
  pinLevel[INA_CRITICAL_PIN]=LOW;
  updateCriticalProtection();
}
static void testProtectionDoesNotStopCapAndVarioMotion() {
  resetHarness();
  retuneServos(111,222);
  assert(capRetune.moving && varioRetune.moving);
  assert(capRetune.target==111 && varioRetune.target==222);
  assert(servoCalls.size()==2);
  tripProtection();
  assert(protectionLatched && !relayPttAvailable && !relayHv);
  assert(capRetune.moving && varioRetune.moving);
  assert(capRetune.target==111 && varioRetune.target==222);
  assert(servoCalls.size()==2);
  assert(pttBlockReason()!=nullptr);
}
static void testProtectionDoesNotRejectOrCancelQueue() {
  resetHarness();
  tripProtection();
  assert(enqueueSwitchCommand(SWITCH_CMD_POSITION,3));
  assert(switchQueueCount==1 && switchQueue[0].type==SWITCH_CMD_POSITION &&
         switchQueue[0].position==3);
  assert(!relayPttAvailable && !relayHv);
  assert(enqueueSwitchCommand(SWITCH_CMD_NEXT,0));
  assert(switchQueueCount==2);
  assert(switchQueue[1].type==SWITCH_CMD_NEXT);
}
static void testNormalTxRequires(bool &permit) {
  resetHarness();
  setPin(PTT_MONITOR_PIN,LOW);
  permit=false;
  assert(pttBlockReason()!=nullptr);
  updatePtt();
  assert(!relayPttAvailable && !pttCommandActive);
  permit=true;
  updatePtt();
  assert(relayPttAvailable && pttCommandActive);
  permit=false;
  updatePtt();
  assert(!relayPttAvailable && !pttCommandActive);
}
static void testPttRequiresRequestAndMonitorReady() {
  resetHarness();
  setPin(PTT_MONITOR_PIN,LOW);
  updatePtt();
  assert(relayPttAvailable && pttCommandActive);
  pttMonitorReady=false;
  updatePtt();
  assert(!relayPttAvailable && !pttCommandActive);
}
static void testPttPersistsCoolingMarkerBeforeEnable() {
  resetHarness();
  powerHistoryFlags=POWER_HISTORY_ON;
  setPin(PTT_MONITOR_PIN,LOW);
  updatePtt();
  assert(durableWriteCount==1);
  assert(powerHistoryFlags==(POWER_HISTORY_ON | POWER_HISTORY_COOLING));
  assert(relayPttAvailable && pttCommandActive);
}
static void testPttStorageWriteFailureAndRebootCooling() {
  resetHarness();
  powerHistoryFlags=POWER_HISTORY_ON;
  failPowerHistoryWrite=true;
  setPin(PTT_MONITOR_PIN,LOW);
  updatePtt();
  assert(!relayPttAvailable && !pttCommandActive);
  assert(durableWriteCount==1);
  failPowerHistoryWrite=false;
  pttCooling=PttCooling();
  ampState=AMP_COOLING;
  assert(coolingSeconds()==240);
  mockNow += 239999;
  assert(coolingSeconds()==1);
  ++mockNow;
  assert(coolingSeconds()==0);
}
static void testPttOffImmediatelyDisablesRelay() {
  resetHarness();
  setPin(PTT_MONITOR_PIN,LOW);
  updatePtt();
  assert(relayPttAvailable);
  setPin(PTT_MONITOR_PIN,HIGH);
  updatePtt();
  assert(!relayPttAvailable && !pttCommandActive);
}

static void testCalibrationStorageFaultBlocksOrdinaryPtt() {
  resetHarness();
  screenCalibrationStorageFault=true;
  setPin(PTT_MONITOR_PIN,LOW);
  assert(pttBlockReason()!=nullptr);
  updatePtt();
  assert(!relayPttAvailable && !pttCommandActive);
}
static void testProtectionAndShutdownSequence() {
  resetHarness();
  assert(enqueueSwitchCommand(SWITCH_CMD_NEXT,0));
  tripProtection();
  mockNow=500;
  ampPowerOff();
  assert(ampState==AMP_COOLING && ampStateSince==500);
  assert(!relayPttAvailable && !relayHv && !relayAnodePsu && !lfBoost);
  assert(switchQueueCount==0 && switchShutdownReturnPending);
  assert(coolingSeconds()==240);
  mockNow=500+239000;
  assert(coolingSeconds()==1);
  mockNow=500+240000;
  assert(coolingSeconds()==0);
  assert(switchShutdownReturnPending);
}
int main() {
  testProtectionDoesNotStopCapAndVarioMotion();
  testCalibrationStorageFaultBlocksOrdinaryPtt();
  testProtectionDoesNotRejectOrCancelQueue();
  testProtectionAndShutdownSequence();
  testNormalTxRequires(measurementCalibration.idleValid);
  testNormalTxRequires(measurements.anodeReady);
  testNormalTxRequires(measurements.screenReady);
  testNormalTxRequires(relayHv);
  testNormalTxRequires(ProtectionTask::ready);
  testPttRequiresRequestAndMonitorReady();
  testPttPersistsCoolingMarkerBeforeEnable();
  testPttStorageWriteFailureAndRebootCooling();
  testPttOffImmediatelyDisablesRelay();
  std::puts("Stage 06 PTT, storage, cooling, protection host tests passed");
}
"""
with tempfile.TemporaryDirectory(prefix="stage04-") as temp_dir:
    cpp = Path(temp_dir) / "stage04_test.cpp"
    binary = Path(temp_dir) / "stage04_test"
    cpp.write_text(prefix + "\n\n" + "\n\n".join(functions) + "\n\n" + tests,
                   encoding="utf-8")
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    str(cpp), "-I", str(ROOT / "esp32-backend"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
