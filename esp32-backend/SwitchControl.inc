int wrapSteps(int steps) {
  steps %= 4096;
  return steps < 0 ? steps + 4096 : steps;
}

int shortestDelta(int from, int to) {
  int delta = wrapSteps(to - from);
  return delta > 2048 ? delta - 4096 : delta;
}

bool switchAngleNearHome(int angle) {
  return angle >= 0 && abs(shortestDelta(angle, switchHomeCenterAngle)) <= SWITCH_TOLERANCE;
}

int switchAngleForPos(int pos) {
  return wrapSteps(switchHomeCenterAngle + (pos - 1) * SWITCH_STEPS_PER_POS);
}

void saveSwitchConfirmed(int pos) {
  prefs.putUChar(PREFS_KEY_SW_POS, (uint8_t)pos);
}

void loadSwitchStateFromNvs() {
  const int lastConfirmed = prefs.getUChar(PREFS_KEY_SW_POS, 0);
  currentSwitch = 0;
  switchHomeKnown = false;
  switchFailed = false;
  appLogPrintf("switch NVS: last confirmed pos=%d; home search required", lastConfirmed);
}

int readSwitchPos() {
  const int raw = stsReadPosition(SERVO_ID_SWITCH);
  return raw < 0 ? -1 : wrapSteps(raw);
}

bool ensureSwitchMultiTurn() {
  const int mode = stsReadByte(SERVO_ID_SWITCH, STS_REG_MODE);
  const int minAngle = stsReadWord(SERVO_ID_SWITCH, STS_REG_MIN_ANGLE);
  const int maxAngle = stsReadWord(SERVO_ID_SWITCH, STS_REG_MAX_ANGLE);
  if (mode < 0 || minAngle < 0 || maxAngle < 0)
    return false;
  if (mode == STS_MODE_POSITION && minAngle == 0 && maxAngle == 0)
    return true;

  stsWriteByte(SERVO_ID_SWITCH, STS_REG_LOCK, 1);
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_POSITION);
  stsWriteWord(SERVO_ID_SWITCH, STS_REG_MIN_ANGLE, 0);
  stsWriteWord(SERVO_ID_SWITCH, STS_REG_MAX_ANGLE, 0);
  return stsReadByte(SERVO_ID_SWITCH, STS_REG_MODE) == STS_MODE_POSITION &&
         stsReadWord(SERVO_ID_SWITCH, STS_REG_MIN_ANGLE) == 0 &&
         stsReadWord(SERVO_ID_SWITCH, STS_REG_MAX_ANGLE) == 0;
}

uint32_t switchTravelMs(int steps, uint16_t speed) {
  const uint32_t travel = (uint32_t)abs(steps) * 1000UL / speed;
  return travel + SWITCH_TIMEOUT_BASE_MS;
}

bool switchOperationIsHome() {
  return switchHomeSearching || switchOperation == SWITCH_OP_HOME_BASELINE ||
         switchOperation == SWITCH_OP_HOME_SEARCH ||
         switchOperation == SWITCH_OP_HOME_SETTLE ||
         switchOperation == SWITCH_OP_HOME_FINALIZE ||
         switchOperation == SWITCH_OP_HOME_RETURN;
}

uint16_t switchOperationSpeed() {
  return switchOperationIsHome() ? SWITCH_HOME_SERVO_SPEED : SWITCH_SERVO_SPEED;
}

bool switchBusy() {
  return switchOperation != SWITCH_OP_IDLE || switchQueueCount > 0 || switchHomePending ||
         switchShutdownReturnPending;
}

void cancelSwitchQueue(const char *reason) {
  if (switchQueueCount > 0)
    appLogPrintf("switch queue: cancelled %d command(s): %s", switchQueueCount, reason);
  switchQueueCount = 0;
}

bool enqueueSwitchCommand(SwitchCommandType type, int position) {
  if (type == SWITCH_CMD_POSITION) {
    int writeIndex = 0;
    for (int readIndex = 0; readIndex < switchQueueCount; readIndex++) {
      if (switchQueue[readIndex].type == SWITCH_CMD_POSITION)
        continue;
      if (writeIndex != readIndex)
        switchQueue[writeIndex] = switchQueue[readIndex];
      writeIndex++;
    }
    switchQueueCount = writeIndex;
  }
  if (switchQueueCount >= SWITCH_QUEUE_CAPACITY) {
    appLogPrintf("switch queue: full; command not accepted");
    return false;
  }

  switchQueue[switchQueueCount].type = type;
  switchQueue[switchQueueCount].position = position;
  switchQueueCount++;
  appLogPrintf("switch queue: accepted type=%d pos=%d depth=%d",
               static_cast<int>(type), position, switchQueueCount);
  if (type != SWITCH_CMD_ZERO && type != SWITCH_CMD_HOME && !switchHomeKnown &&
      !switchHomeFailed && servoSwitchPos >= 0 &&
      !switchOperationIsHome()) {
    switchHomePending = true;
    switchHomeUseKnownPosition = false;
  }
  updatePtt();
  return true;
}

