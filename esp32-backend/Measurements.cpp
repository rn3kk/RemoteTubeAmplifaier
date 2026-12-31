#include "Measurements.h"
#include "ProtectionPeaks.h"
#include <math.h>

namespace {
constexpr uint32_t WireTimeoutMs = 10;

bool polarityValid(int value) { return value == 1 || value == -1; }
bool channelValid(int value) { return value >= 1 && value <= 3; }
bool resistanceValid(float value) { return isfinite(value) && value > 0; }

bool configValid(const MeasurementConfig &c) {
  return c.sda >= 0 && c.scl >= 0 && c.sda != c.scl &&
      c.ina226Address >= 0x40 && c.ina226Address <= 0x4f &&
      c.ina3221Address >= 0x40 && c.ina3221Address <= 0x43 &&
      c.ina226Address != c.ina3221Address &&
      channelValid(c.anodeChannel) && channelValid(c.screenChannel) && channelValid(c.powerChannel) &&
      c.anodeChannel != c.screenChannel && c.anodeChannel != c.powerChannel && c.screenChannel != c.powerChannel &&
      resistanceValid(c.anodeShuntOhms) && resistanceValid(c.screenShuntOhms) &&
      resistanceValid(c.gridShuntOhms) && resistanceValid(c.powerShuntOhms) &&
      polarityValid(c.anodePolarity) && polarityValid(c.screenPolarity) &&
      polarityValid(c.gridPolarity) && polarityValid(c.powerPolarity);
}
}

void Measurements::begin(const MeasurementConfig &config) {
  config_ = config;
  if (!configValid(config)) return;
  Wire.setTimeOut(WireTimeoutMs);
  if (!Wire.begin(config.sda, config.scl)) {
    status226_ = "bus_init_error";
    status3221_ = "bus_init_error";
    return;
  }
  Wire.setTimeOut(WireTimeoutMs);
  configured_ = true;
  status226_ = "connecting";
  status3221_ = "connecting";
}

const char *Measurements::readRegister(int address, uint8_t reg, uint16_t &value) {
  Wire.beginTransmission(address);
  Wire.write(reg);
  const uint8_t result = Wire.endTransmission(false);
  if (result == 2 || result == 3) return "i2c_nack";
  if (result == 5) return "i2c_timeout";
  if (result != 0) return "i2c_error";
  const uint8_t count = Wire.requestFrom(address, 2);
  if (count != 2 || Wire.available() != 2) {
    while (Wire.available()) Wire.read();
    return "i2c_short_read";
  }
  value = static_cast<uint16_t>(Wire.read()) << 8;
  value |= static_cast<uint16_t>(Wire.read());
  return nullptr;
}

const char *Measurements::writeRegister(int address, uint8_t reg, uint16_t value) {
  Wire.beginTransmission(address);
  Wire.write(reg);
  Wire.write(static_cast<uint8_t>(value >> 8));
  Wire.write(static_cast<uint8_t>(value));
  const uint8_t result = Wire.endTransmission();
  if (result == 2 || result == 3) return "i2c_nack";
  if (result == 5) return "i2c_timeout";
  return result == 0 ? nullptr : "i2c_error";
}

const char *Measurements::configureDevice(int address, uint16_t config) {
  const char *error = writeRegister(address, 0x00, config);
  if (error) return error;
  uint16_t actual;
  error = readRegister(address, 0x00, actual);
  if (error) return error;
  return actual == config ? nullptr : "config_mismatch";
}

void Measurements::setCalibration(float anodeOffset, float screenOffset, bool idleValid, float idle) {
  if (calibrationPending_) calibrationLimitVerified_ = false;
  anodeOffset_ = anodeOffset;
  screenOffset_ = screenOffset;
  offsetValid_ = idleValid;
  screenIdle_ = idle;
  anodeLimitReady_ = screenLimitReady_ = false;
  criticalStatus_ = "configuring";
  ready3221_ = false;
}

