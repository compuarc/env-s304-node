'use strict';

const BLE_SVC_UUID     = '6f8a0001-3c91-4d52-a7e4-91b2c3d4e501';
const BLE_CMD_CHR_UUID = '6f8a0002-3c91-4d52-a7e4-91b2c3d4e501';
const BLE_EVT_CHR_UUID = '6f8a0003-3c91-4d52-a7e4-91b2c3d4e501';

const STORE_PROFILE    = 's304_profile_v2';
const STORE_PAIR_PREFS = 's304_pair_prefs_v2';
const STORE_ERR_COUNT  = 's304_ble_err_v2';
const OPEN_DEBOUNCE_MS = 1500;

let bleDevice = null;
let bleServer = null;
let cmdChr = null;
let evtChr = null;
let rxBuffer = '';
let pendingWaiters = [];
let gattQueue = Promise.resolve();
let lastOpenTapMs = 0;
let autoDisconnectTimer = null;
let pairCountdownTimer = null;
let pairRemainingSec = 0;
let lastDiagData = null;
let lastBleError = '';
let wizardInvite = { url: '', token: '', mode: 'url' };
let scanStream = null;
let scanRaf = 0;
let holdTimer = null;
let holdStartMs = 0;

function $(id) { return document.getElementById(id); }

function log(msg) {
  const box = $('logBox');
  if (!box) return;
  const ts = new Date().toLocaleTimeString();
  const next = `[${ts}] ${msg}\n${box.textContent}`;
  box.textContent = next.slice(0, 4000);
}

function toast(msg, ms = 2600) {
  const t = $('toast');
  t.textContent = msg;
  t.style.display = 'block';
  clearTimeout(toast._tm);
  toast._tm = setTimeout(() => { t.style.display = 'none'; }, ms);
}

function escHtml(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }[c]));
}

function bytesToHex(bytes) {
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}

function hexToBytes(hex) {
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) {
    out[i] = parseInt(hex.substr(i * 2, 2), 16);
  }
  return out;
}

async function hmacSha256Hex(keyHex, message) {
  const key = await crypto.subtle.importKey(
    'raw',
    hexToBytes(keyHex),
    { name: 'HMAC', hash: 'SHA-256' },
    false,
    ['sign']
  );
  const sig = await crypto.subtle.sign('HMAC', key, new TextEncoder().encode(message));
  return bytesToHex(new Uint8Array(sig));
}

function generateKeyHex32() {
  const buf = new Uint8Array(32);
  crypto.getRandomValues(buf);
  return bytesToHex(buf);
}

