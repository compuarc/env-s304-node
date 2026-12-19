#include "crypto_auth.h"
#include "config.h"

#include <HMACBuilder.h>
#include <SHA2Builder.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <string.h>

namespace {
portMUX_TYPE g_nonceMux = portMUX_INITIALIZER_UNLOCKED;

bool constantTimeEqual32(const uint8_t a[32], const uint8_t b[32]) {
  uint8_t diff = 0;
  for (size_t i = 0; i < 32; ++i) {
    diff |= a[i] ^ b[i];
  }
  return diff == 0;
}

bool verifyHmacSha256Msg(const uint8_t key32[32], const String &msg, const uint8_t sig[32]) {
  SHA256Builder sha256;
  HMACBuilder   hmac(&sha256);
  hmac.setKey(key32, 32);
  hmac.begin();
  hmac.add(reinterpret_cast<const uint8_t *>(msg.c_str()), msg.length());
  hmac.calculate();

  uint8_t expected[32];
  hmac.getBytes(expected);
  const bool ok = constantTimeEqual32(expected, sig);
  memset(expected, 0, sizeof(expected));
  return ok;
}
}  // namespace

String CryptoAuthManager::issueNonceHex(uint16_t connHandle) {
  uint8_t raw[16];
  esp_fill_random(raw, sizeof(raw));
  const String hex = encodeHex(raw, sizeof(raw));
  memset(raw, 0, sizeof(raw));

  portENTER_CRITICAL(&g_nonceMux);
  strncpy(nonceHex_, hex.c_str(), sizeof(nonceHex_) - 1);
  nonceHex_[sizeof(nonceHex_) - 1] = '\0';
  nonceConnHandle_ = connHandle;
  nonceIssuedMs_   = millis();
  nonceValid_      = true;
  portEXIT_CRITICAL(&g_nonceMux);

  return hex;
}

void CryptoAuthManager::clearNonce() {
  portENTER_CRITICAL(&g_nonceMux);
  nonceValid_      = false;
  nonceConnHandle_ = 0xFFFF;
  nonceHex_[0]     = '\0';
  portEXIT_CRITICAL(&g_nonceMux);
}

uint32_t CryptoAuthManager::remainingCooldownSec() const {
  if (!cooldownActive_) return 0;
  const int32_t remMs = static_cast<int32_t>(cooldownUntilMs_ - millis());
  if (remMs <= 0) return 0;
  return static_cast<uint32_t>((remMs + 999) / 1000);
}

uint32_t CryptoAuthManager::recordFailure(uint32_t nowMs) {
  failedCount_++;
  if (failedCount_ >= MAX_FAILED_ATTEMPTS) {
    cooldownActive_  = true;
    cooldownUntilMs_ = nowMs + COOLDOWN_MS;
    failedCount_     = 0;
    return (COOLDOWN_MS + 999) / 1000;
  }
  return 0;
}

CryptoVerifyResult CryptoAuthManager::verifyCommand(uint16_t connHandle, uint8_t userId,
                                                    const char *domainAction,
                                                    const String &domainExtra,
                                                    const String &hexSig,
                                                    const AppConfig &cfg,
                                                    bool requireAdmin) {
  const uint32_t nowMs = millis();

  if (cooldownActive_) {
    const int32_t remMs = static_cast<int32_t>(cooldownUntilMs_ - nowMs);
    if (remMs > 0) {
      return {CryptoAuthStatus::DENIED_COOLDOWN, nullptr, failedCount_,
              static_cast<uint32_t>((remMs + 999) / 1000)};
    }
    cooldownActive_ = false;
  }

  // Atomically consume active nonce (single-use anti-replay)
  char     localNonce[33] = {};
  uint16_t localHandle    = 0xFFFF;
  uint32_t localIssued    = 0;
  bool     wasValid       = false;

  portENTER_CRITICAL(&g_nonceMux);
  if (nonceValid_) {
    wasValid    = true;
    localHandle = nonceConnHandle_;
    localIssued = nonceIssuedMs_;
    strncpy(localNonce, nonceHex_, sizeof(localNonce) - 1);
  }
  nonceValid_      = false;
  nonceConnHandle_ = 0xFFFF;
  nonceHex_[0]     = '\0';
  portEXIT_CRITICAL(&g_nonceMux);

  if (!wasValid || localHandle != connHandle ||
      static_cast<uint32_t>(nowMs - localIssued) > NONCE_TTL_MS) {
    return {CryptoAuthStatus::DENIED_NONCE, nullptr, failedCount_, 0};
  }

  uint8_t sig[32];
  if (!decodeHex(hexSig, sig, sizeof(sig))) {
    const uint32_t cd = recordFailure(nowMs);
    return {CryptoAuthStatus::DENIED_FORMAT, nullptr, failedCount_, cd};
  }

  const UserRecord *user = findUserById(cfg, userId);
  if (!user || !user->active) {
    const uint32_t cd = recordFailure(nowMs);
    return {CryptoAuthStatus::DENIED_USER, nullptr, failedCount_, cd};
  }

  if (requireAdmin && user->role != UserRole::ADMIN) {
    const uint32_t cd = recordFailure(nowMs);
    return {CryptoAuthStatus::DENIED_ROLE, user, failedCount_, cd};
  }

  String msg;
  msg.reserve(64 + domainExtra.length());
  msg += localNonce;
  msg += '|';
  msg += domainAction;
  msg += '|';
  msg += String(userId);
  if (!domainExtra.isEmpty()) {
    msg += '|';
    msg += domainExtra;
  }

  if (!verifyHmacSha256Msg(user->key, msg, sig)) {
    const uint32_t cd = recordFailure(nowMs);
    return {CryptoAuthStatus::DENIED_HMAC, user, failedCount_, cd};
  }

  failedCount_    = 0;
  cooldownActive_ = false;
  return {CryptoAuthStatus::OK, user, 0, 0};
}
