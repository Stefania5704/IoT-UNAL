<div align="center">

# 📡 IoT Systems Design — UNAL

**Proyectos y laboratorios de la asignatura IoT Systems Design (4201327)**

Universidad Nacional de Colombia · Sede Manizales · Ingeniería Electrónica

![ESP32-C6](https://img.shields.io/badge/MCU-ESP32--C6-E7352C)
![Zephyr](https://img.shields.io/badge/RTOS-Zephyr-7929D2)
![Ubuntu](https://img.shields.io/badge/entorno-Ubuntu-E95420)

</div>

---

## 📂 Proyectos

| Proyecto | Descripción | Hardware | Estado |
|---|---|---|---|
| [🐾 PetFeed](petfeed/) | Dispensador de comida para mascotas: báscula con celda de carga, tolva simulada y página web con los datos | 3× ESP32-C6, ESP32-C3, HX711, celda de 500 g, potenciómetro | 🟡 Fase 1 en placa · fase 2 diseñada |

<!-- Para agregar un proyecto o laboratorio nuevo: crea su carpeta y añade una fila a esta tabla. -->

---

## 🧰 Entorno de trabajo

Todo el firmware usa **Zephyr RTOS** con el entorno del curso, instalado en `~/zephyrproject`
según la [guía de instalación del curso](https://github.com/saacifuentesmu/4201327-iot_systems_design/blob/main/docs/setup.md).

Cada terminal nueva empieza con:

```bash
source ~/zephyrproject/env.sh
```

Y cualquier proyecto se compila desde su carpeta de firmware:

```bash
west build -p always -b esp32c6_devkitc/esp32c6/hpcore .
west flash
west espressif monitor
```

---

## 🗂️ Organización del repositorio

```text
IoT-UNAL/
├── README.md          ← portada de la asignatura (este archivo)
└── petfeed/           ← un proyecto = una carpeta
    ├── README.md      explicación del proyecto
    ├── docs/          diagramas y guías
    └── firmware/      código de cada placa
```

---

## 🔗 Referencias

- Repositorio del curso: [saacifuentesmu/4201327-iot_systems_design](https://github.com/saacifuentesmu/4201327-iot_systems_design)
- Documentación de Zephyr: [docs.zephyrproject.org](https://docs.zephyrproject.org)
- ESP32-C6: [documentación de Espressif](https://www.espressif.com/en/products/socs/esp32-c6)

---

<div align="center">

Hecho por **Stefania** · [@Stefania5704](https://github.com/Stefania5704)

</div>