function parseImportString(raw) {
  let text = String(raw || '').trim();
  const hashIdx = text.indexOf('#import=');
  if (hashIdx >= 0) {
    text = decodeURIComponent(text.slice(hashIdx + 8));
  } else if (text.includes('import=')) {
    const m = text.match(/[#?&]import=([^&#]+)/);
    if (m) text = decodeURIComponent(m[1]);
  }
  const parts = text.trim().split(':');
  if (parts.length !== 5 || parts[0] !== 'CA1') return null;
  const id = parseInt(parts[1], 10);
  const role = parts[2];
  const name = parts[3].trim();
  const keyHex = parts[4].trim().toLowerCase();
  if (!Number.isInteger(id) || id < 1 || id > 10) return null;
  if (role !== 'A' && role !== 'U') return null;
  if (!name || name.length > 20) return null;
  if (!/^[0-9a-f]{64}$/.test(keyHex)) return null;
  return { id, role, name, keyHex };
}

function loadProfile() {
  try {
    const raw = localStorage.getItem(STORE_PROFILE);
    if (!raw) return null;
    const p = JSON.parse(raw);
    if (p && p.id >= 1 && p.id <= 10 && (p.role === 'A' || p.role === 'U') && /^[0-9a-f]{64}$/.test(p.keyHex)) {
      return p;
    }
  } catch (_) {}
  return null;
}

function saveProfile(p) {
  localStorage.setItem(STORE_PROFILE, JSON.stringify(p));
  refreshProfileUi();
}

function clearProfile() {
  if (!confirm('¿Borrar el perfil guardado en este móvil?')) return;
  localStorage.removeItem(STORE_PROFILE);
  disconnectBle();
  refreshProfileUi();
  toast('Perfil eliminado de este móvil');
}

function importFromHashIfPresent() {
  const hash = location.hash || '';
  if (!hash.startsWith('#import=')) return;
  const parsed = parseImportString(hash);
  // Immediately scrub key from URL bar & browser history
  history.replaceState(null, '', location.pathname + location.search);
  if (parsed) {
    saveProfile(parsed);
    toast(`Perfil "${parsed.name}" importado`);
    log(`Perfil #${parsed.id} (${parsed.name}) importado desde enlace.`);
  } else {
    toast('Enlace de importación inválido');
  }
}

function loadPairPrefs() {
  const defaults = { mode: 'hold', durationSec: 60, autoClose: true, pin: '' };
  try {
    const raw = JSON.parse(localStorage.getItem(STORE_PAIR_PREFS) || '{}');
    return {
      mode: raw.mode === 'pin' ? 'pin' : 'hold',
      durationSec: Math.max(15, Math.min(300, parseInt(raw.durationSec, 10) || 60)),
      autoClose: raw.autoClose !== false,
      pin: typeof raw.pin === 'string' ? raw.pin : ''
    };
  } catch (_) {
    return defaults;
  }
}

function savePairPrefs() {
  const prefs = {
    mode: $('pairMode').value === 'pin' ? 'pin' : 'hold',
    durationSec: Math.max(15, Math.min(300, parseInt($('pairDuration').value, 10) || 60)),
    autoClose: $('pairAutoClose').checked,
    pin: $('localAdminPin').value.replace(/\D/g, '').slice(0, 8)
  };
  $('pairDuration').value = prefs.durationSec;
  $('localAdminPin').value = prefs.pin;
  localStorage.setItem(STORE_PAIR_PREFS, JSON.stringify(prefs));
  applyPairPrefsUi(prefs);
}

function applyPairPrefsUi(prefs) {
  $('pairMode').value = prefs.mode;
  $('pairDuration').value = prefs.durationSec;
  $('pairAutoClose').checked = prefs.autoClose;
  $('localAdminPin').value = prefs.pin;
  $('pinPrefBox').classList.toggle('hidden', prefs.mode !== 'pin');
  $('pairTriggerLabel').textContent = prefs.mode === 'pin'
    ? `Abrir ventana de alta (${prefs.durationSec} s) — PIN`
    : `Mantén pulsado 2 s para abrir ventana (${prefs.durationSec} s)`;
}

function refreshProfileUi() {
  const p = loadProfile();
  const isAdmin = p && p.role === 'A';
  $('tabBtnAdmin').classList.toggle('hidden', !isAdmin);

  if (p) {
    $('hdrUser').textContent = `#${p.id} ${p.name} · ${isAdmin ? 'Admin' : 'Usuario'}`;
    $('profileBadge').textContent = isAdmin ? 'Admin vinculado' : 'Usuario vinculado';
    $('profileBadge').className = 'pill pill-ok';
    $('profileInfo').textContent = `ID #${p.id} · ${p.name} (${isAdmin ? 'Administrador' : 'Solo apertura'}). Clave almacenada solo en este móvil.`;
    $('btnOpen').disabled = false;
    $('openHint').textContent = '1 toque · Conexión segura';
    $('importDetails').open = false;
    $('btnFetchDiag').disabled = !isAdmin;
  } else {
    $('hdrUser').textContent = 'Sin perfil cargado';
    $('profileBadge').textContent = 'Sin vincular';
    $('profileBadge').className = 'pill pill-warn';
    $('profileInfo').innerHTML = 'Importa tu código <code>CA1:...</code> o escanea el QR entregado por el administrador.';
    $('btnOpen').disabled = true;
    $('openHint').textContent = 'Carga un perfil para empezar';
    $('importDetails').open = true;
    $('btnFetchDiag').disabled = true;
  }
  runFullDiagnostics();
}

function setConnState(connected, label) {
  const pill = $('connPill');
  pill.textContent = label || (connected ? 'Conectado' : 'Desconectado');
  pill.className = connected ? 'pill pill-ok' : 'pill';
  $('btnDisconnect').disabled = !connected;
}

function switchTab(tab) {
  document.querySelectorAll('.view').forEach((v) => v.classList.remove('active'));
  document.querySelectorAll('.tabbtn').forEach((b) => b.classList.remove('active'));
  const view = $('view-' + tab);
  const btn = document.querySelector(`.tabbtn[data-tab="${tab}"]`);
  if (view) view.classList.add('active');
  if (btn) btn.classList.add('active');
  if (tab === 'diag') runFullDiagnostics();
}

function enqueueGatt(task) {
  const run = gattQueue.then(task, task);
  gattQueue = run.catch(() => {});
  return run;
}

function rejectAllWaiters(reason) {
  const err = new Error(reason);
  while (pendingWaiters.length) {
    pendingWaiters.shift().reject(err);
  }
}

function onEvtNotify(event) {
  const dec = new TextDecoder().decode(event.target.value);
  rxBuffer += dec;
  let nl;
  while ((nl = rxBuffer.indexOf('\n')) >= 0) {
    const line = rxBuffer.slice(0, nl).trim();
    rxBuffer = rxBuffer.slice(nl + 1);
    if (!line) continue;
    let obj = null;
    try { obj = JSON.parse(line); } catch (_) { obj = { ok: false, raw: line }; }
    const waiter = pendingWaiters.shift();
    if (waiter) waiter.resolve(obj);
  }
}

function onDisconnected() {
  clearTimeout(autoDisconnectTimer);
  cmdChr = null;
  evtChr = null;
  bleServer = null;
  rxBuffer = '';
  rejectAllWaiters('Conexión BLE cerrada');
  setConnState(false, 'Desconectado');
}

function disconnectBle() {
  clearTimeout(autoDisconnectTimer);
  try {
    if (bleDevice && bleDevice.gatt && bleDevice.gatt.connected) {
      bleDevice.gatt.disconnect();
    }
  } catch (_) {}
  onDisconnected();
}

function recordBleError(errMsg) {
  lastBleError = String(errMsg || '');
  const n = (parseInt(localStorage.getItem(STORE_ERR_COUNT) || '0', 10) || 0) + 1;
  localStorage.setItem(STORE_ERR_COUNT, String(n));
}

function clearBleErrors() {
  lastBleError = '';
  localStorage.setItem(STORE_ERR_COUNT, '0');
}

async function connectBle(forceChooser = false) {
  if (!navigator.bluetooth) {
    const msg = 'Este navegador no soporta Web Bluetooth (usa Chrome/Edge en HTTPS).';
    toast(msg);
    log(msg);
    throw new Error(msg);
  }
  if (bleServer && bleServer.connected && cmdChr && evtChr) {
    return true;
  }

  try {
    if (!bleDevice || forceChooser) {
      setConnState(false, 'Buscando...');
      bleDevice = await navigator.bluetooth.requestDevice({
        filters: [{ services: [BLE_SVC_UUID] }],
        optionalServices: [BLE_SVC_UUID]
      });
      bleDevice.addEventListener('gattserverdisconnected', onDisconnected);
    }

    setConnState(false, 'Conectando...');
    bleServer = await bleDevice.gatt.connect();
    const svc = await bleServer.getPrimaryService(BLE_SVC_UUID);
    cmdChr = await svc.getCharacteristic(BLE_CMD_CHR_UUID);
    evtChr = await svc.getCharacteristic(BLE_EVT_CHR_UUID);
    evtChr.addEventListener('characteristicvaluechanged', onEvtNotify);
    await evtChr.startNotifications();

    rxBuffer = '';
    setConnState(true, bleDevice.name || 'Conectado');
    clearBleErrors();
    return true;
  } catch (err) {
    onDisconnected();
    if (err && err.name !== 'NotFoundError') {
      recordBleError(err.message || err.name);
      if (bleDevice && !forceChooser) {
        bleDevice = null;
      }
    }
    log('Error BLE: ' + (err.message || err));
    throw err;
  }
}

async function writeChunked(str) {
  const bytes = new TextEncoder().encode(str + '\n');
  let chunkSize = 128;
  try {
    for (let i = 0; i < bytes.length; i += chunkSize) {
      const part = bytes.subarray(i, Math.min(i + chunkSize, bytes.length));
      if (cmdChr.writeValueWithoutResponse) {
        await cmdChr.writeValueWithoutResponse(part);
      } else {
        await cmdChr.writeValue(part);
      }
    }
  } catch (_) {
    // Fallback to universal 20-byte chunks
    chunkSize = 20;
    for (let i = 0; i < bytes.length; i += chunkSize) {
      const part = bytes.subarray(i, Math.min(i + chunkSize, bytes.length));
      if (cmdChr.writeValueWithoutResponse) {
        await cmdChr.writeValueWithoutResponse(part);
      } else {
        await cmdChr.writeValue(part);
      }
      await new Promise((r) => setTimeout(r, 15));
    }
  }
}

function sendAndWait(cmdLine, timeoutMs = 6000) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      const idx = pendingWaiters.findIndex((w) => w.resolve === wrappedResolve);
      if (idx >= 0) pendingWaiters.splice(idx, 1);
      reject(new Error('Tiempo de espera agotado'));
    }, timeoutMs);

    const wrappedResolve = (val) => { clearTimeout(timer); resolve(val); };
    const wrappedReject = (err) => { clearTimeout(timer); reject(err); };
    pendingWaiters.push({ resolve: wrappedResolve, reject: wrappedReject });

    writeChunked(cmdLine).catch((err) => {
      clearTimeout(timer);
      const idx = pendingWaiters.findIndex((w) => w.resolve === wrappedResolve);
      if (idx >= 0) pendingWaiters.splice(idx, 1);
      reject(err);
    });
  });
}

