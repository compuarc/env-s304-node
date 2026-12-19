#include "portal_wifi.h"
#include "config.h"
#include "qr_svg.h"

#include <DNSServer.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_ota_ops.h>

namespace {
DNSServer g_dns;
WebServer g_http(80);

bool   g_otaStarted = false;
bool   g_otaFailed  = false;
String g_otaErr;

const char PORTAL_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="es">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Panel Local | Configuración y OTA</title>
<style>
*{box-sizing:border-box}
body{margin:0;font-family:system-ui,-apple-system,sans-serif;background:#0b1120;color:#e2e8f0;padding:16px}
.wrap{max-width:760px;margin:0 auto;display:grid;gap:14px}
.card{background:#111827;border:1px solid #263244;border-radius:14px;padding:16px}
h1{margin:0 0 6px;font-size:1.2rem;color:#38bdf8}
h2{margin:0 0 12px;font-size:1rem;color:#f8fafc;border-bottom:1px solid #263244;padding-bottom:6px}
.muted{color:#94a3b8;font-size:.86rem;line-height:1.45}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:8px;margin-top:8px}
.stat{background:#0b1120;border:1px solid #1f2937;border-radius:10px;padding:8px 10px}
.stat b{display:block;font-size:.72rem;color:#94a3b8;font-weight:600;text-transform:uppercase}
.stat span{font-family:monospace;font-size:.9rem;color:#f1f5f9}
.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-top:10px}
label{display:block;font-size:.84rem;color:#cbd5e1;margin:8px 0 4px}
input,select{width:100%;padding:9px 10px;border-radius:9px;border:1px solid #334155;background:#0b1120;color:#f8fafc;font-size:.94rem}
input[type=checkbox]{width:auto;margin-right:6px}
button{padding:9px 13px;border:none;border-radius:9px;font-weight:600;cursor:pointer;background:#0284c7;color:#fff;font-size:.88rem}
button:disabled{opacity:.45;cursor:not-allowed}
.btn-ok{background:#16a34a}.btn-warn{background:#d97706}.btn-cyan{background:#0891b2}.btn-danger{background:#dc2626}.btn-sec{background:#334155}
.qr-box{background:#0b1120;border:1px solid #263244;border-radius:10px;padding:12px;text-align:center}
.qr-img{width:200px;height:200px;margin:8px auto;background:#fff;border-radius:8px;padding:6px}
.qr-img svg{width:100%;height:100%;display:block}
.mono{font-family:monospace;font-size:.76rem;word-break:break-all;color:#7dd3fc;background:#020617;padding:8px;border-radius:8px;border:1px solid #1e293b}
.user-row{display:flex;justify-content:space-between;align-items:center;gap:8px;padding:8px 10px;border:1px solid #1f2937;border-radius:9px;background:#0b1120;margin-top:6px;flex-wrap:wrap}
.bar-wrap{width:100%;height:14px;background:#020617;border-radius:999px;overflow:hidden;border:1px solid #334155;margin-top:10px;display:none}
.bar-fill{height:100%;width:0;background:linear-gradient(90deg,#0284c7,#22c55e);transition:width .15s}
.toast{position:fixed;bottom:16px;right:16px;background:#0ea5e9;color:#082f49;padding:10px 14px;border-radius:10px;display:none;font-weight:700;box-shadow:0 4px 16px rgba(0,0,0,.5)}
</style>
</head>
<body>
<div class="wrap">
  <div class="card">
    <h1 id="hdrTitle">Nodo Local — Panel y OTA</h1>
    <div class="muted">Wi-Fi temporal a baja potencia (11 dBm). Auto-cierre tras 5 min de inactividad.</div>
    <div class="grid" id="statsGrid"></div>
    <div class="row">
      <button class="btn-ok" onclick="postAct('/api/test-open','Secuencia completa iniciada')">Abrir Completo</button>
      <button class="btn-cyan" onclick="postAct('/api/test-open-only','Pulso solo OPEN (GPIO 5)')">Solo OPEN</button>
      <button class="btn-cyan" onclick="postAct('/api/test-lock-only','Prueba solo LOCK (GPIO 4)')">Solo Cerradura</button>
      <button class="btn-danger" onclick="exitPortal()">Salir a BLE</button>
    </div>
  </div>

  <div class="card">
    <h2>1. Alta Inicial / Recuperación de Admin</h2>
    <div class="qr-box">
      <div class="muted" style="margin-bottom:4px">Escanea este QR desde la PWA o copia el código <code>CA1:...</code></div>
      <div id="adminQr" class="qr-img"></div>
      <div id="adminTok" class="mono"></div>
      <div class="row" style="justify-content:center">
        <button class="btn-sec" onclick="copyAdminToken()">Copiar Código CA1</button>
        <button class="btn-warn" onclick="regenAdmin()">Crear / Regenerar Admin</button>
      </div>
    </div>
    <div style="margin-top:12px">
      <div class="muted"><strong>Usuarios registrados</strong></div>
      <div id="userList"></div>
    </div>
  </div>

  <div class="card">
    <h2>2. Actualización Firmware OTA (.bin)</h2>
    <div class="muted">Sube el archivo <code>firmware.bin</code> compilado para doble partición OTA con rollback automático.</div>
    <label for="otaFile">Archivo de firmware (.bin):</label>
    <input type="file" id="otaFile" accept=".bin,application/octet-stream">
    <div class="row">
      <button id="btnOta" class="btn-ok" onclick="uploadOta()">Subir e Instalar OTA</button>
    </div>
    <div class="bar-wrap" id="otaBarWrap"><div class="bar-fill" id="otaBarFill"></div></div>
    <div class="muted" id="otaStatus" style="margin-top:8px"></div>
  </div>

  <div class="card">
    <h2>3. Identidad y Tiempos de Relé</h2>
    <label for="devName">Nombre BLE / SSID (3–20 caracteres, sin espacios):</label>
    <input type="text" id="devName" maxlength="20">
    <label for="apPass">Nueva contraseña WPA2 del Portal (opcional, mín. 8):</label>
    <input type="password" id="apPass" placeholder="Dejar vacío para mantener la actual">
    <label><input type="checkbox" id="lockEn">Activar Relé 1 (LOCK GPIO 4)</label>
    <label>Pre-retardo Relé 1 (50–1000 ms):</label>
    <input type="number" id="preMs" min="50" max="1000">
    <label>Pulso OPEN Relé 2 (100–2000 ms):</label>
    <input type="number" id="openMs" min="100" max="2000">
    <label>Retención Relé 1 (100–1500 ms, corte máx. 2500 ms):</label>
    <input type="number" id="holdMs" min="100" max="1500">
    <label><input type="checkbox" id="ksEn">Habilitar selector físico KS100 (GPIO 6)</label>
    <label>Duración por defecto ventana de alta (15–300 s):</label>
    <input type="number" id="pairSec" min="15" max="300">
    <label><input type="checkbox" id="pairAuto">Cerrar ventana automáticamente tras añadir 1 usuario</label>
    <div class="row">
      <button onclick="saveSettings()">Guardar Ajustes</button>
    </div>
  </div>
</div>
<div class="toast" id="toast"></div>
<script>
let adminTokenCache='';
function toast(msg){const t=document.getElementById('toast');t.textContent=msg;t.style.display='block';setTimeout(()=>t.style.display='none',2800);}
function esc(s){return String(s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));}
async function loadState(){
  const r=await fetch('/api/state');
  const d=await r.json();
  document.getElementById('hdrTitle').textContent=d.name+' — Panel Local y OTA';
  const grid=document.getElementById('statsGrid');
  const items=[
    ['Firmware','v'+d.fw],
    ['Partición OTA',d.ota_part],
    ['Uptime',d.up_s+' s'],
    ['Heap libre',Math.round(d.heap/1024)+' KB'],
    ['Último reinicio',d.rst],
    ['KS100 (GPIO 6)',d.ks100?'ACTIVO (LOW)':'REPOSO (HIGH)'],
    ['Arranques (RTC)',d.boots],
    ['Aperturas (RTC)',d.opens]
  ];
  grid.innerHTML=items.map(([k,v])=>'<div class="stat"><b>'+esc(k)+'</b><span>'+esc(v)+'</span></div>').join('');
  adminTokenCache=d.admin_token||'';
  document.getElementById('adminTok').textContent=adminTokenCache;
  const qrRes=await fetch('/api/admin-qr?t='+Date.now());
  if(qrRes.ok) document.getElementById('adminQr').innerHTML=await qrRes.text();
  const ul=document.getElementById('userList');
  ul.innerHTML=(d.users||[]).map(u=>
    '<div class="user-row"><div><strong>#'+u.id+' '+esc(u.n)+'</strong> <span class="muted">('+(u.r==='A'?'Admin':'Usuario')+' · '+(u.a?'Activo':'Pausado')+')</span></div>'+
    '<div class="row" style="margin:0">'+
    '<button class="btn-sec" onclick="toggleUsr('+u.id+','+(u.a?0:1)+')">'+(u.a?'Pausar':'Activar')+'</button>'+
    '<button class="btn-danger" onclick="delUsr('+u.id+')">Borrar</button>'+
    '</div></div>'
  ).join('');
  document.getElementById('devName').value=d.name;
  document.getElementById('lockEn').checked=d.lock_en;
  document.getElementById('preMs').value=d.pre_ms;
  document.getElementById('openMs').value=d.open_ms;
  document.getElementById('holdMs').value=d.hold_ms;
  document.getElementById('ksEn').checked=d.ks_en;
  document.getElementById('pairSec').value=d.pair_sec;
  document.getElementById('pairAuto').checked=d.pair_auto;
}
async function copyAdminToken(){
  try{await navigator.clipboard.writeText(adminTokenCache);toast('Código CA1 copiado');}
  catch(_){toast('Selecciona y copia el texto manualmente');}
}
async function regenAdmin(){
  if(!confirm('¿Regenerar la clave de Admin principal? El QR anterior dejará de funcionar.')) return;
  const r=await fetch('/api/admin-regen',{method:'POST'});
  if(r.ok){toast('Clave Admin regenerada');loadState();}
}
async function toggleUsr(id,a){
  const r=await fetch('/api/user-toggle',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'id='+id+'&a='+a});
  if(r.ok){toast('Estado actualizado');loadState();}else{toast('No se puede desactivar el último Admin');}
}
async function delUsr(id){
  if(!confirm('¿Eliminar usuario #'+id+'?')) return;
  const r=await fetch('/api/user-del',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'id='+id});
  if(r.ok){toast('Usuario eliminado');loadState();}else{toast('No se puede borrar el último Admin');}
}
async function saveSettings(){
  const body=new URLSearchParams({
    dev_name:document.getElementById('devName').value.trim(),
    ap_pass:document.getElementById('apPass').value,
    lock_en:document.getElementById('lockEn').checked?1:0,
    pre_ms:document.getElementById('preMs').value,
    open_ms:document.getElementById('openMs').value,
    hold_ms:document.getElementById('holdMs').value,
    ks_en:document.getElementById('ksEn').checked?1:0,
    pair_sec:document.getElementById('pairSec').value,
    pair_auto:document.getElementById('pairAuto').checked?1:0
  });
  const r=await fetch('/api/settings',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body});
  if(r.ok){document.getElementById('apPass').value='';toast('Ajustes guardados (se aplican al salir a BLE)');loadState();}
  else{toast('Error en los valores (revisa tiempos o nombre)');}
}
async function postAct(url,msg){
  const r=await fetch(url,{method:'POST'});
  toast(r.ok?msg:'Secuencia ocupada, espera 2 s');
}
function uploadOta(){
  const inp=document.getElementById('otaFile');
  const file=inp.files[0];
  if(!file){toast('Selecciona un archivo .bin');return;}
  if(!confirm('¿Instalar '+file.name+' ('+Math.round(file.size/1024)+' KB)? El equipo se reiniciará al terminar.')) return;
  const btn=document.getElementById('btnOta');
  const wrap=document.getElementById('otaBarWrap');
  const fill=document.getElementById('otaBarFill');
  const st=document.getElementById('otaStatus');
  btn.disabled=true; wrap.style.display='block'; fill.style.width='0%'; st.textContent='Subiendo firmware...';
  const fd=new FormData();
  fd.append('firmware',file,file.name);
  const xhr=new XMLHttpRequest();
  xhr.open('POST','/api/ota',true);
  xhr.upload.onprogress=(e)=>{if(e.lengthComputable){const p=Math.round((e.loaded/e.total)*100);fill.style.width=p+'%';st.textContent='Subiendo: '+p+'%';}};
  xhr.onload=()=>{
    btn.disabled=false;
    if(xhr.status===200){fill.style.width='100%';st.textContent='OTA completado. Reiniciando en la nueva versión...';toast('Actualización OTA OK');}
    else{st.textContent='Error OTA: '+xhr.responseText;toast('Fallo en OTA');}
  };
  xhr.onerror=()=>{btn.disabled=false;st.textContent='Conexión interrumpida durante OTA.';toast('Error de red');};
  xhr.send(fd);
}
async function exitPortal(){
  await fetch('/api/exit',{method:'POST'});
  toast('Cerrando Wi-Fi y volviendo a Modo BLE...');
}
loadState();
</script>
</body>
</html>
)rawliteral";
}  // namespace

void PortalWifiController::touchActivity() {
  lastActivityMs_ = millis();
}

void PortalWifiController::sendPortalPage() {
  touchActivity();
  g_http.sendHeader("Connection", "close");
  g_http.send(200, "text/html; charset=utf-8", FPSTR(PORTAL_HTML));
}

void PortalWifiController::setupRoutes(AppConfig &cfg, ActuatorLedController &act) {
  g_http.on("/", HTTP_GET, [this]() { sendPortalPage(); });

  auto redirectRoot = [this]() {
    touchActivity();
    g_http.sendHeader("Connection", "close");
    g_http.sendHeader("Location", "http://192.168.4.1/", true);
    g_http.send(302, "text/plain", "");
  };
  g_http.on("/generate_204", HTTP_GET, redirectRoot);
  g_http.on("/hotspot-detect.html", HTTP_GET, redirectRoot);
  g_http.on("/ncsi.txt", HTTP_GET, redirectRoot);
  g_http.on("/connecttest.txt", HTTP_GET, redirectRoot);
  g_http.on("/canonical.html", HTTP_GET, redirectRoot);

  g_http.on("/api/state", HTTP_GET, [this, &cfg]() {
    touchActivity();
    uint8_t admId = 0;
    UserRecord *adm = ensureOrRegenPrimaryAdmin(cfg, false, admId);
    const RuntimeTelemetry &tel = getRuntimeTelemetry();
    const esp_partition_t *runPart = esp_ota_get_running_partition();

    String json = "{";
    json += "\"fw\":\"" + String(FW_VERSION) + "\",";
    json += "\"name\":\"" + jsonEscape(cfg.deviceName) + "\",";
    json += "\"ota_part\":\"" + String(runPart ? runPart->label : "unknown") + "\",";
    json += "\"up_s\":" + String(getUptimeSec()) + ",";
    json += "\"heap\":" + String(ESP.getFreeHeap()) + ",";
    json += "\"min_heap\":" + String(ESP.getMinFreeHeap()) + ",";
    json += "\"rst\":\"" + String(resetReasonToString(esp_reset_reason())) + "\",";
    json += "\"boots\":" + String(tel.bootCount) + ",";
    json += "\"opens\":" + String(tel.totalOpens) + ",";
    json += "\"ks100\":" + String(digitalRead(PIN_MHOUSE_KEY_BTN) == LOW ? "true" : "false") + ",";
    json += "\"admin_token\":\"" + (adm ? jsonEscape(buildImportToken(*adm).c_str()) : "") + "\",";
    json += "\"lock_en\":" + String(cfg.lockRelayEnabled ? "true" : "false") + ",";
    json += "\"pre_ms\":" + String(cfg.lockPreDelayMs) + ",";
    json += "\"open_ms\":" + String(cfg.openPulseMs) + ",";
    json += "\"hold_ms\":" + String(cfg.lockHoldMs) + ",";
    json += "\"ks_en\":" + String(cfg.keySwitchEnabled ? "true" : "false") + ",";
    json += "\"pair_sec\":" + String(cfg.pairWindowDefaultSec) + ",";
    json += "\"pair_auto\":" + String(cfg.pairAutoCloseOnAdd ? "true" : "false") + ",";
    json += "\"users\":[";
    bool first = true;
    for (size_t i = 0; i < MAX_USERS; ++i) {
      const UserRecord &u = cfg.users[i];
      if (u.id == 0 || u.role == UserRole::NONE) continue;
      if (!first) json += ',';
      first = false;
      json += "{\"id\":" + String(u.id) + ",\"n\":\"" + jsonEscape(u.name) +
              "\",\"r\":\"" + (u.role == UserRole::ADMIN ? "A" : "U") +
              "\",\"a\":" + (u.active ? "1" : "0") + "}";
    }
    json += "]}";
    g_http.sendHeader("Connection", "close");
    g_http.sendHeader("Cache-Control", "no-store");
    g_http.send(200, "application/json", json);
  });

  g_http.on("/api/admin-qr", HTTP_GET, [this, &cfg]() {
    touchActivity();
    uint8_t admId = 0;
    UserRecord *adm = ensureOrRegenPrimaryAdmin(cfg, false, admId);
    const String svg = adm ? generateQrSvg(buildImportToken(*adm)) : String("");
    g_http.sendHeader("Connection", "close");
    g_http.sendHeader("Cache-Control", "no-store");
    g_http.send(200, "image/svg+xml", svg);
  });

  g_http.on("/api/admin-regen", HTTP_POST, [this, &cfg]() {
    touchActivity();
    uint8_t admId = 0;
    ensureOrRegenPrimaryAdmin(cfg, true, admId);
    saveConfig(cfg);
    Serial.printf("[PORTAL] Clave de Admin #%u regenerada.\n", static_cast<unsigned>(admId));
    g_http.sendHeader("Connection", "close");
    g_http.send(200, "application/json", "{\"ok\":true}");
  });

  g_http.on("/api/user-toggle", HTTP_POST, [this, &cfg]() {
    touchActivity();
    const uint8_t id = static_cast<uint8_t>(g_http.arg("id").toInt());
    const bool enable = (g_http.arg("a") == "1");
    g_http.sendHeader("Connection", "close");
    if (!toggleUser(cfg, id, enable)) {
      g_http.send(400, "application/json", "{\"ok\":false}");
      return;
    }
    saveConfig(cfg);
    g_http.send(200, "application/json", "{\"ok\":true}");
  });

  g_http.on("/api/user-del", HTTP_POST, [this, &cfg]() {
    touchActivity();
    const uint8_t id = static_cast<uint8_t>(g_http.arg("id").toInt());
    g_http.sendHeader("Connection", "close");
    if (!deleteUser(cfg, id)) {
      g_http.send(400, "application/json", "{\"ok\":false}");
      return;
    }
    saveConfig(cfg);
    g_http.send(200, "application/json", "{\"ok\":true}");
  });

  g_http.on("/api/settings", HTTP_POST, [this, &cfg, &act]() {
    touchActivity();
    const String newName = g_http.arg("dev_name");
    const String newPass = g_http.arg("ap_pass");
    const uint32_t preMs  = static_cast<uint32_t>(g_http.arg("pre_ms").toInt());
    const uint32_t openMs = static_cast<uint32_t>(g_http.arg("open_ms").toInt());
    const uint32_t holdMs = static_cast<uint32_t>(g_http.arg("hold_ms").toInt());
    const uint32_t pairS  = static_cast<uint32_t>(g_http.arg("pair_sec").toInt());

    char cleanName[21];
    if (!sanitizeLabel(newName, cleanName, sizeof(cleanName), true)) {
      g_http.sendHeader("Connection", "close");
      g_http.send(400, "application/json", "{\"ok\":false,\"err\":\"name\"}");
      return;
    }
    if (preMs < MIN_MHOUSE_LOCK_PRE_MS || preMs > MAX_MHOUSE_LOCK_PRE_MS ||
        openMs < MIN_MHOUSE_OPEN_PULSE_MS || openMs > MAX_MHOUSE_OPEN_PULSE_MS ||
        holdMs < MIN_MHOUSE_LOCK_HOLD_MS || holdMs > MAX_MHOUSE_LOCK_HOLD_MS ||
        (preMs + openMs + holdMs) > (MAX_MHOUSE_LOCK_ON_MS - 100)) {
      g_http.sendHeader("Connection", "close");
      g_http.send(400, "application/json", "{\"ok\":false,\"err\":\"timings\"}");
      return;
    }
    if (newPass.length() > 0 && (newPass.length() < 8 || newPass.length() > 32)) {
      g_http.sendHeader("Connection", "close");
      g_http.send(400, "application/json", "{\"ok\":false,\"err\":\"pass\"}");
      return;
    }

    strncpy(cfg.deviceName, cleanName, sizeof(cfg.deviceName) - 1);
    cfg.deviceName[sizeof(cfg.deviceName) - 1] = '\0';
    if (newPass.length() > 0) {
      strncpy(cfg.apPassword, newPass.c_str(), sizeof(cfg.apPassword) - 1);
      cfg.apPassword[sizeof(cfg.apPassword) - 1] = '\0';
    }
    cfg.lockRelayEnabled     = (g_http.arg("lock_en") == "1");
    cfg.lockPreDelayMs       = preMs;
    cfg.openPulseMs          = openMs;
    cfg.lockHoldMs           = holdMs;
    cfg.keySwitchEnabled     = (g_http.arg("ks_en") == "1");
    cfg.pairWindowDefaultSec = static_cast<uint16_t>(
        constrain(pairS, MIN_PAIR_WINDOW_SEC, MAX_PAIR_WINDOW_SEC));
    cfg.pairAutoCloseOnAdd   = (g_http.arg("pair_auto") == "1");
    saveConfig(cfg);
    act.applyConfig(cfg);

    g_http.sendHeader("Connection", "close");
    g_http.send(200, "application/json", "{\"ok\":true}");
  });

  // Web OTA firmware upload with image magic check & WDT feeding
  g_http.on(
      "/api/ota", HTTP_POST,
      [this]() {
        touchActivity();
        g_http.sendHeader("Connection", "close");
        if (g_otaFailed || !g_otaStarted || Update.hasError()) {
          const String msg = g_otaErr.isEmpty() ? String(Update.errorString()) : g_otaErr;
          g_http.send(500, "application/json",
                      String("{\"ok\":false,\"err\":\"") + jsonEscape(msg.c_str()) + "\"}");
        } else {
          g_http.send(200, "application/json", "{\"ok\":true}");
          pendingRestart_ = true;
          restartAtMs_    = millis() + 800;
        }
        g_otaStarted = false;
        g_otaFailed  = false;
        g_otaErr     = "";
      },
      [this]() {
        HTTPUpload &upload = g_http.upload();
        touchActivity();
        feedLoopWDT();

        if (upload.status == UPLOAD_FILE_START) {
          g_otaStarted = false;
          g_otaFailed  = false;
          g_otaErr     = "";
          Serial.printf("[OTA] Iniciando carga: %s\n", upload.filename.c_str());
        } else if (upload.status == UPLOAD_FILE_WRITE) {
          if (g_otaFailed) return;
          if (!g_otaStarted) {
            if (upload.currentSize == 0 || upload.buf[0] != 0xE9) {
              g_otaFailed = true;
              g_otaErr    = "Imagen invalida (cabecera ESP32 != 0xE9)";
              Serial.println("[OTA] Rechazado: magic byte invalido.");
              return;
            }
            if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
              g_otaFailed = true;
              g_otaErr    = Update.errorString();
              Serial.printf("[OTA] Error Update.begin: %s\n", g_otaErr.c_str());
              return;
            }
            g_otaStarted = true;
          }
          if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            g_otaFailed = true;
            g_otaErr    = Update.errorString();
            Serial.printf("[OTA] Error Update.write: %s\n", g_otaErr.c_str());
          }
        } else if (upload.status == UPLOAD_FILE_END) {
          if (g_otaStarted && !g_otaFailed) {
            if (Update.end(true)) {
              Serial.printf("[OTA] Exito: %u bytes escritos. Reiniciando...\n",
                            static_cast<unsigned>(upload.totalSize));
            } else {
              g_otaFailed = true;
              g_otaErr    = Update.errorString();
              Serial.printf("[OTA] Error Update.end: %s\n", g_otaErr.c_str());
            }
          }
        } else if (upload.status == UPLOAD_FILE_ABORTED) {
          Update.abort();
          g_otaFailed = true;
          g_otaErr    = "Carga abortada";
          Serial.println("[OTA] Carga abortada.");
        }
      });

  auto registerTestRoute = [this, &cfg](const char *path,
                                        bool (ActuatorLedController::*method)(const AppConfig &),
                                        ActuatorLedController &actRef, const char *logMsg) {
    g_http.on(path, HTTP_POST, [this, &cfg, &actRef, method, logMsg]() {
      touchActivity();
      const bool started = (actRef.*method)(cfg);
      if (started) {
        Serial.println(logMsg);
      }
      g_http.sendHeader("Connection", "close");
      g_http.send(started ? 200 : 409, "application/json",
                  started ? "{\"ok\":true}" : "{\"ok\":false}");
    });
  };
  registerTestRoute("/api/test-open", &ActuatorLedController::triggerMhouseOpen, act,
                    "[PORTAL] Secuencia completa ejecutada.");
  registerTestRoute("/api/test-open-only", &ActuatorLedController::triggerOpenOnly, act,
                    "[PORTAL] Pulso solo OPEN ejecutado.");
  registerTestRoute("/api/test-lock-only", &ActuatorLedController::triggerLockOnly, act,
                    "[PORTAL] Pulso solo LOCK ejecutado.");

  g_http.on("/api/exit", HTTP_POST, [this]() {
    touchActivity();
    g_http.sendHeader("Connection", "close");
    g_http.send(200, "application/json", "{\"ok\":true}");
    pendingRestart_ = true;
    restartAtMs_    = millis() + 600;
  });

  g_http.onNotFound(redirectRoot);
}

bool PortalWifiController::begin(AppConfig &cfg, ActuatorLedController &act) {
  String ssid = String(cfg.deviceName) + "-CFG";
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_11dBm);  // Lower peak current to prevent 5 V brownouts
  const IPAddress apIp(192, 168, 4, 1);
  const IPAddress netMask(255, 255, 255, 0);
  WiFi.softAPConfig(apIp, apIp, netMask);

  if (!WiFi.softAP(ssid.c_str(), cfg.apPassword)) {
    Serial.println("[PORTAL] Error iniciando SoftAP Wi-Fi.");
    return false;
  }

  g_dns.start(53, "*", apIp);
  setupRoutes(cfg, act);
  g_http.begin();

  active_         = true;
  pendingRestart_ = false;
  touchActivity();

  Serial.printf("[PORTAL] Activo | SSID: %s | URL: http://192.168.4.1/\n", ssid.c_str());
  return true;
}

void PortalWifiController::stopAndRestart() {
  if (active_) {
    g_http.stop();
    g_dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    active_ = false;
  }
  Serial.println("[PORTAL] Reiniciando en modo BLE...");
  Serial.flush();
  delay(150);
  ESP.restart();
}

void PortalWifiController::update(AppConfig &cfg, ActuatorLedController &act) {
  (void)cfg;
  (void)act;
  if (!active_) return;

  g_dns.processNextRequest();
  g_http.handleClient();

  const uint32_t nowMs = millis();
  if (pendingRestart_ && static_cast<int32_t>(nowMs - restartAtMs_) >= 0) {
    stopAndRestart();
  }
  if (static_cast<uint32_t>(nowMs - lastActivityMs_) >= PORTAL_TIMEOUT_MS) {
    Serial.println("[PORTAL] Timeout de inactividad (5 min) alcanzado.");
    stopAndRestart();
  }
}
