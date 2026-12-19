/* Self-contained ISO/IEC 18004 QR Code SVG generator (Byte mode, ECC Level L)
 * Supports Versions 5-L (<=106 B), 7-L (<=154 B), and 9-L (<=230 B).
 * Zero external dependencies.
 */
(function (root) {
  'use strict';

  const VERSIONS = [
    { ver: 5, size: 37, dataPerBlock: 108, eccPerBlock: 26, blocks: 1, maxBytes: 106, remBits: 7, align: [6, 30] },
    { ver: 7, size: 45, dataPerBlock: 78,  eccPerBlock: 20, blocks: 2, maxBytes: 154, remBits: 0, align: [6, 22, 38] },
    { ver: 9, size: 53, dataPerBlock: 116, eccPerBlock: 30, blocks: 2, maxBytes: 230, remBits: 0, align: [6, 26, 46] }
  ];

  function gfMul(x, y) {
    let r = 0;
    for (let i = 0; i < 8; i++) {
      if (y & 1) r ^= x;
      const hi = (x & 0x80) !== 0;
      x = (x << 1) & 0xFF;
      if (hi) x ^= 0x1D;
      y >>= 1;
    }
    return r;
  }

  function rsGenerator(degree) {
    const gen = new Uint8Array(degree);
    gen[degree - 1] = 1;
    let rootVal = 1;
    for (let i = 0; i < degree; i++) {
      for (let j = 0; j < degree; j++) {
        gen[j] = gfMul(gen[j], rootVal);
        if (j + 1 < degree) gen[j] ^= gen[j + 1];
      }
      rootVal = gfMul(rootVal, 0x02);
    }
    return gen;
  }

  function rsRemainder(data, eccLen) {
    const gen = rsGenerator(eccLen);
    const ecc = new Uint8Array(eccLen);
    for (let i = 0; i < data.length; i++) {
      const factor = data[i] ^ ecc[0];
      ecc.copyWithin(0, 1);
      ecc[eccLen - 1] = 0;
      for (let j = 0; j < eccLen; j++) {
        ecc[j] ^= gfMul(gen[j], factor);
      }
    }
    return ecc;
  }

  function formatBits(mask) {
    // ECC Level L = 0b01
    const data = (0b01 << 3) | (mask & 7);
    let rem = data << 10;
    for (let i = 14; i >= 10; i--) {
      if ((rem >>> i) & 1) rem ^= 0x537 << (i - 10);
    }
    return ((data << 10) | rem) ^ 0x5412;
  }

  function versionBits(ver) {
    let rem = ver << 12;
    for (let i = 17; i >= 12; i--) {
      if ((rem >>> i) & 1) rem ^= 0x1F25 << (i - 12);
    }
    return (ver << 12) | rem;
  }

  function utf8Bytes(str) {
    if (typeof TextEncoder !== 'undefined') {
      return new TextEncoder().encode(str);
    }
    const out = [];
    for (let i = 0; i < str.length; i++) {
      let c = str.charCodeAt(i);
      if (c < 0x80) out.push(c);
      else if (c < 0x800) {
        out.push(0xC0 | (c >> 6), 0x80 | (c & 0x3F));
      } else {
        out.push(0xE0 | (c >> 12), 0x80 | ((c >> 6) & 0x3F), 0x80 | (c & 0x3F));
      }
    }
    return new Uint8Array(out);
  }

  function encodeCodewords(bytes, spec) {
    const totalData = spec.dataPerBlock * spec.blocks;
    const bits = [];
    const pushBits = (val, len) => {
      for (let i = len - 1; i >= 0; i--) bits.push((val >>> i) & 1);
    };

    // Byte mode indicator (0100) + 8-bit length (valid for versions 1..9)
    pushBits(0b0100, 4);
    pushBits(bytes.length, 8);
    for (let i = 0; i < bytes.length; i++) pushBits(bytes[i], 8);

    const maxBits = totalData * 8;
    const term = Math.min(4, maxBits - bits.length);
    for (let i = 0; i < term; i++) bits.push(0);
    while (bits.length % 8 !== 0) bits.push(0);

    const data = new Uint8Array(totalData);
    for (let i = 0; i < bits.length / 8; i++) {
      let b = 0;
      for (let k = 0; k < 8; k++) b = (b << 1) | bits[i * 8 + k];
      data[i] = b;
    }
    const pads = [0xEC, 0x11];
    let p = 0;
    for (let i = bits.length / 8; i < totalData; i++) {
      data[i] = pads[p++ & 1];
    }

    const dataBlocks = [];
    const eccBlocks = [];
    for (let b = 0; b < spec.blocks; b++) {
      const slice = data.subarray(b * spec.dataPerBlock, (b + 1) * spec.dataPerBlock);
      dataBlocks.push(slice);
      eccBlocks.push(rsRemainder(slice, spec.eccPerBlock));
    }

    const out = new Uint8Array(totalData + spec.eccPerBlock * spec.blocks);
    let idx = 0;
    for (let i = 0; i < spec.dataPerBlock; i++) {
      for (let b = 0; b < spec.blocks; b++) out[idx++] = dataBlocks[b][i];
    }
    for (let i = 0; i < spec.eccPerBlock; i++) {
      for (let b = 0; b < spec.blocks; b++) out[idx++] = eccBlocks[b][i];
    }
    return out;
  }

  function makeMatrix(spec) {
    const n = spec.size;
    const mod = Array.from({ length: n }, () => new Uint8Array(n));
    const func = Array.from({ length: n }, () => new Uint8Array(n));

    const setF = (x, y, dark) => {
      if (x < 0 || x >= n || y < 0 || y >= n) return;
      mod[y][x] = dark ? 1 : 0;
      func[y][x] = 1;
    };

    const drawFinder = (cx, cy) => {
      for (let dy = -4; dy <= 4; dy++) {
        for (let dx = -4; dx <= 4; dx++) {
          const dist = Math.max(Math.abs(dx), Math.abs(dy));
          setF(cx + dx, cy + dy, dist !== 2 && dist !== 4);
        }
      }
    };

    drawFinder(3, 3);
    drawFinder(n - 4, 3);
    drawFinder(3, n - 4);

    // Timing patterns
    for (let i = 8; i <= n - 9; i++) {
      setF(i, 6, (i & 1) === 0);
      setF(6, i, (i & 1) === 0);
    }

    // Alignment patterns
    for (let yi = 0; yi < spec.align.length; yi++) {
      for (let xi = 0; xi < spec.align.length; xi++) {
        const cx = spec.align[xi];
        const cy = spec.align[yi];
        const inTL = (xi === 0 && yi === 0);
        const inTR = (xi === spec.align.length - 1 && yi === 0);
        const inBL = (xi === 0 && yi === spec.align.length - 1);
        if (inTL || inTR || inBL) continue;
        for (let dy = -2; dy <= 2; dy++) {
          for (let dx = -2; dx <= 2; dx++) {
            const dist = Math.max(Math.abs(dx), Math.abs(dy));
            setF(cx + dx, cy + dy, dist !== 1);
          }
        }
      }
    }

    // Reserve format info cells
    for (let i = 0; i <= 8; i++) {
      if (i !== 6) {
        setF(8, i, false);
        setF(i, 8, false);
      }
    }
    for (let i = 0; i < 8; i++) {
      setF(n - 1 - i, 8, false);
      setF(8, n - 1 - i, false);
    }
    setF(8, n - 8, true); // Dark module

    // Version info for Version >= 7
    if (spec.ver >= 7) {
      const vb = versionBits(spec.ver);
      for (let i = 0; i < 18; i++) {
        const bit = ((vb >>> i) & 1) === 1;
        const a = Math.floor(i / 3);
        const b = (i % 3) + (n - 11);
        setF(b, a, bit);
        setF(a, b, bit);
      }
    }

    return { mod, func };
  }

  function applyFormat(mod, n, mask) {
    const fb = formatBits(mask);
    // Around top-left finder (ISO/IEC 18004: bit 0 at (8,0) .. bit 14 at (0,8))
    for (let i = 0; i <= 5; i++) mod[i][8] = (fb >>> i) & 1;
    mod[7][8] = (fb >>> 6) & 1;
    mod[8][8] = (fb >>> 7) & 1;
    mod[8][7] = (fb >>> 8) & 1;
    for (let i = 9; i < 15; i++) mod[8][14 - i] = (fb >>> i) & 1;

    // Top-right horizontal & bottom-left vertical
    for (let i = 0; i < 8; i++) mod[8][n - 1 - i] = (fb >>> i) & 1;
    for (let i = 8; i < 15; i++) mod[n - 15 + i][8] = (fb >>> i) & 1;
    mod[n - 8][8] = 1;
  }

  function maskBit(mask, x, y) {
    switch (mask) {
      case 0: return ((x + y) & 1) === 0;
      case 1: return (y & 1) === 0;
      case 2: return (x % 3) === 0;
      case 3: return ((x + y) % 3) === 0;
      case 4: return (((y >> 1) + Math.floor(x / 3)) & 1) === 0;
      case 5: return (((x * y) & 1) + ((x * y) % 3)) === 0;
      case 6: return ((((x * y) & 1) + ((x * y) % 3)) & 1) === 0;
      case 7: return ((((x + y) & 1) + ((x * y) % 3)) & 1) === 0;
      default: return false;
    }
  }

  function penaltyScore(mod, n) {
    let score = 0;
    // Runs in rows and columns
    for (let dir = 0; dir < 2; dir++) {
      for (let i = 0; i < n; i++) {
        let runColor = -1;
        let runLen = 0;
        for (let j = 0; j < n; j++) {
          const c = dir === 0 ? mod[i][j] : mod[j][i];
          if (c === runColor) {
            runLen++;
            if (runLen === 5) score += 3;
            else if (runLen > 5) score += 1;
          } else {
            runColor = c;
            runLen = 1;
          }
        }
      }
    }
    // 2x2 blocks
    for (let y = 0; y < n - 1; y++) {
      for (let x = 0; x < n - 1; x++) {
        const c = mod[y][x];
        if (c === mod[y][x + 1] && c === mod[y + 1][x] && c === mod[y + 1][x + 1]) {
          score += 3;
        }
      }
    }
    // Balance
    let dark = 0;
    for (let y = 0; y < n; y++) {
      for (let x = 0; x < n; x++) dark += mod[y][x];
    }
    const pct = (dark * 100) / (n * n);
    score += Math.floor(Math.abs(pct - 50) / 5) * 10;
    return score;
  }

  function placeData(mod, func, n, codewords) {
    let bitIdx = 0;
    const totalBits = codewords.length * 8;
    let upward = true;
    for (let right = n - 1; right >= 1; right -= 2) {
      if (right === 6) right = 5;
      for (let step = 0; step < n; step++) {
        const y = upward ? (n - 1 - step) : step;
        for (let k = 0; k < 2; k++) {
          const x = right - k;
          if (func[y][x]) continue;
          let bit = 0;
          if (bitIdx < totalBits) {
            bit = (codewords[bitIdx >> 3] >>> (7 - (bitIdx & 7))) & 1;
            bitIdx++;
          }
          mod[y][x] = bit;
        }
      }
      upward = !upward;
    }
  }

  function generateQrSvg(payload) {
    const bytes = utf8Bytes(String(payload || ''));
    const spec = VERSIONS.find((v) => bytes.length <= v.maxBytes);
    if (!spec) {
      throw new Error('Payload too long for QR generator (' + bytes.length + ' bytes)');
    }

    const codewords = encodeCodewords(bytes, spec);
    const { mod: baseMod, func } = makeMatrix(spec);
    placeData(baseMod, func, spec.size, codewords);

    let bestMask = 0;
    let bestScore = Infinity;
    let bestMod = null;

    for (let mask = 0; mask < 8; mask++) {
      const m = baseMod.map((row) => new Uint8Array(row));
      for (let y = 0; y < spec.size; y++) {
        for (let x = 0; x < spec.size; x++) {
          if (!func[y][x] && maskBit(mask, x, y)) {
            m[y][x] ^= 1;
          }
        }
      }
      applyFormat(m, spec.size, mask);
      const sc = penaltyScore(m, spec.size);
      if (sc < bestScore) {
        bestScore = sc;
        bestMask = mask;
        bestMod = m;
      }
    }

    const quiet = 4;
    const total = spec.size + quiet * 2;
    let path = '';
    for (let y = 0; y < spec.size; y++) {
      for (let x = 0; x < spec.size; x++) {
        if (bestMod[y][x]) {
          path += 'M' + (x + quiet) + ',' + (y + quiet) + 'h1v1h-1z';
        }
      }
    }

    return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ' + total + ' ' + total +
      '" shape-rendering="crispEdges"><rect width="100%" height="100%" fill="#fff"/>' +
      '<path d="' + path + '" fill="#000"/></svg>';
  }

  root.generateQrSvg = generateQrSvg;
  if (typeof module !== 'undefined' && module.exports) {
    module.exports = { generateQrSvg };
  }
})(typeof window !== 'undefined' ? window : globalThis);