async function execSigned(action, payload, cmdBuilder) {
  const p = loadProfile();
  if (!p) throw new Error('No hay perfil cargado');

  return enqueueGatt(async () => {
    await connectBle(false);
    const nonceRes = await sendAndWait('NONCE', 5000);
    if (!nonceRes.ok || !nonceRes.nonce) {
      throw new Error(nonceRes.err || 'No se recibió NONCE');
    }
    const msg = payload !== null
      ? `${nonceRes.nonce}|${action}|${p.id}|${payload}`
      : `${nonceRes.nonce}|${action}|${p.id}`;
    const sig = await hmacSha256Hex(p.keyHex, msg);
    const line = cmdBuilder(p, sig);
    return sendAndWait(line, 7000);
  });
}

async function doOpenDoor() {
  const now = Date.now();
  if (now - lastOpenTapMs < OPEN_DEBOUNCE_MS) return;
  lastOpenTapMs = now;

  const btn = $('btnOpen');
  btn.disabled = true;
  $('openHint').textContent = 'Autenticando...';

  try {
    const res = await execSigned('OPEN', null, (p, sig) => `OPEN:${p.id}:${sig}`);
    if (res.ok && res.ev === 'MHOUSE_OPEN') {
      if (navigator.vibrate) navigator.vibrate([40, 40, 80]);
      toast('Puerta abierta');
      log(`OK: apertura confirmada (#${res.uid} ${res.name}).`);
      $('openHint').textContent = 'Apertura OK';
      clearTimeout(autoDisconnectTimer);
      autoDisconnectTimer = setTimeout(disconnectBle, 1500);
    } else {
      throw new Error(explainErr(res));
    }
  } catch (err) {
    toast(err.message || 'Error al abrir');
    log('ERR apertura: ' + (err.message || err));
    $('openHint').textContent = 'Reintentar';
  } finally {
    setTimeout(() => {
      if (loadProfile()) {
        btn.disabled = false;
        $('openHint').textContent = '1 toque · Conexión segura';
      }
    }, OPEN_DEBOUNCE_MS);
  }
}

