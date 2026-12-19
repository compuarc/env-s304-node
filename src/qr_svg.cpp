#include "qr_svg.h"
#include <stdint.h>
#include <string.h>

namespace {
constexpr int QR_SIZE       = 37;  // Version 5
constexpr int DATA_CW_COUNT = 108; // Version 5-L data codewords
constexpr int ECC_CW_COUNT  = 26;  // Version 5-L ECC codewords
constexpr int TOTAL_CW      = DATA_CW_COUNT + ECC_CW_COUNT;

uint8_t gfMul(uint8_t x, uint8_t y) {
  uint8_t r = 0;
  for (int i = 0; i < 8; ++i) {
    if (y & 1) r ^= x;
    const bool hi = (x & 0x80) != 0;
    x <<= 1;
    if (hi) x ^= 0x1D;  // 0x11D mod 256
    y >>= 1;
  }
  return r;
}

void computeReedSolomon(const uint8_t *data, uint8_t *eccOut) {
  uint8_t gen[ECC_CW_COUNT] = {0};
  gen[ECC_CW_COUNT - 1]     = 1;
  uint8_t root              = 1;
  for (int i = 0; i < ECC_CW_COUNT; ++i) {
    for (int j = 0; j < ECC_CW_COUNT; ++j) {
      gen[j] = gfMul(gen[j], root);
      if (j + 1 < ECC_CW_COUNT) {
        gen[j] ^= gen[j + 1];
      }
    }
    root = gfMul(root, 0x02);
  }

  memset(eccOut, 0, ECC_CW_COUNT);
  for (int i = 0; i < DATA_CW_COUNT; ++i) {
    const uint8_t factor = data[i] ^ eccOut[0];
    memmove(eccOut, eccOut + 1, ECC_CW_COUNT - 1);
    eccOut[ECC_CW_COUNT - 1] = 0;
    for (int j = 0; j < ECC_CW_COUNT; ++j) {
      eccOut[j] ^= gfMul(gen[j], factor);
    }
  }
}

void setFunctionModule(uint8_t mod[QR_SIZE][QR_SIZE], uint8_t isFunc[QR_SIZE][QR_SIZE],
                       int x, int y, bool dark) {
  if (x < 0 || x >= QR_SIZE || y < 0 || y >= QR_SIZE) return;
  mod[y][x]    = dark ? 1 : 0;
  isFunc[y][x] = 1;
}

void drawFinder(uint8_t mod[QR_SIZE][QR_SIZE], uint8_t isFunc[QR_SIZE][QR_SIZE], int cx, int cy) {
  for (int dy = -4; dy <= 4; ++dy) {
    for (int dx = -4; dx <= 4; ++dx) {
      const int dist = max(abs(dx), abs(dy));
      const bool dark = (dist != 2 && dist != 4);
      setFunctionModule(mod, isFunc, cx + dx, cy + dy, dark);
    }
  }
}

void drawAlignment(uint8_t mod[QR_SIZE][QR_SIZE], uint8_t isFunc[QR_SIZE][QR_SIZE], int cx, int cy) {
  for (int dy = -2; dy <= 2; ++dy) {
    for (int dx = -2; dx <= 2; ++dx) {
      const int dist = max(abs(dx), abs(dy));
      setFunctionModule(mod, isFunc, cx + dx, cy + dy, dist != 1);
    }
  }
}

void drawFormatBits(uint8_t mod[QR_SIZE][QR_SIZE], uint8_t isFunc[QR_SIZE][QR_SIZE], int mask) {
  // Error correction L = 01
  const int data = (1 << 3) | mask;
  int rem        = data;
  for (int i = 0; i < 10; ++i) {
    rem = (rem << 1) ^ (((rem >> 9) & 1) * 0x537);
  }
  const int bits = ((data << 10) | rem) ^ 0x5412;

  for (int i = 0; i <= 5; ++i) setFunctionModule(mod, isFunc, 8, i, ((bits >> i) & 1) != 0);
  setFunctionModule(mod, isFunc, 8, 7, ((bits >> 6) & 1) != 0);
  setFunctionModule(mod, isFunc, 8, 8, ((bits >> 7) & 1) != 0);
  setFunctionModule(mod, isFunc, 7, 8, ((bits >> 8) & 1) != 0);
  for (int i = 9; i < 15; ++i) setFunctionModule(mod, isFunc, 14 - i, 8, ((bits >> i) & 1) != 0);

  for (int i = 0; i < 8; ++i) setFunctionModule(mod, isFunc, QR_SIZE - 1 - i, 8, ((bits >> i) & 1) != 0);
  for (int i = 8; i < 15; ++i) setFunctionModule(mod, isFunc, 8, QR_SIZE - 15 + i, ((bits >> i) & 1) != 0);
  setFunctionModule(mod, isFunc, 8, QR_SIZE - 8, true);  // Dark module
}

bool maskBit(int mask, int x, int y) {
  switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return ((x / 3) + (y / 2)) % 2 == 0;
    case 5: return ((x * y) % 2 + (x * y) % 3) == 0;
    case 6: return (((x * y) % 2 + (x * y) % 3) % 2) == 0;
    case 7: return (((x + y) % 2 + (x * y) % 3) % 2) == 0;
    default: return false;
  }
}

