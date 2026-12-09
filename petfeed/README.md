<div align="center">

# 🐾 PetFeed

### Dispensador inteligente de comida para mascotas

**IoT Systems Design (4201327) · Universidad Nacional de Colombia, Sede Manizales**

![ESP32-C6](https://img.shields.io/badge/MCU-ESP32--C6-E7352C)
![Zephyr](https://img.shields.io/badge/RTOS-Zephyr-7929D2)
![HX711](https://img.shields.io/badge/Sensor-HX711%20%2B%20celda%20500%20g-0F6E56)
![Estado](https://img.shields.io/badge/estado-fase%201%20%C2%B7%20sensores-EF9F27)

</div>

---

## 📑 Contenido

1. [¿Qué es PetFeed?](#-qué-es-petfeed)
2. [Arquitectura](#-arquitectura)
3. [Hardware](#-hardware)
4. [Conexiones](#-conexiones)
5. [Cómo funciona el firmware](#-cómo-funciona-el-firmware)
6. [Comandos](#-comandos)
7. [Compilar y probar](#-compilar-y-probar)
8. [Hoja de ruta](#-hoja-de-ruta)
9. [Estructura de la carpeta](#-estructura-de-la-carpeta)
10. [Autores](#-autores)

---

## 🐶 ¿Qué es PetFeed?

PetFeed simula un dispensador de comida para mascotas conectado. La idea es que el sistema
sepa **cuánta comida sirvió** y **cuánta le queda guardada**, y que pueda avisarlo a otro
dispositivo.

| Pregunta del sistema | Cómo la responde | Tipo |
|---|---|---|
| ¿Cuánta comida cayó en el plato? | Celda de carga de 500 g + amplificador HX711 | Medición real |
| ¿Cuánta comida queda en la tolva? | Potenciómetro que simula un sensor de nivel | Simulado |
| ¿Está encendido el motor? | LED RGB de la placa en blanco | Simulado |
| ¿Quién recibe la información? | Una ESP32-C3 conectada al nodo | Fase 2 |

> **Analogía:** la tolva es el tanque de gasolina y el plato es el vaso que llenas. El
> potenciómetro hace de aguja de gasolina y la celda de carga es la báscula bajo el vaso.

---

## 🧭 Arquitectura

```mermaid
flowchart LR
    subgraph SENS["Sensores"]
        CELDA["⚖️ Celda de carga<br/>500 g"] --> HX["HX711<br/>ADC de 24 bits"]
        POT["🎛️ Potenciómetro<br/>nivel de la tolva"]
    end

    subgraph NODO["Nodo sensor · ESP32-C6 · Zephyr"]
        SC["scale.c<br/>peso del plato"]
        HO["hopper.c<br/>nivel de la tolva"]
        FE["feeder.c<br/>lógica de dispensado + shell"]
        LED["💡 LED RGB<br/>estado y motor simulado"]
    end

    HX -- "DT y SCK<br/>GPIO18 / GPIO19" --> SC
    POT -- "0 a 3.3 V<br/>GPIO2 · ADC1" --> HO
    SC --> FE
    HO --> FE
    FE --> LED
    FE -. "Fase 2<br/>(enlace por definir)" .-> C3["📡 ESP32-C3<br/>receptor"]
```

Un hilo de Zephyr (`sampler`) lee los dos sensores cada **500 ms**. Con esas lecturas decide
el color del LED y si un dispensado en curso ya terminó. El shell de Zephyr permite tarar,
calibrar y pedir porciones desde la consola serie.

---

## 🔩 Hardware

| Componente | Función en el proyecto |
|---|---|
| ESP32-C6 (DevKitC-1, DevKitM-1 o Super Mini) | Microcontrolador del nodo sensor |
| Celda de carga tipo barra, 500 g | Convierte el peso en un cambio de resistencia (galgas extensométricas) |
| Módulo HX711 | Amplifica la señal de la celda (milivoltios) y la digitaliza a 24 bits |
| Potenciómetro (≈10 kΩ) | Divisor de voltaje que simula el nivel de la tolva |
| Protoboard y cables | Conexiones |
| ESP32-C3 | Receptor de los datos (fase 2) |

---

## 🔌 Conexiones

<p align="center">
  <img src="docs/conexiones.svg" alt="Diagrama de conexiones de PetFeed" width="760">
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

## ⚙️ Cómo funciona el firmware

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

Con una capacidad simulada de 2000 g, el nivel se expresa también en gramos.

| Nivel de la tolva | LED |
|---|---|
| Más de 50 % | 🟢 Verde |
| Entre 20 y 50 % | 🟡 Amarillo |
| Menos de 20 % | 🔴 Rojo |
| Dispensando | ⚪ Blanco ("motor encendido") |

### 3. Lógica de dispensado — `feeder.c`

```mermaid
stateDiagram-v2
    direction LR
    [*] --> EnEspera
    EnEspera --> Dispensando : dispense g (báscula calibrada y tolva ≥ 10 %)
    Dispensando --> EnEspera : el plato subió g (± 2 g) — completo
    Dispensando --> EnEspera : 60 s sin completar — atasco o tolva vacía
    Dispensando --> EnEspera : cancel
```

Al pedir una porción, el sistema guarda el peso inicial del plato y espera a que suba la
cantidad pedida. En la simulación, la comida se echa a mano mientras el LED está en blanco.

---

## 💻 Comandos

Se escriben en la consola serie (`west espressif monitor`), en el prompt `uart:~$`.

| Comando | Qué hace |
|---|---|
| `petfeed stats` | Peso del plato, cuentas crudas, factor, nivel de la tolva y estado |
| `petfeed log on` / `off` | Imprime cada lectura (2 por segundo) |
| `petfeed tare` | El peso actual pasa a ser 0 g |
| `petfeed cal <g>` | Calibra con un peso conocido |
| `petfeed factor <k>` | Fija el factor de calibración sin recompilar |
| `petfeed dispense <g>` | Sirve una porción (simulada) |
| `petfeed cancel` | Cancela el dispensado en curso |

Ejemplo de una sesión:

```text
uart:~$ petfeed stats
plato:    0.4 g (raw 293871, offset 293452, hace 180 ms)
factor:   1043.512 cuentas/g
lecturas: 124, fallidas 0
tolva:    72.5 % = 1450 g (2348 mV)
estado:   en espera

uart:~$ petfeed dispense 50
Dispensando 50.0 g (plato en 0.4 g). LED blanco = motor encendido.
Simulación: echa comida en el plato hasta que el LED cambie.
<inf> feeder: Dispensado completo: 49.1 g de 50.0 g en 8.4 s
```

*(Valores ilustrativos: el offset y el factor dependen de cada celda.)*

---

## 🚀 Compilar y probar

Requisito: el entorno Zephyr del curso instalado en `~/zephyrproject`
([setup del curso](https://github.com/saacifuentesmu/4201327-iot_systems_design/blob/main/docs/setup.md)).

```bash
source ~/zephyrproject/env.sh
cd petfeed/firmware/petfeed_node
west build -p always -b esp32c6_devkitc/esp32c6/hpcore .
west flash
west espressif monitor
```

📘 **La guía completa** (materiales, montaje, calibración, Super Mini y solución de
problemas) está en **[docs/guia-paso-a-paso.md](docs/guia-paso-a-paso.md)**.

---

## 🗺️ Hoja de ruta

- [x] **Fase 1 · Sensores:** HX711 + celda de carga, potenciómetro en el ADC, tara,
      calibración, dispensado simulado y LED de estado
- [ ] Pruebas en placa y registro de resultados (ruido, deriva, precisión de la báscula)
- [ ] **Fase 2 · Comunicación:** enviar peso, nivel y eventos de dispensado a la ESP32-C3
- [ ] Descontar de la tolva lo que se dispensa (el potenciómetro solo "rellena")
- [ ] Alertas: tolva baja y dispensado incompleto

<!--
  📸 EVIDENCIAS: cuando tengas fotos o capturas, guárdalas en docs/img/ y descomenta:
  ![Montaje de la báscula](docs/img/montaje.jpg)
  ![Consola durante un dispensado](docs/img/consola.png)
-->

---

## 📁 Estructura de la carpeta

```text
petfeed/
├── README.md                     ← estás aquí
├── docs/
│   ├── conexiones.svg            diagrama de conexiones
│   └── guia-paso-a-paso.md       montaje, compilación, calibración y problemas comunes
└── firmware/
    └── petfeed_node/             firmware Zephyr de la ESP32-C6
        ├── CMakeLists.txt
        ├── prj.conf              opciones de Zephyr (ADC, GPIO, shell, LED)
        ├── boards/
        │   └── esp32c6_devkitc_hpcore.overlay   pines del HX711, canal del ADC y LED
        ├── usb_console.conf      consola por USB (solo Super Mini)
        ├── usb_console.overlay
        └── src/
            ├── app.h             interfaz entre módulos
            ├── main.c            arranque y LED RGB
            ├── scale.c           driver del HX711 y báscula
            ├── hopper.c          potenciómetro → nivel de la tolva
            └── feeder.c          hilo de muestreo, dispensado y comandos
```

---

## 👩‍💻 Autores

- **Stefania** — [@Stefania5704](https://github.com/Stefania5704)
<!-- Agrega aquí a tus compañeros de equipo: - **Nombre** — [@usuario](https://github.com/usuario) -->

Proyecto basado en la estructura del curso
[IoT Systems Design](https://github.com/saacifuentesmu/4201327-iot_systems_design)
(UNAL Manizales).