SwitchCommand popSwitchCommand() {
  SwitchCommand command = {SWITCH_CMD_HOME, 0};
  if (switchQueueCount == 0)
    return command;
  command = switchQueue[0];
  for (int i = 1; i < switchQueueCount; i++)
    switchQueue[i - 1] = switchQueue[i];
  switchQueueCount--;
  return command;
}

void updateSwitchSensor() {
#if SWITCH_HOME_ENABLED
  const int pinLevel = digitalRead(SWITCH_HOME_PIN);
  const bool raw = pinLevel == SWITCH_HOME_ACTIVE_LEVEL;
  if (raw != switchHomeRaw) {
    switchHomeRaw = raw;
    switchHomeSince = millis();
    const int angle = readSwitchPos();
    const int moving = stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING);
    appLogPrintf("switch home raw edge pin=%d interpreted=%s angle=%d count=%d goal=%d moving=%d",
                 pinLevel, raw ? "active" : "inactive", angle, switchStepCount,
                 switchGoal, moving);
  }
  if (raw != switchHomeActive && millis() - switchHomeSince >= SWITCH_HOME_DEBOUNCE_MS) {
    switchHomeActive = raw;
    switchHomeSensorTransition = switchHomeActive ? 1 : 0;
    const int angle = readSwitchPos();
    const int moving = stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING);
    switchHomeTransitionAngle = angle;
    switchHomeTransitionCount = switchLastPosition >= 0 && angle >= 0
                                    ? switchStepCount + shortestDelta(switchLastPosition, angle)
                                    : switchStepCount;
    switchHomeTransitionMoving = moving;
    appLogPrintf("switch home stable edge -> %s angle=%d count=%d goal=%d moving=%d",
                 switchHomeActive ? "active" : "inactive", angle,
                 switchHomeTransitionCount, switchGoal, moving);
  }
#endif
}

void markSwitchUnknown() {
  currentSwitch = 0;
  switchHomeKnown = false;
  updatePtt();
}

void failSwitchOperation(const char *reason, bool homeFailure) {
  const bool wasHome = switchOperationIsHome();
  switchOperation = SWITCH_OP_IDLE;
  switchHomePhase = SWITCH_HOME_NONE;
  switchMoving = false;
  switchHomeSearching = false;
  switchHomeSettling = false;
  switchCorrecting = false;
  switchHomePending = false;
  switchFailed = true;
  switchHomeFailed = homeFailure || wasHome;
  switchErrorText = reason;
  switchHomeKnown = false;
  currentSwitch = 0;
  ampStartPending = false;
  if (wasHome || homeFailure)
    switchShutdownReturnPending = false;
  autoSwitchRecoveryPending = false;
  cancelSwitchQueue(reason);
  appLogPrintf("switch: operation failed: %s", reason);
  updatePtt();
}

void beginSwitchMotion(int goal, int targetAngle, int targetPosition,
                       SwitchMovePurpose purpose, SwitchOperation operation) {
  const bool pttWasOn = relayPttAvailable;
  const int steps = goal - switchStepCount;
  switchGoal = goal;
  switchTarget = wrapSteps(targetAngle);
  switchTargetPosition = targetPosition;
  switchMovePurpose = purpose;
  switchOperation = operation;
  switchMoving = true;
  switchStableCount = 0;
  switchCorrecting = false;
  switchCorrectionCount = 0;
  switchOperationStart = millis();
  switchLastCommandAt = switchOperationStart;
  const uint16_t speed = switchOperationSpeed();
  switchTimeoutMs = switchTravelMs(steps, speed) * 2 + 2000;
  switchLastSampleAt = switchOperationStart;
  if (operation == SWITCH_OP_HOME_SETTLE || operation == SWITCH_OP_HOME_FINALIZE ||
      operation == SWITCH_OP_HOME_RETURN)
    switchHomeSettling = true;
  updatePtt();
  if (pttWasOn)
    delay(PTT_RELEASE_MS);
  setServoPositionAtSpeed(SERVO_ID_SWITCH, goal, speed);
  if (operation == SWITCH_OP_HOME_SEARCH) {
    switchHomeScanMoveCount++;
    if (switchHomeScanMoveCount == 1 || switchHomeScanMoveCount % 16 == 0)
      appLogPrintf("switch: scan progress move=%d goal=%d measured=%d count=%d reed=%s",
                   switchHomeScanMoveCount, goal, servoSwitchPos, switchStepCount,
                   switchHomeActive ? "active" : "inactive");
  } else {
    appLogPrintf("switch: move goal=%d angle=%d logical=%d speed=%u", goal, switchTarget,
                 targetPosition, speed);
  }
}