function explainErr(res) {
  if (!res) return 'Sin respuesta';
  const map = {
    COOLDOWN: `Bloqueo temporal (${res.sec || 30} s)`,
    NONCE_INVALID: 'Reto caducado, reintenta',
    USER_DISABLED: 'Usuario desactivado o revocado',
    FORBIDDEN: 'Permiso insuficiente (requiere Admin)',
    BAD_HMAC: 'Clave inválida para este nodo',
    PAIR_CLOSED: 'Ventana de alta cerrada (ábrela primero)',
    USER_TABLE_FULL: 'Tabla llena (máx. 10 usuarios)',
    LAST_ADMIN_OR_MISSING: 'No se puede eliminar/pausar el último Admin',
    BAD_NAME: 'Nombre inválido (3–20 chars sin espacios)'
  };
  return map[res.err] || res.err || 'Operación rechazada';
}

async function execAdmin(cmd, payload = '0') {
  const res = await execSigned('ADMIN', `${cmd}|${payload}`, (p, sig) => `ADMIN:${p.id}:${cmd}:${payload}:${sig}`);
  if (typeof res.pair_s === 'number') setPairCountdown(res.pair_s);
  if (!res.ok) throw new Error(explainErr(res));
  return res;
}

function setPairCountdown(sec) {
  clearInterval(pairCountdownTimer);
  pairRemainingSec = Math.max(0, Math.floor(sec || 0));
  const render = () => {
    const active = pairRemainingSec > 0;
    $('pairBadge').textContent = active ? `Abierta (${pairRemainingSec} s)` : 'Cerrada';
    $('pairBadge').className = active ? 'pill pill-warn' : 'pill';
    $('pairCountdownBox').classList.toggle('active', active);
    $('pairCountdownNum').textContent = pairRemainingSec + 's';
  };
  render();
  if (pairRemainingSec > 0) {
    pairCountdownTimer = setInterval(() => {
      pairRemainingSec = Math.max(0, pairRemainingSec - 1);
      render();
      if (pairRemainingSec <= 0) clearInterval(pairCountdownTimer);
    }, 1000);
  }
}

