#pragma once

#include <Arduino.h>
#include "actuator_led.h"
#include "storage_nvs.h"

class PortalWifiController {
 public:
  bool begin(AppConfig &cfg, ActuatorLedController &act);
  void update(AppConfig &cfg, ActuatorLedController &act);
  void stopAndRestart();
  bool isActive() const { return active_; }

 private:
  void setupRoutes(AppConfig &cfg, ActuatorLedController &act);
  void touchActivity();
  void sendPortalPage();

  bool     active_         = false;
  uint32_t lastActivityMs_ = 0;
  bool     pendingRestart_ = false;
  uint32_t restartAtMs_    = 0;
};
