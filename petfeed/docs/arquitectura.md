# Arquitectura del sistema PetFeed

[← Volver al proyecto](../README.md)

> **Estado:** diseño de la fase 2, acordado con el profesor: **3 ESP32-C6 + 1 ESP32-C3**, con el
> enlace UART entre una C6 dedicada (radio) y la C3. La fase 1 (nodo sensor) ya funciona en
> placa. Los puntos marcados con ❓ siguen abiertos.

---

## 1. Vista general

```mermaid
flowchart LR
    subgraph THREAD["Red Thread · 802.15.4 · CoAP + CBOR"]
        S["① Nodo sensor<br/>ESP32-C6<br/>⚖️ celda · 🎛️ pot · 💡 LED"]
        C["② Cliente<br/>ESP32-C6"]
        R["③ Radio (RCP)<br/>ESP32-C6"]
    end

    H["④ Host + web<br/>ESP32-C3"]
    P["📱 Navegador<br/>(celular o PC)"]

    S <-.-> C
    S <-.-> R
    R <-- "UART · Spinel<br/>3 cables" --> H
    H <-- "Wi-Fi · HTTP" --> P
```

| # | Placa | Rol | Firmware | Base en el curso |
|---|---|---|---|---|
| ① | ESP32-C6 | **Nodo sensor (S):** mide el plato y la tolva, ejecuta los dispensados y los publica como recursos CoAP | `petfeed_node` + OpenThread + servidor CoAP | Fase 1 + `lab3_coap` / `lab4_sensors` |
| ② | ESP32-C6 | **Cliente (C):** consulta al nodo y le envía órdenes por CoAP | OpenThread + cliente CoAP | El "C" de los Labs 3–4 |
| ③ | ESP32-C6 | **Radio (RCP):** solo transmite y recibe tramas 802.15.4; no tiene lógica propia | `lab5_rcp` del curso, **sin cambios** | Lab 5 |
| ④ | ESP32-C3 | **Host + servidor web:** corre OpenThread usando la radio de ③, lee al nodo por CoAP y muestra los datos en una página por Wi-Fi | OpenThread (host) + Wi-Fi + servidor HTTP | Labs 0 y 5 |

> **Analogía:** ③ y ④ son una sola "persona" en dos cuerpos. ③ es el oído y la boca (la
> radio Thread) y ④ es el cerebro (decide qué preguntar y lo muestra en la web). El cable
> UART es el nervio que los une.

---

## 2. Por qué la ③ y la ④ trabajan juntas

- La **ESP32-C3 no tiene radio 802.15.4**: por sí sola no puede hablar Thread.
- La **ESP32-C6 sí la tiene**. Con el firmware `lab5_rcp` se convierte en un **RCP**
  (*Radio Co-Processor*): solo maneja la radio y le pasa cada trama a la C3 por UART, con el
  protocolo **Spinel**.
- La C3 corre la pila OpenThread completa como **host**. Para el resto de la red, el par
  ③ + ④ es **un nodo Thread más**.
- Es la misma arquitectura del Border Router del Lab 5 (ESP32-S3 + C6 RCP), cambiando la S3
  por una C3.

### ⚠️ La C3 no puede ser un Border Router completo

Compilando con la revisión de Zephyr del curso (`2f0bc11`):

| Firmware en la ESP32-C3 | SRAM usada (IRAM + DRAM, de 378 KB) | Resultado |
|---|---|---|
| `lab5_border_router` completo del curso | — | ❌ No cabe: faltan **136 KB** |
| Host reducido: OpenThread FTD + CoAP + Wi-Fi + HTTP | ~346 KB (91 %) | ✅ Compila |
| Host reducido con OpenThread **MTD** | ~338 KB (89 %) | ✅ Compila, con ~8 KB más de margen |

El curso lo explica en su propia configuración: en la S3, OpenThread tiene que ir en la PSRAM
porque la RAM interna no alcanza junto al Wi-Fi, y la C3 no tiene PSRAM.

**Decisión:** la C3 corre **solo** lo que el proyecto usa: OpenThread como MTD (nodo final,
no router), cliente CoAP, Wi-Fi y un servidor HTTP pequeño. No hace border routing, NAT64,
DNS, SRP ni commissioning.

**Riesgo:** compilar no garantiza que funcione, porque el Wi-Fi y OpenThread también piden
memoria mientras corren. Es lo primero que se prueba en la fase 2b. Si falla por memoria,
las alternativas son reducir buffers o usar una ESP32-S3 como en el Lab 5.

---

## 3. Cableado ③ ↔ ④ (igual que el Lab 5)

| ③ ESP32-C6 (RCP) | ④ ESP32-C3 (host) |
|---|---|
| GPIO5 (TX) | GPIO4 (RX) |
| GPIO4 (RX) | GPIO5 (TX) |
| GND | GND |

- UART1 a **460 800 baudios**, como `lab5_rcp`.
- TX de una placa va al RX de la otra (**cruzados**).
- ⚠️ **Conecta primero la C6 al USB**, después la C3. Como advierte la SOP-05, una placa sin
  alimentación se puede encender "de rebote" por su pin RX y reiniciar en bucle.
- Cada placa tiene su propio cable USB (alimentación y consola).

---

## 4. Contrato de datos: recursos CoAP del nodo sensor