bool resetSwitchCounterAtCurrentAngle(bool forHome) {
  if (!ensureSwitchMultiTurn())
    return false;
  if (stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0)
    return false;
  int angle = readSwitchPos();
  if (angle < 0)
    return false;

  stsWriteByte(SERVO_ID_SWITCH, STS_REG_LOCK, 1);
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_STEP);
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_POSITION);
  delay(5);
  if (stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0)
    return false;
  angle = readSwitchPos();
  if (angle < 0)
    return false;

  switchGoal = angle;
  switchStepCount = angle;
  switchLastPosition = angle;
  switchLastSampleAt = millis();
  switchStartAngle = angle;
  switchOperationStart = millis();
  switchLastCommandAt = switchOperationStart;
  switchTimeoutMs = SWITCH_TIMEOUT_BASE_MS;
  switchOperation = forHome ? SWITCH_OP_HOME_BASELINE : SWITCH_OP_ZERO_BASELINE;
  switchMovePurpose = forHome ? SWITCH_PURPOSE_HOME_SETTLE : SWITCH_PURPOSE_ZERO;
  switchTarget = angle;
  switchTargetPosition = 0;
  switchMoving = true;
  switchStableCount = 0;
  switchCorrecting = false;
  switchCorrectionCount = 0;
  setServoPositionAtSpeed(SERVO_ID_SWITCH, angle,
                          forHome ? SWITCH_HOME_SERVO_SPEED : SWITCH_SERVO_SPEED);
  return true;
}

bool startSwitchCounterRebase() {
  if (!ensureSwitchMultiTurn())
    return false;
  if (stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0)
    return false;
  int angle = readSwitchPos();
  if (angle < 0)
    return false;
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_LOCK, 1);
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_STEP);
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_POSITION);
  delay(5);
  if (stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0)
    return false;
  angle = readSwitchPos();
  if (angle < 0)
    return false;

  switchGoal = angle;
  switchStepCount = angle;
  switchLastPosition = angle;
  switchLastSampleAt = millis();
  switchTarget = angle;
  switchTargetPosition = currentSwitch;
  switchOperation = SWITCH_OP_REBASE;
  switchMovePurpose = SWITCH_PURPOSE_POSITION;
  switchMoving = true;
  switchStableCount = 0;
  switchCorrectionCount = 0;
  switchCorrecting = false;
  switchOperationStart = millis();
  switchLastCommandAt = switchOperationStart;
  switchTimeoutMs = SWITCH_TIMEOUT_BASE_MS;
  setServoPositionAtSpeed(SERVO_ID_SWITCH, angle, SWITCH_SERVO_SPEED);
  updatePtt();
  appLogPrintf("switch: servo counter rebased at confirmed position %d", currentSwitch);
  return true;
}

void startSwitchHome(bool useKnownPosition) {
  if (servoSwitchPos < 0) {
    switchHomePending = true;
    switchHomeUseKnownPosition = useKnownPosition;
    return;
  }
  switchHomePending = false;
  switchHomeFailed = false;
  switchFailed = false;
  switchErrorText = "";
  switchHomeSearching = true;
  switchHomeSettling = false;
  switchHomeStart = millis();
  switchHomePhase = SWITCH_HOME_NONE;
  switchHomeSensorTransition = -1;
  switchHomeScanMoveCount = 0;
  updatePtt();

  if (useKnownPosition && switchHomeKnown && currentSwitch > 1 && !switchHomeActive) {
    appLogPrintf("switch: return to position 1 using tracked position");
    const int delta = shortestDelta5(currentSwitch, 1);
    const int goal = switchGoal + delta * SWITCH_STEPS_PER_POS * SWITCH_DIRECTION;
    beginSwitchMotion(goal, switchHomeCenterAngle, 1, SWITCH_PURPOSE_HOME_APPROACH,
                      SWITCH_OP_MOVE);
    return;
  }

  if (!resetSwitchCounterAtCurrentAngle(true)) {
    failSwitchOperation("не удалось задать стартовый счёт поиска", true);
    return;
  }
  updatePtt();
  appLogPrintf("switch: home search baseline at angle %d", switchStartAngle);
}

