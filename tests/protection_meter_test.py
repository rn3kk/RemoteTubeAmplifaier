"""Exercise the actual polling, event window and JSON using a fake I2C bus."""
from pathlib import Path
import json
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
backend = root / "esp32-backend"
source = (backend / "esp32-backend.ino").read_text()
functions = source[source.index("String powerNumber(float"):source.index("// pcap/pvario/psw")]
prefix = r"""
#include "Measurements.h"
#include "ProtectionPeaks.h"
#include <cassert>
#include <cstdio>
#include <string>
struct String : std::string {
  using std::string::string;
  String(const std::string &v) : std::string(v) {}
  explicit String(uint32_t v) : std::string(std::to_string(v)) {}
};
MockWire Wire;
Measurements measurements;
ProtectionPeaks protectionPeaks;
uint64_t clockUs = 0, firstTripUs = 0;
uint32_t millis() { return clockUs / 1000; }
uint64_t esp_timer_get_time() { return clockUs; }
int protectionMux = 0;
void portENTER_CRITICAL(int *) {}
void portEXIT_CRITICAL(int *) {}
bool protectionLatched = false;
float powerScale = 10;
struct Calibration {
  float anodeOffset = 1, gridOffset = 0, screenOffset = 2, powerOffset = 0;
  float screenIdle = 30;
  bool idleValid = true;
} measurementCalibration;
"""
main = r"""
int main() {
  measurements.begin({1,2,0x41,0x40,1,2,3,0.05f,0.39f,20,470,1,1,1,1});
  measurements.setCalibration(1,2,true,30);
  for (int ms = 0; ms <= 340; ++ms) {
    clockUs = ms * 1000;
    Wire.registers[255] = ms == 5 ? 0x2260 : 0x3220;
    Wire.registers[1] = ms % 20 == 5 ? uint16_t(-4000) :
        (ms == 110 ? 8000 : ms == 330 ? 9600 : 800);
    Wire.registers[3] = 975 * 8;
    Wire.registers[5] = 1175 * 8;
    pollProtectionMeters();
  }
  assert(protectionPeaksJson() == "null");
  firstTripUs = 320000;
  protectionLatched = true;
  puts(protectionPeaksJson().c_str());
  clockUs = 1000000;
  powerScale = 3;
  pollProtectionMeters();
  puts(protectionPeaksJson().c_str());
}
"""
with tempfile.TemporaryDirectory() as temp:
    path = Path(temp) / "meters.cpp"
    path.write_text(prefix + functions + main)
    exe = path.with_suffix("")
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-I", str(root / "tests/measurement_mocks"), "-I", str(backend),
                    str(path), str(backend / "Measurements.cpp"), "-o", str(exe)], check=True)
    first, second = subprocess.check_output([exe], text=True).splitlines()
    assert first == second
    peaks = json.loads(first)
    for field, expected in dict(windowMs=250, anodeMa=801, gridMa=-0.5, screenMa=72,
                                powerUa=100, powerW=1000).items():
        assert abs(peaks[field] - expected) < 0.001, peaks
    print("Protection meter pipeline passed")
