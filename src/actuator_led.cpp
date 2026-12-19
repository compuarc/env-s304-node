#include "actuator_led.h"
#include "config.h"

#include <Arduino.h>

void ActuatorLedController::writeRgbCached(uint8_t r, uint8_t g, uint8_t b) {
  if (r == lastR_ && g == lastG_ && b == lastB_) {
    return;
  }
  lastR_ = r;
  lastG_ = g;
  lastB_ = b;
#ifdef RGB_BUILTIN
  rgbLedWrite(RGB_BUILTIN, r, g, b);
#endif
}

void ActuatorLedController::setLockRelay(bool on) {
  digitalWrite(PIN_MHOUSE_LOCK_RELAY, on ? HIGH : LOW);
  if (on && !lockActive_) {
    lockActivatedMs_ = millis();
  }
  lockActive_ = on;
}

void ActuatorLedController::setOpenRelay(bool on) {
  digitalWrite(PIN_MHOUSE_OPEN_RELAY, on ? HIGH : LOW);
}

void ActuatorLedController::begin(const AppConfig &cfg) {
  cfg_ = cfg;

  // Glitch-free latch setup BEFORE pinMode(..., OUTPUT) for active-HIGH CW-025 relays
  setLockRelay(false);
  setOpenRelay(false);
  pinMode(PIN_MHOUSE_LOCK_RELAY, OUTPUT);
  pinMode(PIN_MHOUSE_OPEN_RELAY, OUTPUT);
  setLockRelay(false);
  setOpenRelay(false);

  // GPIO 6 (KS100 key switch) & GPIO 7 (reserved aux) MUST remain safe inputs
  pinMode(PIN_MHOUSE_KEY_BTN, INPUT_PULLUP);
  pinMode(PIN_MHOUSE_AUX_IN, INPUT_PULLUP);

  writeRgbCached(0, 0, 0);
}

void ActuatorLedController::applyConfig(const AppConfig &cfg) {
  cfg_ = cfg;
  if (phase_ == MhousePhase::IDLE) {
    setLockRelay(false);
    setOpenRelay(false);
  }
}

void ActuatorLedController::setSystemMode(SystemVisualMode mode) {
  sysMode_ = mode;
}

bool ActuatorLedController::triggerMhouseOpen(const AppConfig &cfg) {
  if (phase_ != MhousePhase::IDLE) {
    Serial.println("[MHOUSE] Secuencia en curso; orden duplicada ignorada.");
    return false;
  }
  cfg_ = cfg;
  const uint32_t nowMs = millis();
  deniedFlashes_       = 0;
  stateEnteredMs_      = nowMs;
  holdDurationMs_      = cfg_.lockHoldMs;

  if (cfg_.lockRelayEnabled) {
    setLockRelay(true);
    phase_ = MhousePhase::LOCK_PRE_DELAY;
    Serial.printf("[MHOUSE] 1/3 Rele 1 (LOCK GPIO%u) ON (pre=%lums, open=%lums, hold=%lums)\n",
                  PIN_MHOUSE_LOCK_RELAY,
                  static_cast<unsigned long>(cfg_.lockPreDelayMs),
                  static_cast<unsigned long>(cfg_.openPulseMs),
                  static_cast<unsigned long>(cfg_.lockHoldMs));
  } else {
    setOpenRelay(true);
    phase_ = MhousePhase::PULSE_OPEN;
    Serial.printf("[MHOUSE] Solo Rele 2 (OPEN GPIO%u) ON (%lums)\n",
                  PIN_MHOUSE_OPEN_RELAY,
                  static_cast<unsigned long>(cfg_.openPulseMs));
  }
  ledGreenEndMs_ = nowMs + MIN_UNLOCK_LED_MS;
  return true;
}

bool ActuatorLedController::triggerOpenOnly(const AppConfig &cfg) {
  if (phase_ != MhousePhase::IDLE) {
    return false;
  }
  cfg_ = cfg;
  const uint32_t nowMs = millis();
  deniedFlashes_       = 0;
  stateEnteredMs_      = nowMs;
  setOpenRelay(true);
  phase_        = MhousePhase::PULSE_OPEN;
  ledCyanEndMs_ = nowMs + MIN_UNLOCK_LED_MS;
  Serial.printf("[MHOUSE] Pulso OPEN solo (Rele 2 GPIO%u, %lums)\n",
                PIN_MHOUSE_OPEN_RELAY, static_cast<unsigned long>(cfg_.openPulseMs));
  return true;
}