void requestSwitchHome(bool useKnownPosition) {
  if (switchOperationIsHome())
    return;
  switchHomePending = true;
  switchHomeUseKnownPosition = useKnownPosition;
  switchHomeFailed = false;
  switchFailed = false;
  switchErrorText = "";
  updatePtt();
}

void startHomeCenterReturn() {
  switchHomeCenterAngle = wrapSteps(switchHomeCenterCount);
  beginSwitchMotion(switchHomeCenterCount, switchHomeCenterAngle, 1,
                    SWITCH_PURPOSE_HOME_SETTLE, SWITCH_OP_HOME_RETURN);
  appLogPrintf("switch: reed zone edges entry=%d exit=%d width=%d center=%d angle=%d; returning to center",
               switchHomeEntryCount, switchHomeExitCount,
               abs(switchHomeExitCount - switchHomeEntryCount),
               switchHomeCenterCount, switchHomeCenterAngle);
}

void startNextHomeSearchStep() {
  const int searchLimit = switchHomeStartedInZone
                              ? SWITCH_HOME_ACTIVE_START_LIMIT
                              : SWITCH_HOME_SEARCH_LIMIT;
  const int forwardLimit = switchHomeOrigin + searchLimit;
  const int reverseLimit = switchHomeOrigin - searchLimit;
  if (switchHomePhase == SWITCH_HOME_FORWARD && switchGoal >= forwardLimit) {
    if (switchHomeStartedInZone) {
      if (switchHomeEdgeStage == SWITCH_EDGE_SEEK_INACTIVE) {
        failSwitchOperation("геркон не вышел из активной зоны за 90° прямого поиска", true);
        return;
      }
      switchHomePhase = SWITCH_HOME_REVERSE;
      appLogPrintf("switch: active at start; reversing to find the other zone edge");
    } else if (switchHomeEdgeStage == SWITCH_EDGE_SEEK_EXIT) {
      if (switchGoal >= forwardLimit + SWITCH_HOME_MAX_ZONE_WIDTH) {
        failSwitchOperation("не удалось выйти из зоны геркона в прямом поиске", true);
        return;
      }
    } else {
      switchHomePhase = SWITCH_HOME_REVERSE;
    }
  }
  if (switchHomePhase == SWITCH_HOME_REVERSE && switchGoal <= reverseLimit) {
    if (switchHomeStartedInZone) {
      failSwitchOperation("не удалось найти обе границы зоны геркона за 90° в каждую сторону", true);
      return;
    }
    if (switchHomeEdgeStage == SWITCH_EDGE_SEEK_EXIT ||
        switchHomeEdgeStage == SWITCH_EDGE_SEEK_INACTIVE) {
      if (switchGoal <= reverseLimit - SWITCH_HOME_MAX_ZONE_WIDTH) {
        failSwitchOperation("не удалось выйти из зоны геркона в обратном поиске", true);
        return;
      }
    } else {
      failSwitchOperation("геркон не найден в пределах ±10240 шагов", true);
      return;
    }
  }

  int nextGoal = switchGoal;
  if (switchHomePhase == SWITCH_HOME_FORWARD) {
    nextGoal += SWITCH_HOME_STEP;
    const int limit = !switchHomeStartedInZone &&
                              (switchHomeEdgeStage == SWITCH_EDGE_SEEK_EXIT ||
                               switchHomeEdgeStage == SWITCH_EDGE_SEEK_INACTIVE)
                          ? forwardLimit + SWITCH_HOME_MAX_ZONE_WIDTH
                          : forwardLimit;
    if (nextGoal > limit)
      nextGoal = limit;
  } else {
    if (switchGoal <= reverseLimit && !switchHomeStartedInZone &&
        switchHomeEdgeStage != SWITCH_EDGE_SEEK_EXIT &&
        switchHomeEdgeStage != SWITCH_EDGE_SEEK_INACTIVE) {
      failSwitchOperation("геркон не найден в пределах ±10240 шагов", true);
      return;
    }
    nextGoal -= SWITCH_HOME_STEP;
    const int limit = !switchHomeStartedInZone &&
                              (switchHomeEdgeStage == SWITCH_EDGE_SEEK_EXIT ||
                               switchHomeEdgeStage == SWITCH_EDGE_SEEK_INACTIVE)
                          ? reverseLimit - SWITCH_HOME_MAX_ZONE_WIDTH
                          : reverseLimit;
    if (nextGoal < limit)
      nextGoal = limit;
  }
  switchHomeSearchedSteps = abs(nextGoal - switchHomeOrigin);
  beginSwitchMotion(nextGoal, wrapSteps(nextGoal), 0, SWITCH_PURPOSE_HOME_SETTLE,
                    SWITCH_OP_HOME_SEARCH);
}

