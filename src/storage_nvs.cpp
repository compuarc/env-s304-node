#include "storage_nvs.h"

#include <Preferences.h>
#include <esp_attr.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <string.h>

namespace {
constexpr const char *NVS_NS_V2   = "mhouse_v2";
constexpr const char *NVS_NS_V1   = "access_cfg";
constexpr uint32_t    MAGIC_V2    = 0x4D485632;  // "MHV2"
constexpr uint32_t    MAGIC_V1    = 0x45535031;  // "ESP1"
constexpr uint32_t    TEL_MAGIC   = 0x54454C32;  // "TEL2"

RTC_NOINIT_ATTR RuntimeTelemetry g_tel;

uint32_t calcTelemetryChecksum(const RuntimeTelemetry &t) {
  uint32_t h = 2166136261UL;
  const uint8_t *p = reinterpret_cast<const uint8_t *>(&t);
  const size_t len = offsetof(RuntimeTelemetry, checksum);
  for (size_t i = 0; i < len; ++i) {
    h ^= p[i];
    h *= 16777619UL;
  }
  return h;
}

uint32_t clampU32(uint32_t val, uint32_t lo, uint32_t hi, uint32_t defVal) {
  return (val >= lo && val <= hi) ? val : defVal;
}

void userKeyName(size_t slotIdx, const char *suffix, char out[12]) {
  snprintf(out, 12, "u%u_%s", static_cast<unsigned>(slotIdx), suffix);
}
}  // namespace

uint32_t getUptimeSec() {
  return static_cast<uint32_t>(esp_timer_get_time() / 1000000ULL);
}

void initRuntimeTelemetry() {
  const esp_reset_reason_t reason = esp_reset_reason();
  const bool valid = (g_tel.magic == TEL_MAGIC) && (g_tel.checksum == calcTelemetryChecksum(g_tel));
  const bool coldBoot = (reason == ESP_RST_POWERON || reason == ESP_RST_UNKNOWN);

  if (!valid || coldBoot) {
    memset(&g_tel, 0, sizeof(g_tel));
    g_tel.magic = TEL_MAGIC;
    g_tel.bootCount = 1;
  } else {
    g_tel.bootCount++;
  }
  g_tel.checksum = calcTelemetryChecksum(g_tel);
}

void recordUserOpenTelemetry(uint8_t userId) {
  g_tel.totalOpens++;
  if (userId >= 1 && userId <= MAX_USERS) {
    const size_t idx = userId - 1;
    g_tel.userOpens[idx]++;
    g_tel.lastOpenBoot[idx]      = g_tel.bootCount;
    g_tel.lastOpenUptimeSec[idx] = getUptimeSec();
  }
  g_tel.checksum = calcTelemetryChecksum(g_tel);
}

const RuntimeTelemetry& getRuntimeTelemetry() {
  return g_tel;
}

int32_t getUserLastSeenSecAgo(uint8_t userId) {
  if (userId < 1 || userId > MAX_USERS) return -1;
  const size_t idx = userId - 1;
  if (g_tel.lastOpenBoot[idx] == 0 || g_tel.lastOpenBoot[idx] != g_tel.bootCount) {
    return -1;
  }
  const uint32_t nowS = getUptimeSec();
  if (nowS < g_tel.lastOpenUptimeSec[idx]) return 0;
  return static_cast<int32_t>(nowS - g_tel.lastOpenUptimeSec[idx]);
}

const char* resetReasonToString(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT";
    case ESP_RST_SW:        return "SW";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    default:                return "OTHER";
  }
}