int evaluatePenalty(const uint8_t m[QR_SIZE][QR_SIZE]) {
  int penalty = 0;
  // Rule 1: runs of 5+ same-color modules
  for (int y = 0; y < QR_SIZE; ++y) {
    int run = 1;
    for (int x = 1; x < QR_SIZE; ++x) {
      if (m[y][x] == m[y][x - 1]) {
        if (++run == 5) penalty += 3;
        else if (run > 5) penalty += 1;
      } else {
        run = 1;
      }
    }
  }
  for (int x = 0; x < QR_SIZE; ++x) {
    int run = 1;
    for (int y = 1; y < QR_SIZE; ++y) {
      if (m[y][x] == m[y - 1][x]) {
        if (++run == 5) penalty += 3;
        else if (run > 5) penalty += 1;
      } else {
        run = 1;
      }
    }
  }
  // Rule 2: 2x2 blocks
  for (int y = 0; y < QR_SIZE - 1; ++y) {
    for (int x = 0; x < QR_SIZE - 1; ++x) {
      uint8_t c = m[y][x];
      if (c == m[y][x + 1] && c == m[y + 1][x] && c == m[y + 1][x + 1]) {
        penalty += 3;
      }
    }
  }
  return penalty;
}
}  // namespace

String generateQrSvg(const String &payload) {
  if (payload.length() > 106) {
    return F("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 10 10\"></svg>");
  }

  // 1. Encode Byte-mode payload into 108 data codewords (static buffers keep stack tiny)
  static uint8_t cw[TOTAL_CW];
  memset(cw, 0, sizeof(cw));
  int bitPos    = 0;
  auto pushBits        = [&](uint32_t val, int len) {
    for (int i = len - 1; i >= 0; --i) {
      if ((val >> i) & 1U) {
        cw[bitPos >> 3] |= static_cast<uint8_t>(1U << (7 - (bitPos & 7)));
      }
      ++bitPos;
    }
  };

  pushBits(0b0100, 4);
  pushBits(static_cast<uint32_t>(payload.length()), 8);
  for (size_t i = 0; i < payload.length(); ++i) {
    pushBits(static_cast<uint8_t>(payload[i]), 8);
  }
  // Terminator (up to 4 bits)
  const int remBits = DATA_CW_COUNT * 8 - bitPos;
  pushBits(0, remBits < 4 ? remBits : 4);
  if ((bitPos & 7) != 0) {
    bitPos = (bitPos + 7) & ~7;
  }
  // Pad bytes 0xEC, 0x11
  bool alt = false;
  while (bitPos < DATA_CW_COUNT * 8) {
    pushBits(alt ? 0x11 : 0xEC, 8);
    alt = !alt;
  }

  // 2. Append 26 Reed-Solomon ECC codewords
  computeReedSolomon(cw, cw + DATA_CW_COUNT);

  // 3. Build function patterns
  static uint8_t baseMod[QR_SIZE][QR_SIZE];
  static uint8_t isFunc[QR_SIZE][QR_SIZE];
  memset(baseMod, 0, sizeof(baseMod));
  memset(isFunc, 0, sizeof(isFunc));

  for (int i = 0; i < QR_SIZE; ++i) {
    setFunctionModule(baseMod, isFunc, 6, i, i % 2 == 0);
    setFunctionModule(baseMod, isFunc, i, 6, i % 2 == 0);
  }
  drawFinder(baseMod, isFunc, 3, 3);
  drawFinder(baseMod, isFunc, QR_SIZE - 4, 3);
  drawFinder(baseMod, isFunc, 3, QR_SIZE - 4);
  drawAlignment(baseMod, isFunc, 30, 30);
  drawFormatBits(baseMod, isFunc, 0);

  // 4. Place data + ECC bits in standard zigzag order
  int idx = 0;
  for (int right = QR_SIZE - 1; right >= 1; right -= 2) {
    if (right == 6) right = 5;
    for (int vert = 0; vert < QR_SIZE; ++vert) {
      for (int j = 0; j < 2; ++j) {
        const int x      = right - j;
        const bool upward = ((right + 1) & 2) == 0;
        const int y      = upward ? (QR_SIZE - 1 - vert) : vert;
        if (!isFunc[y][x] && idx < TOTAL_CW * 8) {
          const bool dark = ((cw[idx >> 3] >> (7 - (idx & 7))) & 1) != 0;
          baseMod[y][x]   = dark ? 1 : 0;
          ++idx;
        }
      }
    }
  }

  // 5. Evaluate masks 0..7 and pick lowest penalty
  static uint8_t bestMod[QR_SIZE][QR_SIZE];
  static uint8_t cand[QR_SIZE][QR_SIZE];
  static uint8_t dummyFunc[QR_SIZE][QR_SIZE];
  int bestPenalty = 0x7FFFFFFF;
  for (int mask = 0; mask < 8; ++mask) {
    memset(dummyFunc, 0, sizeof(dummyFunc));
    memcpy(cand, baseMod, sizeof(cand));
    drawFormatBits(cand, dummyFunc, mask);
    for (int y = 0; y < QR_SIZE; ++y) {
      for (int x = 0; x < QR_SIZE; ++x) {
        if (!isFunc[y][x] && maskBit(mask, x, y)) {
          cand[y][x] ^= 1;
        }
      }
    }
    const int p = evaluatePenalty(cand);
    if (p < bestPenalty) {
      bestPenalty = p;
      memcpy(bestMod, cand, sizeof(bestMod));
    }
  }

  // 6. Render compact SVG path merging horizontal runs (4-module quiet zone -> viewBox 0..45)
  String svg;
  svg.reserve(3600);
  svg += F("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 45 45\" shape-rendering=\"crispEdges\">");
  svg += F("<rect width=\"45\" height=\"45\" fill=\"#ffffff\"/><path d=\"");
  for (int y = 0; y < QR_SIZE; ++y) {
    int x = 0;
    while (x < QR_SIZE) {
      if (!bestMod[y][x]) {
        ++x;
        continue;
      }
      const int xStart = x;
      while (x < QR_SIZE && bestMod[y][x]) {
        ++x;
      }
      const int runLen = x - xStart;
      svg += 'M';
      svg += String(xStart + 4);
      svg += ',';
      svg += String(y + 4);
      svg += 'h';
      svg += String(runLen);
      svg += F("v1h-");
      svg += String(runLen);
      svg += 'z';
    }
  }
  svg += F("\" fill=\"#000000\"/></svg>");
  return svg;
}
