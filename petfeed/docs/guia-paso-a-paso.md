# Guía paso a paso — PetFeed fase 1

[← Volver al proyecto](../README.md)

Firmware Zephyr para la ESP32-C6 del dispensador de comida para mascotas. En esta fase
**no usa radio**: solo lee los dos sensores y simula el dispensado desde el shell. La fase 2
agrega el enlace con la ESP32-C3.

| Qué simula | Con qué | Dónde en el código |
|---|---|---|
| Peso de la comida servida en el plato | Celda de carga de 500 g + módulo HX711 | `firmware/petfeed_node/src/scale.c` |
| Cantidad de comida que queda en la tolva | Potenciómetro en el ADC | `firmware/petfeed_node/src/hopper.c` |
| El motor del dispensador | LED RGB de la placa en blanco | `firmware/petfeed_node/src/feeder.c`, `main.c` |

Base: la estructura del `firmware/lab4_sensors` del curso (hilo de muestreo, comandos de
shell propios, overlay de devicetree), compilado con la revisión de Zephyr que fija el `west.yml` del curso (`2f0bc11`).

---

## 1. Materiales

- 1 ESP32-C6 (DevKitC-1, DevKitM-1 o Super Mini) y su cable USB-C
- 1 kit celda de carga 500 g + módulo HX711 (el verde, con 4 cables: rojo, negro, blanco, verde)
- 1 potenciómetro (10 kΩ es lo típico; sirve cualquiera entre 1 kΩ y 100 kΩ)
- Protoboard y cables jumper macho-macho
- Para montar la celda: 2 tablitas o acrílicos, tornillos M4/M5 (los del kit o comprados) y
  2 separadores o arandelas gruesas
- Un objeto de peso conocido entre 100 g y 400 g (pésalo en una báscula de cocina)
- Cautín y soldadura, para soldar la regleta de pines al HX711

## 2. Conexiones

> **Regla de oro: todo se alimenta de 3V3, nunca de 5V.** Si el HX711 se alimenta con 5 V, su
> pin DT saca 5 V y daña el GPIO de la ESP32-C6. Y todas las tierras (GND) deben ir juntas.

### 2.1 Celda de carga → módulo HX711 (lado de los tornillos/pads "E/A/B")

| Cable de la celda | Pin del HX711 | Qué es |
|---|---|---|
| Rojo | **E+** | Excitación + (alimentación del puente de galgas) |
| Negro | **E−** | Excitación − |
| Blanco | **A−** | Señal − del canal A |
| Verde | **A+** | Señal + del canal A |
| — | B−, B+ | Sin conectar (canal B, no se usa) |

Si al poner peso la lectura **baja** en vez de subir, intercambia blanco y verde (A− ↔ A+),
o voltea la celda.

### 2.2 Módulo HX711 → ESP32-C6 (lado de los 4 pines GND/DT/SCK/VCC)

| Pin del HX711 | Pin de la ESP32-C6 | Para qué |
|---|---|---|
| VCC | **3V3** | Alimentación (2.6–5.5 V; usamos 3.3 V) |
| GND | **GND** | Tierra común |
| DT (o DOUT) | **GPIO18** | Dato: el HX711 → la ESP32 |
| SCK (o PD_SCK) | **GPIO19** | Reloj: la ESP32 → el HX711 |

### 2.3 Potenciómetro → ESP32-C6

| Pata del potenciómetro | Pin de la ESP32-C6 |
|---|---|
| Extremo 1 | **3V3** |
| Central (cursor) | **GPIO2** (canal 2 del ADC1) |
| Extremo 2 | **GND** |

Si al girar a la derecha el nivel baja en vez de subir, intercambia los dos extremos.

### 2.4 Cómo repartir 3V3 y GND

La placa tiene un solo pin de 3V3. Llévalo a la línea **roja (+)** de la protoboard y un GND a la
línea **azul (−)**; de ahí salen VCC del HX711 y un extremo del potenciómetro (3V3), y GND del
HX711 y el otro extremo (GND).

### 2.5 Pines que NO debes usar

GPIO8 y GPIO9 (arranque y LED RGB), GPIO12/13 (USB), GPIO16/17 (UART de la consola). Si
cambias de pin, edita `boards/esp32c6_devkitc_hpcore.overlay`. El potenciómetro debe ir en
GPIO0–GPIO6, los únicos pines con ADC en la C6 (GPIOn = canal n del ADC1).

