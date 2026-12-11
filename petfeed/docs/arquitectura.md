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
        S["🔵 Nodo S · ESP32-C6<br/>actuador<br/>💡 válvula (LED en GPIO22)"]
    end

    subgraph BR["Border Router OpenThread"]
        RCP["ESP32-C6<br/>radio (RCP)"]
        HOST["ESP32-C3<br/>host + Wi-Fi"]
        RCP <-- "UART" --> HOST
    end

    DASH["💻 dashboard_nutripaw.py<br/>(PC en la misma red Wi-Fi)"]
    USER["👤 Cuidador"]

    C <-.-> RCP
    S <-.-> RCP
    HOST <-- "Wi-Fi · IPv6" --> DASH
    DASH --- USER
```

| Bloque | Hardware | Qué hace |
|---|---|---|
| **Nodo C** (sensores) | ESP32-C6 + celda de carga de 500 g + HX711 + potenciómetro | Mide el plato y la tolva y publica el estado en `/status` |
| **Nodo S** (actuador) | ESP32-C6 + LED en GPIO22 | Simula la válvula del dispensador: la abre y la cierra cuando el dashboard lo ordena |
| **Border Router** | ESP32-C6 como radio (RCP) + ESP32-C3 como host con Wi-Fi, unidos por UART | Forma la red Thread, anuncia el prefijo `fdab::/64` y enruta entre Thread y Wi-Fi |
| **Dashboard** | PC con `dashboard_nutripaw.py` | Consulta a los nodos por CoAPS, muestra los datos y envía las órdenes de dispensar |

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

3. Con **SLAAC**, cada nodo se arma una dirección **OMR** con el prefijo `fdab:...` que
   anuncia el Border Router. Con esa dirección, el dashboard llega al nodo desde la red Wi-Fi.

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

⚠️ La clave está escrita en el firmware, como en el Lab 6. Sirve para el prototipo; para un
producto debe salir del repositorio (una clave por instalación, como plantea el Lab 8).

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

### Nodo S (actuador)

| Recurso | Método | Efecto | Respuesta |
|---|---|---|---|
| `/food/status` (y `/status`) | `GET` | — | `{"open": bool}` |
| `/act/dispense` | `PUT` o `POST` | Abre la válvula (LED encendido) | `2.04 Changed` + `{"open": true}` |
| `/act/stop` | `PUT` | Cierre inmediato (parada de emergencia) | `2.04 Changed` + `{"open": false}` |

---

## 5. Funcionamiento de punta a punta

### Monitoreo

El dashboard consulta `/status` del Nodo C periódicamente. En las pruebas, el monitor del
nodo mostró una consulta cada **~10 s**, todas respondidas con `2.05`:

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
    participant S as Nodo S (válvula)
    participant C as Nodo C (sensores)

    U->>D: Pide servir comida
    D->>B: CoAPS PUT /act/dispense (Wi-Fi)
    B->>S: 802.15.4
    S-->>D: 2.04 Changed {"open": true}
    Note over S: LED encendido = válvula abierta
    loop cada ~10 s
        D->>C: CoAPS GET /status
        C-->>D: {"plate_g": ..., "tank_g": ..., ...}
    end
    D->>S: CoAPS PUT /act/stop
    S-->>D: 2.04 Changed {"open": false}
```

El cierre lo ordena el dashboard: puede ser manual (parada de emergencia) o al llegar a la
porción, según la lógica de `dashboard_nutripaw.py`.

### Autodiagnóstico

Las banderas `hx711_cal` y `pot_ok` permiten saber **desde el dashboard** si un sensor dejó
de responder o quedó sin calibrar, sin ir hasta el comedero.

---

## 6. Prototipo frente a producto

| Aspecto | En el prototipo | En un producto |
|---|---|---|
| Válvula | LED en GPIO22 | Motor o solenoide con driver |
| Tolva | Potenciómetro (simulado) | Sensor de nivel (ultrasonido, ToF o segunda celda) |
| Calibración de la báscula | Manual por shell (`petfeed tare` / `petfeed cal`) | Asistida desde el dashboard y guardada en flash |
| Clave PSK | Una sola, escrita en el firmware | Una por instalación, fuera del repositorio |
| Actualización de firmware | Por cable (USB) | OTA firmada |

---

## 7. Memoria del Nodo C

Compilado con la revisión de Zephyr del curso:

| | Usado | Disponible | % |
|---|---|---|---|
| Flash | 653 KB | 8 MB | 7,8 % |
| RAM | 232 KB | 509 KB | 45,5 % |