void startSwitchPositionMove(int position, SwitchMovePurpose purpose) {
  if (position < 1 || position > SWITCH_POSITIONS || switchHomeKnown == false) {
    if (!switchHomeKnown)
      requestSwitchHome(false);
    return;
  }
  if (position == currentSwitch) {
    if (position == 1)
      requestSwitchHome(false);
    return;
  }
  const int delta = shortestDelta5(currentSwitch, position);
  const int goal = switchGoal + delta * SWITCH_STEPS_PER_POS * SWITCH_DIRECTION;
  beginSwitchMotion(goal, switchAngleForPos(position), position, purpose, SWITCH_OP_MOVE);
}

bool setSwitch(int position) {
  if (position < 1 || position > SWITCH_POSITIONS)
    return false;
  return enqueueSwitchCommand(SWITCH_CMD_POSITION, position);
}

bool requestSwitchHomeFromPanel() {
  return enqueueSwitchCommand(SWITCH_CMD_HOME, 0);
}

bool requestSwitchZeroFromPanel() {
  return enqueueSwitchCommand(SWITCH_CMD_ZERO, 0);
}

void declareSwitchHome() {
  if (!switchHomeActive || !switchAngleNearHome(switchLastPosition) ||
      stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0) {
    failSwitchOperation("геркон или середина его зоны не подтверждены", true);
    return;
  }
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_LOCK, 1);
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_STEP);
  stsWriteByte(SERVO_ID_SWITCH, STS_REG_MODE, STS_MODE_POSITION);
  delay(5);
  const int angle = readSwitchPos();
  if (!switchAngleNearHome(angle) || stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0) {
    failSwitchOperation("после фиксации середины зоны изменился угол серво", true);
    return;
  }

  switchStepCount = angle;
  switchGoal = angle;
  switchLastPosition = angle;
  switchTarget = switchHomeCenterAngle;
  switchTargetPosition = 1;
  switchHomeSettling = true;
  switchHomeSearching = true;
  switchHomeStart = millis();
  switchHomeFailed = false;
  switchFailed = false;
  switchOperation = SWITCH_OP_HOME_FINALIZE;
  switchMovePurpose = SWITCH_PURPOSE_HOME_SETTLE;
  switchOperationStart = millis();
  switchLastCommandAt = switchOperationStart;
  switchTimeoutMs = SWITCH_TIMEOUT_BASE_MS;
  switchLastSampleAt = switchOperationStart;
  switchMoving = true;
  switchStableCount = 0;
  setServoPositionAtSpeed(SERVO_ID_SWITCH, angle, SWITCH_HOME_SERVO_SPEED);
  appLogPrintf("switch: logical position 1 set at reed-zone center angle=%d; verifying sensor",
               switchHomeCenterAngle);
}

void completeSwitchHome() {
  switchOperation = SWITCH_OP_IDLE;
  switchHomePhase = SWITCH_HOME_NONE;
  switchMoving = false;
  switchHomeSearching = false;
  switchHomeSettling = false;
  switchHomeFailed = false;
  switchFailed = false;
  switchHomeKnown = true;
  currentSwitch = 1;
  switchHomePending = false;
  switchShutdownReturnPending = false;
  switchCorrecting = false;
  switchStableCount = 0;
  autoSwitchRecoveryPending = false;
  switchErrorText = "";
  if (switchForceInvalidationPending) {
    switchForceInvalidationPending = false;
    markSwitchUnknown();
    switchFailed = false;
    switchErrorText = "немедленное выключение; поиск потребуется при следующем включении";
    appLogPrintf("switch: home reached during force-off; reference remains invalid");
    return;
  }
  saveSwitchConfirmed(1);
  appLogPrintf("switch: position 1 confirmed by sensor");
  if (ampStartPending) {
    ampStartPending = false;
    startAmpPowerSequence();
  }
  updatePtt();
}

