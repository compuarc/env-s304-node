#include <Arduino.h>
#include <esp_ota_ops.h>

#include "actuator_led.h"
#include "ble_lock.h"
#include "config.h"
#include "crypto_auth.h"
#include "portal_wifi.h"
#include "storage_nvs.h"

SET_LOOP_TASK_STACK_SIZE(16384);

namespace {
AppConfig             g_cfg;
CryptoAuthManager     g_auth;
ActuatorLedController g_act;
BleLockController     g_ble;
PortalWifiController  g_portal;

enum class SystemState : uint8_t {
  STATE_A_BLE    = 0,
  STATE_B_PORTAL = 1
};

SystemState g_state = SystemState::STATE_A_BLE;
bool        g_otaConfirmPending = false;
bool        g_pendingReboot     = false;
uint32_t    g_rebootAtMs        = 0;

// Internal BOOT button detector (3 s hold -> Portal/OTA; triple-press -> 60 s enrollment window)
bool     g_btnDown         = false;
uint32_t g_btnDownAtMs     = 0;
bool     g_btnHoldFired    = false;
uint8_t  g_btnClickCount   = 0;
uint32_t g_btnFirstClickMs = 0;

// Boot-safe debounced detector for KS100 physical key selector on GPIO 6 (door open ONLY)
bool     g_keyArmed        = false;
uint32_t g_keyHighSinceMs  = 0;
bool     g_keyHighTracking = false;
bool     g_keyLowTracking  = false;
uint32_t g_keyLowSinceMs   = 0;
uint32_t g_lastKeyTrigMs   = 0;

void enterPortalMode() {
  if (g_state == SystemState::STATE_B_PORTAL) return;
  g_ble.stop();
  delay(100);
  if (g_portal.begin(g_cfg, g_act)) {
    g_state = SystemState::STATE_B_PORTAL;
    g_act.setSystemMode(SystemVisualMode::WIFI_PORTAL);
  } else {
    g_ble.begin(g_cfg, g_auth);
    g_act.setSystemMode(SystemVisualMode::BLE_IDLE);
  }
}

void pollAdminButton() {
  const bool pressed = (digitalRead(PIN_ADMIN_BTN) == LOW);
  const uint32_t now = millis();

  if (pressed && !g_btnDown) {
    g_btnDown      = true;
    g_btnDownAtMs  = now;
    g_btnHoldFired = false;
  } else if (!pressed && g_btnDown) {
    const uint32_t heldMs = static_cast<uint32_t>(now - g_btnDownAtMs);
    g_btnDown = false;
    if (!g_btnHoldFired && heldMs >= 30 && heldMs < 800 && g_state == SystemState::STATE_A_BLE) {
      if (g_btnClickCount == 0 || static_cast<uint32_t>(now - g_btnFirstClickMs) > TRIPLE_PRESS_WIN_MS) {
        g_btnClickCount   = 1;
        g_btnFirstClickMs = now;
      } else {
        g_btnClickCount++;
      }
      if (g_btnClickCount >= 3) {
        g_btnClickCount = 0;
        Serial.println("[BTN] Triple pulsacion -> ventana de alta BLE abierta.");
        g_ble.openPairingWindow(g_cfg.pairWindowDefaultSec, g_cfg.pairAutoCloseOnAdd);
      }
    }
    g_btnHoldFired = false;
  } else if (pressed && g_btnDown && !g_btnHoldFired) {
    if (static_cast<uint32_t>(now - g_btnDownAtMs) >= ADMIN_BTN_HOLD_MS) {
      g_btnHoldFired  = true;
      g_btnClickCount = 0;
      Serial.println("[BTN] Pulsacion larga (3 s) detectada.");
      if (g_state == SystemState::STATE_A_BLE) {
        enterPortalMode();
      } else {
        g_portal.stopAndRestart();
      }
    }
  }
}

void pollKeySwitch() {
  if (!g_cfg.keySwitchEnabled) {
    g_keyArmed        = false;
    g_keyHighTracking = false;
    g_keyLowTracking  = false;
    return;
  }

  const bool     isLow = (digitalRead(PIN_MHOUSE_KEY_BTN) == LOW);
  const uint32_t now   = millis();

  if (!isLow) {
    g_keyLowTracking = false;
    if (!g_keyArmed) {
      if (!g_keyHighTracking) {
        g_keyHighTracking = true;
        g_keyHighSinceMs  = now;
      } else if (static_cast<uint32_t>(now - g_keyHighSinceMs) >= 150) {
        g_keyArmed        = true;
        g_keyHighTracking = false;
      }
    }
    return;
  }

  g_keyHighTracking = false;
  if (!g_keyArmed) {
    return;
  }

  if (!g_keyLowTracking) {
    g_keyLowTracking = true;
    g_keyLowSinceMs  = now;
  } else if (static_cast<uint32_t>(now - g_keyLowSinceMs) >= KEY_BTN_DEBOUNCE_MS) {
    if (static_cast<uint32_t>(now - g_lastKeyTrigMs) >= KEY_BTN_COOLDOWN_MS && g_act.isIdle()) {
      g_keyArmed       = false;
      g_keyLowTracking = false;
      g_lastKeyTrigMs  = now;
      Serial.println("[KS100] Giro de llave detectado -> secuencia local.");
      if (g_act.triggerMhouseOpen(g_cfg)) {
        recordUserOpenTelemetry(0);
      }
    }
  }
}

void printHelp() {
  Serial.println("=== Comandos USB Serie (banco) ===");
  Serial.println("  STATUS     -> Estado general, heap, reinicio, usuarios");
  Serial.println("  DIAG       -> Diagnostico detallado");
  Serial.println("  ADMIN_QR   -> Muestra token CA1 de Admin #1 y datos SoftAP");
  Serial.println("  PAIR_OPEN  -> Abre ventana de alta BLE");
  Serial.println("  PORTAL     -> Entra en Portal Wi-Fi + OTA");
  Serial.println("  EXIT       -> Sale del Portal y reinicia a BLE");
  Serial.println("  OPEN_TEST  -> Secuencia completa (GPIO4 + GPIO5)");
  Serial.println("  OPEN_ONLY  -> Pulso solo OPEN (GPIO5)");
  Serial.println("  LOCK_TEST  -> Prueba solo LOCK (GPIO4)");
  Serial.println("  KEY_STATUS -> Estado selector KS100 (GPIO6)");
}

void handleSerialBench() {
  if (!Serial.available()) return;
  String line = Serial.readStringUntil('\n');
  line.trim();
  if (line.isEmpty()) return;

  if (line.equalsIgnoreCase("STATUS") || line.equalsIgnoreCase("DIAG")) {
    const RuntimeTelemetry &tel = getRuntimeTelemetry();
    const esp_partition_t *runPart = esp_ota_get_running_partition();
    Serial.printf("FW=%s | Name=%s | Part=%s | State=%s | Uptime=%lus | Heap=%lu (min=%lu)\n",
                  FW_VERSION,
                  g_cfg.deviceName,
                  runPart ? runPart->label : "unknown",
                  g_state == SystemState::STATE_A_BLE ? "BLE" : "PORTAL",
                  static_cast<unsigned long>(getUptimeSec()),
                  static_cast<unsigned long>(ESP.getFreeHeap()),
                  static_cast<unsigned long>(ESP.getMinFreeHeap()));
    Serial.printf("Reset=%s | Boots=%lu | Opens=%lu | Users=%u/%u | PairRem=%lus | KS100=%s (en=%d)\n",
                  resetReasonToString(esp_reset_reason()),
                  static_cast<unsigned long>(tel.bootCount),
                  static_cast<unsigned long>(tel.totalOpens),
                  static_cast<unsigned>(countUsers(g_cfg)),
                  static_cast<unsigned>(MAX_USERS),
                  static_cast<unsigned long>(g_ble.pairingRemainingSec()),
                  digitalRead(PIN_MHOUSE_KEY_BTN) == LOW ? "LOW" : "HIGH",
                  g_cfg.keySwitchEnabled ? 1 : 0);
  } else if (line.equalsIgnoreCase("ADMIN_QR")) {
    uint8_t admId = 0;
    UserRecord *adm = ensureOrRegenPrimaryAdmin(g_cfg, false, admId);
    if (adm) {
      Serial.printf("[ADMIN_QR] Token: %s\n", buildImportToken(*adm).c_str());
    }
    Serial.printf("[ADMIN_QR] SoftAP SSID: %s-CFG | Pass: %s | URL: http://192.168.4.1/\n",
                  g_cfg.deviceName, g_cfg.apPassword);
  } else if (line.equalsIgnoreCase("PAIR_OPEN")) {
    g_ble.openPairingWindow(g_cfg.pairWindowDefaultSec, g_cfg.pairAutoCloseOnAdd);
  } else if (line.equalsIgnoreCase("PORTAL")) {
    enterPortalMode();
  } else if (line.equalsIgnoreCase("EXIT")) {
    if (g_state == SystemState::STATE_B_PORTAL) {
      g_portal.stopAndRestart();
    } else {
      Serial.println("Ya estas en Modo BLE.");
    }
  } else if (line.equalsIgnoreCase("OPEN_TEST")) {
    Serial.println(g_act.triggerMhouseOpen(g_cfg) ? "[SERIE] Secuencia iniciada." : "[SERIE] Ocupado.");
  } else if (line.equalsIgnoreCase("OPEN_ONLY")) {
    Serial.println(g_act.triggerOpenOnly(g_cfg) ? "[SERIE] Solo OPEN iniciado." : "[SERIE] Ocupado.");
  } else if (line.equalsIgnoreCase("LOCK_TEST")) {
    Serial.println(g_act.triggerLockOnly(g_cfg) ? "[SERIE] Solo LOCK iniciado." : "[SERIE] Ocupado.");
  } else if (line.equalsIgnoreCase("KEY_STATUS")) {
    Serial.printf("[KS100] GPIO%u = %s (en=%d, armed=%d)\n",
                  PIN_MHOUSE_KEY_BTN,
                  digitalRead(PIN_MHOUSE_KEY_BTN) == LOW ? "LOW" : "HIGH",
                  g_cfg.keySwitchEnabled ? 1 : 0,
                  g_keyArmed ? 1 : 0);
  } else {
    printHelp();
  }
}
}  // namespace

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);
#endif
  delay(250);

  initRuntimeTelemetry();
  loadConfig(g_cfg);
  g_act.begin(g_cfg);
  g_act.setSystemMode(SystemVisualMode::BLE_IDLE);

  // Check if running a newly flashed OTA image awaiting self-validation
  const esp_partition_t *runPart = esp_ota_get_running_partition();
  esp_ota_img_states_t otaState = ESP_OTA_IMG_UNDEFINED;
  if (runPart && esp_ota_get_state_partition(runPart, &otaState) == ESP_OK) {
    if (otaState == ESP_OTA_IMG_PENDING_VERIFY) {
      g_otaConfirmPending = true;
      Serial.println("[OTA] Imagen pendiente de verificacion; se validara tras 8 s estables.");
    }
  }

  Serial.println();
  Serial.printf("=== Node %s | FW v%s | Reset: %s ===\n",
                g_cfg.deviceName, FW_VERSION, resetReasonToString(esp_reset_reason()));

  if (!g_ble.begin(g_cfg, g_auth)) {
    Serial.println("[BOOT] Fallo critico iniciando BLE.");
  }

  enableLoopWDT();
  printHelp();
}

void loop() {
  feedLoopWDT();

  if (g_otaConfirmPending && millis() >= OTA_VALID_UPTIME_MS) {
    g_otaConfirmPending = false;
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
      Serial.println("[OTA] Firmware validado; rollback cancelado.");
    }
  }

  pollAdminButton();
  pollKeySwitch();
  handleSerialBench();

  if (g_state == SystemState::STATE_A_BLE) {
    bool requestPortal = false;
    bool requestReboot = false;
    g_ble.update(g_cfg, g_auth, g_act, requestPortal, requestReboot);
    if (requestPortal) {
      enterPortalMode();
    } else if (requestReboot && !g_pendingReboot) {
      g_pendingReboot = true;
      g_rebootAtMs    = millis() + 800;
    }
  } else {
    g_portal.update(g_cfg, g_act);
  }

  if (g_pendingReboot && static_cast<int32_t>(millis() - g_rebootAtMs) >= 0) {
    Serial.println("[SYS] Reiniciando para aplicar cambios...");
    Serial.flush();
    delay(100);
    ESP.restart();
  }

  g_act.update();
  delay(5);
}
