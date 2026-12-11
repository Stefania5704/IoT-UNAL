# 🌐 Border Router de NutriPaw

[← Volver al proyecto](../README.md)

El Border Router une las dos redes del sistema: la **malla Thread** de los comederos y la
**red Wi-Fi** donde corre el dashboard. Es la "recepción" del edificio: los nodos no tienen
Wi-Fi propio, y todo lo que entra o sale de la malla pasa por aquí.

---

## 🔩 Hardware

| Placa | Rol | Firmware |
|---|---|---|
| **ESP32-S3** | Host: corre OpenThread, se conecta al Wi-Fi y enruta IPv6 | `lab5_border_router` del curso |
| **ESP32-C6** | Radio (RCP): pone la radio IEEE 802.15.4 de Thread | `lab5_rcp` del curso |

Las dos placas se unen por **UART**, como en el Lab 5 (SOP-05). La S3 necesita PSRAM porque
OpenThread y el Wi-Fi no caben juntos en su RAM interna.

---

## 📶 Parámetros de la red

| Parámetro | Valor |
|---|---|
| Prefijo OMR | `fdab:819c:92ef:1::/64` |
| Dirección link-local Wi-Fi del Border Router (`wlan0`) | `fe80::2a84:85ff:fe59:cc68` (verificar con `net iface` tras reiniciar) |
| Protocolo de aplicación | CoAPS sobre DTLS-PSK, UDP 5684, payload `application/cbor` |
| Identidad PSK | `soilsense-pilot` |

Los nodos toman una dirección dentro del prefijo OMR por SLAAC. Con esas direcciones, el
dashboard llega a cada nodo desde la red Wi-Fi.

| Nodo | Dirección OMR de las pruebas |
|---|---|
| Nodo C (sensores) | `fdab:819c:92ef:1:ae19:16a2:426a:735c` |
| Nodo S (actuador) | `fdab:819c:92ef:1:cf7e:cfbd:fcbe:2611` |

Estas direcciones pueden cambiar si se reinicia la red: verifícalas siempre con `ot ipaddr`
en cada nodo.

---

## 🖥️ Comandos de verificación

En la consola serie del Border Router (`uart:~$`):

| Comando | Qué muestra |
|---|---|
| `ot state` | Debe decir `leader` |
| `net iface` | Interfaces de red, con la dirección link-local del Wi-Fi |
| `ot ipaddr` | Direcciones del Border Router en la malla |
| `ot dataset active -x` | El dataset en hexadecimal, que se pega en cada nodo |

---

## 🔗 Unir un nodo a la red

1. En el Border Router: `ot dataset active -x` y copiar el resultado **como texto**.
2. En cada nodo:

   ```text
   ot factoryreset
   ot dataset set active <hex del Border Router>
   ot ifconfig up
   ot thread start
   ```

3. Verificar en el nodo con `ot state` (`child` o `router`) y `ot ipaddr` (dirección `fdab:...`).

El dataset queda guardado en cada nodo. Después de un reinicio basta con `ot ifconfig up` y
`ot thread start`.

---

## 💻 Ruta en el PC del dashboard (Linux / WSL2)

```bash
sudo ip -6 route replace fdab:819c:92ef:1::/64 via fe80::2a84:85ff:fe59:cc68 dev eth0
```

| Parte | Significado |
|---|---|
| `fdab:819c:92ef:1::/64` | La red de los comederos |
| `via fe80::2a84:85ff:fe59:cc68` | Pasar por el Border Router |
| `dev eth0` | La interfaz del PC conectada a esa red. Puede llamarse distinto: revisa con `ip -6 addr` |

Prueba: `ping -6 -c 3 fdab:819c:92ef:1:ae19:16a2:426a:735c` debe responder.