void finishSwitchMotion() {
  const SwitchOperation finishedOperation = switchOperation;
  const SwitchMovePurpose purpose = switchMovePurpose;
  switchOperation = SWITCH_OP_IDLE;
  switchMoving = false;
  switchStableCount = 0;
  switchCorrecting = false;

  if (switchForceInvalidationPending) {
    switchForceInvalidationPending = false;
    switchHomeSearching = false;
    switchHomeSettling = false;
    switchHomePhase = SWITCH_HOME_NONE;
    markSwitchUnknown();
    switchFailed = false;
    switchErrorText = "немедленное выключение; положение нужно найти заново";
    appLogPrintf("switch: motion ended after force-off; position invalidated");
    updatePtt();
    return;
  }

  if (finishedOperation == SWITCH_OP_HOME_BASELINE) {
    switchHomeOrigin = switchStepCount;
    switchHomePhase = SWITCH_HOME_FORWARD;
    switchHomeStartedInZone = switchHomeActive;
    switchHomeEdgeStage = switchHomeActive ? SWITCH_EDGE_SEEK_INACTIVE
                                           : SWITCH_EDGE_SEEK_ACTIVE;
    appLogPrintf("switch: search baseline count=%d angle=%d reed=%s",
                 switchHomeOrigin, switchLastPosition,
                 switchHomeActive ? "active" : "inactive");
    startNextHomeSearchStep();
    return;
  }
  if (finishedOperation == SWITCH_OP_ZERO_BASELINE) {
    const int delta = shortestDelta(switchLastPosition, 0);
    beginSwitchMotion(switchStepCount + delta, 0, 0, SWITCH_PURPOSE_ZERO, SWITCH_OP_ZERO);
    return;
  }
  if (finishedOperation == SWITCH_OP_HOME_SEARCH) {
    startNextHomeSearchStep();
    return;
  }
  if (finishedOperation == SWITCH_OP_HOME_SETTLE ||
      finishedOperation == SWITCH_OP_HOME_RETURN) {
    if (!switchHomeActive) {
      failSwitchOperation("геркон не активен после возврата к середине зоны", true);
      return;
    }
    if (!switchAngleNearHome(switchLastPosition)) {
      failSwitchOperation("вал не дошёл до середины зоны геркона", true);
      return;
    }
    declareSwitchHome();
    return;
  }
  if (finishedOperation == SWITCH_OP_HOME_FINALIZE) {
    if (!switchHomeActive || !switchAngleNearHome(switchLastPosition)) {
      failSwitchOperation("датчик или середина зоны не подтверждены после фиксации home", true);
      return;
    }
    completeSwitchHome();
    return;
  }
  if (finishedOperation == SWITCH_OP_REBASE) {
    appLogPrintf("switch: counter rebase complete; logical position %d retained", currentSwitch);
    updatePtt();
    return;
  }
  if (purpose == SWITCH_PURPOSE_ZERO) {
    markSwitchUnknown();
    switchFailed = false;
    appLogPrintf("switch: shaft moved to 0 degrees; logical position invalidated");
    return;
  }
  if (purpose == SWITCH_PURPOSE_HOME_APPROACH) {
    if (switchHomeActive) {
      declareSwitchHome();
      return;
    }
    markSwitchUnknown();
    if (!resetSwitchCounterAtCurrentAngle(true))
      failSwitchOperation("не удалось начать поиск после неактивного геркона", true);
    return;
  }

  if (switchTargetPosition == 1) {
    if (switchHomeActive) {
      declareSwitchHome();
      return;
    }
    appLogPrintf("switch: position 1 reached by count but sensor is inactive; starting bounded search");
    markSwitchUnknown();
    requestSwitchHome(false);
    return;
  }

  currentSwitch = switchTargetPosition;
  switchFailed = false;
  switchErrorText = "";
  saveSwitchConfirmed(currentSwitch);
  appLogPrintf("switch: position %d confirmed by tracked steps", currentSwitch);
  if (abs(switchGoal) >= SWITCH_GOAL_REBASE_AT && !startSwitchCounterRebase()) {
    failSwitchOperation("не удалось перебазировать счёт серво на фиксаторе", false);
    return;
  }
  updatePtt();
}

