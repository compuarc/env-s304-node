#include "ble_lock.h"
#include "config.h"

#include <BLE.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <freertos/FreeRTOS.h>
#include <string.h>

namespace {
constexpr size_t RX_RING_SIZE = 512;

BLECharacteristic  g_evtChr;
CryptoAuthManager *g_authPtr = nullptr;

portMUX_TYPE g_bleMux = portMUX_INITIALIZER_UNLOCKED;
uint8_t      g_rxRing[RX_RING_SIZE];
size_t       g_rxHead = 0;
size_t       g_rxTail = 0;
uint16_t     g_rxLastHandle = 0xFFFF;

uint16_t     g_cbConnectedHandle = 0xFFFF;
bool         g_cbConnectEvent    = false;
uint16_t     g_cbDisconnectHandle = 0xFFFF;
bool         g_cbDisconnectEvent = false;
uint16_t     g_cbStaleHandle     = 0xFFFF;

void ringResetLocked() {
  g_rxHead = 0;
  g_rxTail = 0;
}

void ringPush(uint16_t connHandle, const uint8_t *data, size_t len) {
  portENTER_CRITICAL(&g_bleMux);
  g_rxLastHandle = connHandle;
  for (size_t i = 0; i < len; ++i) {
    const size_t next = (g_rxHead + 1) % RX_RING_SIZE;
    if (next == g_rxTail) {
      break;  // Drop overflow bytes instead of crashing
    }
    g_rxRing[g_rxHead] = data[i];
    g_rxHead = next;
  }
  portEXIT_CRITICAL(&g_bleMux);
}

int ringPop(uint16_t &outHandle) {
  int ch = -1;
  portENTER_CRITICAL(&g_bleMux);
  if (g_rxTail != g_rxHead) {
    ch = g_rxRing[g_rxTail];
    g_rxTail = (g_rxTail + 1) % RX_RING_SIZE;
    outHandle = g_rxLastHandle;
  }
  portEXIT_CRITICAL(&g_bleMux);
  return ch;
}

String authErrJson(const CryptoVerifyResult &res) {
  switch (res.status) {
    case CryptoAuthStatus::DENIED_COOLDOWN:
      return String("{\"ok\":false,\"err\":\"COOLDOWN\",\"sec\":") +
             String(res.cooldownRemainingSec) + "}";
    case CryptoAuthStatus::DENIED_NONCE:
      return "{\"ok\":false,\"err\":\"NONCE_INVALID\"}";
    case CryptoAuthStatus::DENIED_USER:
      return "{\"ok\":false,\"err\":\"USER_DISABLED\"}";
    case CryptoAuthStatus::DENIED_ROLE:
      return "{\"ok\":false,\"err\":\"FORBIDDEN\"}";
    case CryptoAuthStatus::DENIED_FORMAT:
      return "{\"ok\":false,\"err\":\"BAD_FORMAT\"}";
    case CryptoAuthStatus::DENIED_HMAC:
    default:
      return String("{\"ok\":false,\"err\":\"BAD_HMAC\",\"fails\":") +
             String(res.failedCount) + "}";
  }
}

bool parseUserId(const String &s, uint8_t &outId) {
  if (s.isEmpty() || s.length() > 3) return false;
  uint32_t v = 0;
  for (size_t i = 0; i < s.length(); ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + static_cast<uint32_t>(s[i] - '0');
  }
  if (v < 1 || v > MAX_USERS) return false;
  outId = static_cast<uint8_t>(v);
  return true;
}

bool parseUInt32Strict(const String &s, uint32_t &outVal) {
  if (s.isEmpty() || s.length() > 10) return false;
  uint64_t v = 0;
  for (size_t i = 0; i < s.length(); ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + static_cast<uint64_t>(s[i] - '0');
    if (v > 0xFFFFFFFFULL) return false;
  }
  outVal = static_cast<uint32_t>(v);
  return true;
}
}  // namespace

