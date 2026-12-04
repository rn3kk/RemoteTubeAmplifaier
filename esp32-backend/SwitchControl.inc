int wrapSteps(int steps) {
  steps %= 4096;
  return steps < 0 ? steps + 4096 : steps;
}

int shortestDelta(int from, int to) {
  int delta = wrapSteps(to - from);
  return delta > 2048 ? delta - 4096 : delta;
}

int shortestDelta5(int from, int to) {
  int delta = (to - from + SWITCH_POSITIONS) % SWITCH_POSITIONS;
  if (delta > SWITCH_POSITIONS / 2)
    delta -= SWITCH_POSITIONS;
  return delta;
}

bool switchAngleNearHome(int angle) {
  return angle >= 0 && abs(shortestDelta(angle, 0)) <= SWITCH_TOLERANCE;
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
      !switchHomeFailed)
    switchHomePending = true;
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
  if (switchOperation != SWITCH_OP_HOME_CHECK)
    return;
  const int pinLevel = digitalRead(SWITCH_HOME_PIN);
  const bool raw = pinLevel == SWITCH_HOME_ACTIVE_LEVEL;
  if (raw != switchHomeRaw) {
    switchHomeRaw = raw;
    switchHomeSince = millis();
  }
  if (raw != switchHomeActive && millis() - switchHomeSince >= SWITCH_HOME_DEBOUNCE_MS) {
    switchHomeActive = raw;
    switchHomeSampleKnown = true;
    appLogPrintf("switch: reed %s at angle=%d", switchHomeActive ? "active" : "inactive",
                 servoSwitchPos);
  }
#endif
}

void markSwitchUnknown() {
  switchHomeKnown = false;
  currentSwitch = 0;
}

void failSwitchOperation(const char *reason, bool homeFailure) {
  const bool wasHome = switchHomeSearching || switchOperation == SWITCH_OP_HOME_ALIGN ||
                       switchOperation == SWITCH_OP_HOME_SCAN ||
                       switchOperation == SWITCH_OP_HOME_CHECK;
  switchOperation = SWITCH_OP_IDLE;
  switchMoving = false;
  switchHomeSearching = false;
  switchHomeChecking = false;
  switchHomePending = false;
  switchHomeFailed = homeFailure || wasHome;
  switchFailed = true;
  switchErrorText = reason;
  markSwitchUnknown();
  if (wasHome || homeFailure) {
    cancelSwitchQueue("поиск геркона завершился ошибкой");
    switchShutdownReturnPending = false;
    ampStartPending = false;
    autoSwitchRecoveryPending = false;
  }
  switchForceInvalidationPending = false;
  appLogPrintf("switch error: %s", reason);
  updatePtt();
}

bool resetSwitchCounterAtCurrentAngle() {
  if (!ensureSwitchMultiTurn() || stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING) != 0)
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
  servoSwitchPos = angle;
  return true;
}

void handleSwitchLinkLost();

void beginSwitchMotion(int delta, SwitchOperation operation, int targetPosition) {
  if (delta == 0) {
    switchOperation = operation;
    switchTarget = wrapSteps(switchGoal);
    switchTargetPosition = targetPosition;
    switchStableCount = 0;
    switchOperationStart = millis();
    switchMoving = true;
    return;
  }
  switchGoal += delta;
  switchTarget = wrapSteps(switchGoal);
  switchTargetPosition = targetPosition;
  switchOperation = operation;
  switchStableCount = 0;
  switchOperationStart = millis();
  switchMoving = true;
  setServoPositionAtSpeed(SERVO_ID_SWITCH, switchGoal, SWITCH_SERVO_SPEED);
  appLogPrintf("switch: step goal=%d angle=%d delta=%d speed=max", switchGoal,
               switchTarget, delta);
}

void beginSwitchHomeCheck() {
  switchOperation = SWITCH_OP_HOME_CHECK;
  switchHomeChecking = true;
  switchHomeCheckSince = millis();
  switchMoving = false;
}