void startQueuedSwitchCommand(const SwitchCommand &command) {
  if (command.type == SWITCH_CMD_POSITION) {
    startSwitchPositionMove(command.position, SWITCH_PURPOSE_POSITION);
    return;
  }
  if (command.type == SWITCH_CMD_NEXT || command.type == SWITCH_CMD_PREVIOUS) {
    if (!switchHomeKnown) {
      requestSwitchHome(false);
      return;
    }
    const int target = currentSwitch + (command.type == SWITCH_CMD_NEXT ? 1 : -1);
    if (target < 1 || target > SWITCH_POSITIONS) {
      appLogPrintf("switch: jog at end stop ignored, pos=%d", currentSwitch);
      return;
    }
    startSwitchPositionMove(target, SWITCH_PURPOSE_POSITION);
    return;
  }
  if (command.type == SWITCH_CMD_HOME) {
    requestSwitchHome(false);
    return;
  }
  if (command.type == SWITCH_CMD_ZERO) {
    if (!ensureSwitchMultiTurn() || !resetSwitchCounterAtCurrentAngle(false)) {
      failSwitchOperation("не удалось начать сервисное движение к 0°", false);
      return;
    }
    updatePtt();
  }
}

void startPendingSwitchWork() {
  if (switchOperation != SWITCH_OP_IDLE || servoSwitchPos < 0)
    return;
  if (switchHomePending) {
    if (controlMode == ControlMode::Automatic && transceiverTransmitting())
      return;
    const bool useKnownPosition = switchHomeUseKnownPosition;
    startSwitchHome(useKnownPosition);
    return;
  }
  if (switchShutdownReturnPending) {
    startSwitchHome(true);
    return;
  }
  if (switchQueueCount == 0)
    return;
  if (switchQueue[0].type == SWITCH_CMD_HOME || switchQueue[0].type == SWITCH_CMD_ZERO) {
    const SwitchCommand command = popSwitchCommand();
    startQueuedSwitchCommand(command);
    return;
  }
  if (!switchHomeKnown) {
    requestSwitchHome(false);
    return;
  }
  const SwitchCommand command = popSwitchCommand();
  startQueuedSwitchCommand(command);
}

void handleSwitchLinkLost() {
  if (switchLinkKnown || servoSwitchPos >= 0)
    appLogPrintf("switch: servo ID 3 communication lost");
  switchLinkKnown = false;
  servoSwitchPos = -1;
  switchOperation = SWITCH_OP_IDLE;
  switchHomePhase = SWITCH_HOME_NONE;
  switchMoving = false;
  switchHomeSearching = false;
  switchHomeSettling = false;
  switchHomeFailed = false;
  switchFailed = true;
  switchErrorText = "связь с приводом БМЗ потеряна";
  switchHomePending = false;
  switchHomeKnown = false;
  currentSwitch = 0;
  autoSwitchRecoveryPending = controlMode == ControlMode::Automatic;
  updatePtt();
}