bool BleLockController::begin(const AppConfig &cfg, CryptoAuthManager &auth) {
  // Keep Wi-Fi completely off in BLE mode
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);

  g_authPtr        = &auth;
  sessionHandle_   = 0xFFFF;
  lastActivityMs_  = millis();
  isAdminSession_  = false;
  disconnectArmed_ = false;
  disconnectAtMs_  = 0;
  lastAdvCheckMs_  = millis();
  pairWindowActive_ = false;
  pairUntilMs_     = 0;
  pairAutoClose_   = cfg.pairAutoCloseOnAdd;
  rxLine_          = "";
  lastRxByteMs_    = 0;

  portENTER_CRITICAL(&g_bleMux);
  ringResetLocked();
  g_rxLastHandle       = 0xFFFF;
  g_cbConnectedHandle  = 0xFFFF;
  g_cbConnectEvent     = false;
  g_cbDisconnectHandle = 0xFFFF;
  g_cbDisconnectEvent  = false;
  g_cbStaleHandle      = 0xFFFF;
  portEXIT_CRITICAL(&g_bleMux);

  auth.clearNonce();

  BTStatus st = BLE.begin(cfg.deviceName);
  if (!st) {
    Serial.printf("[BLE] Error iniciando stack BLE: %s\n", st.toString());
    return false;
  }
  BLE.setMTU(247);
  BLE.setPower(9);  // +9 dBm for outdoor gate coverage

  // Clear any legacy bonds from v1; v2 uses app-layer HMAC-SHA256 without OS bonding/PIN
  BLESecurity sec = BLE.getSecurity();
  if (sec) {
    sec.deleteAllBonds();
  }

  BLEServer server = BLE.createServer();
  if (!server) {
    Serial.println("[BLE] Error creando servidor GATT.");
    return false;
  }
  server.advertiseOnDisconnect(true);

  server.onConnect([](BLEServer &srv, const BLEConnInfo &conn) {
    (void)srv;
    const uint16_t h = conn.getHandle();
    portENTER_CRITICAL(&g_bleMux);
    if (g_cbConnectedHandle != 0xFFFF && g_cbConnectedHandle != h) {
      g_cbStaleHandle = g_cbConnectedHandle;
    }
    g_cbConnectedHandle = h;
    g_cbConnectEvent    = true;
    ringResetLocked();
    portEXIT_CRITICAL(&g_bleMux);
    if (g_authPtr) {
      g_authPtr->clearNonce();
    }
  });

  server.onDisconnect([](BLEServer &srv, const BLEConnInfo &conn, uint8_t reason) {
    (void)srv;
    (void)reason;
    const uint16_t h = conn.getHandle();
    portENTER_CRITICAL(&g_bleMux);
    if (g_cbConnectedHandle == h) {
      g_cbConnectedHandle = 0xFFFF;
    }
    g_cbDisconnectHandle = h;
    g_cbDisconnectEvent  = true;
    ringResetLocked();
    portEXIT_CRITICAL(&g_bleMux);
    if (g_authPtr) {
      g_authPtr->clearNonce();
    }
  });

  BLEService svc = server.createService(BLEUUID(BLE_SVC_UUID));
  if (!svc) {
    Serial.println("[BLE] Error creando servicio GATT.");
    return false;
  }

  BLECharacteristic cmdChr = svc.createCharacteristic(
      BLEUUID(BLE_CMD_CHR_UUID),
      BLEProperty::Write | BLEProperty::WriteNR,
      BLEPermission::WriteOpen);
  cmdChr.onWrite([](BLECharacteristic chr, const BLEConnInfo &conn) {
    size_t len = 0;
    const uint8_t *raw = chr.getValue(&len);
    if (!raw || len == 0) return;
    ringPush(conn.getHandle(), raw, len);
  });

  g_evtChr = svc.createCharacteristic(
      BLEUUID(BLE_EVT_CHR_UUID),
      BLEProperty::Read | BLEProperty::Notify,
      BLEPermission::ReadOpen);
  g_evtChr.setValue(String("{\"ok\":true,\"ev\":\"READY\",\"fw\":\"") + FW_VERSION + "\"}");

  server.start();

  BLEAdvertising adv = BLE.getAdvertising();
  if (adv) {
    adv.reset();
    adv.setName(cfg.deviceName);
    adv.addServiceUUID(BLEUUID(BLE_SVC_UUID));
    adv.setScanResponse(true);
    adv.start();
  }

  active_ = true;
  Serial.printf("[BLE] Modo activo (%s) | FW %s | Sin bonding SO (HMAC-SHA256).\n",
                cfg.deviceName, FW_VERSION);
  return true;
}