void startNextSwitchHomeStep() {
  if (switchHomeSearchedSteps >= SWITCH_HOME_SEARCH_LIMIT) {
    failSwitchOperation("геркон не найден за 5 полных оборотов серво", true);
    return;
  }
  beginSwitchMotion(SWITCH_DIRECTION * SWITCH_HOME_STEP, SWITCH_OP_HOME_SCAN, 0);
}

void completeSwitchHome() {
  switchOperation = SWITCH_OP_IDLE;
  switchMoving = false;
  switchHomeSearching = false;
  switchHomeChecking = false;
  switchHomePending = false;
  switchHomeFailed = false;
  switchHomeKnown = true;
  switchFailed = false;
  currentSwitch = 1;
  switchErrorText = "";
  switchShutdownReturnPending = false;
  if (switchForceInvalidationPending) {
    switchForceInvalidationPending = false;
    markSwitchUnknown();
    switchErrorText = "немедленное выключение; поиск потребуется при следующем старте";
    appLogPrintf("switch: home reached during force-off; reference invalidated");
  } else {
    appLogPrintf("switch: position 1 confirmed at servo 0°, reed active");
    if (ampStartPending) {
      ampStartPending = false;
      startAmpPowerSequence();
    }
    if (autoSwitchRecoveryPending) {
      autoSwitchRecoveryPending = false;
      autoAppliedFreqKhz = 0;
    }
  }
  updatePtt();
}

void startSwitchHome() {
  if (millis() - lastSwitchCheck < SWITCH_CHECK_MS)
    return;
  lastSwitchCheck = millis();
  if (switchOperation != SWITCH_OP_IDLE) {
    switchHomePending = true;
    return;
  }
  int angle = readSwitchPos();
  const int moving = stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING);
  if (angle < 0 || moving < 0) {
    handleSwitchLinkLost();
    return;
  }
  if (moving != 0) {
    switchHomePending = true;
    return;
  }
  if (!resetSwitchCounterAtCurrentAngle()) {
    failSwitchOperation("не удалось подготовить серво к поиску геркона", true);
    return;
  }
  angle = switchLastPosition;

  switchHomePending = false;
  switchHomeKnown = false;
  currentSwitch = 0;
  switchHomeSearching = true;
  switchHomeChecking = false;
  switchHomeFailed = false;
  switchFailed = false;
  switchErrorText = "";
  switchHomeSearchedSteps = 0;
  if (switchAngleNearHome(angle)) {
    beginSwitchHomeCheck();
  } else {
    const int delta = shortestDelta(angle, 0);
    beginSwitchMotion(delta, SWITCH_OP_HOME_ALIGN, 0);
  }
  appLogPrintf("switch: homing started angle=%d direction=%d; check reed only at 0°",
               angle, SWITCH_DIRECTION);
  updatePtt();
}

void requestSwitchHome() {
  switchHomePending = true;
  switchHomeFailed = false;
  switchErrorText = "";
  updatePtt();
}

bool requestSwitchHomeFromPanel() {
  return enqueueSwitchCommand(SWITCH_CMD_HOME, 0);
}

bool requestSwitchZeroFromPanel() {
  return enqueueSwitchCommand(SWITCH_CMD_ZERO, 0);
}

