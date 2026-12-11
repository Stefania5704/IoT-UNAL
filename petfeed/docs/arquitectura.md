# Arquitectura del sistema NutriPaw

[← Volver al proyecto](../README.md)

Este documento describe el sistema **como quedó construido**: dos nodos ESP32-C6 en una red
Thread, un Border Router OpenThread que conecta esa red con Wi-Fi, y el dashboard
`dashboard_nutripaw.py`, que consulta y controla los nodos por **CoAPS** (CoAP sobre DTLS
con clave precompartida).

---

## 1. Vista general

```mermaid
flowchart LR
    subgraph MALLA["Red Thread · 802.15.4 · CoAPS + CBOR"]
        C["🟢 Nodo C · ESP32-C6<br/>sensores<br/>⚖️ HX711 + celda · 🎛️ potenciómetro"]
        S["🔵 Nodo S · ESP32-C6<br/>actuador<br/>⚙️ servo de la compuerta (GPIO22)"]
    end

    subgraph BR["Border Router OpenThread"]
        RCP["ESP32-C6<br/>radio (RCP)"]
        HOST["ESP32-S3<br/>host + Wi-Fi"]
        RCP <-- "UART" --> HOST
    end

    DASH["💻 Dashboard web<br/>dashboard_nutripaw.py"]
    USER["👤 Cuidador"]

    C <-.-> RCP
    S <-.-> RCP
    HOST <-- "Wi-Fi · IPv6" --> DASH
    DASH --- USER
```

| Bloque | Hardware | Qué hace |
|---|---|---|
| **Nodo C** (sensores) | ESP32-C6 + celda de carga de 500 g + HX711 + potenciómetro | Mide el plato y la tolva y publica el estado en `/status` |
| **Nodo S** (actuador) | ESP32-C6 + servo por PWM en GPIO22 | Abre la compuerta de comida y la cierra sola a los 3 s; parada de emergencia a pedido |
| **Border Router** | ESP32-S3 como host con Wi-Fi + ESP32-C6 como radio (RCP), unidos por UART (firmware `lab5_border_router` y `lab5_rcp`) | Forma la red Thread, anuncia el prefijo `fdab:819c:92ef:1::/64` y enruta entre Thread y Wi-Fi ([detalles](border-router.md)) |
| **Dashboard** | PC con `dashboard_nutripaw.py` (Python + Flask, puerto 8050) | Consulta a los nodos por CoAPS, muestra los datos, verifica cada dispensado y envía la parada de emergencia ([detalles](../dashboard)) |

> **Analogía:** los nodos son empleados en una bodega sin teléfono propio. El Border Router
> es la recepción, que conecta la bodega con la calle, y el dashboard es el gerente que llama
> desde afuera para preguntar cómo va todo y dar órdenes.

---

## 2. Red

1. El Border Router forma la red Thread y comparte su dataset activo
   (`ot dataset active -x`).
2. Cada nodo entra a esa red:

   ```text
   ot factoryreset
   ot dataset set active <hex del Border Router>
   ot ifconfig up
   ot thread start
   ```

3. Con **SLAAC**, cada nodo se arma una dirección **OMR** con el prefijo
   `fdab:819c:92ef:1::/64` que anuncia el Border Router.
4. En el PC del dashboard, una ruta IPv6 manda ese prefijo a través del Border Router
   (`ip -6 route replace fdab:819c:92ef:1::/64 via <link-local del BR> dev <interfaz>`).

| Dirección | Para qué |
|---|---|
| OMR `fdab:...` | La que usa el dashboard: alcanzable desde fuera de la red Thread |
| ML-EID (prefijo mesh-local, sin `ff:fe00`) | Fija, solo dentro de la red Thread |
| RLOC (con `ff:fe00`) | Interna; cambia con el rol del nodo |

---

## 3. Seguridad: CoAPS con DTLS-PSK

Los dos nodos son **servidores CoAPS en el puerto UDP 5684** (DTLS 1.2,
`TLS_PSK_WITH_AES_128_CCM_8`, la misma configuración del Lab 6 del curso).

| Dato | Valor |
|---|---|
| Identidad PSK | `soilsense-pilot` |
| Clave PSK | `nutripaw-2026` (en `Kconfig` del firmware) |
| Puerto | UDP 5684 |
| Descubrimiento | `GET /.well-known/core` (RFC 6690) |

**Por qué cifrar:** quien pueda enviar un `PUT /act/dispense` puede vaciar la tolva o
sobrealimentar a una mascota. Con DTLS-PSK, el nodo solo acepta órdenes de quien tenga la
clave.

| Nodo | Dónde está la clave |
|---|---|
| Nodo C | En `Kconfig` del firmware (como en el Lab 6) |
| Nodo S | En `secrets.conf`, que git ignora (como en el Lab 8) |

⚠️ Todas las instalaciones comparten la misma clave de laboratorio. Para un producto hace
falta una clave por instalación.

---

## 4. Contrato de datos

Todos los payloads van en **CBOR** (Content-Format `60`, `application/cbor`).

### Nodo C (sensores) — firmware en [`firmware/petfeed_node`](../firmware/petfeed_node)