void BleLockController::stop() {
  if (!active_) return;
  BLE.end(true);
  const uint32_t t0 = millis();
  while (BLE.isEnding() && static_cast<uint32_t>(millis() - t0) < 1000) {
    delay(10);
  }
  active_           = false;
  sessionHandle_    = 0xFFFF;
  pairWindowActive_ = false;
  g_authPtr         = nullptr;
  g_evtChr          = BLECharacteristic();
  Serial.println("[BLE] Stack BLE detenido.");
}

void BleLockController::openPairingWindow(uint16_t durationSec, bool autoCloseOnAdd) {
  uint16_t dur = durationSec;
  if (dur < MIN_PAIR_WINDOW_SEC) dur = MIN_PAIR_WINDOW_SEC;
  if (dur > MAX_PAIR_WINDOW_SEC) dur = MAX_PAIR_WINDOW_SEC;
  pairWindowActive_ = true;
  pairUntilMs_      = millis() + static_cast<uint32_t>(dur) * 1000UL;
  pairAutoClose_    = autoCloseOnAdd;
  Serial.printf("[PAIR] Ventana de alta abierta por %u s (auto_close=%d).\n",
                static_cast<unsigned>(dur), autoCloseOnAdd ? 1 : 0);
}

void BleLockController::closePairingWindow() {
  if (pairWindowActive_) {
    pairWindowActive_ = false;
    Serial.println("[PAIR] Ventana de alta cerrada.");
  }
}

uint32_t BleLockController::pairingRemainingSec() const {
  if (!pairWindowActive_) return 0;
  const int32_t remMs = static_cast<int32_t>(pairUntilMs_ - millis());
  if (remMs <= 0) return 0;
  return static_cast<uint32_t>((remMs + 999) / 1000);
}

bool BleLockController::isConnected() const {
  return active_ && sessionHandle_ != 0xFFFF;
}

void BleLockController::startAdvIfIdle() {
  BLEServer server = BLE.createServer();
  if (!server) return;
  if (server.getConnectedCount() > 0) return;
  BLEAdvertising adv = BLE.getAdvertising();
  if (adv && !adv.isAdvertising()) {
    adv.start();
  }
}

void BleLockController::sendJsonLine(uint16_t connHandle, const String &json) {
  if (!active_ || !g_evtChr || connHandle == 0xFFFF) return;

  String line = json;
  line += '\n';

  BLEServer server = BLE.createServer();
  uint16_t peerMtu = 23;
  if (server) {
    const uint16_t reported = server.getPeerMTU(connHandle);
    if (reported >= 23) peerMtu = reported;
  }

  size_t maxChunk = (peerMtu > 3) ? static_cast<size_t>(peerMtu - 3) : 20;
  if (maxChunk < 20) maxChunk = 20;
  if (maxChunk > 180) maxChunk = 180;

  const uint8_t *ptr = reinterpret_cast<const uint8_t *>(line.c_str());
  const size_t total = line.length();
  size_t sent = 0;

  // Keep short snapshot readable via Read characteristic
  if (total <= 180) {
    g_evtChr.setValue(json);
  }

  while (sent < total) {
    const size_t chunk = ((total - sent) > maxChunk) ? maxChunk : (total - sent);
    g_evtChr.notify(connHandle, ptr + sent, chunk);
    sent += chunk;
    if (sent < total) {
      delay(6);
      feedLoopWDT();
    }
  }
}

