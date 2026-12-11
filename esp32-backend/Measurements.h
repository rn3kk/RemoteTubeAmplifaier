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
  void update(uint32_t now);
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
  uint16_t takeCriticalFlags();
  bool readCriticalFlags();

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
  bool configureCritical();
  void poll226(uint32_t now);
  void poll3221(uint32_t now, int channel, float shunt, int polarity, MeasurementValue &value);
};