| Recurso | Método | Respuesta |
|---|---|---|
| `/status` y `/telemetry/status` | `GET` (+ Observe) | Mapa de 5 llaves, ver abajo |
| `/pet/bowl` | `GET` (+ Observe) | `{"w": float16}`: peso del plato |
| `/pet/hopper` | `GET` (+ Observe) | `{"p": uint}`: % de la tolva |
| `/act/dispense` | `GET` / `PUT {"g": n}` | Dispensado simulado en el propio nodo (pruebas por shell) |

El dashboard lee `/status`:

```text
{"plate_g": 49.1, "tank_g": 1875.0, "hx711_cal": true, "pot_ok": true, "dispensing": false}
```

| Llave | Significado |
|---|---|
| `plate_g` | Peso en el plato, en gramos (HX711). Sin calibrar, son cuentas |
| `tank_g` | Comida en la tolva, en gramos (potenciómetro, capacidad simulada de 2000 g) |
| `hx711_cal` | `true` si la báscula está calibrada **y** el HX711 respondió en los últimos 3 s |
| `pot_ok` | `true` si la última lectura del ADC del potenciómetro fue correcta |
| `dispensing` | `true` mientras hay un dispensado en curso en el nodo |

Son 57 bytes por respuesta: caben en una sola trama 802.15.4.

### Nodo S (actuador) — firmware en [`firmware/node_s_actuator`](../firmware/node_s_actuator)

| Recurso | Método | Efecto | Respuesta |
|---|---|---|---|
| `/food/status` (y `/status`) | `GET` | — | `{"open": bool}` |
| `/act/dispense` | `PUT` o `POST` | Abre la compuerta; **se cierra sola a los 3 s** | `2.04 Changed` + `{"open": true}`, o `5.03` si está ocupado o en falla |
| `/act/stop` | `PUT` o `POST` | Cierre inmediato (parada de emergencia) | `2.04 Changed` + `{"open": false}` |

Protecciones del Nodo S: ninguna apertura pasa de 5 s; un limitador permite 8 peticiones
por cliente cada 10 s (las demás reciben `4.29`); un watchdog reinicia el nodo si se bloquea
10 s.

---

## 5. Funcionamiento de punta a punta

### Monitoreo

El dashboard consulta `/telemetry/status` del Nodo C y `/food/status` del Nodo S cada
**10 s**, y cada **~250 ms** mientras hay un dispensado. En las pruebas, el monitor del Nodo C
mostró las consultas respondidas con `2.05`:

```text
<inf> coap_res: GET /status desde fd19:4e43:4969:d722:...: 2.05 (CBOR a567706c6174655f67...)
```

### Un dispensado

```mermaid
sequenceDiagram
    autonumber
    actor U as Cuidador
    participant D as Dashboard (PC)
    participant B as Border Router
    participant S as Nodo S (compuerta)
    participant C as Nodo C (sensores)

    U->>D: Pide servir comida
    D->>B: CoAPS PUT /act/dispense (Wi-Fi)
    B->>S: 802.15.4
    S-->>D: 2.04 Changed {"open": true}
    Note over S: El servo abre la compuerta
    loop cada ~250 ms
        D->>C: CoAPS GET /telemetry/status
        C-->>D: {"plate_g": ..., "tank_g": ..., ...}
    end
    Note over S: A los 3 s el Nodo S cierra solo
    D->>C: GET /telemetry/status
    C-->>D: plate_g subió: dispensado verificado
```

Si algo sale mal, la **parada de emergencia** del dashboard envía `PUT /act/stop` directo al
Nodo S.

El modo automático y el botón "servir" del dashboard se piden al Nodo C
(`POST /control/auto` y `POST /control/manual`). El firmware actual del Nodo C todavía no
expone esas rutas; mientras tanto, la orden se envía directo al Nodo S, por ejemplo desde la
consola del Nodo C con `coaps put <IPv6 del Nodo S> act/dispense 1`.

### Autodiagnóstico

Las banderas `hx711_cal` y `pot_ok` permiten saber **desde el dashboard** si un sensor dejó
de responder o quedó sin calibrar, sin ir hasta el comedero.

---

## 6. Prototipo frente a producto

| Aspecto | En el prototipo | En un producto |
|---|---|---|
| Compuerta | Servo en GPIO22, probado en banco | Mecanismo validado con comida real y cortes de energía |
| Tolva | Potenciómetro (simulado) | Sensor de nivel (ultrasonido, ToF o segunda celda) |
| Calibración de la báscula | Manual por shell (`petfeed tare` / `petfeed cal`) | Asistida desde el dashboard y guardada en flash |
| Clave PSK | Una sola para todas las instalaciones | Una por instalación, fuera del repositorio |
| Actualización de firmware | Por cable (USB) | OTA firmada |

---

## 7. Memoria del Nodo C

Compilado con la revisión de Zephyr del curso:

| | Usado | Disponible | % |
|---|---|---|---|
| Flash | 653 KB | 8 MB | 7,8 % |
| RAM | 232 KB | 509 KB | 45,5 % |
