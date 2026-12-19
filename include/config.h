#pragma once

#include <Arduino.h>

// Firmware version
constexpr const char* FW_VERSION = "2.0.0";

// Safe GPIO pins on ESP32-S3-N16R8 (Mhouse CL2 + EL1 replacement)
constexpr uint8_t PIN_ADMIN_BTN         = 0;  // Internal BOOT button (active LOW)
constexpr uint8_t PIN_MHOUSE_LOCK_RELAY = 4;  // Relay 1 (CW-025 jumper H): FLASH -> NO Lock / NC Beacon
constexpr uint8_t PIN_MHOUSE_OPEN_RELAY = 5;  // Relay 2 (CW-025 jumper H): dry contact on Mhouse OPEN
constexpr uint8_t PIN_MHOUSE_KEY_BTN    = 6;  // KS100 selector OPEN pair (GND + 1k ext pull-up to 3V3)
constexpr uint8_t PIN_MHOUSE_AUX_IN     = 7;  // Reserved safe input (future PC817 / reed sensor)

// Discreet default identity (editable from Admin PWA or Wi-Fi Portal)
constexpr const char* DEFAULT_DEVICE_NAME = "ENV-S304";
constexpr const char* DEFAULT_AP_PASS     = "NodeCfg2026!";

// Single neutral BLE GATT service (no bonding/PIN required; app-layer HMAC-SHA256 auth)
constexpr const char* BLE_SVC_UUID     = "6f8a0001-3c91-4d52-a7e4-91b2c3d4e501";
constexpr const char* BLE_CMD_CHR_UUID = "6f8a0002-3c91-4d52-a7e4-91b2c3d4e501";
constexpr const char* BLE_EVT_CHR_UUID = "6f8a0003-3c91-4d52-a7e4-91b2c3d4e501";

// Multi-user & cryptographic security parameters
constexpr size_t   MAX_USERS           = 10;
constexpr uint32_t NONCE_TTL_MS        = 10000;  // 10 s single-use challenge
constexpr uint8_t  MAX_FAILED_ATTEMPTS = 5;
constexpr uint32_t COOLDOWN_MS         = 30000;  // 30 s cooldown after 5 invalid attempts

// Anti-hijack BLE session lifecycle timings
constexpr uint32_t BLE_POST_OPEN_DISCONNECT_MS = 2500;   // Disconnect 2.5 s after OK:MHOUSE_OPEN
constexpr uint32_t BLE_IDLE_USER_TIMEOUT_MS    = 15000;  // 15 s idle for normal sessions
constexpr uint32_t BLE_IDLE_ADMIN_TIMEOUT_MS   = 60000;  // 60 s idle for admin sessions
constexpr uint32_t BLE_ADV_WATCHDOG_MS         = 5000;   // Self-heal advertising check

// Enrollment window defaults (configurable)
constexpr uint16_t DEFAULT_PAIR_WINDOW_SEC = 60;
constexpr uint16_t MIN_PAIR_WINDOW_SEC     = 15;
constexpr uint16_t MAX_PAIR_WINDOW_SEC     = 300;

// Admin Wi-Fi Captive Portal & OTA settings
constexpr uint32_t ADMIN_BTN_HOLD_MS   = 3000;
constexpr uint32_t TRIPLE_PRESS_WIN_MS = 2000;
constexpr uint32_t PORTAL_TIMEOUT_MS   = 300000;  // 5 minutes inactivity
constexpr uint32_t OTA_VALID_UPTIME_MS = 8000;    // Confirm OTA image valid after 8 s healthy loop

// Mhouse EL1 + CL2 deterministic relay timings & safety limits
constexpr uint32_t DEFAULT_MHOUSE_LOCK_PRE_MS   = 150;
constexpr uint32_t MIN_MHOUSE_LOCK_PRE_MS       = 50;
constexpr uint32_t MAX_MHOUSE_LOCK_PRE_MS       = 1000;

constexpr uint32_t DEFAULT_MHOUSE_OPEN_PULSE_MS = 500;
constexpr uint32_t MIN_MHOUSE_OPEN_PULSE_MS     = 100;
constexpr uint32_t MAX_MHOUSE_OPEN_PULSE_MS     = 2000;

constexpr uint32_t DEFAULT_MHOUSE_LOCK_HOLD_MS  = 950;
constexpr uint32_t MIN_MHOUSE_LOCK_HOLD_MS      = 100;
constexpr uint32_t MAX_MHOUSE_LOCK_HOLD_MS      = 1500;

constexpr uint32_t MAX_MHOUSE_LOCK_ON_MS        = 2500;  // Hard coil-protection cutoff
constexpr uint32_t MIN_UNLOCK_LED_MS            = 2000;

// KS100 physical key switch debounce & anti-retrigger guard
constexpr uint32_t KEY_BTN_DEBOUNCE_MS = 60;
constexpr uint32_t KEY_BTN_COOLDOWN_MS = 1000;