void updateSwitch() {
  updateSwitchSensor();
  if (switchOperation == SWITCH_OP_IDLE) {
    switchHomeSensorTransition = -1;
    startPendingSwitchWork();
    return;
  }

  if (switchOperationIsHome() && millis() - switchHomeStart > SWITCH_HOME_TIMEOUT_MS) {
    failSwitchOperation("превышено общее время поиска положения 1", true);
    return;
  }

  const uint32_t now = millis();
  if (now - lastSwitchCheck < SWITCH_CHECK_MS)
    return;
  lastSwitchCheck = now;

  const int moving = stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING);
  const int angle = readSwitchPos();
  if (moving < 0 || angle < 0) {
    handleSwitchLinkLost();
    return;
  }
  servoSwitchPos = angle;
  if (switchLastPosition < 0) {
    switchLastPosition = angle;
    switchStepCount = angle;
    switchLastSampleAt = now;
  } else {
    const uint32_t sampleGap = now - switchLastSampleAt;
    if (sampleGap > SWITCH_MAX_SAMPLE_GAP_MS) {
      failSwitchOperation("интервал опроса превысил безопасный предел; счёт неоднозначен",
                          switchOperationIsHome());
      return;
    }
    const int delta = shortestDelta(switchLastPosition, angle);
    if (abs(delta) >= 2048) {
      failSwitchOperation("неоднозначный переход угла между чтениями", switchOperationIsHome());
      return;
    }
    switchStepCount += delta;
    switchLastPosition = angle;
    switchLastSampleAt = now;
  }

  int sensorTransition = switchHomeSensorTransition;
  switchHomeSensorTransition = -1;
  if (switchOperation != SWITCH_OP_HOME_SEARCH)
    sensorTransition = -1;

  if (switchOperation == SWITCH_OP_HOME_SEARCH && sensorTransition >= 0) {
    if (switchHomeEdgeStage == SWITCH_EDGE_SEEK_INACTIVE &&
        sensorTransition == 0) {
      if (switchHomeStartedInZone) {
        switchHomeEntryCount = switchHomeTransitionCount;
        switchHomePhase = SWITCH_HOME_REVERSE;
      }
      switchHomeEdgeStage = SWITCH_EDGE_SEEK_ACTIVE;
      appLogPrintf("switch: active zone exit edge=%d angle=%d; %s",
                   switchHomeTransitionCount, switchHomeTransitionAngle,
                   switchHomeStartedInZone ? "searching back across start zone"
                                           : "continuing to locate reed zone");
    } else if (switchHomeEdgeStage == SWITCH_EDGE_SEEK_ACTIVE &&
               sensorTransition == 1) {
      if (!switchHomeStartedInZone)
        switchHomeEntryCount = switchHomeTransitionCount;
      switchHomeEdgeStage = SWITCH_EDGE_SEEK_EXIT;
      appLogPrintf("switch: reed zone active edge count=%d angle=%d moving=%d",
                   switchHomeTransitionCount, switchHomeTransitionAngle,
                   switchHomeTransitionMoving);
    } else if (switchHomeEdgeStage == SWITCH_EDGE_SEEK_EXIT &&
               sensorTransition == 0) {
      switchHomeExitCount = switchHomeTransitionCount;
      const int zoneWidth = abs(switchHomeExitCount - switchHomeEntryCount);
      if (zoneWidth < 1 || zoneWidth > SWITCH_HOME_MAX_ZONE_WIDTH) {
        appLogPrintf("switch: invalid reed zone width=%d entry=%d exit=%d",
                     zoneWidth, switchHomeEntryCount, switchHomeExitCount);
        failSwitchOperation("границы зоны геркона не удалось измерить", true);
        return;
      }
      switchHomeCenterCount = (switchHomeEntryCount + switchHomeExitCount) / 2;
      appLogPrintf("switch: reed zone exit count=%d angle=%d width=%d center=%d",
                   switchHomeExitCount, switchHomeTransitionAngle, zoneWidth,
                   switchHomeCenterCount);
      startHomeCenterReturn();
      return;
    }
  }

  if (now - switchOperationStart > switchTimeoutMs) {
    const char *reason = switchOperation == SWITCH_OP_HOME_SEARCH
                             ? "точка поиска геркона не достигнута за таймаут шага"
                             : "таймаут движения";
    failSwitchOperation(reason, switchOperationIsHome());
    return;
  }

  if (moving == 1) {
    switchStableCount = 0;
    return;
  }

  const bool exactHomeAngle = switchOperation != SWITCH_OP_HOME_SETTLE &&
                              switchOperation != SWITCH_OP_HOME_FINALIZE &&
                              switchOperation != SWITCH_OP_HOME_RETURN
                                  ? abs(shortestDelta(angle, switchTarget)) <= SWITCH_TOLERANCE
                                  : switchAngleNearHome(angle);
  const bool countInTolerance = abs(switchStepCount - switchGoal) <= SWITCH_TOLERANCE;
  if (countInTolerance && exactHomeAngle) {
    switchStableCount++;
    if (switchStableCount >= SWITCH_STABLE_READS)
      finishSwitchMotion();
    return;
  }

  switchStableCount = 0;
  if (now - switchLastCommandAt < 200)
    return;
  const bool homeScan = switchOperation == SWITCH_OP_HOME_SEARCH;
  if (!homeScan && switchCorrectionCount >= SWITCH_MAX_CORRECTIONS) {
    failSwitchOperation("привод остановился не у цели после двух повторных команд",
                        switchOperationIsHome());
    return;
  }
  switchCorrectionCount++;
  switchCorrecting = true;
  switchLastCommandAt = now;
  setServoPositionAtSpeed(SERVO_ID_SWITCH, switchGoal, switchOperationSpeed());
  if (homeScan) {
    if (switchCorrectionCount == 1 || switchCorrectionCount % 5 == 0)
      appLogPrintf("switch: повтор шага поиска геркона №%d angle=%d count=%d goal=%d countError=%d targetAngle=%d moving=%d reed=%s",
                   switchCorrectionCount, angle, switchStepCount, switchGoal,
                   switchGoal - switchStepCount, switchTarget, moving,
                   switchHomeActive ? "active" : "inactive");
  } else {
    appLogPrintf("switch: повтор команды цели %d/%d angle=%d count=%d goal=%d countError=%d targetAngle=%d moving=%d reed=%s",
                 switchCorrectionCount, SWITCH_MAX_CORRECTIONS, angle, switchStepCount,
                 switchGoal, switchGoal - switchStepCount, switchTarget, moving,
                 switchHomeActive ? "active" : "inactive");
  }
}
