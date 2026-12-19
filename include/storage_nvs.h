#pragma once

#include <Arduino.h>
#include <esp_system.h>
#include <stdint.h>

#include "config.h"

enum class UserRole : uint8_t {
  NONE  = 0,
  USER  = 1,
  ADMIN = 2
};

struct UserRecord {
  uint8_t  id;         // 1..MAX_USERS (0 = empty slot)
  UserRole role;
  bool     active;
  char     name[21];   // Max 20 printable chars + NUL
  uint8_t  key[32];    // 256-bit HMAC-SHA256 secret
};

struct AppConfig {
  char       deviceName[21];      // Discreet BLE name & AP SSID prefix
  char       apPassword[33];      // WPA2 SoftAP password (8..32 chars)
  bool       lockRelayEnabled;    // Relay 1 (GPIO 4) EL1 lock sequence enabled
  uint32_t   lockPreDelayMs;      // Pre-delay before Relay 2 OPEN pulse
  uint32_t   openPulseMs;         // Relay 2 (GPIO 5) pulse duration on Mhouse OPEN
  uint32_t   lockHoldMs;          // Hold time after OPEN pulse ends
  bool       keySwitchEnabled;    // KS100 physical selector on GPIO 6 enabled
  uint16_t   pairWindowDefaultSec;
  bool       pairAutoCloseOnAdd;
  UserRecord users[MAX_USERS];
};

struct RuntimeTelemetry {
  uint32_t magic;
  uint32_t bootCount;
  uint32_t totalOpens;
  uint32_t userOpens[MAX_USERS];
  uint32_t lastOpenBoot[MAX_USERS];
  uint32_t lastOpenUptimeSec[MAX_USERS];
  uint32_t checksum;
};

/** Initialize RTC_NOINIT telemetry (zero flash wear). Call once in setup(). */
void initRuntimeTelemetry();

/** Increment open counters in RTC SRAM for a user id (0 = physical KS100/local). */
void recordUserOpenTelemetry(uint8_t userId);

/** Read current RTC SRAM telemetry snapshot. */
const RuntimeTelemetry& getRuntimeTelemetry();

/** Returns seconds since user's last open in current boot, or -1 if none in current boot. */
int32_t getUserLastSeenSecAgo(uint8_t userId);

/** Monotonic uptime in seconds since boot. */
uint32_t getUptimeSec();

/** Human-readable reset reason string. */
const char* resetReasonToString(esp_reset_reason_t reason);

/** Load config from NVS ("mhouse_v2") or migrate relay timings from v1 and initialize Admin #1. */
void loadConfig(AppConfig &cfg);

/** Persist full configuration into NVS ("mhouse_v2"). */
void saveConfig(const AppConfig &cfg);

/** Clamp relay timings and pairing window to safe hardware limits. */
void clampConfig(AppConfig &cfg);

/** User table management helpers (in-memory; call saveConfig after mutations). */
const UserRecord* findUserById(const AppConfig &cfg, uint8_t id);
UserRecord*       findUserByIdMut(AppConfig &cfg, uint8_t id);
size_t            countUsers(const AppConfig &cfg);
size_t            countActiveAdmins(const AppConfig &cfg);
bool              addUser(AppConfig &cfg, const char *rawName, UserRole role,
                          const uint8_t key32[32], uint8_t &outId);
bool              toggleUser(AppConfig &cfg, uint8_t id, bool active);
bool              deleteUser(AppConfig &cfg, uint8_t id);
UserRecord*       ensureOrRegenPrimaryAdmin(AppConfig &cfg, bool regenKey, uint8_t &outId);

/** Sanitize user label or BLE device name. Returns false if result is empty (or <3 chars for deviceName). */
bool sanitizeLabel(const String &raw, char *out, size_t outSize, bool isDeviceName);

/** Build compact import token CA1:<id>:<A|U>:<name>:<hex64> (fits QR v5-L <= 106 bytes). */
String buildImportToken(const UserRecord &u);

/** Escape string for safe JSON output. */
String jsonEscape(const char *s);

/** Encode raw bytes as lowercase hex string. */
String encodeHex(const uint8_t *data, size_t len);

/** Decode exact-length hex string into bytes; returns false on invalid length/chars. */
bool decodeHex(const String &hex, uint8_t *out, size_t expectedLen);
