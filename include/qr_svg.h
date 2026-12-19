#pragma once

#include <Arduino.h>

/**
 * Generate an offline SVG QR Code (Version 5-L, 37x37 modules, max 106 bytes)
 * for otpauth://totp/... URIs without external dependencies.
 */
String generateQrSvg(const String &payload);
