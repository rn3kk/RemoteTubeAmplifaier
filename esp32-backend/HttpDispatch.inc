// Core 1 performs the final checks immediately before applying a command.
template<ControlExchange::Handler Handler>
void executeCommand() {
  if (Handler != sendState && Handler != snapshotTable && blockedByCalibration()) {
    sendError(409, "PTT active");
    return;
  }
  Handler();
}

// Only this task accesses WebServer, including during slow socket writes.
template<ControlExchange::Handler Handler>
void dispatch() {
  if (!command.prepare(server)) {
    sendHttpError(413, "Слишком большой запрос");
    return;
  }
  if (!command.submit(executeCommand<Handler>)) {
    sendHttpError(503, "Контроллер занят");
    return;
  }
  switch (command.result) {
    case ControlExchange::Result::State: stateSnapshot.send(); break;
    case ControlExchange::Result::Table: handleTable(); break;
    case ControlExchange::Result::Csv: handleExport(); break;
    case ControlExchange::Result::Json:
      server.send(command.status, "application/json", command.body);
      break;
  }
}

void runHttp(void *) {
  if (LittleFS.begin(true))
    appLogPrintf("LittleFS: %u of %u bytes used\n", (unsigned)LittleFS.usedBytes(), (unsigned)LittleFS.totalBytes());
  else
    appLogPrintf("LittleFS mount failed");

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/www", HTTP_POST, handleWwwDone, handleWwwUpload);
  server.onNotFound(handleNotFound);
  server.on("/api/table", HTTP_GET, dispatch<snapshotTable>);
  server.on("/api/state", HTTP_GET, dispatch<sendState>);
  server.on("/api/tci", HTTP_POST, dispatch<handleTciSettings>);
  server.on("/api/control", HTTP_POST, dispatch<handleControlMode>);
  server.on("/api/logs", HTTP_GET, handleLogs);
  server.on("/api/logs", HTTP_POST, dispatch<handleLogging>);
  server.on("/api/logs/download", HTTP_GET, handleLogs);
  server.on("/api/select", HTTP_POST, dispatch<handleSelect>);
  server.on("/api/mode", HTTP_POST, dispatch<handleMode>);
  server.on("/api/move", HTTP_POST, dispatch<handleMove>);
  server.on("/api/save", HTTP_POST, dispatch<handleSave>);
  server.on("/api/reset", HTTP_POST, dispatch<handleReset>);
  server.on("/api/points.csv", HTTP_GET, dispatch<snapshotTable>);
  server.on("/api/points.csv", HTTP_POST, dispatch<handleImport>);
  server.on("/api/power", HTTP_POST, dispatch<handlePower>);
  server.on("/api/protection/reset", HTTP_POST, dispatch<handleProtectionReset>);
  server.on("/api/measurements/calibration", HTTP_POST, dispatch<handleMeasurementCalibration>);
  server.on("/api/measurements/power-calibration", HTTP_POST, dispatch<handlePowerCalibration>);
  server.on("/api/measurements/screen-calibration", HTTP_POST, dispatch<handleScreenCalibration>);
  server.on("/api/servo/scan", HTTP_POST, dispatch<handleServoScan>);
  server.on("/api/servo/id", HTTP_POST, dispatch<handleServoId>);
  server.on("/api/switch/zero", HTTP_POST, dispatch<handleSwitchZero>);
  server.on("/api/switch/home", HTTP_POST, dispatch<handleSwitchHome>);
  server.on("/api/switch/jog", HTTP_POST, dispatch<handleSwitchJog>);
  server.begin();
  appLogPrintf("HTTP: server ready on port 80");
  for (;;) {
    server.handleClient();
    vTaskDelay(1);
  }
}