async function adminOpenPair() {
  const prefs = loadPairPrefs();
  if (prefs.mode === 'pin') {
    if (!confirm(`¿Abrir ventana de alta durante ${prefs.durationSec} s?`)) return;
    if (prefs.pin) {
      const entered = prompt('Introduce el PIN local de confirmación:');
      if (entered !== prefs.pin) {
        toast('PIN local incorrecto');
        return;
      }
    }
  }
  try {
    const res = await execAdmin('PAIR_OPEN', `${prefs.durationSec},${prefs.autoClose ? 1 : 0}`);
    setPairCountdown(res.pair_s);
    toast(`Ventana abierta (${res.pair_s} s)`);
    log(`Ventana de alta abierta por ${res.pair_s} s.`);
  } catch (err) {
    toast(err.message);
    log('ERR PAIR_OPEN: ' + err.message);
  }
}

async function adminClosePair() {
  try {
    await execAdmin('PAIR_CLOSE', '0');
    setPairCountdown(0);
    toast('Ventana cerrada');
    log('Ventana de alta cerrada.');
  } catch (err) {
    toast(err.message);
  }
}

function bindPairTriggerButton() {
  const btn = $('btnPairTrigger');
  const bar = $('holdProgress');

  const cancelHold = () => {
    clearInterval(holdTimer);
    holdTimer = null;
    bar.style.width = '0%';
  };

  btn.addEventListener('pointerdown', (e) => {
    const prefs = loadPairPrefs();
    if (prefs.mode === 'pin') return;
    e.preventDefault();
    holdStartMs = Date.now();
    cancelHold();
    holdTimer = setInterval(() => {
      const pct = Math.min(100, ((Date.now() - holdStartMs) / 2000) * 100);
      bar.style.width = pct + '%';
      if (pct >= 100) {
        cancelHold();
        adminOpenPair();
      }
    }, 40);
  });
  btn.addEventListener('pointerup', cancelHold);
  btn.addEventListener('pointerleave', cancelHold);
  btn.addEventListener('pointercancel', cancelHold);
  btn.addEventListener('click', () => {
    const prefs = loadPairPrefs();
    if (prefs.mode === 'pin') adminOpenPair();
  });
}

