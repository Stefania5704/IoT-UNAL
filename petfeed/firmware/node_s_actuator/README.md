# 🔵 Nodo S — actuador de NutriPaw

[← Volver al proyecto](../../README.md)

Firmware Zephyr del **Nodo S**: un servidor **CoAPS** (CoAP sobre DTLS 1.2 con clave
precompartida) que abre y cierra la compuerta de comida. Está construido sobre la
infraestructura del Lab 8 del curso (Golden Master): CoAPS, limitador de peticiones y
watchdog.

| | |
|---|---|
| Placa | ESP32-C6 DevKitC (`esp32c6_devkitc/esp32c6/hpcore`) |
| Actuador | Servo de la compuerta por **PWM en GPIO22** (canal 0 del LEDC, en `petfeed.overlay`) |
| Indicador | LED RGB de la placa: muestra cuándo la compuerta está abierta |
| Red | OpenThread, unido al Border Router de la sede (dirección OMR `fdab:...`) |
| Puerto | UDP **5684** (CoAPS) |

---

## 🔌 Conexión del servo

| Cable del servo | ESP32-C6 |
|---|---|
| Señal (naranja o amarillo) | **GPIO22** |
| Alimentación (rojo) | 5V |
| Tierra (café o negro) | GND |

> ⚠️ Prueba el servo **sin compuerta ni comida** antes de montarlo. Los pulsos de cerrado
> y abierto (`CLOSED_US = 1000`, `OPEN_US = 1500` en `src/petfeed.c`) se ajustan según el servo.

---

## 📡 Recursos CoAPS (payload CBOR)

| Método | Recurso | Respuesta |
|---|---|---|
| `GET` | `/food/status` (también `/status`) | `2.05` · `{"open": bool}` |
| `PUT` / `POST` | `/act/dispense` | `2.04` · `{"open": true}`. **Se cierra solo a los 3 s.** `5.03` si está ocupado o en falla |
| `PUT` / `POST` | `/act/stop` | `2.04` · `{"open": false}`: parada de emergencia |
| `GET` | `/.well-known/core` | Lista de recursos (formato link) |

Compatibilidad con un Nodo C que coordine el dispensado: `/act/feed`, `/act/auto` y `/act/finish`.

---

## 🛡️ Protecciones

| Protección | Qué hace | Dónde |
|---|---|---|
| **Cierre automático** | Un `PUT /act/dispense` abre la compuerta y el nodo la cierra solo a los **3 s**. Ninguna apertura pasa de **5 s** | `DISPENSE_MS` y `MAX_OPEN_MS` en `src/petfeed.c` |
| **Limitador de peticiones** | Cada cliente puede enviar **8 peticiones cada 10 s**; las demás reciben `4.29 Too Many Requests` | `src/rate_limit.c`, `CONFIG_LAB_RATE_LIMIT_*` |
| **Watchdog** | Si el hilo principal o la cola de trabajo se bloquean **10 s**, el nodo se reinicia solo | `src/watchdog.c`, `CONFIG_LAB_WATCHDOG_S` |
| **Falla segura** | Si el servo no responde al cerrar, el nodo pasa a estado de falla y rechaza nuevas aperturas | `fail()` en `src/petfeed.c` |
| **DTLS-PSK** | Solo quien tiene la clave puede leer o mover la compuerta | `src/main.c` (`tls_credential_add`) |

La clave **no** está en el código: va en `secrets.conf`, que git ignora.

---

## 🚀 Compilar y flashear

```bash
source ~/zephyrproject/env.sh
cd petfeed/firmware/node_s_actuator
cp secrets.conf.example secrets.conf
west build -p always -b esp32c6_devkitc/esp32c6/hpcore . -- \
  -DEXTRA_CONF_FILE=secrets.conf -DEXTRA_DTC_OVERLAY_FILE=petfeed.overlay
west flash --esp-device /dev/ttyACM0
west espressif monitor -p /dev/ttyACM0
```

| Parte | Qué hace |
|---|---|
| `cp secrets.conf.example secrets.conf` | Crea el archivo con la clave PSK (no se sube a GitHub) |
| `-DEXTRA_CONF_FILE=secrets.conf` | Le pasa la clave al firmware |
| `-DEXTRA_DTC_OVERLAY_FILE=petfeed.overlay` | Configura el PWM del servo en GPIO22. **Obligatorio:** `CMakeLists.txt` no lo carga solo |

Compilado con la revisión de Zephyr del curso: 8,5 % de la flash y 46 % de la RAM.

---

## 🧪 Prueba rápida

Desde el monitor del **Nodo C**, que tiene el comando `coaps`:

```text
coaps get <IPv6 fdab:... del Nodo S> food/status
coaps put <IPv6 fdab:... del Nodo S> act/dispense 1
```

El primero responde `{"open": false}`. El segundo abre la compuerta, que se cierra sola a los 3 s.

---

## 📁 Archivos

| Archivo | Para qué |
|---|---|
| `src/main.c` | Arranque, LED, registro de la PSK y servidor CoAPS |
| `src/petfeed.c` | Servo, máquina de estados y recursos CoAPS |
| `src/rate_limit.c` | Limitador de peticiones por cliente |
| `src/watchdog.c` | Watchdog de tareas |
| `src/dtls_stats.c` | Cuenta los handshakes DTLS fallidos |
| `petfeed.overlay` | PWM del servo en GPIO22 |
| `Kconfig`, `prj.conf` | Opciones: PSK, límites, watchdog, OpenThread, DTLS |
| `secrets.conf.example` | Plantilla de la clave |

`src/valve.c`, `env_temp.c`, `reading.c`, `health.c` y la carpeta `sensors/` vienen del
firmware base del Lab 8 y **no se compilan** en el Nodo S (no están en `CMakeLists.txt`).