void clampConfig(AppConfig &cfg) {
  cfg.lockPreDelayMs = clampU32(cfg.lockPreDelayMs, MIN_MHOUSE_LOCK_PRE_MS, MAX_MHOUSE_LOCK_PRE_MS,
                                DEFAULT_MHOUSE_LOCK_PRE_MS);
  cfg.openPulseMs    = clampU32(cfg.openPulseMs, MIN_MHOUSE_OPEN_PULSE_MS, MAX_MHOUSE_OPEN_PULSE_MS,
                                DEFAULT_MHOUSE_OPEN_PULSE_MS);
  cfg.lockHoldMs     = clampU32(cfg.lockHoldMs, MIN_MHOUSE_LOCK_HOLD_MS, MAX_MHOUSE_LOCK_HOLD_MS,
                                DEFAULT_MHOUSE_LOCK_HOLD_MS);

  const uint32_t maxAllowedSum = MAX_MHOUSE_LOCK_ON_MS - 100;
  const uint32_t total = cfg.lockPreDelayMs + cfg.openPulseMs + cfg.lockHoldMs;
  if (total > maxAllowedSum) {
    const uint32_t excess = total - maxAllowedSum;
    if (cfg.lockHoldMs > MIN_MHOUSE_LOCK_HOLD_MS + excess) {
      cfg.lockHoldMs -= excess;
    } else {
      cfg.lockHoldMs = MIN_MHOUSE_LOCK_HOLD_MS;
    }
  }

  if (cfg.pairWindowDefaultSec < MIN_PAIR_WINDOW_SEC ||
      cfg.pairWindowDefaultSec > MAX_PAIR_WINDOW_SEC) {
    cfg.pairWindowDefaultSec = DEFAULT_PAIR_WINDOW_SEC;
  }

  char cleanName[21];
  if (!sanitizeLabel(String(cfg.deviceName), cleanName, sizeof(cleanName), true)) {
    strncpy(cfg.deviceName, DEFAULT_DEVICE_NAME, sizeof(cfg.deviceName) - 1);
    cfg.deviceName[sizeof(cfg.deviceName) - 1] = '\0';
  } else {
    strncpy(cfg.deviceName, cleanName, sizeof(cfg.deviceName) - 1);
    cfg.deviceName[sizeof(cfg.deviceName) - 1] = '\0';
  }

  const size_t passLen = strnlen(cfg.apPassword, sizeof(cfg.apPassword));
  if (passLen < 8 || passLen > 32) {
    strncpy(cfg.apPassword, DEFAULT_AP_PASS, sizeof(cfg.apPassword) - 1);
    cfg.apPassword[sizeof(cfg.apPassword) - 1] = '\0';
  }
}

bool sanitizeLabel(const String &raw, char *out, size_t outSize, bool isDeviceName) {
  if (!out || outSize < 2) return false;
  size_t pos = 0;
  bool lastSpace = false;

  for (size_t i = 0; i < raw.length() && pos < (outSize - 1); ++i) {
    const char c = raw[i];
    if (isDeviceName) {
      const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_';
      if (ok) {
        out[pos++] = c;
      }
    } else {
      if (c < 32 || c > 126) continue;
      if (c == ':' || c == ',' || c == '|' || c == '"' || c == '\\') continue;
      if (c == ' ') {
        if (pos == 0 || lastSpace) continue;
        lastSpace = true;
      } else {
        lastSpace = false;
      }
      out[pos++] = c;
    }
  }
  while (pos > 0 && out[pos - 1] == ' ') {
    --pos;
  }
  out[pos] = '\0';

  if (isDeviceName) {
    return pos >= 3;
  }
  return pos >= 1;
}

String jsonEscape(const char *s) {
  String out;
  if (!s) return out;
  out.reserve(strlen(s) + 4);
  for (const char *p = s; *p != '\0'; ++p) {
    const char c = *p;
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c >= 32 && c <= 126) {
      out += c;
    }
  }
  return out;
}

String encodeHex(const uint8_t *data, size_t len) {
  static constexpr const char *HEX_CHARS = "0123456789abcdef";
  String out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out += HEX_CHARS[(data[i] >> 4) & 0x0F];
    out += HEX_CHARS[data[i] & 0x0F];
  }
  return out;
}

