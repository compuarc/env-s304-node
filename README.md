# Control S304 — Nodo BLE Multiusuario + OTA Wi-Fi (v2.0)

Firmware y **Web App PWA offline-first** para control de acceso local sobre **ESP32-S3-N16R8**, diseñado para sustituir el módulo **Mhouse EL1** en una central **Mhouse CL2** sin conexión a Internet y sin emparejamiento Bluetooth de sistema operativo (*bonding*/PIN).

## 1. Arquitectura v2.0 (Fiabilidad 24/7)

- **BLE de 1 solo canal sin *bonding* Android:** Usa el stack NimBLE nativo de ESP-IDF (via `<BLE.h>`), sin tabla de *bonds* saturable, sin rotación problemática de MAC (RPA) y sin popups de PIN.
- **Autenticación criptográfica de aplicación (`NONCE` + `HMAC-SHA256`):**
  - Hasta **10 usuarios** individuales persistidos en NVS (`mhouse_v2`) con rol `Admin` (`A`) o `Usuario` (`U`).
  - `NONCE` aleatorio TRNG de 16 bytes, válido **10 s** y de **un solo uso**.
  - Separación de dominio: `OPEN` (`<nonce>|OPEN|<id>`), `PING` (`<nonce>|PING|<id>`), `ADMIN` (`<nonce>|ADMIN|<id>|<cmd>|<payload>`).
  - Verificación en tiempo constante y bloqueo temporal de 30 s tras 5 intentos inválidos.
- **Cero desgaste de memoria Flash:** Contadores de arranque, aperturas y último acceso viven en memoria **`RTC_NOINIT_ATTR`** (RAM/RTC), nunca se escribe en NVS al abrir.
- **Anti-secuestro de canal:** Autodesconexión **2,5 s** tras abrir, **15 s** por inactividad (normal), **60 s** (Admin), expulsión de conexiones previas zombi, autocuración de *advertising* cada 5 s y liberación inmediata en `visibilitychange`/`pagehide` desde la PWA.
- **Doble ranura OTA con *rollback* automático:** Particiones `app0`/`app1` de 3 MB en 16 MB Flash (`partitions_16mb_ota.csv`). Si una actualización no se estabiliza tras 8 s de `loop()`, vuelve automáticamente a la versión anterior.
- **Watchdog de hardware (`loopWDT`):** Recuperación automática ante cualquier bloqueo.
- **Nombre discreto configurable:** Por defecto **`ENV-S304`** (BLE) y **`ENV-S304-CFG`** (Portal Wi-Fi bajo demanda a `11 dBm`).

## 2. Asignación de Pines (ESP32-S3-N16R8 + 2x CW-025 + KS100)

| Función | GPIO | Notas |
| :--- | :---: | :--- |
| **LED RGB integrado** | `RGB_BUILTIN` | Azul = BLE / Violeta = Ventana alta / Verde = Apertura / Rojo = Denegado / Ámbar = Portal OTA |
| **Pulsador interior (`BOOT`)** | `GPIO0` | Mantener **3 s** → Portal Wi-Fi + OTA · **Triple pulsación** → Ventana alta BLE |
| **Relé 1 (`LOCK` / Cerradura y Baliza)** | `GPIO4` | `CW-025` jumper `H` (activo `HIGH`, arranque limpio en `LOW`) |
| **Relé 2 (`OPEN` / Mhouse CL2)** | `GPIO5` | `CW-025` jumper `H` (contacto seco `COM`/`NO` al borne gris `OPEN`) |
| **Selector llave `KS100`** | `GPIO6` | `INPUT_PULLUP` + pull-up externa `1 kΩ` a `3V3` (**solo** apertura local) |
| **Entrada auxiliar reservada** | `GPIO7` | `INPUT_PULLUP` seguro |

### Secuencia no bloqueante de relés
`Relé 1 ON` → `150 ms` pre-retardo → `Relé 2 ON` (`500 ms`) → `Relé 2 OFF` → retención `Relé 1` (`950 ms`) → `Relé 1 OFF` (corte máximo de seguridad por hardware/software a **`2500 ms`**).

## 3. Protocolo GATT (Canal único)

- Servicio: `6f8a0001-3c91-4d52-a7e4-91b2c3d4e501`
- `CMD` (Write / WriteNR): `6f8a0002-3c91-4d52-a7e4-91b2c3d4e501`
- `EVT` (Read / Notify, respuestas JSON terminadas en `\n`): `6f8a0003-3c91-4d52-a7e4-91b2c3d4e501`

Comandos:
- `NONCE`
- `OPEN:<user_id>:<hmac64>`
- `PING:<user_id>:<hmac64>` *(test firmado sin mover relés)*
- `ADMIN:<user_id>:<cmd>:<payload>:<hmac64>` donde `<cmd>` es `PAIR_OPEN`, `PAIR_CLOSE`, `USER_LIST`, `USER_ADD`, `USER_TOGGLE`, `USER_DEL`, `SET_NAME`, `SET_CFG`, `DIAG`, `PORTAL`.

## 4. Compilación y Flasheo

### Primera instalación (obligatorio por USB para instalar particiones OTA de 16 MB)
1. **Desconecta siempre la alimentación de `5 V`** antes de enchufar el cable USB-C.
2. Compila y flashea:
   ```bash
   pio run
   pio run -t upload --upload-port /dev/ttyACM0
   pio device monitor -p /dev/ttyACM0 -b 115200
   ```
   *(En macOS sin PlatformIO global: `uvx --from platformio pio run`)*

### Actualizaciones futuras (sin cables, por OTA Wi-Fi)
1. Activa el Portal Wi-Fi manteniendo `BOOT` **3 segundos** (o desde la PWA en **Admin → Activar Portal Wi-Fi / OTA**).
2. Conéctate a la red **`ENV-S304-CFG`** (contraseña por defecto de fábrica configurable en el portal) y abre `http://192.168.4.1/`.
3. Sube `.pio/build/esp32s3/firmware.bin` en la sección **Actualización Firmware OTA**.
4. El equipo se reinicia y valida la imagen automáticamente tras 8 s estables.

## 5. Guía de Migración Limpia (desde v1)

1. **En todos los móviles Android antiguos:** Ve a **Ajustes → Bluetooth** y pulsa **Olvidar / Desvincular** sobre el antiguo dispositivo `ESP32-Access`.
2. **En la placa:** Desconecta los 5 V, flashea v2.0 por USB-C (solo esta vez para cambiar las particiones OTA) y vuelve a alimentar con 5 V.
3. **Primer administrador (Admin #1):**
   - Escribe `ADMIN_QR` en el monitor serie USB (`115200`), **o**
   - Mantén `BOOT` **3 s**, conéctate a `ENV-S304-CFG` → `http://192.168.4.1/` y escanea el **QR de Admin** desde la PWA.
4. **En la PWA (Chrome Android bajo HTTPS):**
   - Importa el QR / enlace `#import=...` de Admin #1.
   - Ve a **Revisión → Test de autenticación (PING firmado)** para validar sin abrir el portón.
   - Ve a **Admin → Añadir nuevo usuario**, elige nombre y rol, y escanea el QR resultante en cada móvil de la familia.
5. **Cambia la contraseña por defecto del Portal Wi-Fi** desde `http://192.168.4.1/` en la primera visita.

## 6. Web App PWA (`docs/`)

Alojada como sitio estático offline-first (sin backend ni datos personales en el repositorio). Cada móvil guarda únicamente su clave en `localStorage`.
