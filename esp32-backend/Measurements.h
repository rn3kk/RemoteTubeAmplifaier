#pragma once
#include <Arduino.h>
#include <Wire.h>

// Настройку применять только после подтверждения монтажа и номиналов шунтов.
struct MeasurementConfig {
  int sda;
  int scl;
  int ina226Address;
  int ina3221Address;
  int anodeChannel;
  int screenChannel;
  int powerChannel;
  float anodeShuntOhms;
  float screenShuntOhms;
  float gridShuntOhms;
  float powerShuntOhms;
  int anodePolarity;
  int screenPolarity;
  int gridPolarity;
  int powerPolarity;
};

struct MeasurementValue {
  float value;
  uint32_t sampledAt;
  bool valid;
};

class Measurements {
public:
  void begin(const MeasurementConfig &config);
  bool update(uint32_t now);  // One polling step completed
  bool configured() const { return configured_; }
  const char *ina226Status() const { return status226_; }
  const char *ina3221Status() const { return status3221_; }
  MeasurementValue anode() const { return anode_; }
  MeasurementValue screenRaw() const { return screen_; }
  MeasurementValue grid() const { return grid_; }
  MeasurementValue powerMicroamps() const { return power_; }
  void setCalibration(float anodeOffset, float screenOffset, bool idleValid, float idle);
  const char *criticalStatus() const { return criticalStatus_; }
  bool anodeLimitReady() const { return anodeLimitReady_; }
  bool screenLimitReady() const { return screenLimitReady_; }
  bool screenCalibrationValid() const { return offsetValid_; }
  bool calibrationTransactionPending() const { return calibrationPending_; }
  uint16_t takeCriticalFlags();
  bool readCriticalFlags();

  // Caller must hold PTT and high-voltage outputs OFF throughout programming.
  // A failure leaves the screen limit unverified; caller must inhibit TX.
  const char *setTemporaryScreenLimit();
  const char *setWorkingScreenLimit(float idleMa);
  // Only after durable NVS write and readback of this exact idle value.
  bool commitScreenCalibration(float idleMa);
  // Caller holds PTT and HV OFF and validates the old NVS record separately.
  const char *rollbackScreenCalibration();
  // Returns the full clear-on-read status; CF bits are accumulated internally.
  const char *readCalibrationStatus(uint16_t &status);
  const char *readCalibrationScreen(float &rawCurrent);

private:
  MeasurementConfig config_ = {};
  MeasurementValue anode_ = {};
  MeasurementValue screen_ = {};
  MeasurementValue grid_ = {};
  MeasurementValue power_ = {};
  bool configured_ = false;
  bool ready226_ = false;
  bool ready3221_ = false;
  bool anodeLimitReady_ = false;
  bool screenLimitReady_ = false;
  bool offsetValid_ = false;
  bool calibrationPending_ = false;
  bool calibrationLimitVerified_ = false;
  float pendingScreenIdle_ = 0;
  float previousAnodeOffset_ = 0;
  float previousScreenOffset_ = 0;
  float previousScreenIdle_ = 0;
  bool previousIdleValid_ = false;
  float anodeOffset_ = 0;
  float screenOffset_ = 0;
  float screenIdle_ = 0;
  uint16_t criticalFlags_ = 0;
  uint16_t criticalLimits_[3] = {};
  uint8_t step_ = 0;
  uint32_t lastPoll_ = 0;
  const char *status226_ = "not_configured";
  const char *status3221_ = "not_configured";
  const char *criticalStatus_ = "not_configured";
  const char *readRegister(int address, uint8_t reg, uint16_t &value);
  const char *writeRegister(int address, uint8_t reg, uint16_t value);
  const char *configureDevice(int address, uint16_t config);
  void beginCalibrationTransaction();
  const char *read3221Status(uint16_t &status);
  const char *setCalibrationScreenLimit(float totalCorrectedMa);
  bool configureCritical();
  void poll226(uint32_t now);
  void poll3221(uint32_t now, int channel, float shunt, int polarity, MeasurementValue &value);
};