void finishSwitchMove() {
  const SwitchOperation completed = switchOperation;
  switchMoving = false;
  switchStableCount = 0;
  if (completed == SWITCH_OP_HOME_ALIGN) {
    switchHomeSearchedSteps = 0;
    beginSwitchHomeCheck();
    return;
  }
  if (completed == SWITCH_OP_HOME_SCAN) {
    switchHomeSearchedSteps += SWITCH_HOME_STEP;
    appLogPrintf("switch: search step complete angle=%d travelled=%d reed=%s",
                 servoSwitchPos, switchHomeSearchedSteps,
                 switchHomeActive ? "active" : "inactive");
    if (switchAngleNearHome(servoSwitchPos))
      beginSwitchHomeCheck();
    else
      startNextSwitchHomeStep();
    return;
  }
  if (completed == SWITCH_OP_ZERO) {
    switchOperation = SWITCH_OP_IDLE;
    switchHomeSearching = false;
    switchHomeChecking = false;
    markSwitchUnknown();
    switchErrorText = "";
    appLogPrintf("switch: service move finished; logical position is unknown");
    if (switchForceInvalidationPending) {
      switchForceInvalidationPending = false;
      markSwitchUnknown();
    }
    updatePtt();
    return;
  }
  if (completed != SWITCH_OP_MOVE) {
    failSwitchOperation("неизвестное завершение движения БМЗ", false);
    return;
  }

  switchMoveRemainingSegments--;
  if (switchMoveRemainingSegments > 0) {
    beginSwitchMotion(switchMoveDirection * SWITCH_STEPS_PER_POS,
                      SWITCH_OP_MOVE, switchTargetPosition);
    return;
  }

  switchOperation = SWITCH_OP_IDLE;
  switchHomeKnown = true;
  currentSwitch = switchTargetPosition;
  switchFailed = false;
  switchHomeFailed = false;
  switchErrorText = "";
  if (currentSwitch == 1 && switchAngleNearHome(servoSwitchPos) && !switchHomeActive) {
    failSwitchOperation("положение 1 достигнуто, но геркон не активен", true);
    return;
  }
  if (switchForceInvalidationPending) {
    switchForceInvalidationPending = false;
    markSwitchUnknown();
    switchErrorText = "немедленное выключение; положение нужно найти заново";
  }
  appLogPrintf("switch: position %d reached at angle=%d", currentSwitch, servoSwitchPos);
  updatePtt();
}

void startSwitchPositionMove(int position) {
  if (position < 1 || position > SWITCH_POSITIONS || !switchHomeKnown) {
    requestSwitchHome();
    return;
  }
  if (position == currentSwitch)
    return;
  if (!resetSwitchCounterAtCurrentAngle()) {
    failSwitchOperation("не удалось подготовить серво к позиционному шагу", false);
    return;
  }
  const int delta = shortestDelta5(currentSwitch, position);
  switchMoveRemainingSegments = abs(delta);
  switchMoveDirection = (delta > 0 ? 1 : -1) * SWITCH_DIRECTION;
  beginSwitchMotion(switchMoveDirection * SWITCH_STEPS_PER_POS,
                    SWITCH_OP_MOVE, position);
}

bool setSwitch(int position) {
  if (position < 1 || position > SWITCH_POSITIONS)
    return false;
  return enqueueSwitchCommand(SWITCH_CMD_POSITION, position);
}

void startSwitchZero() {
  if (!resetSwitchCounterAtCurrentAngle()) {
    failSwitchOperation("не удалось подготовить серво к движению к 0°", false);
    return;
  }
  switchHomeKnown = false;
  currentSwitch = 0;
  switchHomeFailed = false;
  switchFailed = false;
  switchErrorText = "";
  const int angle = switchLastPosition;
  int distance = SWITCH_DIRECTION < 0 ? angle : 4096 - angle;
  if (switchAngleNearHome(angle))
    distance = 4096;
  beginSwitchMotion(SWITCH_DIRECTION * distance, SWITCH_OP_ZERO, 0);
  appLogPrintf("switch: service button moving one-way to next 0° angle=%d distance=%d",
               angle, distance);
  updatePtt();
}

void startQueuedSwitchCommand(const SwitchCommand &command) {
  if (command.type == SWITCH_CMD_HOME) {
    requestSwitchHome();
    return;
  }
  if (command.type == SWITCH_CMD_ZERO) {
    startSwitchZero();
    return;
  }
  if (!switchHomeKnown) {
    switchHomePending = true;
    return;
  }
  if (command.type == SWITCH_CMD_POSITION) {
    startSwitchPositionMove(command.position);
    return;
  }
  const int target = currentSwitch + (command.type == SWITCH_CMD_NEXT ? 1 : -1);
  if (target < 1 || target > SWITCH_POSITIONS) {
    appLogPrintf("switch: jog at end position ignored, pos=%d", currentSwitch);
    return;
  }
  startSwitchPositionMove(target);
}

