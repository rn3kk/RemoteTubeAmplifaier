#pragma once

#include <Arduino.h>
#include <WebServer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

// WebServer dispatches one request at a time. The controller owns the
// exchange from queue receive until completion. Never queue a String by value.
class ControlExchange {
public:
  using Handler = void (*)();
  enum class Result { Json, State, Table, Csv };
  Result result = Result::Json;
  String uri;
  String body;
  int status = 500;

  bool begin() {
    pending = xQueueCreate(1, sizeof(Handler));
    done = xSemaphoreCreateBinary();
    if (pending && done) return true;
    if (pending) vQueueDelete(pending);
    if (done) vSemaphoreDelete(done);
    pending = nullptr;
    done = nullptr;
    return false;
  }

  bool prepare(WebServer &http) {
    uri = http.uri();
    body = "";
    status = 500;
    result = Result::Json;
    for (auto &item : arguments) {
      item.present = http.hasArg(item.key);
      if (!item.present) continue;
      item.value = http.arg(item.key);
      if (!item.value || item.value.length() > (strcmp(item.key, "plain") == 0 ? 32768u : 256u))
        return false;
    }
    return uri.length() > 0;
  }

  bool hasArg(const char *key) const {
    for (const auto &item : arguments)
      if (!strcmp(item.key, key)) return item.present;
    return false;
  }

  String arg(const char *key) const {
    for (const auto &item : arguments)
      if (item.present && !strcmp(item.key, key)) return item.value;
    return "";
  }

  void reply(int code, const String &json) {
    status = code;
    body = json;
  }

  bool submit(Handler handler) {
    if (xQueueSend(pending, &handler, 0) != pdTRUE) return false;
    if (xSemaphoreTake(done, pdMS_TO_TICKS(500)) == pdTRUE) return true;
    // Cancel only a request still queued. Once claimed, wait for the
    // controller to give ownership back, even if the client disconnected.
    Handler cancelled;
    if (xQueueReceive(pending, &cancelled, 0) == pdTRUE) return false;
    return xSemaphoreTake(done, portMAX_DELAY) == pdTRUE;
  }

  // Controller only. A tuning command can postpone its snapshot until
  // the relay dwell time has elapsed, retaining ownership of this exchange.
  void defer(Handler handler) {
    continuation = handler;
  }

  void processOne() {
    if (continuation) {
      Handler resume = continuation;
      continuation = nullptr;
      resume();
      xSemaphoreGive(done);
      return;
    }
    Handler handler;
    if (pending && done && xQueueReceive(pending, &handler, 0) == pdTRUE) {
      handler();
      if (!continuation) xSemaphoreGive(done);
    }
  }

private:
  Handler continuation = nullptr;
  QueueHandle_t pending = nullptr;
  SemaphoreHandle_t done = nullptr;
  struct Argument {
    const char *key;
    bool present = false;
    String value = {};
  };
  Argument arguments[24] = {
    {"action"},
    {"anode"},
    {"cap"},
    {"confirm"},
    {"dir"},
    {"enabled"},
    {"force"},
    {"freq"},
    {"grid"},
    {"host"},
    {"idle"},
    {"lf"},
    {"mode"},
    {"noRf"},
    {"on"},
    {"plain"},
    {"port"},
    {"power"},
    {"referenceUa"},
    {"referenceW"},
    {"screen"},
    {"sw"},
    {"tuning"},
    {"vario"}
  };
};
