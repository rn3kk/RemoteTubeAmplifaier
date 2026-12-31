// Only the controller reads live hardware state. Text pointers refer to
// static status literals. HTTP formats this snapshot after ownership returns.
struct StateSnapshot {
  Point point;
  bool hasPoint;
  bool pttOutput;
  bool canSelect;
  bool canEdit;
  int autoTarget;
  int currentFreqKhz;
  int currentCap;
  int currentVario;
  int currentSwitch;
  int switchQueueCount;
  int servoCapPos;
  int servoVarioPos;
  int servoSwitchPos;
  int switchHomeSearchedSteps;
  int pendingRadioFreqKhz;
  bool switchHomeKnown;
  bool tuningMode;
  bool relayPower;
  bool relaySoftstart;
  bool ampStartPending;
  bool relayAnodePsu;
  bool relayHv;
  bool lfBoost;
  bool protectionLatched;
  bool switchMoving;
  bool switchFailed;
  bool switchHomeActive;
  bool switchHomeSearching;
  bool switchHomeChecking;
  bool switchHomeSampleKnown;
  bool switchHomeFailed;
  bool radioFrequencyFailed;
  bool screenCalibrationStorageFault;
  bool screenCalibrationRetryAvailable;
  bool screenCalibrationRecoveryAvailable;
  bool criticalUnknown;
  Retune capRetune;
  Retune varioRetune;
  ControlMode controlMode;
  TciSettings tciSettings;
  MeasurementCalibration measurementCalibration;
  MeasurementCalibration screenCalibrationRecovery;
  float powerScale;
  uint16_t criticalCauses;
  bool busy;
  const char* switchErrorText;
  const char* reason;
  const char* amp;
  int remain;
  bool logging;
  TciStatus tci;
  uint32_t measurementNow;
  int calibrationState;
  int calibrationError;
  bool configured;
  const char* ina226;
  const char* ina3221;
  MeasurementValue anode;
  MeasurementValue screenRaw;
  MeasurementValue grid;
  MeasurementValue powerUa;
  bool anodeReady;
  bool screenReady;
  const char* criticalStatus;
  String peaks;
  String watts;
  void send() const;
};
StateSnapshot stateSnapshot;

void sendState() {
  StateSnapshot &v = stateSnapshot;
  const Point *p = findPoint(currentFreqKhz);
  v.hasPoint = p != nullptr;
  if (p) v.point = *p;
  portENTER_CRITICAL(&protectionMux);
  v.pttOutput = pttCommandActive;
  portEXIT_CRITICAL(&protectionMux);
  v.currentFreqKhz = currentFreqKhz;
  v.currentCap = currentCap;
  v.currentVario = currentVario;
  v.currentSwitch = currentSwitch;
  v.switchQueueCount = switchQueueCount;
  v.servoCapPos = servoCapPos;
  v.servoVarioPos = servoVarioPos;
  v.servoSwitchPos = servoSwitchPos;
  v.switchHomeSearchedSteps = switchHomeSearchedSteps;
  v.pendingRadioFreqKhz = pendingRadioFreqKhz;
  v.switchHomeKnown = switchHomeKnown;
  v.tuningMode = tuningMode;
  v.relayPower = relayPower;
  v.relaySoftstart = relaySoftstart;
  v.ampStartPending = ampStartPending;
  v.relayAnodePsu = relayAnodePsu;
  v.relayHv = relayHv;
  v.lfBoost = lfBoost;
  v.protectionLatched = protectionLatched;
  v.switchMoving = switchMoving;
  v.switchFailed = switchFailed;
  v.switchHomeActive = switchHomeActive;
  v.switchHomeSearching = switchHomeSearching;
  v.switchHomeChecking = switchHomeChecking;
  v.switchHomeSampleKnown = switchHomeSampleKnown;
  v.switchHomeFailed = switchHomeFailed;
  v.radioFrequencyFailed = radioFrequencyFailed;
  v.screenCalibrationStorageFault = screenCalibrationStorageFault;
  v.screenCalibrationRetryAvailable = screenCalibrationRetryAvailable;
  v.screenCalibrationRecoveryAvailable = screenCalibrationRecoveryAvailable;
  v.criticalUnknown = criticalUnknown;
  v.capRetune = capRetune;
  v.varioRetune = varioRetune;
  v.controlMode = controlMode;
  v.tciSettings = tciSettings;
  v.measurementCalibration = measurementCalibration;
  v.screenCalibrationRecovery = screenCalibrationRecovery;
  v.powerScale = powerScale;
  v.criticalCauses = criticalCauses;
  v.busy = switchBusy();
  v.switchErrorText = switchErrorText;
  v.reason = pttBlockReason();
  v.amp = ampStateName();
  v.remain = ampRemainSeconds();
  v.logging = appLogEnabled();
  v.tci = tciReadStatus();
  v.measurementNow = millis();
  v.calibrationState = static_cast<int>(screenCalibration.state());
  v.calibrationError = static_cast<int>(screenCalibration.error());
  v.configured = measurements.configured();
  v.ina226 = measurements.ina226Status();
  v.ina3221 = measurements.ina3221Status();
  v.anode = measurements.anode();
  v.screenRaw = measurements.screenRaw();
  v.grid = measurements.grid();
  v.powerUa = measurements.powerMicroamps();
  v.anodeReady = measurements.anodeLimitReady();
  v.screenReady = measurements.screenLimitReady();
  v.criticalStatus = measurements.criticalStatus();
  v.peaks = protectionPeaksJson();
  v.watts = powerWattsNumber(measurements.powerMicroamps(), v.measurementNow);
  const AutoSelection selection = automaticSelection();
  const TciStatus &selectionTci = v.tci;
  v.canSelect = ampState == AMP_READY && (controlMode == ControlMode::Manual ||
      (tuningMode && pendingRadioRequest == 0 && selectionTci.link == TciLink::Connected &&
       selectionTci.radio.runningKnown && selectionTci.radio.running && !transceiverTransmitting()));
  v.canEdit = ampState == AMP_READY && tuningMode && currentFreqKhz > 0 &&
      (controlMode == ControlMode::Manual || automaticEditingAllowed());
  v.autoTarget = selection.index >= 0 ? points[selection.index].freqKhz : 0;
  command.result = ControlExchange::Result::State;
}