uint16_t Measurements::takeCriticalFlags() {
  const uint16_t flags = criticalFlags_;
  criticalFlags_ = 0;
  return flags;
}

const char *Measurements::read3221Status(uint16_t &status) {
  uint16_t flags;
  const char *error = readRegister(config_.ina3221Address, 0x0f, flags);
  if (error) return error;
  criticalFlags_ |= flags & 0x0380;
  status = flags;
  return nullptr;
}

void Measurements::beginCalibrationTransaction() {
  if (calibrationPending_) return;
  previousAnodeOffset_ = anodeOffset_;
  previousScreenOffset_ = screenOffset_;
  previousScreenIdle_ = screenIdle_;
  previousIdleValid_ = offsetValid_;
  calibrationPending_ = true;
}

const char *Measurements::rollbackScreenCalibration() {
  if (!calibrationPending_) return "no_transaction";
  calibrationLimitVerified_ = false;
  anodeLimitReady_ = screenLimitReady_ = false;
  ready3221_ = false;
  anode_.valid = screen_.valid = power_.valid = false;
  anodeOffset_ = previousAnodeOffset_;
  screenOffset_ = previousScreenOffset_;
  screenIdle_ = previousScreenIdle_;
  offsetValid_ = previousIdleValid_;
  uint16_t identity;
  const char *error = readRegister(config_.ina3221Address, 0xff, identity);
  if (error) return error;
  if (identity != 0x3220) return "wrong_device";
  uint16_t status;
  error = read3221Status(status);
  if (error) return error;
  error = configureDevice(config_.ina3221Address, 0x7127);
  if (error) return error;
  if (!configureCritical()) return criticalStatus_;
  ready3221_ = true;
  status3221_ = "connecting";
  calibrationPending_ = false;
  return nullptr;
}

const char *Measurements::readCalibrationStatus(uint16_t &status) {
  const char *error = read3221Status(status);
  if (error) {
    beginCalibrationTransaction();
    calibrationLimitVerified_ = false;
    status3221_ = error;
    criticalStatus_ = "sensor_error";
    ready3221_ = false;
    anodeLimitReady_ = screenLimitReady_ = false;
    anode_.valid = screen_.valid = power_.valid = false;
  }
  return error;
}

const char *Measurements::readCalibrationScreen(float &rawCurrent) {
  if (!ready3221_ || !anodeLimitReady_) return "sensor_not_ready";
  uint16_t word;
  const char *error = readRegister(config_.ina3221Address,
                                   0x01 + (config_.screenChannel - 1) * 2, word);
  if (error) return error;
  const int16_t raw = static_cast<int16_t>(word);
  if (raw == INT16_MIN || raw == 0x7ff8) return "out_of_range";
  rawCurrent = (raw / 8) * 0.04f / config_.screenShuntOhms * config_.screenPolarity;
  return isfinite(rawCurrent) ? nullptr : "out_of_range";
}

const char *Measurements::setTemporaryScreenLimit() {
  beginCalibrationTransaction();
  calibrationLimitVerified_ = false;
  return setCalibrationScreenLimit(110.0f);
}

const char *Measurements::setWorkingScreenLimit(float idleMa) {
  if (!isfinite(idleMa) || idleMa < 0) {
    beginCalibrationTransaction();
    calibrationLimitVerified_ = false;
    screenLimitReady_ = false;
    return "invalid_limit";
  }
  beginCalibrationTransaction();
  calibrationLimitVerified_ = false;
  const char *error = setCalibrationScreenLimit(70.0f + idleMa);
  if (!error) {
    pendingScreenIdle_ = idleMa;
    calibrationLimitVerified_ = true;
  }
  return error;
}

