# 💻 Dashboard NutriPaw

[← Volver al proyecto](../README.md)

Panel web en Python (Flask) que consulta el **Nodo C** y el **Nodo S** por **CoAPS**
(DTLS 1.2 con PSK), muestra el estado del comedero y envía las órdenes. Corre en un PC
conectado a la misma red Wi-Fi que el Border Router.

| Sección del panel | Qué muestra |
|---|---|
| Alimento en el plato | `plate_g` del Nodo C (HX711) |
| Alimento en el depósito | `tank_g` del Nodo C (potenciómetro) |
| Actuador y estado | Compuerta abierta o cerrada (`/food/status` del Nodo S) |
| Control supervisado | Modo automático, servir una porción y **parada de emergencia** |
| Comportamiento del peso | Gráfica del plato frente al depósito |
| Historial de dispensaciones | Cada dispensado, verificado por el aumento real de peso en el plato |
| Soporte técnico | Ping IPv6, descubrimiento de recursos y cambio de credenciales PSK |

---

## ⚙️ Cómo trabaja

| Parámetro | Valor |
|---|---|
| Consulta normal | `GET` cada **10 s** al Nodo C (`/telemetry/status`) y al Nodo S (`/food/status`) |
| Consulta durante un dispensado | Cada **~250 ms** |
| Porción objetivo | 100 g |
| Reserva mínima para dispensar | 110 g en el depósito |
| Espera entre dispensados | 60 s |
| Datos "viejos" (en gris) | Sin respuesta en 25 s |

- **Parada de emergencia:** `PUT /act/stop` directo al Nodo S.
- **Modo automático y servir:** se piden al Nodo C (`POST /control/auto` y
  `POST /control/manual`). Si el Nodo C no expone esas rutas, el panel lo informa en pantalla.

---

## 🚀 Ejecutar

### 1. Instalar dependencias (una vez)

```bash
cd petfeed/dashboard
pip install -r requirements.txt
```

`requirements.txt` instala `flask` (el servidor web), `cbor2` (el formato de los datos) y
`cryptography` (el cifrado DTLS que usa `coaps.py`).

### 2. Ruta hacia la red Thread

El PC tiene que saber que las direcciones `fdab:...` se alcanzan a través del Border Router.
En Linux o WSL2:

```bash
sudo ip -6 route replace fdab:819c:92ef:1::/64 via <IPv6 link-local del Border Router> dev <interfaz>
```

La dirección link-local del Border Router se ve en su consola con `net iface`. Detalles en
[docs/border-router.md](../docs/border-router.md).

### 3. Lanzar el panel

```bash
python3 dashboard_nutripaw.py \
  --host-c <IPv6 fdab:... del Nodo C> \
  --host-s <IPv6 fdab:... del Nodo S>
```

Abre en el navegador **http://localhost:8050**.

| Opción | Para qué | Por defecto |
|---|---|---|
| `--host-c` / `--host-s` | Direcciones OMR de los nodos (`ot ipaddr` en cada uno) | — |
| `--port` | Puerto CoAPS | 5684 |
| `--psk-id` / `--psk` | Credenciales DTLS | `soilsense-pilot` / la clave de laboratorio |
| `--path-c` | Recurso de estado del Nodo C | `/telemetry/status` |
| `--web-port` | Puerto del panel web | 8050 |
| `--demo` | Modo simulación, sin placas | — |

Para probar la interfaz sin hardware: `python3 dashboard_nutripaw.py --demo`.

---

## 📁 Archivos

| Archivo | Para qué |
|---|---|
| `dashboard_nutripaw.py` | El panel: servidor Flask, lógica de consulta e interfaz HTML |
| `coaps.py` | Cliente CoAP sobre DTLS 1.2 con PSK (`TLS_PSK_WITH_AES_128_CCM_8`), tomado de `tools/` del repositorio del curso |
| `requirements.txt` | Dependencias de Python |