void StateSnapshot::send() const {
  const Point *p = hasPoint ? &point : nullptr;
  String json = "{\"freq\":" + String(currentFreqKhz) + ",\"cap\":" + String(currentCap) +
                ",\"vario\":" + String(currentVario) + ",\"sw\":" + String(currentSwitch) +
                ",\"swmax\":" + String(SWITCH_POSITIONS) + ",\"swZero\":" + jsonBool(switchHomeKnown) +
                ",\"swQueue\":" + String(switchQueueCount) + ",\"swQueueBusy\":" + jsonBool(busy) +
                ",\"swError\":\"" + String(switchErrorText) + "\",\"tuning\":" + (tuningMode ? "true" : "false") +
                ",\"saved\":" + (p && p->saved ? "true" : "false") +
                ",\"pcap\":" + String(p ? p->cap : -1) + ",\"pvario\":" + String(p ? p->vario : -1) +
                ",\"psw\":" + String(p ? p->sw : 0) + ",\"plf\":" + String(p ? p->lf : 0);
  json += String(",\"amp\":\"") + amp + "\",\"remain\":" + String(remain) +
          ",\"power\":" + jsonBool(relayPower) + ",\"soft\":" + jsonBool(relaySoftstart) +
          ",\"ampStartPending\":" + jsonBool(ampStartPending) +
          ",\"anodePsu\":" + jsonBool(relayAnodePsu) + ",\"anode\":" + jsonBool(relayHv) +
          ",\"lf\":" + jsonBool(lfBoost) +
          ",\"protect\":false,\"protectLatched\":" + jsonBool(protectionLatched) +
          ",\"pttAllowed\":" + jsonBool(reason == nullptr) +
          ",\"pttOutput\":" + jsonBool(pttOutput) +
          ",\"pttReason\":\"" + (reason ? reason : "") + "\"" +
          ",\"servoCap\":" + String(servoCapPos) + ",\"servoVario\":" + String(servoVarioPos) +
          ",\"servoSwitch\":" + String(servoSwitchPos) + ",\"swMoving\":" + jsonBool(switchMoving) +
          ",\"swFailed\":" + jsonBool(switchFailed) +
#if SWITCH_HOME_ENABLED
          ",\"swHome\":" + jsonBool(switchHomeActive) + ",\"swHomeSearch\":" + jsonBool(switchHomeSearching) +
          ",\"swHomeChecking\":" + jsonBool(switchHomeChecking) +
          ",\"swHomeSampleKnown\":" + jsonBool(switchHomeSampleKnown) +
          ",\"swHomeSteps\":" + String(switchHomeSearchedSteps) +
          ",\"swHomeFailed\":" + jsonBool(switchHomeFailed) +
#endif
          ",\"capMoving\":" + jsonBool(capRetune.moving) + ",\"capFailed\":" + jsonBool(capRetune.failed) +
          ",\"varioMoving\":" + jsonBool(varioRetune.moving) + ",\"varioFailed\":" + jsonBool(varioRetune.failed) +
          ",\"api\":" + String(WWW_API_VERSION) + ",\"logsEnabled\":" + jsonBool(logging) +
          ",\"control\":\"" + (controlMode == ControlMode::Automatic ? "auto" : "manual") + "\"";
  json += ",\"radioPending\":" + String(pendingRadioFreqKhz) + ",\"radioFailed\":" + jsonBool(radioFrequencyFailed);
  json += ",\"autoTarget\":" + String(autoTarget) +
          ",\"canSelect\":" + jsonBool(canSelect) + ",\"canEdit\":" + jsonBool(canEdit);
  const bool connected = tci.link == TciLink::Connected;
  const bool dataValid = connected && (!tci.radio.runningKnown || tci.radio.running);
  json += String(",\"tci\":{\"host\":\"") + tciSettings.host + "\",\"port\":" + String(tciSettings.port) +
          ",\"enabled\":" + jsonBool(tciSettings.enabled) + ",\"link\":\"" + tciLinkName(tci.link) +
          "\",\"running\":" + (connected && tci.radio.runningKnown ? jsonBool(tci.radio.running) : "null") +
          ",\"frequency\":" + (dataValid && tci.radio.frequencyValid ? String(tci.radio.frequencyHz) : String("null")) +
          ",\"modulation\":" + (dataValid && tci.radio.modulationValid ? String("\"") + tci.radio.modulation + "\"" : String("null")) + "}}";
  json.remove(json.length() - 1);
  json += String(",\"measurements\":{\"calibrationState\":") + String(calibrationState) +
          ",\"calibrationError\":" + String(calibrationError) +
          ",\"calibrationFault\":" + jsonBool(screenCalibrationStorageFault) +
          ",\"calibrationRetry\":" + jsonBool(screenCalibrationRetryAvailable) +
          ",\"calibrationRecovery\":" + (screenCalibrationRecoveryAvailable ? String(screenCalibrationRecovery.screenIdle, 3) : String("null")) +
          ",\"configured\":" + jsonBool(configured) +
          ",\"ina226\":\"" + ina226 + "\",\"ina3221\":\"" + ina3221 +
          "\",\"anodeMa\":" + measurementNumber(anode, measurementNow, measurementCalibration.anodeOffset) +
          ",\"screenRawMa\":" + measurementNumber(screenRaw, measurementNow, measurementCalibration.screenOffset) +
          ",\"gridMa\":" + measurementNumber(grid, measurementNow, measurementCalibration.gridOffset) +
          ",\"powerUa\":" + measurementNumber(powerUa, measurementNow, measurementCalibration.powerOffset) +
          ",\"powerScale\":" + (isfinite(powerScale) && powerScale > 0.0f ? powerNumber(powerScale) : String("null")) +
          ",\"powerW\":" + watts +
          ",\"screenMa\":" + (measurementCalibration.idleValid ?
              measurementNumber(screenRaw, measurementNow, measurementCalibration.screenOffset - measurementCalibration.screenIdle) : String("null")) +
          ",\"screenCalibrated\":" + jsonBool(measurementCalibration.idleValid) +
          ",\"anodeLimitSet\":" + jsonBool(anodeReady) +
          ",\"screenLimitSet\":" + jsonBool(screenReady) +
          ",\"criticalStatus\":\"" + criticalStatus + "\"" +
          ",\"peaks\":" + peaks +
          ",\"criticalCauses\":" + String(criticalCauses) +
          ",\"criticalUnknown\":" + jsonBool(criticalUnknown) +
          ",\"anodeOffset\":" + String(measurementCalibration.anodeOffset, 3) +
          ",\"screenOffset\":" + String(measurementCalibration.screenOffset, 3) +
          ",\"gridOffset\":" + String(measurementCalibration.gridOffset, 3) +
          ",\"powerOffset\":" + String(measurementCalibration.powerOffset, 3) +
          ",\"screenIdle\":" + (measurementCalibration.idleValid ? String(measurementCalibration.screenIdle, 3) : String("null")) + "}}";
  server.send(200, "application/json", json);
}