bool Measurements::commitScreenCalibration(float idleMa) {
  if (!calibrationPending_ || !calibrationLimitVerified_ || !ready3221_ ||
      !anodeLimitReady_ || !isfinite(idleMa) || idleMa != pendingScreenIdle_)
    return false;
  screenIdle_ = idleMa;
  offsetValid_ = true;
  screenLimitReady_ = true;
  calibrationLimitVerified_ = false;
  calibrationPending_ = false;
  return true;
}

const char *Measurements::setCalibrationScreenLimit(float totalCorrectedMa) {
  screenLimitReady_ = false;
  if (!configured_ || !ready3221_ || !anodeLimitReady_ || config_.screenPolarity != 1)
    return "sensor_not_ready";
  const float steps = (totalCorrectedMa - screenOffset_) * config_.screenShuntOhms / 0.04f;
  if (!isfinite(totalCorrectedMa) || !isfinite(steps) || steps <= 0 || steps >= 4095)
    return "invalid_limit";
  // INA3221 compares strictly greater, hence the preceding quantized step.
  const uint16_t limit = static_cast<uint16_t>(ceilf(steps - 0.0001f) - 1) << 3;
  const uint8_t reg = 0x07 + (config_.screenChannel - 1) * 2;
  const char *error = writeRegister(config_.ina3221Address, reg, limit);
  if (error) return error;
  uint16_t actual;
  error = readRegister(config_.ina3221Address, reg, actual);
  if (error) return error;
  if (actual != limit) return "limit_mismatch";
  criticalLimits_[config_.screenChannel - 1] = limit;
  // Both temporary and candidate limits stay uncommitted until NVS is checked.
  return nullptr;
}

bool Measurements::readCriticalFlags() {
  uint16_t flags;
  const char *error = read3221Status(flags);
  if (error) {
    status3221_ = error;
    criticalStatus_ = "sensor_error";
    ready3221_ = false;
    anodeLimitReady_ = screenLimitReady_ = false;
    anode_.valid = screen_.valid = power_.valid = false;
    return false;
  }
  return true;
}

bool Measurements::configureCritical() {
  anodeLimitReady_ = false;
  screenLimitReady_ = false;
  if (config_.anodePolarity != 1 || config_.screenPolarity != 1) {
    criticalStatus_ = "unsupported_polarity";
    return false;
  }
  const float anodeSteps = (900.0f - anodeOffset_) * config_.anodeShuntOhms / 0.04f;
  const float screenSteps = (70.0f + screenIdle_ - screenOffset_) * config_.screenShuntOhms / 0.04f;
  if (!isfinite(anodeSteps) || anodeSteps < 0 || anodeSteps >= 4095 ||
      (offsetValid_ && (!isfinite(screenSteps) || screenSteps <= 0 || screenSteps >= 4095))) {
    criticalStatus_ = "invalid_limit";
    return false;
  }
  const uint16_t anode = static_cast<uint16_t>(floorf(anodeSteps + 0.0001f)) << 3;
  // Сравнение в INA3221 строгое (>); для >= используем предыдущую ступень.
  const uint16_t screen = offsetValid_ ? static_cast<uint16_t>(ceilf(screenSteps - 0.0001f) - 1) << 3 : 0x7ff8;
  uint16_t limits[3] = {0x7ff8, 0x7ff8, 0x7ff8};
  limits[config_.anodeChannel - 1] = anode;
  limits[config_.screenChannel - 1] = screen;
  for (int i = 0; i < 3; ++i) {
    const uint8_t reg = 0x07 + i * 2;
    const char *error = writeRegister(config_.ina3221Address, reg, limits[i]);
    if (error) { criticalStatus_ = error; return false; }
    uint16_t actual;
    error = readRegister(config_.ina3221Address, reg, actual);
    if (error || actual != limits[i]) { criticalStatus_ = error ? error : "limit_mismatch"; return false; }
  }
  const char *error = writeRegister(config_.ina3221Address, 0x0f, 0x0400);
  if (error) { criticalStatus_ = error; return false; }
  uint16_t flags;
  error = read3221Status(flags);
  if (error) { criticalStatus_ = error; return false; }
  if (!(flags & 0x0400)) { criticalStatus_ = "latch_mismatch"; return false; }
  for (int i = 0; i < 3; ++i) criticalLimits_[i] = limits[i];
  criticalStatus_ = "configured";
  anodeLimitReady_ = true;
  screenLimitReady_ = offsetValid_;
  return true;
}