## 3. Montaje mecánico de la celda

La celda mide fuerza porque **se dobla** un poquito; si no puede doblarse, no mide.

1. Atornilla **un extremo** de la barra a una base (los dos agujeros de un lado).
2. Atornilla el **otro extremo** a la plataforma donde irá el plato.
3. Pon separadores entre barra y base y entre barra y plataforma, para que la parte del medio
   quede en el aire.
4. La **flecha** grabada en la barra debe apuntar **hacia abajo** (dirección del peso).
5. No presiones ni toques el centro blanco (ahí están las galgas pegadas).

Sin montar, apretando la barra con los dedos, sirve para ver que los números cambian, pero no
para calibrar.

## 4. Compilar y flashear (Ubuntu)

El proyecto se compila desde cualquier carpeta: solo necesita la instalación de Zephyr del
curso (`~/zephyrproject`). En una terminal nueva:

```bash
source ~/zephyrproject/env.sh                       # activa west y Zephyr (cada terminal nueva)
cd ~/IoT-UNAL/petfeed/firmware/petfeed_node         # ajusta si clonaste en otra ruta
```

**DevKitC-1 o DevKitM-1** (conecta el puerto **UART**, aparece como `/dev/ttyUSB0`):

```bash
west build -p always -b esp32c6_devkitc/esp32c6/hpcore .
west flash
west espressif monitor          # Ctrl+] para salir
```

**Super Mini** (solo tiene puerto USB, aparece como `/dev/ttyACM0`):

```bash
west build -p always -b esp32c6_devkitc/esp32c6/hpcore . -- \
    -DEXTRA_CONF_FILE=usb_console.conf -DEXTRA_DTC_OVERLAY_FILE=usb_console.overlay
west flash
west espressif monitor -p /dev/ttyACM0
```

Qué hace cada comando:

| Comando | Qué hace |
|---|---|
| `west build -p always` | Compila desde cero (`-p always` borra la compilación anterior) |
| `-b esp32c6_devkitc/esp32c6/hpcore` | La placa destino (la misma para las 3 versiones de la C6, como en los labs) |
| `.` | El proyecto es la carpeta actual |
| `-- -DEXTRA_...` | Agrega el overlay y la config que pasan la consola al USB nativo |
| `west flash` | Graba el firmware en la placa |
| `west espressif monitor` | Abre la consola serie: ves los logs y escribes comandos |

Si `west flash` se queda colgado: mantén **BOOT**, toca **RESET**, suelta **BOOT** y repite.
Si dice `Permission denied: /dev/ttyUSB0`: `sudo usermod -aG dialout $USER` y abre otra terminal
(o reinicia la sesión).

## 5. Probar paso a paso

**Enciende con el plato vacío**: al arrancar se hace la tara automática.

### 5.1 Arranque

Debes ver algo así:

```
*** Booting Zephyr OS ***
<inf> petfeed: PetFeed nodo sensor listo. Comandos: ...
<inf> scale: Tara: offset = 84213 cuentas
<inf> feeder: Tara automática hecha (deja el plato vacío al encender)
<wrn> feeder: Báscula SIN calibrar: "grams" muestra cuentas. Usa: petfeed cal <g>
```

### 5.2 Ver los sensores

```
uart:~$ petfeed stats
plato:    12.0 cuentas (raw 84225, offset 84213, hace 210 ms)
factor:   0.000 cuentas/g (SIN calibrar)
lecturas: 18, fallidas 0
tolva:    63.2 % = 1264 g (2059 mV)
estado:   en espera
```

`petfeed log on` imprime cada lectura (2 por segundo); `petfeed log off` la detiene. Con el log
encendido:

- Aprieta suavemente la plataforma: `raw` debe **subir** varios miles.
- Gira el potenciómetro de un extremo al otro: los `mV` deben ir de ~0 a ~3200 y el `%` de 0 a 100.
  El LED cambia: verde (>50 %), amarillo (20–50 %), rojo (<20 %).

### 5.3 Calibrar la báscula

1. Plato vacío: `petfeed tare`
2. Pon tu peso conocido (ejemplo: 200 g) y escribe `petfeed cal 200`
3. Responde algo como:

   ```
   Factor = 1043.512 cuentas/g
   Para que no se pierda al reiniciar, pon en src/scale.c:
     #define CAL_COUNTS_PER_G 1043.512f
   ```