void BleLockController::handleAdminCommand(uint16_t connHandle, uint8_t userId,
                                           const String &cmd, const String &payload,
                                           const String &hmacHex, AppConfig &cfg,
                                           CryptoAuthManager &auth, ActuatorLedController &act,
                                           bool &requestPortal, bool &requestReboot) {
  const String extra = cmd + "|" + payload;
  const CryptoVerifyResult res = auth.verifyCommand(connHandle, userId, "ADMIN", extra, hmacHex, cfg, true);
  if (res.status != CryptoAuthStatus::OK) {
    act.triggerDenied();
    sendJsonLine(connHandle, authErrJson(res));
    Serial.printf("[ADMIN] Denegado (%s) uid=%u\n", cmd.c_str(), static_cast<unsigned>(userId));
    return;
  }

  isAdminSession_ = true;
  lastActivityMs_ = millis();

  if (cmd == "PAIR_OPEN") {
    uint16_t dur = cfg.pairWindowDefaultSec;
    bool autoClose = cfg.pairAutoCloseOnAdd;
    const int comma = payload.indexOf(',');
    if (comma > 0) {
      uint32_t d = 0;
      if (parseUInt32Strict(payload.substring(0, comma), d)) {
        dur = static_cast<uint16_t>(constrain(d, MIN_PAIR_WINDOW_SEC, MAX_PAIR_WINDOW_SEC));
      }
      autoClose = (payload.substring(comma + 1) != "0");
    } else if (!payload.isEmpty() && payload != "0") {
      uint32_t d = 0;
      if (parseUInt32Strict(payload, d)) {
        dur = static_cast<uint16_t>(constrain(d, MIN_PAIR_WINDOW_SEC, MAX_PAIR_WINDOW_SEC));
      }
    }
    openPairingWindow(dur, autoClose);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"PAIR_STATE\",\"pair_s\":") +
                                 String(pairingRemainingSec()) + ",\"auto\":" +
                                 (autoClose ? "true" : "false") + "}");
    return;
  }

  if (cmd == "PAIR_CLOSE") {
    closePairingWindow();
    sendJsonLine(connHandle, "{\"ok\":true,\"ev\":\"PAIR_STATE\",\"pair_s\":0}");
    return;
  }

  if (cmd == "USER_LIST") {
    const RuntimeTelemetry &tel = getRuntimeTelemetry();
    String json = "{\"ok\":true,\"ev\":\"USERS\",\"pair_s\":";
    json += String(pairingRemainingSec());
    json += ",\"max\":";
    json += String(MAX_USERS);
    json += ",\"users\":[";
    bool first = true;
    for (size_t i = 0; i < MAX_USERS; ++i) {
      const UserRecord &u = cfg.users[i];
      if (u.id == 0 || u.role == UserRole::NONE) continue;
      if (!first) json += ',';
      first = false;
      const int32_t ago = getUserLastSeenSecAgo(u.id);
      const uint32_t opens = (u.id >= 1 && u.id <= MAX_USERS) ? tel.userOpens[u.id - 1] : 0;
      json += "{\"id\":";
      json += String(u.id);
      json += ",\"n\":\"";
      json += jsonEscape(u.name);
      json += "\",\"r\":\"";
      json += (u.role == UserRole::ADMIN) ? "A" : "U";
      json += "\",\"a\":";
      json += (u.active ? "1" : "0");
      json += ",\"o\":";
      json += String(opens);
      json += ",\"ago\":";
      json += String(ago);
      json += '}';
    }
    json += "]}";
    sendJsonLine(connHandle, json);
    return;
  }

  if (cmd == "USER_ADD") {
    if (pairingRemainingSec() == 0) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"PAIR_CLOSED\"}");
      return;
    }
    const int c1 = payload.indexOf(',');
    const int c2 = (c1 >= 0) ? payload.indexOf(',', c1 + 1) : -1;
    if (c1 <= 0 || c2 <= c1 + 1) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_PAYLOAD\"}");
      return;
    }
    const String nameStr = payload.substring(0, c1);
    const String roleStr = payload.substring(c1 + 1, c2);
    const String keyHex  = payload.substring(c2 + 1);

    UserRole role = UserRole::NONE;
    if (roleStr == "A") role = UserRole::ADMIN;
    else if (roleStr == "U") role = UserRole::USER;

    uint8_t key32[32];
    if (role == UserRole::NONE || !decodeHex(keyHex, key32, sizeof(key32))) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_KEY\"}");
      return;
    }

    uint8_t newId = 0;
    if (!addUser(cfg, nameStr.c_str(), role, key32, newId)) {
      memset(key32, 0, sizeof(key32));
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"USER_TABLE_FULL\"}");
      return;
    }
    memset(key32, 0, sizeof(key32));
    saveConfig(cfg);

    if (pairAutoClose_) {
      closePairingWindow();
    }

    const UserRecord *created = findUserById(cfg, newId);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"USER_ADDED\",\"id\":") +
                                 String(newId) + ",\"n\":\"" +
                                 jsonEscape(created ? created->name : "") +
                                 "\",\"r\":\"" + (role == UserRole::ADMIN ? "A" : "U") +
                                 "\",\"pair_s\":" + String(pairingRemainingSec()) + "}");
    Serial.printf("[ADMIN] Usuario %u agregado (rol=%s).\n",
                  static_cast<unsigned>(newId), role == UserRole::ADMIN ? "A" : "U");
    return;
  }

  if (cmd == "USER_TOGGLE") {
    const int c1 = payload.indexOf(',');
    uint8_t targetId = 0;
    if (c1 <= 0 || !parseUserId(payload.substring(0, c1), targetId)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_PAYLOAD\"}");
      return;
    }
    const bool enable = (payload.substring(c1 + 1) == "1");
    if (!toggleUser(cfg, targetId, enable)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"LAST_ADMIN_OR_MISSING\"}");
      return;
    }
    saveConfig(cfg);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"USER_TOGGLED\",\"id\":") +
                                 String(targetId) + ",\"a\":" + (enable ? "1" : "0") + "}");
    return;
  }

  if (cmd == "USER_DEL") {
    uint8_t targetId = 0;
    if (!parseUserId(payload, targetId)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_PAYLOAD\"}");
      return;
    }
    if (!deleteUser(cfg, targetId)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"LAST_ADMIN_OR_MISSING\"}");
      return;
    }
    saveConfig(cfg);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"USER_DELETED\",\"id\":") +
                                 String(targetId) + "}");
    return;
  }

  if (cmd == "SET_NAME") {
    char cleanName[21];
    if (!sanitizeLabel(payload, cleanName, sizeof(cleanName), true)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_NAME\"}");
      return;
    }
    strncpy(cfg.deviceName, cleanName, sizeof(cfg.deviceName) - 1);
    cfg.deviceName[sizeof(cfg.deviceName) - 1] = '\0';
    saveConfig(cfg);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"NAME_SET\",\"name\":\"") +
                                 jsonEscape(cfg.deviceName) + "\",\"reboot\":true}");
    requestReboot = true;
    return;
  }

  if (cmd == "SET_CFG") {
    // Format: <lockEn01>,<preMs>,<openMs>,<holdMs>,<ks100En01>
    int parts[5] = {};
    int idx = 0;
    int start = 0;
    while (idx < 5) {
      const int comma = payload.indexOf(',', start);
      const String token = (comma < 0) ? payload.substring(start) : payload.substring(start, comma);
      uint32_t v = 0;
      if (!parseUInt32Strict(token, v)) {
        sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_PAYLOAD\"}");
        return;
      }
      parts[idx++] = static_cast<int>(v);
      if (comma < 0) break;
      start = comma + 1;
    }
    if (idx != 5) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_PAYLOAD\"}");
      return;
    }
    cfg.lockRelayEnabled = (parts[0] != 0);
    cfg.lockPreDelayMs   = static_cast<uint32_t>(parts[1]);
    cfg.openPulseMs      = static_cast<uint32_t>(parts[2]);
    cfg.lockHoldMs       = static_cast<uint32_t>(parts[3]);
    cfg.keySwitchEnabled = (parts[4] != 0);
    clampConfig(cfg);
    saveConfig(cfg);
    act.applyConfig(cfg);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"CFG_SAVED\",\"pre\":") +
                                 String(cfg.lockPreDelayMs) + ",\"open\":" +
                                 String(cfg.openPulseMs) + ",\"hold\":" +
                                 String(cfg.lockHoldMs) + "}");
    return;
  }

  if (cmd == "DIAG") {
    const RuntimeTelemetry &tel = getRuntimeTelemetry();
    const esp_reset_reason_t rr = esp_reset_reason();
    const esp_partition_t *runPart = esp_ota_get_running_partition();
    const char *partLabel = runPart ? runPart->label : "unknown";
    size_t activeCount = 0;
    for (size_t i = 0; i < MAX_USERS; ++i) {
      if (cfg.users[i].id != 0 && cfg.users[i].active) ++activeCount;
    }

    String json = "{\"ok\":true,\"ev\":\"DIAG\",\"fw\":\"";
    json += FW_VERSION;
    json += "\",\"name\":\"";
    json += jsonEscape(cfg.deviceName);
    json += "\",\"up_s\":";
    json += String(getUptimeSec());
    json += ",\"heap\":";
    json += String(ESP.getFreeHeap());
    json += ",\"min_heap\":";
    json += String(ESP.getMinFreeHeap());
    json += ",\"rst\":\"";
    json += resetReasonToString(rr);
    json += "\",\"rst_code\":";
    json += String(static_cast<int>(rr));
    json += ",\"users\":";
    json += String(countUsers(cfg));
    json += ",\"max_users\":";
    json += String(MAX_USERS);
    json += ",\"active\":";
    json += String(activeCount);
    json += ",\"pair_s\":";
    json += String(pairingRemainingSec());
    json += ",\"ks100\":";
    json += (digitalRead(PIN_MHOUSE_KEY_BTN) == LOW ? "1" : "0");
    json += ",\"ks100_en\":";
    json += (cfg.keySwitchEnabled ? "1" : "0");
    json += ",\"opens\":";
    json += String(tel.totalOpens);
    json += ",\"boots\":";
    json += String(tel.bootCount);
    json += ",\"ota_part\":\"";
    json += partLabel;
    json += "\",\"pre\":";
    json += String(cfg.lockPreDelayMs);
    json += ",\"open\":";
    json += String(cfg.openPulseMs);
    json += ",\"hold\":";
    json += String(cfg.lockHoldMs);
    json += ",\"lck_en\":";
    json += (cfg.lockRelayEnabled ? "1" : "0");
    json += '}';
    sendJsonLine(connHandle, json);
    return;
  }

  if (cmd == "PORTAL") {
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"PORTAL\",\"ssid\":\"") +
                                 jsonEscape(cfg.deviceName) + "-CFG\"}");
    requestPortal = true;
    return;
  }

  sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"UNKNOWN_ADMIN_CMD\"}");
}