void Measurements::poll226(uint32_t now) {
  uint16_t word;
  if (!ready226_) {
    status226_ = readRegister(config_.ina226Address, 0xff, word);
    if (status226_) return;
    if (word != 0x2260) { status226_ = "wrong_device"; return; }
    status226_ = configureDevice(config_.ina226Address, 0x4127);
    if (status226_) return;
    ready226_ = true;
    status226_ = "connecting";
    return;
  }
  status226_ = readRegister(config_.ina226Address, 0x01, word);
  if (status226_) { ready226_ = false; grid_.valid = false; return; }
  const int16_t raw = static_cast<int16_t>(word);
  if (raw == INT16_MIN || raw == INT16_MAX) {
    grid_.valid = false;
    status226_ = "out_of_range";
    return;
  }
  grid_.value = raw * 0.0025f / config_.gridShuntOhms * config_.gridPolarity;
  grid_.sampledAt = now;
  grid_.valid = true;
  status226_ = "ok";
}

void Measurements::poll3221(uint32_t now, int channel, float shunt, int polarity, MeasurementValue &value) {
  uint16_t word;
  if (!ready3221_) {
    if (calibrationPending_) return;
    status3221_ = readRegister(config_.ina3221Address, 0xff, word);
    if (status3221_) return;
    if (word != 0x3220) { status3221_ = "wrong_device"; return; }
    status3221_ = configureDevice(config_.ina3221Address, 0x7127);
    if (status3221_) return;
    configureCritical();
    ready3221_ = true;
    status3221_ = "connecting";
    return;
  }
  status3221_ = readRegister(config_.ina3221Address, 0x01 + (channel - 1) * 2, word);
  if (status3221_) {
    ready3221_ = false;
    anodeLimitReady_ = screenLimitReady_ = false;
    criticalStatus_ = "sensor_error";
    anode_.valid = screen_.valid = power_.valid = false;
    return;
  }
  if (anodeLimitReady_) {
    uint16_t limit;
    const char *error = readRegister(config_.ina3221Address, 0x07 + (channel - 1) * 2, limit);
    if (error || limit != criticalLimits_[channel - 1]) {
      criticalStatus_ = error ? error : "limit_mismatch";
      anodeLimitReady_ = screenLimitReady_ = false;
      ready3221_ = false;
      value.valid = false;
      return;
    }
  }
  const int16_t raw = static_cast<int16_t>(word);
  if (raw == INT16_MIN || raw == 0x7ff8) {
    value.valid = false;
    status3221_ = "out_of_range";
    return;
  }
  value.value = (raw / 8) * 0.04f / shunt * polarity;
  value.sampledAt = now;
  value.valid = true;
  status3221_ = "ok";
}

bool Measurements::update(uint32_t now) {
  if (!configured_ || now - lastPoll_ < ProtectionPeaks::pollMs) return false;
  lastPoll_ = now;
  switch (step_) {
    case 0: poll226(now); break;
    case 1: poll3221(now, config_.anodeChannel, config_.anodeShuntOhms, config_.anodePolarity, anode_); break;
    case 2: poll3221(now, config_.screenChannel, config_.screenShuntOhms, config_.screenPolarity, screen_); break;
    case 3:
      poll3221(now, config_.powerChannel, config_.powerShuntOhms, config_.powerPolarity, power_);
      if (power_.valid) power_.value *= 1000.0f;
      break;
  }
  step_ = (step_ + 1) % 4;
  return true;
}
