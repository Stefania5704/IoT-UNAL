<div align="center">

# 🐾 NutriPaw

### Comedero inteligente para mascotas: cuánto comió, cuánto queda y servir a distancia

**IoT Systems Design (4201327) · Universidad Nacional de Colombia, Sede Manizales**

![ESP32-C6](https://img.shields.io/badge/MCU-ESP32--C6-E7352C)
![Zephyr](https://img.shields.io/badge/RTOS-Zephyr-7929D2)
![Thread](https://img.shields.io/badge/red-Thread%20%C2%B7%20802.15.4-1D4ED8)
![CoAPS](https://img.shields.io/badge/seguridad-CoAPS%20%C2%B7%20DTLS--PSK-0F6E56)
![Estado](https://img.shields.io/badge/estado-integrado%20con%20el%20dashboard-EF9F27)

**Equipo:** Juan David Gutiérrez Duque · Juan Diego Moreno Morales · Stefania García López

</div>

---

## 📑 Contenido

1. [¿Qué es NutriPaw?](#-qué-es-nutripaw)
2. [Arquitectura](#-arquitectura)
3. [Funcionamiento de punta a punta](#-funcionamiento-de-punta-a-punta)
4. [Hardware](#-hardware)
5. [Nodo C: conexiones](#-nodo-c-conexiones)
6. [Nodo C: cómo funciona el firmware](#-nodo-c-cómo-funciona-el-firmware)
7. [Comandos](#-comandos)
8. [Puesta en marcha](#-puesta-en-marcha)
9. [Estado del proyecto](#-estado-del-proyecto)
10. [Estructura de la carpeta](#-estructura-de-la-carpeta)
11. [Equipo](#-equipo)

---

## 🐶 ¿Qué es NutriPaw?

Quien cuida mascotas, en casa o en una guardería canina, necesita saber dos cosas sin tener
que acercarse al plato: **si el animal comió** y **si queda comida**. Hoy eso se revisa a
ojo, varias veces al día, y nadie lleva el registro.

NutriPaw mide el plato con una báscula, vigila el nivel de la tolva y permite **servir una
porción desde un dashboard**, todo por una red inalámbrica cifrada.

| Pregunta | Cómo la responde NutriPaw | En el prototipo |
|---|---|---|
| ¿Cuánta comida hay en el plato? | Celda de carga de 500 g + HX711 en el **Nodo C** | Medición real |
| ¿Cuánta comida queda en la tolva? | Sensor de nivel en el **Nodo C** | Potenciómetro (simulado) |
| ¿Cómo se sirve una porción? | Compuerta movida por un servo en el **Nodo S** | Servo por PWM en GPIO22 |
| ¿Cómo lo ve y lo controla el cuidador? | **Dashboard NutriPaw**, a través del **Border Router** | Panel web (Flask) en un PC |
| ¿Cómo se sabe que un sensor falló? | Autodiagnóstico: `hx711_cal` y `pot_ok` | Real |

---

## 🧭 Arquitectura

```mermaid
flowchart LR
    subgraph MALLA["Red Thread · 802.15.4 · CoAPS + CBOR"]
        C["🟢 Nodo C · ESP32-C6<br/>sensores"]
        S["🔵 Nodo S · ESP32-C6<br/>válvula"]
    end

    subgraph BR["Border Router OpenThread"]
        RCP["ESP32-C6<br/>radio (RCP)"]
        HOST["ESP32-S3<br/>host + Wi-Fi"]
        RCP <-- "UART" --> HOST
    end

    DASH["💻 Dashboard web<br/>dashboard_nutripaw.py"]

    C <-.-> RCP
    S <-.-> RCP
    HOST <-- "Wi-Fi · IPv6" --> DASH
```

| Bloque | Qué hace |
|---|---|
| **Nodo C** (sensores) | Mide el peso del plato (HX711) y el nivel de la tolva (potenciómetro). Publica todo en `GET /telemetry/status` (también `/status`) |
| **Nodo S** (actuador) | Mueve la compuerta con un servo: `PUT /act/dispense` la abre y **se cierra sola a los 3 s**; `PUT /act/stop` la cierra de inmediato |
| **Border Router** | ESP32-S3 + ESP32-C6 (RCP). Forma la red Thread, anuncia el prefijo `fdab:819c:92ef:1::/64` y enruta entre Thread y Wi-Fi |
| **Dashboard** | Panel web en Python: consulta a los nodos por CoAPS, muestra los datos, guarda el historial y envía las órdenes |

**Seguridad:** los dos nodos son servidores **CoAPS** (DTLS 1.2 con clave precompartida) en
el puerto **UDP 5684**, con identidad PSK `soilsense-pilot`. Solo quien tiene la clave puede
leer los datos o abrir la válvula.

| Para ver… | Abre |
|---|---|
| El diseño completo: red, seguridad, contrato CBOR, secuencia de un dispensado | 📐 [docs/arquitectura.md](docs/arquitectura.md) |
| El Nodo C (sensores) | 🟢 [firmware/petfeed_node](firmware/petfeed_node) y [docs/guia-paso-a-paso.md](docs/guia-paso-a-paso.md) |
| El Nodo S (actuador) | 🔵 [firmware/node_s_actuator](firmware/node_s_actuator) |
| El Border Router | 🌐 [docs/border-router.md](docs/border-router.md) |
| El dashboard | 💻 [dashboard](dashboard) |

---

## 🔄 Funcionamiento de punta a punta

1. **Monitoreo:** el dashboard pide `/telemetry/status` al Nodo C (en las pruebas, cada ~10 s) y
   recibe un mapa CBOR de 57 bytes:

   ```text
   {"plate_g": 49.1, "tank_g": 1875.0, "hx711_cal": true, "pot_ok": true, "dispensing": false}
   ```

2. **Servir:** el Nodo S recibe `PUT /act/dispense`, abre la compuerta y **la cierra solo a
   los 3 s** (nunca más de 5 s).
3. **Seguimiento:** durante el dispensado, el dashboard consulta cada ~250 ms y verifica
   que `plate_g` realmente suba.
4. **Parada de emergencia:** el dashboard envía `PUT /act/stop` directo al Nodo S.
5. **Diagnóstico:** si `hx711_cal` o `pot_ok` pasan a `false`, el dashboard sabe que un
   sensor falló o quedó sin calibrar, sin que nadie tenga que ir al comedero.

Evidencia del monitoreo, en el log del Nodo C:

```text
<inf> coap_res: GET /status desde fd19:4e43:4969:d722:...: 2.05 (CBOR a567706c6174655f67...)
```

---

## 🔩 Hardware

| Bloque | Componentes |
|---|---|
| **Nodo C** | ESP32-C6 · celda de carga tipo barra de 500 g · módulo HX711 · potenciómetro ≈10 kΩ · protoboard y cables |
| **Nodo S** | ESP32-C6 · servo de la compuerta por PWM en GPIO22 |
| **Border Router** | ESP32-S3 con Wi-Fi (host) · ESP32-C6 como radio (RCP) · cables UART (TX, RX, GND) |
| **Dashboard** | PC con Python 3 en la misma red que el Border Router |

Total: **3 ESP32-C6 + 1 ESP32-S3**.

---

## 🔌 Nodo C: conexiones

<p align="center">
  <img src="docs/conexiones.svg" alt="Diagrama de conexiones del Nodo C" width="760">
</p>

| Desde | Hacia | Para qué |
|---|---|---|
| HX711 **VCC** | ESP32-C6 **3V3** | Alimentación. ⚠️ Nunca 5 V: el pin DT dañaría la C6 |
| HX711 **GND** | **GND** | Tierra común |
| HX711 **DT** | **GPIO18** | Dato: HX711 → ESP32 |
| HX711 **SCK** | **GPIO19** | Reloj: ESP32 → HX711 |
| Celda **rojo / negro** | HX711 **E+ / E−** | Excitación del puente de galgas |
| Celda **blanco / verde** | HX711 **A− / A+** | Señal del canal A |
| Potenciómetro **pata 1 / pata 3** | **3V3 / GND** | Extremos del divisor de voltaje |
| Potenciómetro **cursor** | **GPIO2** (ADC1, canal 2) | Voltaje proporcional al nivel |

**Montaje de la celda:** un extremo se atornilla a la base y el otro a la plataforma del
plato, con separadores para que el centro quede en el aire y la flecha grabada apunte hacia
abajo. La celda mide porque **se dobla**; si no puede doblarse, no mide.

---

## ⚙️ Nodo C: cómo funciona el firmware

```mermaid
flowchart LR
    subgraph SENS["Sensores"]
        CELDA["⚖️ Celda de carga<br/>500 g"] --> HX["HX711<br/>ADC de 24 bits"]
        POT["🎛️ Potenciómetro<br/>nivel de la tolva"]
    end

    subgraph NODO["Nodo C · ESP32-C6 · Zephyr"]
        SC["scale.c<br/>peso del plato"]
        HO["hopper.c<br/>nivel de la tolva"]
        FE["feeder.c<br/>muestreo + shell"]
        CO["coap_res.c<br/>servidor CoAPS"]
    end

    HX -- "DT y SCK<br/>GPIO18 / GPIO19" --> SC
    POT -- "0 a 3.3 V<br/>GPIO2 · ADC1" --> HO
    SC --> FE
    HO --> FE
    FE --> CO
    CO -- "Thread · UDP 5684<br/>/status en CBOR" --> NET["Border Router<br/>→ dashboard"]
```

Un hilo de Zephyr (`sampler`) lee los dos sensores cada **500 ms**. El servidor CoAPS
entrega la última lectura a quien la pida.

### 1. Báscula del plato — `scale.c`

Zephyr no incluye driver para el HX711, así que el protocolo está implementado a mano con
dos GPIO:

1. Mientras convierte, el HX711 mantiene **DT en alto**. Cuando el dato está listo, baja DT
   (a 10 muestras/s, cada 100 ms).
2. La ESP32 genera **24 pulsos** en SCK y en cada uno lee un bit, empezando por el más
   significativo. El dato está en **complemento a dos** (puede ser negativo).
3. Un **pulso 25** le indica al HX711 que la siguiente lectura sea del canal A con ganancia 128.
4. Los pulsos se generan con las interrupciones bloqueadas: si SCK queda en alto más de
   **60 µs**, el HX711 entra en modo de bajo consumo y la lectura se pierde.

Para convertir las cuentas del HX711 en gramos se usan dos constantes:

$$
m = \frac{\text{raw} - \text{offset}}{k}
\qquad\qquad
k = \frac{\text{raw}_{\text{con peso}} - \text{offset}}{m_{\text{conocida}}}
$$

- **offset (tara):** la lectura con el plato vacío. Se toma automáticamente al encender y
  con `petfeed tare`.
- **k (factor de calibración):** cuentas por gramo. Se obtiene con `petfeed cal <g>` usando
  un objeto de peso conocido.

Cada lectura promedia 4 conversiones para reducir el ruido, y el firmware detecta si el
HX711 no responde o si su salida está saturada.

### 2. Tolva simulada — `hopper.c`

El potenciómetro es un **divisor de voltaje**: el cursor entrega un voltaje entre 0 V y
3.3 V según su posición. El ADC de la ESP32-C6 lo mide con atenuación de 12 dB, promedia 8
muestras y lo convierte a porcentaje:

$$
\text{nivel}\,(\%) = 100 \cdot \frac{V_{\text{cursor}} - 100\ \text{mV}}{3200\ \text{mV} - 100\ \text{mV}}
\qquad\text{(recortado a 0–100 \%)}
$$

Con una capacidad simulada de 2000 g, el nivel se expresa en gramos (`tank_g`). El LED RGB
de la placa también lo muestra:

| Nivel de la tolva | LED |
|---|---|
| Más de 50 % | 🟢 Verde |
| Entre 20 y 50 % | 🟡 Amarillo |
| Menos de 20 % | 🔴 Rojo |
| Dispensando | ⚪ Blanco |

### 3. Servidor CoAPS — `coap_res.c`

- `COAPS_SERVICE_DEFINE` en el puerto **5684**, con la PSK registrada mediante
  `tls_credential_add` (identidad `soilsense-pilot`, clave en `Kconfig`).
- `/status` y `/telemetry/status`: el mapa CBOR de 5 llaves que lee el dashboard.
- `/.well-known/core`: lista los recursos para el descubrimiento.
- Observe: también avisa por su cuenta cuando cambia algún valor, con un "sigo vivo" cada 45 s.

### 4. Autodiagnóstico

| Bandera | Es `true` cuando… |
|---|---|
| `hx711_cal` | La báscula está calibrada **y** el HX711 entregó una lectura en los últimos 3 s |
| `pot_ok` | La última lectura del ADC del potenciómetro fue correcta |

---

## 💻 Comandos

En la consola serie del Nodo C (`west espressif monitor`), prompt `uart:~$`:

| Comando | Qué hace |
|---|---|
| `petfeed stats` | Peso del plato, cuentas crudas, factor, nivel de la tolva y estado |
| `petfeed log on` / `off` | Imprime cada lectura (2 por segundo) |
| `petfeed tare` | El peso actual pasa a ser 0 g |
| `petfeed cal <g>` | Calibra con un peso conocido |
| `petfeed factor <k>` | Fija el factor de calibración sin recompilar |
| `petfeed dispense <g>` / `cancel` | Dispensado simulado en el propio nodo (pruebas) |
| `ot state`, `ot ipaddr`, `ot dataset ...` | Red Thread (OpenThread) |
| `coaps get <IPv6> <recurso>` | Cliente CoAPS para probar otros nodos (por ejemplo, `food/status` del Nodo S) |

---

## 🚀 Puesta en marcha

**Orden de encendido:** Border Router → Nodo C y Nodo S → dashboard.

### 1. Border Router

Firmware `lab5_border_router` (ESP32-S3) y `lab5_rcp` (ESP32-C6) del curso. En su consola,
`ot state` debe decir `leader`. Ver [docs/border-router.md](docs/border-router.md).

### 2. Nodo C (sensores)

```bash
source ~/zephyrproject/env.sh
cd petfeed/firmware/petfeed_node
west build -p always -b esp32c6_devkitc/esp32c6/hpcore .
west flash --esp-device /dev/ttyACM0
west espressif monitor -p /dev/ttyACM0
```

Guía completa (montaje, calibración, problemas comunes):
[docs/guia-paso-a-paso.md](docs/guia-paso-a-paso.md).

### 3. Nodo S (actuador)

```bash
cd petfeed/firmware/node_s_actuator
cp secrets.conf.example secrets.conf
west build -p always -b esp32c6_devkitc/esp32c6/hpcore . -- \
  -DEXTRA_CONF_FILE=secrets.conf -DEXTRA_DTC_OVERLAY_FILE=petfeed.overlay
west flash --esp-device /dev/ttyACM0
```

Detalles en [firmware/node_s_actuator](firmware/node_s_actuator).

### 4. Unir los dos nodos a la red

En la consola de cada nodo, con el dataset del Border Router (`ot dataset active -x`):

```text
ot factoryreset
ot dataset set active <hex del Border Router>
ot ifconfig up
ot thread start
```

Verificar con `ot state` (`child` o `router`) y anotar la dirección `fdab:...` de
`ot ipaddr`. Tras un reinicio solo hacen falta `ot ifconfig up` y `ot thread start`.

### 5. Dashboard

```bash
cd petfeed/dashboard
pip install -r requirements.txt
sudo ip -6 route replace fdab:819c:92ef:1::/64 via <link-local del Border Router> dev <interfaz>
python3 dashboard_nutripaw.py --host-c <IPv6 del Nodo C> --host-s <IPv6 del Nodo S>
```

Abrir **http://localhost:8050**. Detalles en [dashboard](dashboard).

---

## 📊 Estado del proyecto

- [x] **Nodo C · sensores:** driver del HX711, potenciómetro en el ADC, tara, calibración y LED de estado
- [x] **Nodo C · red y seguridad:** OpenThread con SLAAC y servidor CoAPS (DTLS-PSK) con `/telemetry/status` en CBOR
- [x] **Nodo S · actuador:** servo en GPIO22, cierre automático a los 3 s, limitador de peticiones y watchdog
- [x] **Border Router:** ESP32-S3 + ESP32-C6 (RCP), prefijo OMR `fdab:819c:92ef:1::/64`
- [x] **Dashboard:** panel web con monitoreo, historial, parada de emergencia y diagnóstico
- [x] **Integración:** el dashboard lee el Nodo C por CoAPS (respuestas `2.05` cada ~10 s)
- [ ] Nodo C: exponer `/control/auto` y `/control/manual` para el modo automático y el botón "servir" del dashboard
- [ ] Calibración repetible de la báscula (montaje en voladizo) y guardada en el equipo
- [ ] Reconexión automática a Thread después de un corte de luz
- [ ] Clave por instalación y actualización de firmware remota (OTA)

<!--
  📸 EVIDENCIAS: cuando tengas fotos o capturas, guárdalas en docs/img/ y descomenta:
  ![Montaje del Nodo C](docs/img/montaje.jpg)
  ![Dashboard NutriPaw](docs/img/dashboard.png)
  ![Log del Nodo C respondiendo /status](docs/img/log-status.png)
-->

---

## 📁 Estructura de la carpeta

```text
petfeed/
├── README.md                     ← estás aquí
├── docs/
│   ├── arquitectura.md           sistema completo: red, seguridad, contrato CBOR, secuencias
│   ├── border-router.md          Border Router: hardware, red, verificación y rutas
│   ├── conexiones.svg            diagrama de conexiones del Nodo C
│   └── guia-paso-a-paso.md       Nodo C: montaje, compilación, calibración y problemas comunes
├── dashboard/                    panel web (Python + Flask)
│   ├── dashboard_nutripaw.py
│   ├── coaps.py                  cliente CoAP sobre DTLS-PSK
│   └── requirements.txt
└── firmware/
    ├── node_s_actuator/          firmware Zephyr del Nodo S (servo, ESP32-C6)
    └── petfeed_node/             firmware Zephyr del Nodo C (sensores, ESP32-C6)
        ├── CMakeLists.txt
        ├── prj.conf              opciones de Zephyr (ADC, GPIO, shell, LED, OpenThread, CoAPS)
        ├── Kconfig               identidad y clave PSK
        ├── boards/
        │   └── esp32c6_devkitc_hpcore.overlay   pines del HX711, canal del ADC y LED
        ├── sections-ram.ld       lista de recursos CoAP (como en los labs)
        ├── usb_console.conf      consola por USB (solo Super Mini)
        ├── usb_console.overlay
        └── src/
            ├── app.h             interfaz entre módulos
            ├── main.c            arranque, LED RGB y servidor CoAPS
            ├── scale.c           driver del HX711 y báscula
            ├── hopper.c          potenciómetro → nivel de la tolva
            ├── feeder.c          hilo de muestreo, dispensado simulado y comandos
            ├── coap_res.c        servidor CoAPS: /status, /pet/bowl, /pet/hopper, /act/dispense
            └── coaps_client.c    comando "coaps get" para probar (del Lab 6)
```

---

## 👥 Equipo

| Integrante |
|---|
| Juan David Gutiérrez Duque |
| Juan Diego Moreno Morales |
| Stefania García López — [@Stefania5704](https://github.com/Stefania5704) |

Proyecto final de **IoT Systems Design (4201327)**, Universidad Nacional de Colombia, Sede
Manizales, basado en la estructura del
[repositorio del curso](https://github.com/saacifuentesmu/4201327-iot_systems_design).