bool decodeHex(const String &hex, uint8_t *out, size_t expectedLen) {
  if (hex.length() != expectedLen * 2) return false;
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < expectedLen; ++i) {
    const int hi = nibble(hex[i * 2]);
    const int lo = nibble(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

String buildImportToken(const UserRecord &u) {
  String token;
  token.reserve(104);
  token += "CA1:";
  token += String(u.id);
  token += ":";
  token += (u.role == UserRole::ADMIN) ? "A" : "U";
  token += ":";
  // Keep name short enough that total token stays <= 106 bytes for QR v5-L
  char shortName[21];
  strncpy(shortName, u.name, sizeof(shortName) - 1);
  shortName[sizeof(shortName) - 1] = '\0';
  token += shortName;
  token += ":";
  token += encodeHex(u.key, sizeof(u.key));
  return token;
}

const UserRecord* findUserById(const AppConfig &cfg, uint8_t id) {
  if (id == 0) return nullptr;
  for (size_t i = 0; i < MAX_USERS; ++i) {
    if (cfg.users[i].id == id && cfg.users[i].role != UserRole::NONE) {
      return &cfg.users[i];
    }
  }
  return nullptr;
}

UserRecord* findUserByIdMut(AppConfig &cfg, uint8_t id) {
  if (id == 0) return nullptr;
  for (size_t i = 0; i < MAX_USERS; ++i) {
    if (cfg.users[i].id == id && cfg.users[i].role != UserRole::NONE) {
      return &cfg.users[i];
    }
  }
  return nullptr;
}

size_t countUsers(const AppConfig &cfg) {
  size_t n = 0;
  for (size_t i = 0; i < MAX_USERS; ++i) {
    if (cfg.users[i].id != 0 && cfg.users[i].role != UserRole::NONE) {
      ++n;
    }
  }
  return n;
}

size_t countActiveAdmins(const AppConfig &cfg) {
  size_t n = 0;
  for (size_t i = 0; i < MAX_USERS; ++i) {
    if (cfg.users[i].id != 0 && cfg.users[i].role == UserRole::ADMIN && cfg.users[i].active) {
      ++n;
    }
  }
  return n;
}

bool addUser(AppConfig &cfg, const char *rawName, UserRole role,
             const uint8_t key32[32], uint8_t &outId) {
  if (role != UserRole::USER && role != UserRole::ADMIN) return false;
  char clean[21];
  if (!sanitizeLabel(String(rawName ? rawName : ""), clean, sizeof(clean), false)) {
    return false;
  }

  for (size_t i = 0; i < MAX_USERS; ++i) {
    if (cfg.users[i].id == 0 || cfg.users[i].role == UserRole::NONE) {
      UserRecord &u = cfg.users[i];
      u.id     = static_cast<uint8_t>(i + 1);
      u.role   = role;
      u.active = true;
      strncpy(u.name, clean, sizeof(u.name) - 1);
      u.name[sizeof(u.name) - 1] = '\0';
      memcpy(u.key, key32, sizeof(u.key));
      outId = u.id;
      return true;
    }
  }
  return false;
}

bool toggleUser(AppConfig &cfg, uint8_t id, bool active) {
  UserRecord *u = findUserByIdMut(cfg, id);
  if (!u) return false;
  if (!active && u->role == UserRole::ADMIN && u->active && countActiveAdmins(cfg) <= 1) {
    return false;  // Never disable the last active admin
  }
  u->active = active;
  return true;
}

bool deleteUser(AppConfig &cfg, uint8_t id) {
  UserRecord *u = findUserByIdMut(cfg, id);
  if (!u) return false;
  if (u->role == UserRole::ADMIN && u->active && countActiveAdmins(cfg) <= 1) {
    return false;  // Never delete the last active admin
  }
  memset(u, 0, sizeof(UserRecord));
  return true;
}

UserRecord* ensureOrRegenPrimaryAdmin(AppConfig &cfg, bool regenKey, uint8_t &outId) {
  // Prefer existing first admin if present
  for (size_t i = 0; i < MAX_USERS; ++i) {
    if (cfg.users[i].id != 0 && cfg.users[i].role == UserRole::ADMIN) {
      if (regenKey) {
        esp_fill_random(cfg.users[i].key, sizeof(cfg.users[i].key));
        cfg.users[i].active = true;
      }
      outId = cfg.users[i].id;
      return &cfg.users[i];
    }
  }
  // Otherwise use slot 0 (or any free slot)
  size_t slot = 0;
  for (size_t i = 0; i < MAX_USERS; ++i) {
    if (cfg.users[i].id == 0 || cfg.users[i].role == UserRole::NONE) {
      slot = i;
      break;
    }
  }
  UserRecord &u = cfg.users[slot];
  memset(&u, 0, sizeof(u));
  u.id     = static_cast<uint8_t>(slot + 1);
  u.role   = UserRole::ADMIN;
  u.active = true;
  strncpy(u.name, "Admin", sizeof(u.name) - 1);
  esp_fill_random(u.key, sizeof(u.key));
  outId = u.id;
  return &u;
}

void loadConfig(AppConfig &cfg) {
  memset(&cfg, 0, sizeof(cfg));

  Preferences prefs;
  prefs.begin(NVS_NS_V2, true);
  const uint32_t magic = prefs.getUInt("magic", 0);

  if (magic != MAGIC_V2) {
    prefs.end();

    // Defaults
    strncpy(cfg.deviceName, DEFAULT_DEVICE_NAME, sizeof(cfg.deviceName) - 1);
    strncpy(cfg.apPassword, DEFAULT_AP_PASS, sizeof(cfg.apPassword) - 1);
    cfg.lockRelayEnabled     = true;
    cfg.lockPreDelayMs       = DEFAULT_MHOUSE_LOCK_PRE_MS;
    cfg.openPulseMs          = DEFAULT_MHOUSE_OPEN_PULSE_MS;
    cfg.lockHoldMs           = DEFAULT_MHOUSE_LOCK_HOLD_MS;
    cfg.keySwitchEnabled     = true;
    cfg.pairWindowDefaultSec = DEFAULT_PAIR_WINDOW_SEC;
    cfg.pairAutoCloseOnAdd   = true;

    // Preserve tuned hardware relay timings from legacy v1 NVS (read-only)
    Preferences v1;
    if (v1.begin(NVS_NS_V1, true)) {
      if (v1.getUInt("magic", 0) == MAGIC_V1) {
        cfg.lockRelayEnabled = v1.getBool("mh_lck_en", true);
        cfg.lockPreDelayMs   = v1.getUInt("mh_pre_ms", DEFAULT_MHOUSE_LOCK_PRE_MS);
        cfg.openPulseMs      = v1.getUInt("mh_opn_ms", DEFAULT_MHOUSE_OPEN_PULSE_MS);
        cfg.lockHoldMs       = v1.getUInt("mh_hld_ms", DEFAULT_MHOUSE_LOCK_HOLD_MS);
        cfg.keySwitchEnabled = v1.getBool("mh_key_en", true);
      }
      v1.end();
    }

    uint8_t key32[32];
    esp_fill_random(key32, sizeof(key32));
    uint8_t adminId = 0;
    addUser(cfg, "Admin", UserRole::ADMIN, key32, adminId);

    clampConfig(cfg);
    saveConfig(cfg);
    return;
  }

  String devName = prefs.getString("dev_name", DEFAULT_DEVICE_NAME);
  strncpy(cfg.deviceName, devName.c_str(), sizeof(cfg.deviceName) - 1);
  String apPass = prefs.getString("ap_pass", DEFAULT_AP_PASS);
  strncpy(cfg.apPassword, apPass.c_str(), sizeof(cfg.apPassword) - 1);

  cfg.lockRelayEnabled     = prefs.getBool("mh_lck_en", true);
  cfg.lockPreDelayMs       = prefs.getUInt("mh_pre_ms", DEFAULT_MHOUSE_LOCK_PRE_MS);
  cfg.openPulseMs          = prefs.getUInt("mh_opn_ms", DEFAULT_MHOUSE_OPEN_PULSE_MS);
  cfg.lockHoldMs           = prefs.getUInt("mh_hld_ms", DEFAULT_MHOUSE_LOCK_HOLD_MS);
  cfg.keySwitchEnabled     = prefs.getBool("mh_key_en", true);
  cfg.pairWindowDefaultSec = prefs.getUShort("pair_sec", DEFAULT_PAIR_WINDOW_SEC);
  cfg.pairAutoCloseOnAdd   = prefs.getBool("pair_auto", true);

  for (size_t i = 0; i < MAX_USERS; ++i) {
    char kMeta[12], kName[12], kKey[12];
    userKeyName(i, "m", kMeta);
    userKeyName(i, "n", kName);
    userKeyName(i, "k", kKey);

    const uint32_t meta = prefs.getUInt(kMeta, 0);
    if (meta == 0) continue;

    const uint8_t  uid    = static_cast<uint8_t>(meta & 0xFF);
    const UserRole role   = static_cast<UserRole>((meta >> 8) & 0xFF);
    const bool     active = ((meta >> 16) & 0xFF) != 0;
    if (uid == 0 || uid > MAX_USERS || (role != UserRole::USER && role != UserRole::ADMIN)) {
      continue;
    }

    uint8_t keyBuf[32];
    if (prefs.getBytes(kKey, keyBuf, sizeof(keyBuf)) != sizeof(keyBuf)) {
      continue;
    }

    UserRecord &u = cfg.users[i];
    u.id     = uid;
    u.role   = role;
    u.active = active;
    String nm = prefs.getString(kName, "User");
    if (!sanitizeLabel(nm, u.name, sizeof(u.name), false)) {
      strncpy(u.name, "User", sizeof(u.name) - 1);
    }
    memcpy(u.key, keyBuf, sizeof(u.key));
  }
  prefs.end();

  bool needSave = false;
  if (countActiveAdmins(cfg) == 0) {
    uint8_t outId = 0;
    ensureOrRegenPrimaryAdmin(cfg, true, outId);
    needSave = true;
  }
  clampConfig(cfg);
  if (needSave) {
    saveConfig(cfg);
  }
}

void saveConfig(const AppConfig &cfg) {
  AppConfig clean = cfg;
  clampConfig(clean);

  Preferences prefs;
  if (!prefs.begin(NVS_NS_V2, false)) {
    return;
  }

  prefs.putUInt("magic", MAGIC_V2);
  prefs.putString("dev_name", clean.deviceName);
  prefs.putString("ap_pass", clean.apPassword);
  prefs.putBool("mh_lck_en", clean.lockRelayEnabled);
  prefs.putUInt("mh_pre_ms", clean.lockPreDelayMs);
  prefs.putUInt("mh_opn_ms", clean.openPulseMs);
  prefs.putUInt("mh_hld_ms", clean.lockHoldMs);
  prefs.putBool("mh_key_en", clean.keySwitchEnabled);
  prefs.putUShort("pair_sec", clean.pairWindowDefaultSec);
  prefs.putBool("pair_auto", clean.pairAutoCloseOnAdd);

  for (size_t i = 0; i < MAX_USERS; ++i) {
    char kMeta[12], kName[12], kKey[12];
    userKeyName(i, "m", kMeta);
    userKeyName(i, "n", kName);
    userKeyName(i, "k", kKey);

    const UserRecord &u = clean.users[i];
    if (u.id != 0 && (u.role == UserRole::USER || u.role == UserRole::ADMIN)) {
      const uint32_t meta = static_cast<uint32_t>(u.id) |
                            (static_cast<uint32_t>(u.role) << 8) |
                            (static_cast<uint32_t>(u.active ? 1 : 0) << 16);
      prefs.putUInt(kMeta, meta);
      prefs.putString(kName, u.name);
      prefs.putBytes(kKey, u.key, sizeof(u.key));
    } else {
      prefs.remove(kMeta);
      prefs.remove(kName);
      prefs.remove(kKey);
    }
  }
  prefs.end();
}