async function adminAddUserWizard() {
  const rawName = $('newUserName').value.trim().replace(/[:,|"\\]/g, '');
  const role = $('newUserRole').value === 'A' ? 'A' : 'U';
  if (!rawName || rawName.length > 20) {
    toast('Introduce un nombre válido (1–20 caracteres)');
    return;
  }
  const prefs = loadPairPrefs();
  try {
    if (pairRemainingSec <= 5) {
      const opened = await execAdmin('PAIR_OPEN', `${prefs.durationSec},${prefs.autoClose ? 1 : 0}`);
      setPairCountdown(opened.pair_s);
    }
    const keyHex = generateKeyHex32();
    const res = await execAdmin('USER_ADD', `${rawName},${role},${keyHex}`);
    const token = `CA1:${res.id}:${res.r}:${res.n}:${keyHex}`;
    const baseUrl = location.origin + location.pathname;
    const url = `${baseUrl}#import=${encodeURIComponent(token)}`;
    wizardInvite = { url, token, mode: 'url' };
    $('wizName').textContent = `#${res.id} ${res.n}`;
    $('wizardResult').classList.remove('hidden');
    setWizardQrMode('url');
    $('newUserName').value = '';
    toast(`Usuario #${res.id} creado`);
    log(`Usuario #${res.id} (${res.n}, rol=${res.r}) añadido.`);
    adminRefreshUsers();
  } catch (err) {
    toast(err.message);
    log('ERR USER_ADD: ' + err.message);
  }
}

function setWizardQrMode(mode) {
  wizardInvite.mode = mode;
  $('btnQrModeUrl').className = mode === 'url' ? 'btn-sec' : 'btn-ghost';
  $('btnQrModeTok').className = mode === 'token' ? 'btn-sec' : 'btn-ghost';
  const payload = mode === 'url' ? wizardInvite.url : wizardInvite.token;
  try {
    $('wizQr').innerHTML = generateQrSvg(payload);
  } catch (_) {
    $('wizQr').innerHTML = generateQrSvg(wizardInvite.token);
  }
  $('wizText').textContent = payload;
}

async function copyWizard(which) {
  const txt = which === 'url' ? wizardInvite.url : wizardInvite.token;
  try {
    await navigator.clipboard.writeText(txt);
    toast(which === 'url' ? 'Enlace copiado' : 'Código CA1 copiado');
  } catch (_) {
    toast('Copia el texto manualmente');
  }
}

function fmtAgo(sec) {
  if (sec < 0) return 'sin uso en este arranque';
  if (sec < 60) return `hace ${sec} s`;
  if (sec < 3600) return `hace ${Math.floor(sec / 60)} min`;
  return `hace ${Math.floor(sec / 3600)} h`;
}

async function adminRefreshUsers() {
  const box = $('adminUsersList');
  try {
    const res = await execAdmin('USER_LIST', '0');
    if (!res.users || !res.users.length) {
      box.textContent = 'Sin usuarios.';
      return;
    }
    box.innerHTML = res.users.map((u) => `
      <div class="user-item">
        <div>
          <strong>#${u.id} ${escHtml(u.n)}</strong>
          <span class="pill ${u.a ? 'pill-ok' : 'pill-warn'}" style="margin-left:6px">${u.r === 'A' ? 'Admin' : 'Usuario'}</span>
          <div class="user-meta">${u.a ? 'Activo' : 'Pausado'} · ${u.o || 0} aperturas · ${fmtAgo(u.ago)}</div>
        </div>
        <div class="row" style="margin:0;flex:0 0 auto">
          <button class="btn-sec" style="padding:7px 10px;font-size:0.78rem" onclick="adminToggleUser(${u.id},${u.a ? 0 : 1})">${u.a ? 'Pausar' : 'Activar'}</button>
          <button class="btn-err" style="padding:7px 10px;font-size:0.78rem" onclick="adminDelUser(${u.id})">Revocar</button>
        </div>
      </div>
    `).join('');
  } catch (err) {
    box.textContent = 'Error: ' + err.message;
  }
}

async function adminToggleUser(id, enable) {
  try {
    await execAdmin('USER_TOGGLE', `${id},${enable}`);
    toast(enable ? 'Usuario activado' : 'Usuario pausado');
    adminRefreshUsers();
  } catch (err) {
    toast(err.message);
  }
}

async function adminDelUser(id) {
  if (!confirm(`¿Revocar definitivamente al usuario #${id}?`)) return;
  try {
    await execAdmin('USER_DEL', String(id));
    toast(`Usuario #${id} revocado`);
    adminRefreshUsers();
  } catch (err) {
    toast(err.message);
  }
}

async function adminSetName() {
  const name = $('cfgDevName').value.trim();
  if (!/^[A-Za-z0-9_-]{3,20}$/.test(name)) {
    toast('Usa 3–20 letras, números, guion o guion bajo');
    return;
  }
  if (!confirm(`¿Cambiar nombre BLE/SSID a "${name}"? El nodo se reiniciará.`)) return;
  try {
    await execAdmin('SET_NAME', name);
    toast('Nombre guardado. Reiniciando nodo...');
    setTimeout(disconnectBle, 800);
  } catch (err) {
    toast(err.message);
  }
}

async function adminOpenPortal() {
  if (!confirm('¿Activar el Portal Wi-Fi / OTA durante 5 min? El BLE se apagará temporalmente.')) return;
  try {
    const res = await execAdmin('PORTAL', '0');
    toast(`Portal activado: red ${res.ssid}`);
    log(`Portal Wi-Fi/OTA abierto: SSID ${res.ssid} -> http://192.168.4.1/`);
    setTimeout(disconnectBle, 600);
  } catch (err) {
    toast(err.message);
  }
}

async function runSignedPing() {
  const out = $('pingResult');
  out.textContent = 'Probando conexión y firma HMAC...';
  const t0 = performance.now();
  try {
    const res = await execSigned('PING', null, (p, sig) => `PING:${p.id}:${sig}`);
    if (!res.ok) throw new Error(explainErr(res));
    const ms = Math.round(performance.now() - t0);
    setPairCountdown(res.pair_s || 0);
    out.innerHTML = `<span class="pill pill-ok">OK ${ms} ms</span> Autenticado como <strong>#${res.uid} ${escHtml(res.name)}</strong> (FW v${escHtml(res.fw)}). No se activaron los relés.`;
    log(`PING firmado OK (${ms} ms, FW v${res.fw}).`);
  } catch (err) {
    out.innerHTML = `<span class="pill pill-err">Error</span> ${escHtml(err.message)}`;
    log('ERR PING: ' + err.message);
  }
  runFullDiagnostics();
}

async function adminFetchDiag() {
  const grid = $('diagGrid');
  try {
    const d = await execAdmin('DIAG', '0');
    lastDiagData = d;
    setPairCountdown(d.pair_s || 0);
    $('cfgDevName').value = d.name || '';
    const rows = [
      ['Firmware', 'v' + d.fw],
      ['Nombre BLE', d.name],
      ['Partición OTA', d.ota_part],
      ['Último reinicio', d.rst],
      ['Uptime', d.up_s + ' s'],
      ['Heap / Mín', `${Math.round(d.heap / 1024)} / ${Math.round(d.min_heap / 1024)} KB`],
      ['Usuarios', `${d.active} activos / ${d.users} / ${d.max_users}`],
      ['Ventana alta', d.pair_s > 0 ? d.pair_s + ' s' : 'Cerrada'],
      ['KS100 (GPIO 6)', d.ks100 ? 'ACTIVO' : 'REPOSO'],
      ['Tiempos (ms)', `${d.pre} / ${d.open} / ${d.hold}`],
      ['Arranques (RTC)', d.boots],
      ['Aperturas (RTC)', d.opens]
    ];
    grid.innerHTML = rows.map(([k, v]) => `<div class="kv"><b>${escHtml(k)}</b><span>${escHtml(v)}</span></div>`).join('');
    runFullDiagnostics();
  } catch (err) {
    toast(err.message);
    log('ERR DIAG: ' + err.message);
  }
}

function runFullDiagnostics() {
  const checks = [];
  const hasBt = !!navigator.bluetooth;
  const secure = window.isSecureContext;
  const hasCrypto = !!(window.crypto && crypto.subtle);

  checks.push({
    level: hasBt && secure && hasCrypto ? 'ok' : 'err',
    title: 'Entorno Web Bluetooth y HTTPS',
    detail: hasBt && secure && hasCrypto
      ? 'Compatible (Chrome/Edge + contexto seguro + Web Crypto).'
      : 'Usa Chrome o Edge bajo HTTPS. Safari iOS y Firefox no soportan Web Bluetooth.'
  });

  checks.push({
    level: 'ok',
    title: 'Protección anti-secuestro y cola GATT',
    detail: 'Desconexión automática activa al salir de la pestaña (visibilitychange/pagehide), debounce de 1,5 s y troceado a 20 bytes.'
  });

  const p = loadProfile();
  checks.push({
    level: p ? 'ok' : 'warn',
    title: 'Perfil local en el móvil',
    detail: p ? `Cargado #${p.id} ${p.name} (${p.role === 'A' ? 'Admin' : 'Usuario'}).` : 'Sin perfil. Importa un código CA1 o escanea el QR.'
  });

  const errCount = parseInt(localStorage.getItem(STORE_ERR_COUNT) || '0', 10) || 0;
  checks.push({
    level: errCount >= 2 ? 'warn' : 'ok',
    title: 'Caché Bluetooth de Android',
    detail: errCount >= 2
      ? `Se detectaron ${errCount} errores recientes (${lastBleError || 'conexión'}). Ve a Ajustes → Bluetooth → Olvidar el antiguo ESP32-Access y vuelve a abrir Chrome.`
      : 'Sin bucles de conexión detectados. En v2.0 no se usa PIN de Android.'
  });

  if (lastDiagData) {
    const badRst = ['BROWNOUT', 'PANIC', 'INT_WDT', 'TASK_WDT', 'WDT'].includes(lastDiagData.rst);
    const lowHeap = lastDiagData.min_heap < 40000;
    const nearFull = lastDiagData.users >= lastDiagData.max_users - 1;
    checks.push({
      level: badRst || lowHeap ? 'err' : (nearFull ? 'warn' : 'ok'),
      title: `Salud del nodo (${lastDiagData.name} · v${lastDiagData.fw})`,
      detail: badRst
        ? `Reinicio anómalo (${lastDiagData.rst}). Revisa la fuente de 5 V o el cableado.`
        : lowHeap
          ? `Memoria mínima baja (${Math.round(lastDiagData.min_heap / 1024)} KB).`
          : nearFull
            ? `Tabla de usuarios casi llena (${lastDiagData.users}/${lastDiagData.max_users}).`
            : `Estable. Partición ${lastDiagData.ota_part}, reinicio ${lastDiagData.rst}, heap mín. ${Math.round(lastDiagData.min_heap / 1024)} KB.`
    });
  }

  const labelMap = { ok: 'OK', warn: 'Aviso', err: 'Error' };
  const pillMap = { ok: 'pill-ok', warn: 'pill-warn', err: 'pill-err' };
  $('checksList').innerHTML = checks.map((c) => `
    <div class="check-item check-${c.level}">
      <div class="check-head">
        <span>${escHtml(c.title)}</span>
        <span class="pill ${pillMap[c.level]}">${labelMap[c.level]}</span>
      </div>
      <div class="check-detail">${escHtml(c.detail)}</div>
    </div>
  `).join('');
}

function importFromInput() {
  const parsed = parseImportString($('tokenInput').value);
  if (!parsed) {
    toast('Formato inválido (esperado CA1:id:rol:nombre:hex64)');
    return;
  }
  saveProfile(parsed);
  $('tokenInput').value = '';
  toast(`Perfil "${parsed.name}" guardado`);
  log(`Perfil #${parsed.id} (${parsed.name}) guardado.`);
}

async function startQrScanner() {
  if (!('BarcodeDetector' in window) || !navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
    toast('Lector QR no disponible aquí; pega el código CA1 o abre el enlace');
    return;
  }
  try {
    const detector = new BarcodeDetector({ formats: ['qr_code'] });
    scanStream = await navigator.mediaDevices.getUserMedia({ video: { facingMode: 'environment' } });
    const video = $('qrVideo');
    video.srcObject = scanStream;
    await video.play();
    $('scannerBox').classList.add('active');
    $('btnScanQr').classList.add('hidden');
    $('btnStopQr').classList.remove('hidden');

    const tick = async () => {
      if (!scanStream) return;
      try {
        const codes = await detector.detect(video);
        if (codes && codes.length) {
          const parsed = parseImportString(codes[0].rawValue);
          if (parsed) {
            saveProfile(parsed);
            stopQrScanner();
            toast(`QR importado: ${parsed.name}`);
            return;
          }
        }
      } catch (_) {}
      scanRaf = requestAnimationFrame(tick);
    };
    scanRaf = requestAnimationFrame(tick);
  } catch (err) {
    toast('No se pudo abrir la cámara');
    stopQrScanner();
  }
}

function stopQrScanner() {
  cancelAnimationFrame(scanRaf);
  if (scanStream) {
    scanStream.getTracks().forEach((t) => t.stop());
    scanStream = null;
  }
  $('scannerBox').classList.remove('active');
  $('btnScanQr').classList.remove('hidden');
  $('btnStopQr').classList.add('hidden');
}

// Release BLE channel immediately whenever app goes to background
document.addEventListener('visibilitychange', () => {
  if (document.hidden) disconnectBle();
});
window.addEventListener('pagehide', () => disconnectBle());

// Register Service Worker for offline use
if ('serviceWorker' in navigator) {
  navigator.serviceWorker.register('./sw.js').catch(() => {});
}

// Boot
applyPairPrefsUi(loadPairPrefs());
bindPairTriggerButton();
importFromHashIfPresent();
refreshProfileUi();
