"""Check core ownership and run the real exchange against a deterministic queue."""
from pathlib import Path
import re
import subprocess
import tempfile

backend = Path(__file__).resolve().parents[1] / "esp32-backend"
main = (backend / "esp32-backend.ino").read_text()
routes = (backend / "HttpDispatch.inc").read_text()
exchange = (backend / "ControlExchange.h").read_text()
snapshot = (backend / "StateSnapshot.inc").read_text()
loop = main.split("void loop() {")[1]
assert "server." not in loop and "command.processOne();" in loop
assert "ARDUINO_RUNNING_CORE == 1" in main
assert re.search(r"xTaskCreatePinnedToCore\(runHttp, .*?, 0\)", main)
assert re.search(r"xTaskCreatePinnedToCore\(runTci, .*?, 0\)", (backend / "TciClient.cpp").read_text())
assert "server.handleClient();" in routes
assert "dispatch<handleProtectionReset>" in routes
assert routes.index("blockedByCalibration()") < routes.index("Handler();")
for key in re.findall(r'(?:command\.(?:hasArg|arg)|readCalibrationArgument)\("(\w+)"', main):
    assert '{"' + key + '"}' in exchange, key
for name in re.findall(r"dispatch<(\w+)>", routes):
    fn = (main + snapshot).split("void " + name + "() {")[1].split("\n}")[0]
    assert "server." not in fn, name
for name in ("handleNotFound", "handleRoot", "handleLogs", "handleWwwUpload", "handleWwwDone", "handleExport", "handleTable"):
    fn = main.split("void " + name + "() {")[1].split("\n}")[0]
    assert "sendError(" not in fn and "command." not in fn, name
assert "measurements." not in snapshot.split("void StateSnapshot::send() const {")[1]

program = r"""
#include <cassert>
#include <cstring>
#include <map>
#include <string>
struct String : std::string {
  using std::string::string;
  explicit operator bool() const { return true; }
};
struct WebServer {
  std::map<String, String> values;
  bool hasArg(const char *key) { return values.count(key); }
  String arg(const char *key) { return values.at(key); }
  String uri() const { return "/api/power"; }
};
using Handler = void (*)();
using QueueHandle_t = Handler *;
using SemaphoreHandle_t = bool *;
constexpr int pdTRUE = 1, portMAX_DELAY = -1;
int pdMS_TO_TICKS(int ms) { return ms; }
Handler queued = nullptr;
bool ready = false;
QueueHandle_t xQueueCreate(int length, size_t size) {
  assert(length == 1 && size == sizeof(Handler));
  return &queued;
}
SemaphoreHandle_t xSemaphoreCreateBinary() { return &ready; }
void vQueueDelete(QueueHandle_t) {}
void vSemaphoreDelete(SemaphoreHandle_t) {}
bool xQueueSend(QueueHandle_t q, Handler *h, int wait) {
  assert(wait == 0);
  if (*q) return false;
  *q = *h;
  return true;
}
bool xQueueReceive(QueueHandle_t q, Handler *h, int wait) {
  assert(wait == 0);
  if (!*q) return false;
  *h = *q;
  *q = nullptr;
  return true;
}
void xSemaphoreGive(bool *s) { assert(!*s); *s = true; }
bool xSemaphoreTake(bool *, int);
#include "ControlExchange.h"
ControlExchange exchange;
int calls = 0;
enum Mode { Serve, Timeout, Race } mode;
bool xSemaphoreTake(bool *s, int wait) {
  if (wait != portMAX_DELAY) {
    if (mode == Timeout) return false;
    exchange.processOne();
    if (mode == Race) return false;
  }
  assert(*s);
  *s = false;
  return true;
}
void execute() {
  ++calls;
  assert(exchange.arg("on") == "1");
  exchange.reply(200, "done");
}
void deferReply() { exchange.defer(execute); }
int main() {
  WebServer http;
  assert(exchange.begin());
  exchange.processOne();
  http.values["on"] = "1";
  assert(exchange.prepare(http));
  http.values.clear();
  mode = Timeout;
  assert(!exchange.submit(execute));
  exchange.processOne();
  assert(!calls && !queued && !ready);
  mode = Race;
  assert(exchange.submit(execute));
  assert(calls == 1 && !ready && exchange.body == "done");
  mode = Serve;
  assert(exchange.submit(execute));
  assert(calls == 2 && exchange.status == 200);
  Handler deferredHandler = deferReply;
  assert(xQueueSend(&queued, &deferredHandler, 0));
  exchange.processOne();
  assert(!ready && calls == 2);
  exchange.processOne();
  assert(ready && calls == 3);
  ready = false;
  assert(exchange.prepare(http));
  assert(!exchange.hasArg("on") && exchange.body.empty());
  assert(exchange.status == 500);
  http.values["plain"] = String(32769, 'x');
  assert(!exchange.prepare(http));
}
"""
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    (tmp / "freertos").mkdir()
    for header in ("Arduino.h", "WebServer.h", "freertos/FreeRTOS.h", "freertos/queue.h", "freertos/semphr.h"):
        (tmp / header).touch()
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                    "-I", str(backend), "-x", "c++", "-", "-o", str(tmp / "test")],
                   input=program, text=True, check=True)
    subprocess.run([str(tmp / "test")], check=True)
