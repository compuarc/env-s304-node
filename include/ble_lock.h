#pragma once

#include <Arduino.h>
#include "actuator_led.h"
#include "crypto_auth.h"
#include "storage_nvs.h"

class BleLockController {
 public:
  bool begin(const AppConfig &cfg, CryptoAuthManager &auth);
  void stop();
  void update(AppConfig &cfg, CryptoAuthManager &auth, ActuatorLedController &act,
              bool &requestPortal, bool &requestReboot);

  void     openPairingWindow(uint16_t durationSec, bool autoCloseOnAdd);
  void     closePairingWindow();
  uint32_t pairingRemainingSec() const;
  bool     isConnected() const;

 private:
  void sendJsonLine(uint16_t connHandle, const String &json);
  void handleCommand(const String &rawCmd, uint16_t connHandle, AppConfig &cfg,
                     CryptoAuthManager &auth, ActuatorLedController &act,
                     bool &requestPortal, bool &requestReboot);
  void handleAdminCommand(uint16_t connHandle, uint8_t userId, const String &cmd,
                          const String &payload, const String &hmacHex,
                          AppConfig &cfg, CryptoAuthManager &auth,
                          ActuatorLedController &act, bool &requestPortal,
                          bool &requestReboot);
  void startAdvIfIdle();

  bool     active_           = false;
  uint16_t sessionHandle_    = 0xFFFF;
  uint32_t lastActivityMs_   = 0;
  bool     isAdminSession_   = false;
  bool     disconnectArmed_  = false;
  uint32_t disconnectAtMs_   = 0;
  uint32_t lastAdvCheckMs_   = 0;

  bool     pairWindowActive_ = false;
  uint32_t pairUntilMs_      = 0;
  bool     pairAutoClose_    = true;

  String   rxLine_;
  uint32_t lastRxByteMs_     = 0;
};