4. Copia ese `#define` en `src/scale.c` (reemplaza el `0.0f`), compila y flashea otra vez.
5. Comprueba: quita y pon el peso; `petfeed stats` debe mostrar ~0 g y ~200 g.

**Antes de calibrar, deja la placa encendida 3–5 minutos** y haz la tara justo antes de
`cal`. Al calentarse, la lectura en vacío se corre un poco (deriva). En las primeras pruebas
se corrió ~450 cuentas en 5 minutos, que es normal en estas celdas.

**Si no tienes un objeto de peso conocido, usa agua:** 1 mL de agua pesa ≈ 1 g.

1. Pon un vaso **vacío** en el plato y escribe `petfeed tare`. El vaso queda descontado.
2. Mide 200 mL de agua con una jeringa (por ejemplo, 10 veces 20 mL) o una taza medidora, y
   viértelos en el vaso.
3. Escribe `petfeed cal 200`.

La precisión depende de lo bien que midas el agua: una jeringa da mejor resultado que una
taza. También sirve un producto sellado que diga su peso neto, sabiendo que el empaque le
suma unos gramos.

### 5.4 Simular un dispensado

```
uart:~$ petfeed dispense 50
Dispensando 50.0 g (plato en 0.3 g). LED blanco = motor encendido.
Simulación: echa comida en el plato hasta que el LED cambie.
```

Echa comida poco a poco. Cuando el plato sube 50 g (±2 g):

```
<inf> feeder: Dispensado completo: 49.1 g de 50.0 g en 8.4 s
```

Si pasan 60 s sin llegar, se aborta con "INCOMPLETO". Con la tolva por debajo de 10 % (gira el
potenciómetro al mínimo) el dispensado se rechaza. `petfeed cancel` lo detiene.

### 5.5 Todos los comandos

| Comando | Hace |
|---|---|
| `petfeed stats` | Peso, cuentas crudas, factor, nivel de la tolva y estado |
| `petfeed log on` / `off` | Imprimir cada lectura |
| `petfeed tare` | El peso actual pasa a ser 0 g |
| `petfeed cal <g>` | Calibrar con un peso conocido (después de la tara) |
| `petfeed factor <n>` | Poner el factor a mano, sin recompilar |
| `petfeed dispense <g>` | Servir una porción (simulada) |
| `petfeed cancel` | Cancelar el dispensado |

## 6. Ajustes en el código

| Qué | Dónde | Valor inicial |
|---|---|---|
| Factor de calibración | `CAL_COUNTS_PER_G` en `src/scale.c` | 0 (sin calibrar) |
| mV de tolva vacía / llena | `POT_MV_EMPTY`, `POT_MV_FULL` en `src/hopper.c` | 100 / 3200 |
| Capacidad simulada de la tolva | `HOPPER_CAPACITY_G` en `src/hopper.c` | 2000 g |
| Periodo de muestreo | `SAMPLE_MS` en `src/feeder.c` | 500 ms |
| Tolva mínima para dispensar | `HOPPER_MIN_PCT` en `src/feeder.c` | 10 % |
| Tiempo máximo de dispensado | `DISPENSE_TIMEOUT_S` en `src/feeder.c` | 60 s |

## 7. Problemas comunes

| Síntoma | Causa probable | Solución |
|---|---|---|
| `HX711 no responde: revisa VCC, GND, DT...` | Sin alimentación, DT/SCK sueltos o cruzados | Revisa la tabla 2.2. DT→GPIO18, SCK→GPIO19 |
| `HX711 saturado` | Cables de la celda sueltos o mal puestos | Revisa la tabla 2.1; suelda o ajusta los tornillos |
| `raw` salta miles de cuentas sin tocar nada | Pines del HX711 sin soldar, celda sin montar o cables largos | Suelda la regleta, monta la celda, acorta cables |
| El peso baja al poner comida | A+ y A− intercambiados o celda al revés | Intercambia blanco y verde, o voltea la celda |
| El peso "se corre" con el tiempo (deriva) | Normal en los primeros minutos | Espera 2–3 min encendida y vuelve a tarar |
| La tolva no llega a 0 % o 100 % | El pot no llega a los extremos de voltaje | Mira los mV en los extremos y ajusta `POT_MV_EMPTY` / `POT_MV_FULL` |
| La tolva no cambia al girar | El cursor no está en GPIO2 | La pata central va a GPIO2 |
| No sale nada por la consola (Super Mini) | Compilado sin `usb_console` | Usa el comando de la Super Mini (sección 4) |