void BleLockController::handleCommand(const String &rawCmd, uint16_t connHandle, AppConfig &cfg,
                                      CryptoAuthManager &auth, ActuatorLedController &act,
                                      bool &requestPortal, bool &requestReboot) {
  String cmd = rawCmd;
  cmd.trim();
  if (cmd.isEmpty()) return;

  lastActivityMs_ = millis();

  if (cmd == "NONCE") {
    const String nonceHex = auth.issueNonceHex(connHandle);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"NONCE\",\"nonce\":\"") + nonceHex + "\"}");
    return;
  }

  if (cmd.startsWith("OPEN:")) {
    const int c1 = cmd.indexOf(':', 5);
    if (c1 <= 5) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_FORMAT\"}");
      return;
    }
    uint8_t userId = 0;
    if (!parseUserId(cmd.substring(5, c1), userId)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_USER\"}");
      return;
    }
    const String hmacHex = cmd.substring(c1 + 1);
    const CryptoVerifyResult res = auth.verifyCommand(connHandle, userId, "OPEN", "", hmacHex, cfg, false);
    if (res.status != CryptoAuthStatus::OK) {
      act.triggerDenied();
      sendJsonLine(connHandle, authErrJson(res));
      Serial.printf("[BLE] OPEN denegado uid=%u\n", static_cast<unsigned>(userId));
      return;
    }

    act.triggerMhouseOpen(cfg);
    recordUserOpenTelemetry(userId);
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"MHOUSE_OPEN\",\"uid\":") +
                                 String(userId) + ",\"name\":\"" +
                                 jsonEscape(res.user->name) + "\"}");
    Serial.printf("[BLE] OPEN autorizado uid=%u (%s).\n",
                  static_cast<unsigned>(userId), res.user->name);

    // Auto-disconnect after 2.5 s for normal users to prevent channel hijacking
    if (!isAdminSession_) {
      disconnectArmed_ = true;
      disconnectAtMs_  = millis() + BLE_POST_OPEN_DISCONNECT_MS;
    }
    return;
  }

  if (cmd.startsWith("PING:")) {
    const int c1 = cmd.indexOf(':', 5);
    if (c1 <= 5) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_FORMAT\"}");
      return;
    }
    uint8_t userId = 0;
    if (!parseUserId(cmd.substring(5, c1), userId)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_USER\"}");
      return;
    }
    const String hmacHex = cmd.substring(c1 + 1);
    const CryptoVerifyResult res = auth.verifyCommand(connHandle, userId, "PING", "", hmacHex, cfg, false);
    if (res.status != CryptoAuthStatus::OK) {
      act.triggerDenied();
      sendJsonLine(connHandle, authErrJson(res));
      return;
    }
    if (res.user->role == UserRole::ADMIN) {
      isAdminSession_ = true;
    }
    sendJsonLine(connHandle, String("{\"ok\":true,\"ev\":\"PING\",\"uid\":") +
                                 String(userId) + ",\"name\":\"" +
                                 jsonEscape(res.user->name) + "\",\"role\":\"" +
                                 (res.user->role == UserRole::ADMIN ? "A" : "U") +
                                 "\",\"fw\":\"" + FW_VERSION + "\",\"pair_s\":" +
                                 String(pairingRemainingSec()) + "}");
    return;
  }

  if (cmd.startsWith("ADMIN:")) {
    // Format: ADMIN:<uid>:<cmd>:<payload>:<hmac64>
    const int p1 = 6;
    const int p2 = cmd.indexOf(':', p1);
    const int p3 = (p2 >= 0) ? cmd.indexOf(':', p2 + 1) : -1;
    const int lastColon = cmd.lastIndexOf(':');
    if (p2 <= p1 || p3 <= p2 + 1 || lastColon <= p3) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_FORMAT\"}");
      return;
    }
    uint8_t userId = 0;
    if (!parseUserId(cmd.substring(p1, p2), userId)) {
      sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"BAD_USER\"}");
      return;
    }
    const String subCmd  = cmd.substring(p2 + 1, p3);
    const String payload = cmd.substring(p3 + 1, lastColon);
    const String hmacHex = cmd.substring(lastColon + 1);
    handleAdminCommand(connHandle, userId, subCmd, payload, hmacHex, cfg, auth, act,
                       requestPortal, requestReboot);
    return;
  }

  sendJsonLine(connHandle, "{\"ok\":false,\"err\":\"UNKNOWN_CMD\"}");
}

