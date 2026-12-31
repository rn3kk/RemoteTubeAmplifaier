"""Run the protection worker and the real INA drivers with deterministic queues."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
backend = root / "esp32-backend"
source = (backend / "esp32-backend.ino").read_text()
assert "measurements.begin(" not in source and "measurements.update(" not in source
assert "ProtectionTask::wakeFromISR();" in source
assert "ProtectionTask::resetReadyLocked(resetGeneration)" in source
assert "ProtectionTask::refresh();" in source
assert "ProtectionTask::permitsLocked(false)" in source
assert "ProtectionTask::permitsLocked(true)" in source

program = r"""
#include "ProtectionHost.h"
namespace pt = ProtectionTask;
void tripDuringStatusRead(uint8_t reg) {
  assert(reg == 15);
  Wire.onRead = nullptr;
  pt::inhibitLocked(PROTECTION_CAUSE_CRITICAL_GPIO);
}
void ready() {
  assert(pt::begin());
  assert(!pt::permitsLocked(false));
  for (int i=1; i<=12; ++i) {
    clockUs = i*5000;
    Wire.registers[255] = i==1 ? 0x2260 : 0x3220;
    Wire.registers[1] = 800;
    Wire.registers[3] = 975*8;
    tick();
  }
  assert(pt::permitsLocked(false));
}
void checkFault() {
  assert(pt::failed && protectionLatched && criticalUnknown);
  assert(!pt::permitsLocked(false) && !pt::permitsLocked(true));
  assert(!pt::resetReadyLocked(protectionGeneration));
  assert(!pttCommandActive && !relayHv && !relayPttAvailable);
  assert(GPIO.out_w1ts==BIT(15) && GPIO.out1_w1ts.val==BIT(10));
}
int main(int argc, char **argv) {
  assert(argc==2);
  const int mode=argv[1][0]-'0';
  if (mode==0) {
    startOk=false;
    assert(!pt::begin());
    checkFault();
    return 0;
  }
  ready();
  pttCommandActive=relayHv=relayPttAvailable=true;
  if (mode==1) {
    serviced=false;
    assert(!pt::setScale(4));
    pt::step(); // late response must not recover a failed exchange
    assert(!pt::setScale(2));
    checkFault();
  } else if (mode==2) {
    pt::Request r{pt::Op::Status};
    assert(xQueueSend(pt::requests,&r,0));
    assert(!pt::setScale(2));
    checkFault();
  } else if (mode==3) {
    clockUs += 500000;
    assert(!pt::txReady() && pt::permitsLocked(true));
    clockUs += 1000;
    assert(!pt::refresh());
    checkFault();
  } else if (mode==4) {
    Wire.fail=true;
    clockUs += 5000; tick();
    clockUs += 5000; tick();
    assert(!pttCommandActive && !pt::permitsLocked(false));
    Wire.fail=false;
    for (int i=0;i<10;++i) {
      clockUs += 5000; tick();
    }
    assert(pt::permitsLocked(false));
  } else if (mode==5) {
    firstTripUs=clockUs;
    protectionIsrReasons=1;
    ++protectionGeneration;
    pt::wakeFromISR();
    assert(wakeCount==1 && !pt::resetReadyLocked(protectionGeneration));
    Wire.registers[15]=0x420;
    tick();
    assert(pt::resetReadyLocked(protectionGeneration));
    float peak=protectionPeaks.value(ProtectionPeaks::Anode);
    assert(isfinite(peak));
    ++protectionGeneration;
    Wire.registers[15]=0x480;
    assert(!pt::resetReadyLocked(protectionGeneration));
    tick();
    assert(pt::current.causes==0x80 && !pttCommandActive);
    assert(protectionPeaks.value(ProtectionPeaks::Anode)==peak);
    protectionIsrReasons=0;
    firstTripUs=0;
    pt::resetPeaksLocked();
    assert(pt::refresh() && !pt::current.causes);
    assert(!isfinite(protectionPeaks.value(ProtectionPeaks::Anode)));
    Wire.registers[15]=0x400;
    tick();
    assert(!pt::ring.frozen());
  } else if (mode==6) {
    pttCommandActive=relayHv=relayPttAvailable=false;
    assert(!pt::setTemporaryScreenLimit());
    assert(!pt::permitsLocked(false));
    screenCalibrationTx=true;
    assert(pt::permitsLocked(false));
    screenCalibrationTx=false;
    assert(!pt::setWorkingScreenLimit(32));
    assert(pt::commitScreenCalibration(32));
    assert(pt::permitsLocked(false));
    assert(!pt::setTemporaryScreenLimit());
    assert(!pt::rollbackScreenCalibration());
    assert(!measurements.calibrationTransactionPending());
  } else if (mode==7) {
    Wire.registers[15]=0x501;
    uint16_t status = 0;
    assert(!pt::readCalibrationStatus(status));
    assert(status==0x501 && pt::current.causes==0x100);
    assert(!pttCommandActive && protectionIsrReasons && firstTripUs==clockUs);
    assert(!pt::current.unknown && pt::ring.frozen());
  } else if (mode==8) {
    pt::inhibitLocked(PROTECTION_CAUSE_CRITICAL_GPIO);
    const uint64_t first = firstTripUs;
    clockUs += 1000;
    Wire.registers[15]=0x600;
    Wire.onRead=tripDuringStatusRead;
    pt::collectEvents();
    pt::publish();
    assert(pt::refresh() && !pt::resetReadyLocked(protectionGeneration));
    assert(!Wire.onRead && firstTripUs==first && pt::current.causes==0x200);
    Wire.registers[15]=0x500;
    tick();
    assert(pt::resetReadyLocked(protectionGeneration));
    assert(pt::current.causes==0x300 && firstTripUs==first);
    protectionIsrReasons=pendingProtectionIsrReasons=0;
    firstTripUs=0;
    pt::resetPeaksLocked();
    clockUs += 1000;
    pt::inhibitLocked(PROTECTION_CAUSE_CRITICAL_GPIO);
    Wire.registers[15]=0x480;
    tick();
    assert(firstTripUs==clockUs && pt::current.causes==0x80);
    assert(!isfinite(protectionPeaks.value(ProtectionPeaks::Anode)));
  }
  shutdownWorker();
}
"""
with tempfile.TemporaryDirectory() as folder:
    exe = Path(folder) / "worker"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-I", str(root / "tests/measurement_mocks"), "-I", str(backend),
                    "-x", "c++", "-", str(backend / "Measurements.cpp"), "-o", str(exe)],
                   input=program, text=True, check=True)
    for scenario in range(9):
        subprocess.run([str(exe), str(scenario)], check=True)
