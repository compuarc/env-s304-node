#pragma once

#include <stdint.h>
#include "storage_nvs.h"

enum class SystemVisualMode : uint8_t {
  BLE_IDLE    = 0,
  WIFI_PORTAL = 1,
  BLE_PAIRING = 2
};

class ActuatorLedController {
 public:
  void begin(const AppConfig &cfg);
  void applyConfig(const AppConfig &cfg);
  void setSystemMode(SystemVisualMode mode);
  bool triggerMhouseOpen(const AppConfig &cfg);
  bool triggerOpenOnly(const AppConfig &cfg);
  bool triggerLockOnly(const AppConfig &cfg);
  void triggerDenied();
  void update();

  bool isIdle() const { return phase_ == MhousePhase::IDLE; }

 private:
  enum class MhousePhase : uint8_t {
    IDLE = 0,
    LOCK_PRE_DELAY,
    PULSE_OPEN,
    LOCK_HOLD
  };

  void setLockRelay(bool on);
  void setOpenRelay(bool on);
  void updateLed(uint32_t nowMs);
  void updateActuator(uint32_t nowMs);
  void writeRgbCached(uint8_t r, uint8_t g, uint8_t b);

  AppConfig        cfg_{};
  SystemVisualMode sysMode_         = SystemVisualMode::BLE_IDLE;
  MhousePhase      phase_           = MhousePhase::IDLE;
  uint32_t         stateEnteredMs_  = 0;
  uint32_t         holdDurationMs_  = 0;
  bool             lockActive_      = false;
  uint32_t         lockActivatedMs_ = 0;

  uint32_t         ledGreenEndMs_   = 0;
  uint32_t         ledCyanEndMs_    = 0;
  uint8_t          deniedFlashes_   = 0;
  uint32_t         deniedStepMs_    = 0;
  bool             deniedLedOn_     = false;

  uint8_t          lastR_           = 255;
  uint8_t          lastG_           = 255;
  uint8_t          lastB_           = 255;
};