void BleLockController::update(AppConfig &cfg, CryptoAuthManager &auth, ActuatorLedController &act,
                               bool &requestPortal, bool &requestReboot) {
  if (!active_) return;
  const uint32_t nowMs = millis();

  // Auto-expire pairing window
  if (pairWindowActive_ && static_cast<int32_t>(nowMs - pairUntilMs_) >= 0) {
    closePairingWindow();
  }
  act.setSystemMode(pairWindowActive_ ? SystemVisualMode::BLE_PAIRING : SystemVisualMode::BLE_IDLE);

  // Pull deferred GAP events from callbacks
  uint16_t connH    = 0xFFFF;
  bool     hasConn  = false;
  uint16_t discH    = 0xFFFF;
  bool     hasDisc  = false;
  uint16_t staleH   = 0xFFFF;

  portENTER_CRITICAL(&g_bleMux);
  if (g_cbStaleHandle != 0xFFFF) {
    staleH          = g_cbStaleHandle;
    g_cbStaleHandle = 0xFFFF;
  }
  if (g_cbConnectEvent) {
    connH            = g_cbConnectedHandle;
    hasConn          = true;
    g_cbConnectEvent = false;
  }
  if (g_cbDisconnectEvent) {
    discH               = g_cbDisconnectHandle;
    hasDisc             = true;
    g_cbDisconnectEvent = false;
  }
  portEXIT_CRITICAL(&g_bleMux);

  BLEServer server = BLE.createServer();
  if (staleH != 0xFFFF && server) {
    server.disconnect(staleH, 0x13);
    Serial.printf("[BLE] Conexion anterior (%u) liberada por nuevo cliente.\n",
                  static_cast<unsigned>(staleH));
  }

  if (hasDisc && discH == sessionHandle_) {
    sessionHandle_   = 0xFFFF;
    isAdminSession_  = false;
    disconnectArmed_ = false;
    rxLine_          = "";
    auth.clearNonce();
    startAdvIfIdle();
  }

  if (hasConn && connH != 0xFFFF) {
    sessionHandle_   = connH;
    lastActivityMs_  = nowMs;
    isAdminSession_  = false;
    disconnectArmed_ = false;
    rxLine_          = "";
    auth.clearNonce();
  }

  // Drain RX ring buffer
  uint16_t rxHandle = 0xFFFF;
  int ch;
  while ((ch = ringPop(rxHandle)) >= 0) {
    if (sessionHandle_ == 0xFFFF && rxHandle != 0xFFFF) {
      sessionHandle_ = rxHandle;
    }
    lastRxByteMs_   = nowMs;
    lastActivityMs_ = nowMs;
    if (ch == '\r' || ch == '\n') {
      if (!rxLine_.isEmpty()) {
        String cmd = rxLine_;
        rxLine_ = "";
        handleCommand(cmd, sessionHandle_, cfg, auth, act, requestPortal, requestReboot);
      }
    } else if (rxLine_.length() < 320) {
      rxLine_ += static_cast<char>(ch);
    }
  }

  // Flush line even if client omitted trailing newline
  if (!rxLine_.isEmpty() && static_cast<uint32_t>(nowMs - lastRxByteMs_) >= 120) {
    String cmd = rxLine_;
    rxLine_ = "";
    handleCommand(cmd, sessionHandle_, cfg, auth, act, requestPortal, requestReboot);
  }

  // Enforce anti-hijack disconnect timers
  if (sessionHandle_ != 0xFFFF && server) {
    if (disconnectArmed_ && static_cast<int32_t>(nowMs - disconnectAtMs_) >= 0) {
      disconnectArmed_ = false;
      server.disconnect(sessionHandle_, 0x13);
    } else {
      const uint32_t idleLimit = isAdminSession_ ? BLE_IDLE_ADMIN_TIMEOUT_MS : BLE_IDLE_USER_TIMEOUT_MS;
      if (static_cast<uint32_t>(nowMs - lastActivityMs_) >= idleLimit) {
        Serial.println("[BLE] Timeout de sesion alcanzado -> desconectando cliente.");
        server.disconnect(sessionHandle_, 0x13);
      }
    }
  }

  // Periodic advertising self-heal check
  if (static_cast<uint32_t>(nowMs - lastAdvCheckMs_) >= BLE_ADV_WATCHDOG_MS) {
    lastAdvCheckMs_ = nowMs;
    startAdvIfIdle();
  }
}