Mismo estilo que [`docs/api.md`](https://github.com/saacifuentesmu/4201327-iot_systems_design/blob/main/docs/api.md)
del curso: Content-Format `60` (`application/cbor`) y claves de una letra para que cada
mensaje quepa en una trama 802.15.4. Los usan tanto el cliente ② como el host ④.

### `/pet/bowl` — peso en el plato

| | |
|---|---|
| **Métodos** | `GET`, `GET` + Observe |
| **Payload** | `{"w": float16}`, gramos, siempre 6 bytes |
| **Política Observe** | notificación NON si el peso cambia más de 2 g; CON de "sigo vivo" cada 45 s |

```
A1            mapa, 1 par
61 77         texto de 1 byte: "w"
F9 hh ll      float de media precisión (IEEE 754), big-endian
```

Ejemplo: 50.0 g → `A1 61 77 F9 52 40`

### `/pet/hopper` — nivel de la tolva

| | |
|---|---|
| **Métodos** | `GET`, `GET` + Observe |
| **Payload** | `{"p": uint}`, porcentaje entero 0–100 |
| **Política Observe** | notificación si el nivel cambia 5 puntos o más |

Ejemplo: 72 % → `A1 61 70 18 48`

### `/act/dispense` — dispensador (como `/act/valve` del curso)

| Método | Payload de la petición | Respuesta |
|---|---|---|
| `GET` (+ Observe) | — | `{"s": uint, "r": float16}`: estado (`0` en espera, `1` dispensando) y gramos servidos en el último dispensado |
| `PUT` (CON) | `{"g": uint}`: gramos a servir, 1–400 | `2.04 Changed` si empezó · `4.00 Bad Request` si `g` está fuera de rango · `5.03 Service Unavailable` si la tolva está vacía, la báscula sin calibrar o ya hay un dispensado en curso |

---

## 5. La página web (en la ESP32-C3)

La C3 se conecta al hotspot por Wi-Fi y sirve la página en `http://<IP de la C3>/`. El
celular debe estar en la misma red.

| Ruta | Método | Qué hace |
|---|---|---|
| `/` | GET | Devuelve la página HTML |
| `/api/state` | GET | Devuelve el último estado conocido en JSON: `{"bowl":49.1,"hopper":72,"state":0,"last":49.1,"age":3}` |
| `/api/dispense` | POST `{"g":50}` | Hace el `PUT /act/dispense` al nodo y responde si el nodo lo aceptó |

La C3 mantiene ese estado actualizado observando (Observe) los tres recursos del nodo. La
página consulta `/api/state` cada 2 s y muestra:

- ⚖️ el **peso del plato** en gramos;
- 🛢️ una **barra de nivel de la tolva**, con los mismos colores del LED;
- 🔄 el **estado** (en espera o dispensando) y el último dispensado;
- 🍽️ un botón **"Servir"** con un campo de gramos;
- ⚠️ un aviso de **"nodo desconectado"** si `age` pasa de 60 s.

---

## 6. Un dispensado de punta a punta

```mermaid
sequenceDiagram
    autonumber
    actor U as Persona (celular)
    participant H as ④ ESP32-C3 (host + web)
    participant R as ③ ESP32-C6 (RCP)
    participant S as ① ESP32-C6 (nodo)

    U->>H: POST /api/dispense {"g":50} (Wi-Fi)
    H->>R: trama CoAP PUT /act/dispense (UART · Spinel)
    R->>S: 802.15.4
    S-->>R: 2.04 Changed
    R-->>H: UART · Spinel
    H-->>U: 200 OK
    Note over S: LED blanco, cae la comida
    S-)R: Observe /pet/bowl (el peso sube)
    S-)R: Observe /act/dispense {"s":0,"r":49.1}
    R-)H: UART · Spinel
    U->>H: GET /api/state (cada 2 s)
    H-->>U: plato 49.1 g · último dispensado 49.1 g
```

El cliente ② puede hacer lo mismo desde su shell (`GET` y `PUT` por CoAP), como el C de
los Labs 3–4. Así el nodo atiende a **dos clientes** a la vez.

---

## 7. Plan de implementación

| Fase | Qué se construye | Cómo se comprueba | Estado |
|---|---|---|---|
| **1** | Nodo sensor: HX711, potenciómetro, dispensado simulado | Shell `petfeed ...` | ✅ En placa (falta calibrar) |
| **2a** | ① con OpenThread y los 3 recursos CoAP; ② en la misma red | Desde ②: `GET /pet/bowl` y `PUT /act/dispense` | ⬜ |
| **2b** | ③ con `lab5_rcp`; ④ como host OpenThread que entra a la red | En ④: `ot rcp version`, `ot state` y un `GET /pet/bowl` | ⬜ |
| **2c** | ④ con Wi-Fi y la página web | Abrir la página desde el celular | ⬜ |
| **2d** | Pruebas de punta a punta: latencia del botón, nodo apagado, tolva vacía, RAM libre en la C3 | Medidas para el informe | ⬜ |

Cada fase se prueba sola antes de pasar a la siguiente. En la 2b se verifica primero que la
C3 tenga memoria suficiente funcionando, antes de agregarle la web.

---

## 8. Decisiones abiertas

- [ ] ❓ ¿Qué hace el cliente ② además de consultar? Por ejemplo, programar comidas a horas fijas.
- [ ] ❓ ¿Qué canal Thread asigna el profesor al equipo? (en el curso: 15, 20, 25 o 26)
- [ ] ❓ ¿Hace falta seguridad en esta fase (DTLS en CoAP, contraseña en la página)?
- [x] Enlace UART entre una C6 dedicada (RCP) y la C3 — **confirmado por el profesor**