void startPendingSwitchWork() {
  if (switchOperation != SWITCH_OP_IDLE || servoSwitchPos < 0)
    return;
  if (switchHomePending || switchShutdownReturnPending) {
    if (controlMode == ControlMode::Automatic && transceiverTransmitting())
      return;
    startSwitchHome();
    return;
  }
  if (switchQueueCount == 0)
    return;
  if (switchQueue[0].type != SWITCH_CMD_HOME &&
      switchQueue[0].type != SWITCH_CMD_ZERO && !switchHomeKnown) {
    switchHomePending = true;
    return;
  }
  const SwitchCommand command = popSwitchCommand();
  startQueuedSwitchCommand(command);
}

void initializeSwitchControl() {
  currentSwitch = 0;
  switchHomeKnown = false;
  switchFailed = false;
  switchHomeFailed = false;
  switchHomePending = true;
  switchErrorText = "";
  appLogPrintf("switch: startup homing scheduled; no BMZ position is restored from storage");
}

void handleSwitchLinkLost() {
  if (switchLinkKnown || servoSwitchPos >= 0)
    appLogPrintf("switch: servo ID 3 communication lost");
  switchLinkKnown = false;
  servoSwitchPos = -1;
  switchOperation = SWITCH_OP_IDLE;
  switchMoving = false;
  switchHomeSearching = false;
  switchHomeChecking = false;
  switchHomeFailed = false;
  switchFailed = true;
  switchErrorText = "связь с приводом БМЗ потеряна";
  switchHomePending = false;
  markSwitchUnknown();
  autoSwitchRecoveryPending = controlMode == ControlMode::Automatic;
  updatePtt();
}

void updateSwitch() {
  updateSwitchSensor();
  if (switchOperation == SWITCH_OP_HOME_CHECK) {
    if (millis() - lastSwitchCheck < SWITCH_CHECK_MS)
      return;
    lastSwitchCheck = millis();
    const int moving = stsReadByte(SERVO_ID_SWITCH, STS_REG_MOVING);
    const int angle = readSwitchPos();
    if (moving < 0 || angle < 0) {
      handleSwitchLinkLost();
      return;
    }
    if (moving != 0) {
      switchHomeCheckSince = millis();
      return;
    }
    if (switchHomeRaw != switchHomeActive ||
        millis() - switchHomeSince < SWITCH_HOME_DEBOUNCE_MS) {
      if (millis() - switchHomeCheckSince < 3 * SWITCH_HOME_DEBOUNCE_MS)
        return;
      appLogPrintf("switch: reed unstable at 0 degrees; treating as inactive");
      switchHomeActive = false;
    }
    servoSwitchPos = angle;
    switchHomeSampleKnown = true;
    appLogPrintf("switch: reed check at stopped angle=%d active=%d", angle, switchHomeActive);
    if (!switchAngleNearHome(angle)) {
      failSwitchOperation("проверка геркона выполнена вне угла 0°",
                          switchOperation == SWITCH_OP_HOME_CHECK);
      return;
    }
    if (switchHomeActive) {
      completeSwitchHome();
      return;
    }
    switchHomeChecking = false;
    startNextSwitchHomeStep();
    return;
  }

  if (switchOperation == SWITCH_OP_IDLE) {
    startPendingSwitchWork();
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
    switchStepCount = switchGoal;
  } else {
    const int delta = shortestDelta(switchLastPosition, angle);
    if (abs(delta) >= 2048) {
      failSwitchOperation("неоднозначное изменение угла серво между чтениями",
                          switchHomeSearching);
      return;
    }
    switchStepCount += delta;
    switchLastPosition = angle;
  }

  if (now - switchOperationStart > SWITCH_MOVE_TIMEOUT_MS) {
    failSwitchOperation(switchHomeSearching
                            ? "серво не достигло очередного шага поиска за 10 секунд"
                            : "серво не достигло заданного угла за 10 секунд",
                        switchHomeSearching);
    return;
  }
  if (moving != 0) {
    switchStableCount = 0;
    return;
  }
  const bool angleReached = abs(shortestDelta(angle, switchTarget)) <= SWITCH_TOLERANCE;
  const bool countReached = abs(switchStepCount - switchGoal) <= SWITCH_TOLERANCE;
  if (angleReached && countReached) {
    switchStableCount++;
    if (switchStableCount >= SWITCH_STABLE_READS)
      finishSwitchMove();
  } else {
    switchStableCount = 0;
  }
}
