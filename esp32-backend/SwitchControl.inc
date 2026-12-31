int wrapSteps(int steps) {
  steps %= 4096;
  return steps < 0 ? steps + 4096 : steps;
}

int shortestDelta(int from, int to) {
  int delta = wrapSteps(to - from);
  return delta > 2048 ? delta - 4096 : delta;
}

bool switchAngleNearHome(int angle) {
  return angle >= 0 && abs(shortestDelta(angle, 0)) <= SWITCH_TOLERANCE;
}

bool switchBusy() {
  return switchMoving || switchOperation != SWITCH_OP_IDLE || switchQueueCount > 0 || switchHomePending ||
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
  appLogPrintf("switch error: %s", reason);
  updatePtt();
}

void handleSwitchLinkLost();

void beginSwitchMotion(int delta, SwitchOperation operation, int targetPosition) {
  switchGoal += delta;
  switchTargetPosition = targetPosition;
  switchOperation = operation;
  switchStableCount = 0;
  switchOperationStart = millis();
  switchMoving = true;
  if (!ServoBus::submit({ServoOp::Target, SERVO_ID_SWITCH, switchGoal})) {
    failSwitchOperation("не удалось отправить задание БМЗ", switchHomeSearching);
    return;
  }
  appLogPrintf("switch: step goal=%d angle=%d delta=%d speed=max", switchGoal,
               wrapSteps(switchGoal), delta);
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
  appLogPrintf("switch: position 1 confirmed at servo 0°, reed active");
  if (ampStartPending) {
    ampStartPending = false;
    startAmpPowerSequence();
  }
  if (autoSwitchRecoveryPending) {
    autoSwitchRecoveryPending = false;
    autoAppliedFreqKhz = 0;
  }
  updatePtt();
}

void prepareSwitch(SwitchCommandType type, int position = 0) {
  ServoJob job{ServoOp::Prepare};
  job.preparation = type;
  job.target = position;
  switchMoving = true;
  if (type == SWITCH_CMD_HOME) switchHomePending = false;
  updatePtt();
  if (!ServoBus::submit(job))
    failSwitchOperation("не удалось запустить подготовку БМЗ", type == SWITCH_CMD_HOME);
}

void startSwitchHome() {
  if (millis() - lastSwitchCheck < SWITCH_CHECK_MS)
    return;
  lastSwitchCheck = millis();
  if (switchOperation != SWITCH_OP_IDLE) {
    switchHomePending = true;
    return;
  }
  prepareSwitch(SWITCH_CMD_HOME);
}

void beginPreparedHome(int angle) {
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
  prepareSwitch(SWITCH_CMD_POSITION, position);
}

void beginPreparedPosition(int position) {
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
  prepareSwitch(SWITCH_CMD_ZERO);
}

void beginPreparedZero() {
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
  // The old UART waits are no longer an implicit pause before motion.
  if (millis() - pttOffSince < PTT_RELEASE_MS)
    return;
  if (switchHomePending) {
    if (controlMode == ControlMode::Automatic && transceiverTransmitting())
      return;
    startSwitchHome();
    return;
  }
  if (switchShutdownReturnPending) {
    switchShutdownReturnPending = false;
    if (switchHomeKnown) {
      appLogPrintf("switch: shutdown return to position 1 by tracked steps");
      startSwitchPositionMove(1);
    } else {
      appLogPrintf("switch: shutdown return skipped; BMZ position is unknown");
    }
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

void finishSwitchPreparation(const ServoJob &job) {
  switchMoving = false;
  if (job.status == ServoStatus::Missing) {
    handleSwitchLinkLost();
    return;
  }
  if (job.status == ServoStatus::Moving) {
    if (!switchShutdownReturnPending) switchHomePending = true;
    return;
  }
  if (job.status != ServoStatus::Ok || job.angle < 0) {
    failSwitchOperation("не удалось подготовить привод БМЗ", job.preparation == SWITCH_CMD_HOME);
    return;
  }
  switchGoal = job.angle;
  switchStepCount = job.angle;
  switchLastPosition = job.angle;
  servoSwitchPos = job.angle;
  if (switchShutdownReturnPending) return;
  if (job.preparation == SWITCH_CMD_HOME) {
    if (controlMode == ControlMode::Automatic && transceiverTransmitting()) {
      switchHomePending = true;
      return;
    }
    beginPreparedHome(job.angle);
  } else if (job.preparation == SWITCH_CMD_ZERO) {
    beginPreparedZero();
  } else {
    beginPreparedPosition(job.target);
  }
}

void updateSwitch() {
  if (switchOperation == SWITCH_OP_IDLE) {
    startPendingSwitchWork();
    return;
  }
  const uint32_t now = millis();
  if (now - lastSwitchCheck >= SWITCH_CHECK_MS && ServoBus::submit({ServoOp::Feedback}))
    lastSwitchCheck = now;
}

void finishSwitchFeedback(int moving, int angle) {
  if (moving < 0 || angle < 0) {
    handleSwitchLinkLost();
    return;
  }
  if (switchOperation == SWITCH_OP_HOME_CHECK) {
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

  const uint32_t now = millis();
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
  const bool angleReached = abs(shortestDelta(angle, wrapSteps(switchGoal))) <= SWITCH_TOLERANCE;
  const bool countReached = abs(switchStepCount - switchGoal) <= SWITCH_TOLERANCE;
  if (angleReached && countReached) {
    switchStableCount++;
    if (switchStableCount >= SWITCH_STABLE_READS)
      finishSwitchMove();
  } else {
    switchStableCount = 0;
  }
}