## 8. Fase 2a: unir el nodo a la red Thread

Desde la fase 2a el firmware incluye **OpenThread** (comandos `ot ...`) y un **servidor
CoAP** con tres recursos: `/pet/bowl`, `/pet/hopper` y `/act/dispense`.

### 8.1 Entrar a la red

Todas las placas de la red deben tener **el mismo dataset**: canal, PAN ID, Extended PAN ID,
clave de red y prefijo. Escribe los comandos uno por uno en el monitor (`uart:~$`). Cada uno
debe responder `Done`:

```text
ot thread stop
ot ifconfig down
ot dataset clear
ot dataset channel <canal>
ot dataset panid <0x....>
ot dataset extpanid <16 hex>
ot dataset networkkey <32 hex>
ot dataset meshlocalprefix <prefijo>::
ot dataset commit active
ot ifconfig up
ot thread start
```

| Comando | Qué hace |
|---|---|
| `ot thread stop` / `ot ifconfig down` | Apaga Thread y la interfaz de radio para poder cambiar la configuración |
| `ot dataset clear` | Borra el borrador del dataset |
| `ot dataset channel` | Canal 802.15.4 (11–26). Todas las placas en el mismo |
| `ot dataset panid` / `extpanid` | Identificadores de la red, como el "nombre" del Wi-Fi |
| `ot dataset networkkey` | Clave de 128 bits que cifra la red, como la contraseña del Wi-Fi |
| `ot dataset meshlocalprefix` | Prefijo IPv6 de las direcciones internas de la red |
| `ot dataset commit active` | Guarda el borrador como dataset activo (queda en la flash) |
| `ot ifconfig up` / `ot thread start` | Enciende la radio y se une a la red, o la crea si nadie la tiene |

⚠️ **No subas la clave de red a GitHub.** Es la contraseña de su red Thread.

### 8.2 Comprobar

```text
ot state        → child, router o leader (si dice detached, aún no encuentra a nadie)
ot ipaddr       → direcciones IPv6 del nodo
```

En el log también aparece `Rol Thread: ...` cada vez que cambia. La dirección que conviene
compartir con las otras placas es la que empieza con el prefijo mesh-local y **no** contiene
`ff:fe00` (la ML-EID, que no cambia aunque cambie el rol).

### 8.3 Nodo C para el dashboard NutriPaw (CoAPS)

El servidor del nodo es **CoAPS**: CoAP cifrado con DTLS 1.2 y una clave precompartida
(PSK), en el **puerto UDP 5684**, igual que el Lab 6.

| Dato | Valor (en `Kconfig`) |
|---|---|
| Identidad PSK | `soilsense-pilot` |
| Clave PSK | `nutripaw-2026` (hex `6e757472697061772d32303236`) |

Recurso para el dashboard: **`/status`** (también responde en **`/telemetry/status`**),
`GET` y Observe, CBOR (Content-Format 60):

```text
{"plate_g": 49.1, "tank_g": 1875.0, "hx711_cal": true, "pot_ok": true, "dispensing": false}
```

| Llave | Qué es |
|---|---|
| `plate_g` | Peso del plato (gramos; si `hx711_cal` es `false`, son cuentas sin calibrar) |
| `tank_g` | Comida en la tolva, en gramos (potenciómetro) |
| `hx711_cal` | `true` si la báscula está calibrada **y** el HX711 entregó una lectura en los últimos 3 s |
| `pot_ok` | `true` si la última lectura del ADC del potenciómetro fue correcta |
| `dispensing` | `true` mientras hay un dispensado en curso |

Siguen disponibles `/pet/bowl`, `/pet/hopper` y `/act/dispense`, y `GET /.well-known/core`
lista todos los recursos.

### 8.4 Probar desde otra placa

⚠️ Con CoAPS, **`ot coap get` ya no funciona**: no cifra. Hay que usar el comando `coaps`,
que viene en este firmware y en los del Lab 6. La otra placa debe tener **la misma PSK**:

```text
coaps get <IPv6 del nodo C> status
coaps get <IPv6 del nodo C> .well-known/core
```

Cada comando imprime cuánto tardó el handshake DTLS, el código (`2.05`) y el payload en
hexadecimal. En el monitor del nodo C aparece `GET /status desde ...: 2.05`.

Si la otra placa tiene otra PSK, cámbiala sin recompilar con `coaps key nutripaw-2026`.