bool ActuatorLedController::triggerLockOnly(const AppConfig &cfg) {
  if (phase_ != MhousePhase::IDLE) {
    return false;
  }
  cfg_ = cfg;
  const uint32_t nowMs = millis();
  deniedFlashes_       = 0;
  stateEnteredMs_      = nowMs;
  uint32_t totalMs     = cfg_.lockPreDelayMs + cfg_.openPulseMs + cfg_.lockHoldMs;
  if (totalMs >= MAX_MHOUSE_LOCK_ON_MS) {
    totalMs = MAX_MHOUSE_LOCK_ON_MS - 100;
  }
  holdDurationMs_ = totalMs;
  setLockRelay(true);
  phase_        = MhousePhase::LOCK_HOLD;
  ledCyanEndMs_ = nowMs + MIN_UNLOCK_LED_MS;
  Serial.printf("[MHOUSE] Prueba LOCK solo (Rele 1 GPIO%u, %lums)\n",
                PIN_MHOUSE_LOCK_RELAY, static_cast<unsigned long>(holdDurationMs_));
  return true;
}

void ActuatorLedController::triggerDenied() {
  deniedFlashes_ = 6;  // 3 full red ON/OFF cycles
  deniedLedOn_   = true;
  deniedStepMs_  = millis();
}

void ActuatorLedController::updateActuator(uint32_t nowMs) {
  // Hard safety watchdog: never keep the lock coil energized beyond MAX_MHOUSE_LOCK_ON_MS
  if (lockActive_ && static_cast<uint32_t>(nowMs - lockActivatedMs_) >= MAX_MHOUSE_LOCK_ON_MS) {
    setLockRelay(false);
    setOpenRelay(false);
    phase_ = MhousePhase::IDLE;
    Serial.println("[WARN] Corte de seguridad de electrocerradura activado (timeout).");
    return;
  }

  switch (phase_) {
    case MhousePhase::IDLE:
      return;

    case MhousePhase::LOCK_PRE_DELAY:
      if (static_cast<uint32_t>(nowMs - stateEnteredMs_) >= cfg_.lockPreDelayMs) {
        setOpenRelay(true);
        stateEnteredMs_ = nowMs;
        phase_          = MhousePhase::PULSE_OPEN;
        Serial.printf("[MHOUSE] 2/3 Rele 2 (OPEN GPIO%u) ON (%lums)\n",
                      PIN_MHOUSE_OPEN_RELAY, static_cast<unsigned long>(cfg_.openPulseMs));
      }
      break;

    case MhousePhase::PULSE_OPEN:
      if (static_cast<uint32_t>(nowMs - stateEnteredMs_) >= cfg_.openPulseMs) {
        setOpenRelay(false);
        stateEnteredMs_ = nowMs;
        if (lockActive_) {
          phase_ = MhousePhase::LOCK_HOLD;
        } else {
          phase_ = MhousePhase::IDLE;
          Serial.println("[MHOUSE] Pulso OPEN completado.");
        }
      }
      break;

    case MhousePhase::LOCK_HOLD:
      if (static_cast<uint32_t>(nowMs - stateEnteredMs_) >= holdDurationMs_) {
        setLockRelay(false);
        phase_ = MhousePhase::IDLE;
        Serial.println("[MHOUSE] 3/3 Rele 1 (LOCK) OFF -> FLASH devuelto a baliza (NC).");
      }
      break;
  }
}

void ActuatorLedController::updateLed(uint32_t nowMs) {
  // Priority 1a: Bright Green notification on House unlock
  if (static_cast<int32_t>(nowMs - ledGreenEndMs_) < 0) {
    writeRgbCached(0, 180, 0);
    return;
  }

  // Priority 1b: Bright Cyan notification on Garage pulse
  if (static_cast<int32_t>(nowMs - ledCyanEndMs_) < 0) {
    writeRgbCached(0, 140, 180);
    return;
  }

  // Priority 2: Fast Red flashes on denied / cooldown
  if (deniedFlashes_ > 0) {
    if (static_cast<int32_t>(nowMs - deniedStepMs_) >= 120) {
      deniedStepMs_ = nowMs;
      deniedLedOn_  = !deniedLedOn_;
      --deniedFlashes_;
    }
    if (deniedLedOn_) {
      writeRgbCached(180, 0, 0);
    } else {
      writeRgbCached(0, 0, 0);
    }
    return;
  }

  // Priority 3: Base state indicator
  if (sysMode_ == SystemVisualMode::WIFI_PORTAL) {
    writeRgbCached(120, 55, 0);  // Steady Amber in Captive Portal / OTA
  } else if (sysMode_ == SystemVisualMode::BLE_PAIRING) {
    // Gentle Purple pulse while 60s enrollment window is open
    const uint32_t phase = nowMs % 1000;
    if (phase < 400) {
      writeRgbCached(85, 0, 120);
    } else {
      writeRgbCached(12, 0, 18);
    }
  } else {
    // Slow Blue heartbeat in BLE Mode (100 ms ON every 2500 ms)
    const uint32_t phase = nowMs % 2500;
    if (phase < 100) {
      writeRgbCached(0, 0, 28);
    } else {
      writeRgbCached(0, 0, 0);
    }
  }
}

void ActuatorLedController::update() {
  const uint32_t nowMs = millis();
  updateActuator(nowMs);
  updateLed(nowMs);
}
