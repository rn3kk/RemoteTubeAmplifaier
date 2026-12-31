#!/usr/bin/env python3
"""Exercise the production power calibration API and NVS code with host mocks."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parent.parent
source = (root / 'esp32-backend/esp32-backend.ino').read_text()
source += (root / 'esp32-backend/StateSnapshot.inc').read_text()

def extract(name):
    match = re.search(r'(?m)^(?:void|bool|String) ' + name + r'\([^;]*?\)\s*\{', source)
    assert match, name
    start = source.index('{', match.start())
    depth = 0
    for pos in range(start, len(source)):
        if source[pos] == '{': depth += 1
        if source[pos] == '}':
            depth -= 1
            if depth == 0: return source[match.start():pos + 1]
    raise AssertionError(name)

assert re.search(r'WWW_API_VERSION\s*=\s*18\s*;', source)
assert 'server.on("/api/measurements/power-calibration", HTTP_POST, dispatch<handlePowerCalibration>)' in (root / "esp32-backend/HttpDispatch.inc").read_text()
assert '"/api/measurements/power-calibration" || uri == "/api/protection/reset"' in source
assert '\\"powerScale\\"' in source and '\\"powerW\\"' in source
functions = '\n'.join(extract(name) for name in ['readCalibrationArgument', 'loadPowerScale', 'handlePowerCalibration', 'powerNumber', 'powerWattsNumber'])
prefix = r'''
#include <cassert>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <map>
#include <limits>
#include "CheckedPreferences.h"
using std::isfinite;
class String {
 std::string value;
 public:
 String(const char *s) : value(s) {}
 size_t length() const { return value.length(); }
 const char *c_str() const { return value.c_str(); }
};
struct Server {
 std::map<std::string, std::string> args;
 bool hasArg(const char *name) { return args.count(name) != 0; }
 String arg(const char *name) { return String(args[name].c_str()); }
} command;
struct Store {
 float value = 0;
 size_t length = 0;
 bool failWrite = false, shortRead = false, wrongRead = false;
 size_t putBytes(const char *, const void *src, size_t n) {
   if (failWrite) return 0;
   std::memcpy(&value, src, n); length = n; return n;
 }
 size_t getBytesLength(const char *) { return length; }
 size_t getBytes(const char *, void *dst, size_t n) {
   if (length != n) return 0;
   std::memcpy(dst, &value, n);
   if (wrongRead) static_cast<unsigned char *>(dst)[0] ^= 1;
   return shortRead ? n - 1 : n;
 }
} prefs;
struct Measurements { bool pending = false; bool calibrationTransactionPending() { return pending; } } measurements;
struct Calibration { float powerOffset = 0; } measurementCalibration;
struct MeasurementValue { bool valid; float value; uint32_t sampledAt; };
float powerScale = NAN;
namespace ProtectionTask { bool setScale(float) { return true; } }
bool running = false, screenCalibrationTx = false, pttCommandActive = false;
bool screenCalibrationRunning() { return running; }
int status = 0;
void sendError(int code, const char *) { status = code; }
void sendState() { status = 200; }
'''
tests = r'''
int main() {
 loadPowerScale(); assert(std::isnan(powerScale));
 prefs.length = sizeof(float); prefs.value = -1; loadPowerScale(); assert(std::isnan(powerScale));
 prefs.value = INFINITY; loadPowerScale(); assert(std::isnan(powerScale));
 prefs.value = 10; prefs.shortRead = true; loadPowerScale(); assert(std::isnan(powerScale)); prefs.shortRead = false;
 loadPowerScale(); assert(powerScale == 10);
 command.args = {{"referenceUa", "100"}, {"referenceW", "1000"}};
 handlePowerCalibration(); assert(status == 200 && powerScale == 10 && prefs.value == 10);
 MeasurementValue v = {true, 98, 100}; measurementCalibration.powerOffset = 2;
 assert(std::strtof(powerWattsNumber(v, 1100).c_str(), nullptr) == 1000);
 v.value = -3; assert(std::strtof(powerWattsNumber(v, 100).c_str(), nullptr) == -10);
 assert(std::string(powerWattsNumber(v, 1101).c_str()) == "null");
 v.valid = false; assert(std::string(powerWattsNumber(v, 100).c_str()) == "null");
 v.valid = true; v.value = std::numeric_limits<float>::max(); powerScale = 10;
 assert(std::string(powerWattsNumber(v, 100).c_str()) == "null");
 command.args["referenceUa"] = "0"; handlePowerCalibration(); assert(status == 400);
 command.args["referenceUa"] = "nan"; handlePowerCalibration(); assert(status == 400);
 command.args["referenceUa"] = "1e-40"; command.args["referenceW"] = "1e38"; handlePowerCalibration(); assert(status == 400);
 command.args["referenceUa"] = "1e38"; command.args["referenceW"] = "1e-40"; handlePowerCalibration(); assert(status == 400);
 command.args["referenceUa"] = "100"; command.args["referenceW"] = "1000";
 running = true; handlePowerCalibration(); assert(status == 409); running = false;
 screenCalibrationTx = true; handlePowerCalibration(); assert(status == 409); screenCalibrationTx = false;
 measurements.pending = true; handlePowerCalibration(); assert(status == 409); measurements.pending = false;
 pttCommandActive = true; handlePowerCalibration(); assert(status == 409); pttCommandActive = false;
 prefs.failWrite = true; handlePowerCalibration(); assert(status == 500 && std::isnan(powerScale)); prefs.failWrite = false;
 prefs.wrongRead = true; handlePowerCalibration(); assert(status == 500 && std::isnan(powerScale)); prefs.wrongRead = false;
 prefs.shortRead = true; handlePowerCalibration(); assert(status == 500 && std::isnan(powerScale)); prefs.shortRead = false;
 command.args["referenceUa"] = "1e20"; command.args["referenceW"] = "1"; handlePowerCalibration();
 assert(status == 200 && std::strtof(powerNumber(powerScale).c_str(), nullptr) > 0);
}
'''
with tempfile.TemporaryDirectory() as temp:
    cpp = Path(temp) / 'test.cpp'
    binary = Path(temp) / 'test'
    cpp.write_text(prefix + functions + tests)
    subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'esp32-backend'), str(cpp), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('power calibration host tests passed')
