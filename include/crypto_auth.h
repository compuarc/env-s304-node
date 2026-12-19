#pragma once

#include <Arduino.h>
#include <stdint.h>
#include "storage_nvs.h"

enum class CryptoAuthStatus : uint8_t {
  OK              = 0,
  DENIED_COOLDOWN = 1,
  DENIED_NONCE    = 2,
  DENIED_USER     = 3,
  DENIED_ROLE     = 4,
  DENIED_FORMAT   = 5,
  DENIED_HMAC     = 6
};

struct CryptoVerifyResult {
  CryptoAuthStatus  status;
  const UserRecord *user;
  uint8_t           failedCount;
  uint32_t          cooldownRemainingSec;
};

class CryptoAuthManager {
 public:
  String issueNonceHex(uint16_t connHandle);
  void   clearNonce();

  /**
   * Verify domain-separated HMAC-SHA256 signature against active single-use nonce.
   * Signed message:
   *   - empty domainExtra: "<nonceHex>|<domainAction>|<userId>"
   *   - non-empty extra:   "<nonceHex>|<domainAction>|<userId>|<domainExtra>"
   */
  CryptoVerifyResult verifyCommand(uint16_t connHandle, uint8_t userId,
                                   const char *domainAction, const String &domainExtra,
                                   const String &hexSig, const AppConfig &cfg,
                                   bool requireAdmin);

  uint32_t remainingCooldownSec() const;
  uint8_t  failedAttempts() const { return failedCount_; }

 private:
  uint32_t recordFailure(uint32_t nowMs);

  uint8_t  failedCount_     = 0;
  bool     cooldownActive_  = false;
  uint32_t cooldownUntilMs_ = 0;

  char     nonceHex_[33]    = {};
  uint16_t nonceConnHandle_ = 0xFFFF;
  uint32_t nonceIssuedMs_   = 0;
  bool     nonceValid_      = false;
};
