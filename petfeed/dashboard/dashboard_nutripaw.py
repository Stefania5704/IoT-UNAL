#!/usr/bin/env python3
"""
NutriPaw (PetFeed IoT) - Dashboard Web (Operación + Soporte Técnico con un clic)
Arquitectura de 4 placas:
- ESP32-S3 Border Router + ESP32-C6 RCP (Puente Wi-Fi <-> Thread IPv6 OMR)
- ESP32-C6 Cliente C (HX711 plato + Potenciómetro depósito simulado + lógica auto)
- ESP32-C6 Servidor S (Control exclusivo de Válvula LED GPIO 22 + protección 5s)
"""

import argparse
import asyncio
import json
import os
import subprocess
import threading
import time
from collections import deque
from datetime import datetime

from flask import Flask, jsonify, render_template_string, request

try:
    import cbor2
except ImportError:
    raise SystemExit("Falta cbor2. Instala con: pip install cbor2 flask")

try:
    import aiocoap
    from aiocoap import Context, Message, GET, POST, PUT
    HAS_AIOCOAP = True
except ImportError:
    HAS_AIOCOAP = False

# ==============================================================================
# PARÁMETROS DEL SISTEMA
# ==============================================================================
TANK_CAPACITY_G = 2000.0       # Capacidad simulada del depósito (potenciómetro)
PLATE_CAPACITY_G = 1000.0       # Capacidad del plato (HX711)
EMPTY_THRESHOLD_G = 10.0       # Plato o depósito vacío <= 10 g
LOW_RESERVE_G = 200.0          # Reserva baja <= 200 g
MIN_DISPENSE_RESERVE_G = 110.0 # Reserva mínima para dispensar
TARGET_PORTION_G = 100.0       # Porción objetivo
EARLY_STOP_ADD_G = 95.0        # Orden de cierre anticipada (+95 g)
POLL_NORMAL_SEC = 10.0         # Monitoreo normal: 10 s
POLL_DISPENSE_SEC = 0.25       # Monitoreo durante dispensación: ~250 ms
MAX_VALVE_OPEN_SEC = 5.0       # Tiempo máximo de apertura en S: 5 s
MIN_COOLDOWN_SEC = 60.0        # Tiempo mínimo entre dispensaciones exitosas: 60 s
STALE_DATA_SEC = 25.0          # Tiempo para considerar datos desactualizados (Gris)

app = Flask(__name__)

# ==============================================================================
# ESTADO GLOBAL EN MEMORIA
# ==============================================================================
CONFIG = {
    "host_c": "",
    "host_s": "",
    "port": 5684,
    "psk_id": "soilsense-pilot",
    "psk": "nutripaw-2026",
    "path_c_status": "/telemetry/status",
    "path_c_auto": "/control/auto",
    "path_c_manual": "/control/manual",
    "demo": False,
}

STATE_LOCK = threading.Lock()
SYS = {
    # Mediciones Cliente C
    "plate_g": 0.0,
    "tank_g": 0.0,
    "tank_pct": 0.0,
    "hx711_cal": False,
    "pot_ok": False,
    "auto_enabled": True,
    "c_state": "INIT",
    # Estado Servidor S (Válvula simulada por LED GPIO 22)
    "servo_open": False,
    "active_op_id": None,
    "servo_open_elapsed": 0.0,
    # Conectividad y tiempos
    "c_online": False,
    "s_online": False,
    "br_online": True,
    "last_c_update": 0.0,
    "last_s_update": 0.0,
    "last_error": "",
    "error_log": deque(maxlen=25),
    # Lógica de verificación de dispensación
    "dispensing_active": False,
    "dispense_start_plate_g": 0.0,
    "dispense_start_ts": 0.0,
    "last_success_dispense_ts": 0.0,
    # Alerta actual
    "alert_color": "gray",
    "alert_title": "Inicializando sistema...",
    "alert_msg": "Esperando primera lectura de Cliente C y Servidor S.",
    # Series históricas e historial de eventos
    "history_series": deque(maxlen=120),
    "dispense_log": deque(maxlen=30),
}


def record_error_locked(source: str, msg: str):
    clean = str(msg).strip()
    if not clean:
        return
    entry = f"[{datetime.now().strftime('%H:%M:%S')}] {source}: {clean}"
    SYS["last_error"] = f"{source}: {clean}"
    if not SYS["error_log"] or SYS["error_log"][0] != entry:
        SYS["error_log"].appendleft(entry)


# ==============================================================================
# CAPA DE COMUNICACIÓN COAPS / DTLS / CBOR (UDP 5684)
# ==============================================================================
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from coaps import CoapsSession, DtlsError, code_str

_SESSIONS = {}
_SESSION_LOCKS = {}

def _get_session(host: str):
    key = (host, CONFIG["port"], CONFIG["psk_id"], CONFIG["psk"])
    if key not in _SESSION_LOCKS:
        _SESSION_LOCKS[key] = threading.Lock()
    return key, _SESSION_LOCKS[key]

def _coaps_request_native(method_str: str, host: str, path: str, payload_dict: dict = None):
    key, lock = _get_session(host)
    payload_bytes = cbor2.dumps(payload_dict) if payload_dict is not None else b""
    is_cbor = payload_dict is not None
    t0 = time.time()
    with lock:
        for attempt in range(2):
            sess = _SESSIONS.get(key)
            try:
                if sess is None:
                    psk_raw = CONFIG["psk"]
                    psk_bytes = bytes.fromhex(psk_raw[4:]) if psk_raw.startswith("hex:") else psk_raw.encode()
                    sess = CoapsSession(host, CONFIG["psk_id"], psk_bytes, port=CONFIG["port"], timeout=10.0)
                    sess.__enter__()
                    _SESSIONS[key] = sess
                code, body, _opts = sess.request(method_str.upper(), path, payload=payload_bytes, cbor=is_cbor)
                rtt_ms = round((time.time() - t0) * 1000.0, 1)
                if (code >> 5) != 2:
                    return None, f"CoAPS {code_str(code)}", rtt_ms
                if not body:
                    return {}, None, rtt_ms
                try:
                    return cbor2.loads(body), None, rtt_ms
                except Exception:
                    return {"raw": body.decode(errors="ignore").strip()}, None, rtt_ms
            except Exception as e:
                if sess is not None:
                    try:
                        sess.close()
                    except Exception:
                        pass
                    _SESSIONS.pop(key, None)
                if attempt == 1:
                    rtt_ms = round((time.time() - t0) * 1000.0, 1)
                    return None, str(e), rtt_ms

async def _aiocoap_request(method_str: str, host: str, path: str, payload_dict: dict = None):
    return await asyncio.to_thread(_coaps_request_native, method_str, host, path, payload_dict)

def send_coap_sync(method_str: str, host: str, path: str, payload_dict: dict = None):
    if not host:
        return None, "IPv6 no configurada", 0.0
    return asyncio.run(_aiocoap_request(method_str, host, path, payload_dict))


# ==============================================================================
# EVALUACIÓN DE ALERTAS VISUALES (7 ESTADOS)
# ==============================================================================
def compute_alert_locked(now: float):
    c_age = now - SYS["last_c_update"] if SYS["last_c_update"] > 0 else 9999
    s_age = now - SYS["last_s_update"] if SYS["last_s_update"] > 0 else 9999

    # 1. GRIS: Error de medición, sin calibrar, desactualizado o pérdida de comunicación
    if not SYS["c_online"] or c_age > STALE_DATA_SEC:
        SYS["alert_color"] = "gray"
        SYS["alert_title"] = "Pérdida de comunicación / Datos desactualizados (Cliente C)"
        SYS["alert_msg"] = "Sin respuesta reciente del nodo de sensores ESP32-C6 (C) a través del Border Router."
        return

    if not SYS["s_online"] or s_age > STALE_DATA_SEC:
        SYS["alert_color"] = "gray"
        SYS["alert_title"] = "Pérdida de comunicación con Actuador (Servidor S)"
        SYS["alert_msg"] = "No se recibe estado de GET /food/status desde ESP32-C6 (S)."
        return

    if not SYS["hx711_cal"] or not SYS["pot_ok"]:
        SYS["alert_color"] = "gray"
        SYS["alert_title"] = "Sensor sin calibrar o error de lectura"
        SYS["alert_msg"] = "Verifica calibración del HX711 del plato o señal del potenciómetro del depósito."
        return

    plate = SYS["plate_g"]
    tank = SYS["tank_g"]

    # 2. AZUL: Dispensación en proceso
    if SYS["dispensing_active"] or SYS["servo_open"]:
        SYS["alert_color"] = "blue"
        SYS["alert_title"] = "Dispensación en proceso · Válvula LED ON (Monitoreo ~250 ms)"
        SYS["alert_msg"] = (
            f"Válvula abierta (protección máx. {MAX_VALVE_OPEN_SEC:.0f}s). "
            f"Objetivo: +{TARGET_PORTION_G:.0f}g (corte anticipado a +{EARLY_STOP_ADD_G:.0f}g)."
        )
        return

    # 3. MORADO: Plato y depósito vacíos simultáneamente
    if plate <= EMPTY_THRESHOLD_G and tank <= EMPTY_THRESHOLD_G:
        SYS["alert_color"] = "purple"
        SYS["alert_title"] = "Plato y depósito vacíos"
        SYS["alert_msg"] = (
            f"Plato ({plate:.1f} g) y depósito simulado ({tank:.1f} g) por debajo de {EMPTY_THRESHOLD_G:.0f} g. "
            "Recarga el depósito urgente."
        )
        return

    # 4. ROJO: Depósito vacío, necesita recarga
    if tank <= EMPTY_THRESHOLD_G:
        SYS["alert_color"] = "red"
        SYS["alert_title"] = "Depósito vacío — Necesita recarga"
        SYS["alert_msg"] = (
            f"Reserva simulada en {tank:.1f} g (<= {EMPTY_THRESHOLD_G:.0f} g). "
            "Dispensación bloqueada hasta recargar."
        )
        return

    # 5. NARANJA: Reserva baja o insuficiente
    if tank < MIN_DISPENSE_RESERVE_G:
        SYS["alert_color"] = "orange"
        SYS["alert_title"] = "Reserva insuficiente para dispensar"
        SYS["alert_msg"] = (
            f"Depósito simulado en {tank:.1f} g (< {MIN_DISPENSE_RESERVE_G:.0f} g mínimos para porción de {TARGET_PORTION_G:.0f} g)."
        )
        return

    if tank <= LOW_RESERVE_G:
        SYS["alert_color"] = "orange"
        SYS["alert_title"] = "Reserva baja en depósito"
        SYS["alert_msg"] = (
            f"Nivel simulado en {tank:.1f} g ({SYS['tank_pct']:.0f}%). Programa recarga pronto."
        )
        return

    # 6. AMARILLO: Plato vacío, solicitando alimento
    if plate <= EMPTY_THRESHOLD_G:
        SYS["alert_color"] = "yellow"
        SYS["alert_title"] = "Plato vacío — Solicitando alimento"
        if SYS["auto_enabled"]:
            SYS["alert_msg"] = (
                f"Plato en {plate:.1f} g (<= {EMPTY_THRESHOLD_G:.0f} g). "
                "Cliente C evaluando condiciones de seguridad para dispensar."
            )
        else:
            SYS["alert_msg"] = (
                f"Plato en {plate:.1f} g (<= {EMPTY_THRESHOLD_G:.0f} g). "
                "Modo automático deshabilitado; requiere solicitud manual supervisada."
            )
        return

    # 7. VERDE: Funcionamiento normal
    SYS["alert_color"] = "green"
    SYS["alert_title"] = "Funcionamiento normal"
    SYS["alert_msg"] = (
        f"Plato con {plate:.1f} g / {PLATE_CAPACITY_G:.0f} g y reserva simulada en "
        f"{tank:.1f} g ({SYS['tank_pct']:.0f}%)."
    )


# ==============================================================================
# VERIFICACIÓN DE RESULTADO DE DISPENSACIÓN POR PESO DEL PLATO
# ==============================================================================
def track_dispensation_verification_locked(now: float, was_dispensing: bool):
    is_dispensing = SYS["dispensing_active"] or SYS["servo_open"]

    if is_dispensing and not was_dispensing:
        SYS["dispense_start_plate_g"] = SYS["plate_g"]
        SYS["dispense_start_ts"] = now

    if was_dispensing and not is_dispensing:
        gained_g = round(SYS["plate_g"] - SYS["dispense_start_plate_g"], 1)
        duration_s = round(now - SYS["dispense_start_ts"], 2)
        op_id = SYS["active_op_id"] or f"OP-{int(now)}"

        verified_ok = gained_g >= 20.0
        if verified_ok:
            SYS["last_success_dispense_ts"] = now
            status_txt = f"Verificada (+{gained_g:.1f} g reales en plato)"
        else:
            status_txt = f"Fallo / Sin caída de alimento (+{gained_g:.1f} g)"

        SYS["dispense_log"].appendleft({
            "time": datetime.now().strftime("%H:%M:%S"),
            "op_id": op_id,
            "initial_g": round(SYS["dispense_start_plate_g"], 1),
            "final_g": round(SYS["plate_g"], 1),
            "gained_g": gained_g,
            "duration_s": duration_s,
            "verified": verified_ok,
            "status": status_txt,
        })
        SYS["active_op_id"] = None


# ==============================================================================
# BUCLE DE SONDEO EN SEGUNDO PLANO (10 s normal / 250 ms en dispensación)
# ==============================================================================
def demo_step():
    now = time.time()
    with STATE_LOCK:
        was_dispensing = SYS["dispensing_active"] or SYS["servo_open"]

        if not SYS["c_online"]:
            SYS["c_online"] = True
            SYS["s_online"] = True
            SYS["hx711_cal"] = True
            SYS["pot_ok"] = True
            SYS["plate_g"] = 45.0
            SYS["tank_g"] = 1450.0

        if SYS["dispensing_active"]:
            added = SYS["plate_g"] - SYS["dispense_start_plate_g"]
            elapsed = now - SYS["dispense_start_ts"]
            if added < EARLY_STOP_ADD_G and elapsed < MAX_VALVE_OPEN_SEC and SYS["tank_g"] > 15:
                step_g = 12.0
                SYS["plate_g"] = min(PLATE_CAPACITY_G, SYS["plate_g"] + step_g)
                SYS["tank_g"] = max(0.0, SYS["tank_g"] - step_g)
                SYS["servo_open"] = True
                SYS["c_state"] = "DISPENSING"
            else:
                SYS["dispensing_active"] = False
                SYS["servo_open"] = False
                SYS["c_state"] = "COOLDOWN_60S"
        else:
            if SYS["plate_g"] > 0:
                SYS["plate_g"] = max(0.0, round(SYS["plate_g"] - 3.5, 1))
            cooldown_ok = (now - SYS["last_success_dispense_ts"]) >= MIN_COOLDOWN_SEC
            if (
                SYS["auto_enabled"]
                and SYS["plate_g"] <= EMPTY_THRESHOLD_G
                and SYS["tank_g"] >= MIN_DISPENSE_RESERVE_G
                and cooldown_ok
            ):
                SYS["dispensing_active"] = True
                SYS["servo_open"] = True
                SYS["active_op_id"] = f"AUTO-{int(now) % 10000}"
                SYS["c_state"] = "DISPENSING"
            else:
                SYS["c_state"] = "MONITORING"

        SYS["tank_pct"] = round((SYS["tank_g"] / TANK_CAPACITY_G) * 100.0, 1)
        SYS["last_c_update"] = now
        SYS["last_s_update"] = now

        track_dispensation_verification_locked(now, was_dispensing)
        compute_alert_locked(now)

        SYS["history_series"].append({
            "t": datetime.now().strftime("%H:%M:%S"),
            "plate_g": round(SYS["plate_g"], 1),
            "tank_g": round(SYS["tank_g"], 1),
        })


def real_poll_step():
    now = time.time()
    data_c, err_c, _ = send_coap_sync("GET", CONFIG["host_c"], CONFIG["path_c_status"])
    data_s, err_s, _ = send_coap_sync("GET", CONFIG["host_s"], "/food/status")

    with STATE_LOCK:
        was_dispensing = SYS["dispensing_active"] or SYS["servo_open"]

        if data_c is not None and isinstance(data_c, dict):
            SYS["c_online"] = True
            SYS["last_c_update"] = now
            plate = data_c.get("plate_g", data_c.get("b", SYS["plate_g"]))
            tank = data_c.get("tank_g", data_c.get("h", SYS["tank_g"]))
            SYS["plate_g"] = -float(plate)
            SYS["tank_g"] = float(tank)
            SYS["tank_pct"] = round(min(100.0, max(0.0, (SYS["tank_g"] / TANK_CAPACITY_G) * 100.0)), 1)
            SYS["hx711_cal"] = bool(data_c.get("hx711_cal", data_c.get("cal", True)))
            SYS["pot_ok"] = bool(data_c.get("pot_ok", True))
            if "auto_enabled" in data_c:
                SYS["auto_enabled"] = bool(data_c["auto_enabled"])
            if "state" in data_c:
                SYS["c_state"] = str(data_c["state"])
            if "dispensing" in data_c:
                SYS["dispensing_active"] = bool(data_c["dispensing"])
        else:
            SYS["c_online"] = False
            if err_c:
                record_error_locked("GET C", err_c)

        if data_s is not None and isinstance(data_s, dict):
            SYS["s_online"] = True
            SYS["last_s_update"] = now
            valve_state = data_s.get("open", data_s.get("servo_open", data_s.get("led", False)))
            SYS["servo_open"] = bool(valve_state)
            if "op_id" in data_s and data_s["op_id"] is not None:
                SYS["active_op_id"] = str(data_s["op_id"])
            if "elapsed_s" in data_s:
                SYS["servo_open_elapsed"] = float(data_s["elapsed_s"])
            if SYS["servo_open"]:
                SYS["dispensing_active"] = True
            elif not data_c or not data_c.get("dispensing", False):
                SYS["dispensing_active"] = False
        else:
            SYS["s_online"] = False
            if err_s:
                record_error_locked("GET S", err_s)

        track_dispensation_verification_locked(now, was_dispensing)
        compute_alert_locked(now)

        if SYS["c_online"]:
            SYS["history_series"].append({
                "t": datetime.now().strftime("%H:%M:%S"),
                "plate_g": round(SYS["plate_g"], 1),
                "tank_g": round(SYS["tank_g"], 1),
            })


def poller_worker():
    while True:
        if CONFIG["demo"]:
            demo_step()
        else:
            real_poll_step()

        with STATE_LOCK:
            fast = SYS["dispensing_active"] or SYS["servo_open"]
        time.sleep(POLL_DISPENSE_SEC if fast else POLL_NORMAL_SEC)


# ==============================================================================
# ENDPOINTS REST DEL DASHBOARD (OPERACIÓN)
# ==============================================================================
@app.route("/api/state")
def api_state():
    now = time.time()
    with STATE_LOCK:
        c_age = round(now - SYS["last_c_update"], 1) if SYS["last_c_update"] > 0 else None
        s_age = round(now - SYS["last_s_update"], 1) if SYS["last_s_update"] > 0 else None
        cooldown_rem = max(0, round(MIN_COOLDOWN_SEC - (now - SYS["last_success_dispense_ts"])))
        return jsonify({
            "demo": CONFIG["demo"],
            "hosts": {"c": CONFIG["host_c"], "s": CONFIG["host_s"]},
            "plate_g": SYS["plate_g"],
            "plate_capacity_g": PLATE_CAPACITY_G,
            "tank_g": SYS["tank_g"],
            "tank_pct": SYS["tank_pct"],
            "tank_capacity_g": TANK_CAPACITY_G,
            "hx711_cal": SYS["hx711_cal"],
            "pot_ok": SYS["pot_ok"],
            "auto_enabled": SYS["auto_enabled"],
            "c_state": SYS["c_state"],
            "servo_open": SYS["servo_open"],
            "active_op_id": SYS["active_op_id"],
            "c_online": SYS["c_online"],
            "s_online": SYS["s_online"],
            "br_online": SYS["br_online"],
            "c_age_s": c_age,
            "s_age_s": s_age,
            "cooldown_rem_s": cooldown_rem,
            "alert": {
                "color": SYS["alert_color"],
                "title": SYS["alert_title"],
                "msg": SYS["alert_msg"],
            },
            "series": list(SYS["history_series"]),
            "dispense_log": list(SYS["dispense_log"]),
            "last_error": SYS["last_error"],
            "error_log": list(SYS["error_log"]),
            "diag_meta": {
                "port": CONFIG["port"],
                "psk_id": CONFIG["psk_id"],
                "psk_is_hex": CONFIG["psk"].startswith("hex:"),
                "psk_len": len(CONFIG["psk"].removeprefix("hex:")),
                "path_c_status": CONFIG["path_c_status"],
                "path_c_auto": CONFIG["path_c_auto"],
                "path_c_manual": CONFIG["path_c_manual"],
                "bin": "coap-client-openssl",
            },
        })


@app.route("/api/control/auto", methods=["POST"])
def api_toggle_auto():
    body = request.get_json(silent=True) or {}
    target_auto = bool(body.get("enabled", True))

    if CONFIG["demo"]:
        with STATE_LOCK:
            SYS["auto_enabled"] = target_auto
            compute_alert_locked(time.time())
        return jsonify({"ok": True, "auto_enabled": target_auto})

    resp, err, _ = send_coap_sync("POST", CONFIG["host_c"], CONFIG["path_c_auto"], {"auto": target_auto})
    if err:
        with STATE_LOCK:
            record_error_locked("POST auto", err)
        return jsonify({"ok": False, "error": f"Cliente C no soporta o rechazó {CONFIG['path_c_auto']}: {err}"}), 502

    with STATE_LOCK:
        SYS["auto_enabled"] = target_auto
    return jsonify({"ok": True, "auto_enabled": target_auto, "resp": resp})


@app.route("/api/control/manual_dispense", methods=["POST"])
def api_manual_dispense():
    now = time.time()
    with STATE_LOCK:
        if not SYS["c_online"] or not SYS["s_online"]:
            return jsonify({"ok": False, "error": "Bloqueado: Cliente C o Servidor S sin conexión."}), 400
        if not SYS["hx711_cal"] or not SYS["pot_ok"]:
            return jsonify({"ok": False, "error": "Bloqueado: Sensores sin calibrar o con fallo de lectura."}), 400
        if SYS["dispensing_active"] or SYS["servo_open"]:
            return jsonify({"ok": False, "error": "Ya hay una dispensación en curso."}), 400
        if SYS["tank_g"] < MIN_DISPENSE_RESERVE_G:
            return jsonify({
                "ok": False,
                "error": f"Bloqueado por seguridad: reserva simulada ({SYS['tank_g']:.1f}g) < {MIN_DISPENSE_RESERVE_G:.0f}g."
            }), 400
        if SYS["plate_g"] + TARGET_PORTION_G > PLATE_CAPACITY_G:
            return jsonify({
                "ok": False,
                "error": f"Bloqueado: el plato ({SYS['plate_g']:.1f}g) desbordaría su capacidad ({PLATE_CAPACITY_G:.0f}g)."
            }), 400
        elapsed_cd = now - SYS["last_success_dispense_ts"]
        if elapsed_cd < MIN_COOLDOWN_SEC:
            rem = int(MIN_COOLDOWN_SEC - elapsed_cd)
            return jsonify({
                "ok": False,
                "error": f"Protección anti-sobrealimentación: espera {rem}s (mínimo 60s entre dispensaciones)."
            }), 400

    if CONFIG["demo"]:
        with STATE_LOCK:
            SYS["dispensing_active"] = True
            SYS["servo_open"] = True
            SYS["active_op_id"] = f"MAN-{int(now) % 10000}"
            SYS["dispense_start_plate_g"] = SYS["plate_g"]
            SYS["dispense_start_ts"] = now
        return jsonify({"ok": True, "msg": "Dispensación manual supervisada iniciada en simulación."})

    resp, err, _ = send_coap_sync("POST", CONFIG["host_c"], CONFIG["path_c_manual"], {"portion_g": TARGET_PORTION_G})
    if err:
        with STATE_LOCK:
            record_error_locked("POST manual", err)
        return jsonify({
            "ok": False,
            "error": (
                f"Cliente C aún no expone {CONFIG['path_c_manual']} o rechazó la solicitud ({err}). "
                "Por seguridad, el dashboard no envía apertura directa a S."
            )
        }), 502

    with STATE_LOCK:
        SYS["dispensing_active"] = True
        SYS["dispense_start_plate_g"] = SYS["plate_g"]
        SYS["dispense_start_ts"] = now
    return jsonify({"ok": True, "msg": "Solicitud supervisada aceptada por Cliente C.", "resp": resp})


@app.route("/api/control/emergency_stop", methods=["POST"])
def api_emergency_stop():
    if CONFIG["demo"]:
        with STATE_LOCK:
            SYS["dispensing_active"] = False
            SYS["servo_open"] = False
            SYS["c_state"] = "EMERGENCY_STOP"
            compute_alert_locked(time.time())
        return jsonify({"ok": True, "msg": "Parada de emergencia ejecutada (simulación)."})

    resp_s, err_s, _ = send_coap_sync("PUT", CONFIG["host_s"], "/act/stop", {"stop": True})
    with STATE_LOCK:
        SYS["dispensing_active"] = False
        SYS["servo_open"] = False
    if err_s:
        with STATE_LOCK:
            record_error_locked("PUT /act/stop", err_s)
        return jsonify({"ok": False, "error": f"Fallo al enviar PUT /act/stop a S: {err_s}"}), 502
    return jsonify({"ok": True, "msg": "Orden PUT /act/stop confirmada por Servidor S (LED GPIO 22 apagado).", "resp": resp_s})


@app.route("/api/control/refresh", methods=["POST"])
def api_refresh():
    if CONFIG["demo"]:
        demo_step()
    else:
        real_poll_step()
    return jsonify({"ok": True})


# ==============================================================================
# ENDPOINTS DE SOPORTE TÉCNICO Y DIAGNÓSTICO (IPv6 / CoAPS / DTLS)
# ==============================================================================
def _run_ping6(host: str):
    if not host:
        return {"ok": False, "host": "", "summary": "IPv6 no configurada", "raw": ""}
    try:
        res = subprocess.run(
            ["ping6", "-c", "2", "-W", "1", host],
            capture_output=True, text=True, timeout=4
        )
        out = (res.stdout + "\n" + res.stderr).strip()
        summary = [ln for ln in out.splitlines() if "packets transmitted" in ln or "rtt" in ln]
        return {
            "ok": res.returncode == 0,
            "host": host,
            "summary": " | ".join(summary) if summary else out[-180:],
            "raw": out,
        }
    except Exception as e:
        return {"ok": False, "host": host, "summary": str(e), "raw": str(e)}


@app.route("/api/diag/ping", methods=["POST"])
def api_diag_ping():
    return jsonify({
        "ok": True,
        "c": _run_ping6(CONFIG["host_c"]),
        "s": _run_ping6(CONFIG["host_s"]),
    })


@app.route("/api/diag/discover", methods=["POST"])
def api_diag_discover():
    res_c, err_c, rtt_c = send_coap_sync("GET", CONFIG["host_c"], "/.well-known/core")
    res_s, err_s, rtt_s = send_coap_sync("GET", CONFIG["host_s"], "/.well-known/core")
    status_c, err_sc, rtt_sc = send_coap_sync("GET", CONFIG["host_c"], CONFIG["path_c_status"])
    status_s, err_ss, rtt_ss = send_coap_sync("GET", CONFIG["host_s"], "/food/status")
    return jsonify({
        "ok": True,
        "c_well_known_core": {"rtt_ms": rtt_c, "data": res_c, "error": err_c},
        "s_well_known_core": {"rtt_ms": rtt_s, "data": res_s, "error": err_s},
        "c_status_probe": {"path": CONFIG["path_c_status"], "rtt_ms": rtt_sc, "data": status_c, "error": err_sc},
        "s_status_probe": {"path": "/food/status", "rtt_ms": rtt_ss, "data": status_s, "error": err_ss},
    })


@app.route("/api/diag/psk", methods=["POST"])
def api_diag_psk():
    body = request.get_json(silent=True) or {}
    new_id = str(body.get("psk_id", "")).strip()
    new_psk = str(body.get("psk", "")).strip()
    new_path_c = str(body.get("path_c", "")).strip()
    if new_id:
        CONFIG["psk_id"] = new_id
    if new_psk:
        CONFIG["psk"] = new_psk
    if new_path_c:
        CONFIG["path_c_status"] = new_path_c if new_path_c.startswith("/") else "/" + new_path_c
    with STATE_LOCK:
        SYS["last_error"] = ""
    if not CONFIG["demo"]:
        real_poll_step()
    return jsonify({
        "ok": True,
        "msg": f"Credenciales actualizadas (ID='{CONFIG['psk_id']}', ruta C='{CONFIG['path_c_status']}'). Sondeo ejecutado."
    })


# ==============================================================================
# INTERFAZ WEB RESPONSIVA (OPERACIÓN + SOPORTE TÉCNICO CON UN CLIC)
# ==============================================================================
HTML_PAGE = """
<!doctype html>
<html lang="es">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>NutriPaw · PetFeed IoT Dashboard</title>
  
  <style>
    :root {
      --bg: #0f172a;
      --card: #1e293b;
      --border: #334155;
      --text: #f8fafc;
      --muted: #94a3b8;
      --accent: #38bdf8;
    }
    * { box-sizing: border-box; }
    body {
      margin: 0; font-family: system-ui, -apple-system, sans-serif;
      background: var(--bg); color: var(--text); padding: 16px;
    }
    .container { max-width: 1180px; margin: 0 auto; }
    header {
      display: flex; flex-wrap: wrap; justify-content: space-between;
      align-items: center; gap: 12px; margin-bottom: 16px;
    }
    h1 { margin: 0; font-size: 1.45rem; }
    .sub { color: var(--muted); font-size: 0.85rem; }
    .badges { display: flex; flex-wrap: wrap; gap: 8px; }
    .badge {
      padding: 5px 10px; border-radius: 999px; font-size: 0.78rem;
      font-weight: 600; background: var(--card); border: 1px solid var(--border);
    }
    .dot { display: inline-block; width: 8px; height: 8px; border-radius: 50%; margin-right: 6px; }
    .dot.on { background: #22c55e; }
    .dot.off { background: #ef4444; }

    .alert-banner {
      padding: 14px 18px; border-radius: 12px; margin-bottom: 16px;
      border-left: 6px solid #64748b; background: #1e293b;
      transition: all 0.25s ease;
    }
    .alert-green  { border-color: #22c55e; background: rgba(34, 197, 94, 0.14); }
    .alert-yellow { border-color: #eab308; background: rgba(234, 179, 8, 0.16); }
    .alert-orange { border-color: #f97316; background: rgba(249, 115, 22, 0.16); }
    .alert-red    { border-color: #ef4444; background: rgba(239, 68, 68, 0.18); }
    .alert-purple { border-color: #a855f7; background: rgba(168, 85, 247, 0.18); }
    .alert-blue   { border-color: #3b82f6; background: rgba(59, 130, 246, 0.18); }
    .alert-gray   { border-color: #94a3b8; background: rgba(148, 163, 184, 0.15); }
    .alert-title { font-weight: 700; font-size: 1rem; margin-bottom: 4px; }
    .alert-msg { font-size: 0.9rem; color: #e2e8f0; }

    .grid {
      display: grid; grid-template-columns: repeat(auto-fit, minmax(270px, 1fr));
      gap: 14px; margin-bottom: 16px;
    }
    .card {
      background: var(--card); border: 1px solid var(--border);
      border-radius: 12px; padding: 16px;
    }
    .card h2 {
      margin: 0 0 8px 0; font-size: 0.95rem; color: var(--muted);
      text-transform: uppercase; letter-spacing: 0.04em;
    }
    .big-val { font-size: 2rem; font-weight: 800; }
    .unit { font-size: 1rem; color: var(--muted); font-weight: 500; }
    .sim-tag {
      display: inline-block; margin-top: 4px; padding: 2px 8px;
      font-size: 0.72rem; border-radius: 6px;
      background: rgba(245, 158, 11, 0.18); color: #fbbf24; border: 1px solid rgba(245, 158, 11, 0.4);
    }
    .bar-bg {
      width: 100%; height: 14px; background: #0f172a; border-radius: 999px;
      overflow: hidden; margin: 12px 0 8px 0; border: 1px solid var(--border);
    }
    .bar-fill { height: 100%; background: var(--accent); transition: width 0.3s ease; }
    .meta { font-size: 0.82rem; color: var(--muted); line-height: 1.45; }

    .controls { display: flex; flex-wrap: wrap; gap: 10px; margin-top: 10px; }
    button {
      cursor: pointer; border: none; border-radius: 8px; padding: 10px 14px;
      font-weight: 700; font-size: 0.88rem; transition: opacity 0.2s;
    }
    button:hover { opacity: 0.9; }
    .btn-auto-on { background: #22c55e; color: #052e16; }
    .btn-auto-off { background: #64748b; color: #f8fafc; }
    .btn-manual { background: #3b82f6; color: #ffffff; }
    .btn-stop { background: #ef4444; color: #ffffff; }
    .btn-refresh { background: #334155; color: #f8fafc; }
    #action-feedback { margin-top: 10px; font-size: 0.85rem; color: #fbbf24; min-height: 1.2em; }

    .chart-box { height: 240px; }
    table { width: 100%; border-collapse: collapse; font-size: 0.84rem; margin-top: 8px; }
    th, td { text-align: left; padding: 8px; border-bottom: 1px solid var(--border); }
    th { color: var(--muted); }
    input.diag-inp {
      background: #0f172a; color: #f8fafc; border: 1px solid var(--border);
      border-radius: 6px; padding: 8px 10px; font-size: 0.84rem; min-width: 185px;
    }
    pre.diag-box {
      background: #0f172a; color: #38bdf8; border: 1px solid var(--border);
      border-radius: 8px; padding: 12px; font-size: 0.8rem; max-height: 230px;
      overflow: auto; margin: 0; white-space: pre-wrap;
    }
  </style>
</head>
<body>
<div class="container">
  <header>
    <div>
      <h1>🐾 NutriPaw · PetFeed IoT</h1>
      <div class="sub">Malla OpenThread IPv6 · CoAPS / DTLS-PSK / CBOR (UDP 5684)</div>
    </div>
    <div class="badges">
      <div class="badge"><span id="dot-br" class="dot on"></span>Border Router S3 + RCP</div>
      <div class="badge"><span id="dot-c" class="dot off"></span>Cliente C (Sensores)</div>
      <div class="badge"><span id="dot-s" class="dot off"></span>Servidor S (Válvula LED)</div>
    </div>
  </header>

  <div id="alert-box" class="alert-banner alert-gray">
    <div id="alert-title" class="alert-title">Conectando...</div>
    <div id="alert-msg" class="alert-msg">Esperando telemetría de las placas ESP32-C6.</div>
  </div>

  <div class="grid">
    <!-- Plato HX711 -->
    <div class="card">
      <h2>Alimento en Plato (HX711 · Cliente C)</h2>
      <div><span id="plate-val" class="big-val">0.0</span> <span class="unit">/ 1000 g</span></div>
      <div class="bar-bg"><div id="plate-bar" class="bar-fill" style="width:0%"></div></div>
      <div class="meta">
        Calibración HX711: <strong id="hx-cal">--</strong><br/>
        Umbral vacío: &le; 10 g · Porción objetivo: +100 g (corte +95 g)
      </div>
    </div>

    <!-- Depósito Simulado Potenciómetro -->
    <div class="card">
      <h2>Alimento en Depósito (Cliente C)</h2>
      <div>
        <span id="tank-val" class="big-val">0.0</span> <span class="unit">/ 2000 g</span>
        <span id="tank-pct" class="unit">(0%)</span>
      </div>
      <div class="sim-tag">⚠ Nivel simulado mediante potenciómetro</div>
      <div class="bar-bg"><div id="tank-bar" class="bar-fill" style="width:0%; background:#10b981"></div></div>
      <div class="meta">
        Estado potenciómetro: <strong id="pot-ok">--</strong><br/>
        Reserva baja: &le; 200 g · Mínimo dispensar: 110 g
      </div>
    </div>

    <!-- Actuador y Estado de Operación -->
    <div class="card">
      <h2>Actuador (Servidor S) &amp; Estado</h2>
      <div style="font-size:1.3rem; font-weight:700; margin-bottom:6px;">
        Válvula (LED): <span id="servo-state">--</span>
      </div>
      <div class="sim-tag">⚠ Actuador simulado mediante LED indicador (GPIO 22)</div>
      <div class="meta" style="margin-top:8px;">
        Modo automático: <strong id="auto-state">--</strong><br/>
        Estado lógico C: <strong id="c-logic">--</strong><br/>
        Última lectura C: <strong id="c-age">--</strong> · S: <strong id="s-age">--</strong><br/>
        Cooldown entre raciones (60s): <strong id="cd-rem">--</strong>
      </div>
    </div>
  </div>

  <!-- Panel de Control Supervisado -->
  <div class="card" style="margin-bottom:16px;">
    <h2>Control Supervisado del Sistema</h2>
    <div class="meta">Las solicitudes de alimentación pasan por las validaciones de Cliente C. El botón de emergencia envía <code>PUT /act/stop</code> directo a Servidor S para apagar el LED inmediatamente.</div>
    <div class="controls">
      <button id="btn-auto" class="btn-auto-on" onclick="toggleAuto()">Modo Automático: ON</button>
      <button class="btn-manual" onclick="manualDispense()">Dispensar Ración Supervisada (100 g)</button>
      <button class="btn-stop" onclick="emergencyStop()">🛑 PARADA DE EMERGENCIA (PUT /act/stop)</button>
      <button class="btn-refresh" onclick="forceRefresh()">Consultar Estado Ahora</button>
    </div>
    <div id="action-feedback"></div>
  </div>

  <!-- Gráfica Histórica -->
  <div class="card" style="margin-bottom:16px;">
    <h2>Comportamiento del Peso (Plato vs. Depósito Simulado)</h2>
    <div class="chart-box"><canvas id="weightChart"></canvas></div>
  </div>

  <!-- Historial de Dispensaciones Verificadas -->
  <div class="card" style="margin-bottom:16px;">
    <h2>Historial de Dispensaciones (Verificadas por incremento real en HX711)</h2>
    <div style="overflow-x:auto;">
      <table>
        <thead>
          <tr>
            <th>Hora</th>
            <th>ID Operación</th>
            <th>Plato Inicial</th>
            <th>Plato Final</th>
            <th>Ganancia Real</th>
            <th>Duración</th>
            <th>Resultado</th>
          </tr>
        </thead>
        <tbody id="log-body">
          <tr><td colspan="7" class="meta">Sin dispensaciones registradas aún.</td></tr>
        </tbody>
      </table>
    </div>
  </div>

  <!-- Panel de Soporte Técnico y Diagnóstico (Thread IPv6 · CoAPS / DTLS-PSK) -->
  <div class="card">
    <h2>🛠 Soporte Técnico y Diagnóstico (Thread IPv6 · CoAPS / DTLS-PSK)</h2>
    <div class="meta" style="margin-bottom:10px;">
      Cliente C: <code id="diag-host-c">--</code> · Servidor S: <code id="diag-host-s">--</code> ·
      Cliente CLI: <code>coap-client-openssl</code> · PSK ID activo: <code id="diag-psk-id">--</code>
    </div>

    <div style="background:#0f172a; border:1px solid var(--border); border-radius:8px; padding:10px; margin-bottom:12px; font-size:0.84rem;">
      <strong>Último error CoAPS/DTLS registrado:</strong>
      <span id="diag-last-err" style="color:#fbbf24;">Ninguno (comunicación limpia)</span>
    </div>

    <div class="controls" style="margin-bottom:12px;">
      <button class="btn-refresh" onclick="runPingDiag()">1. Probar Ping IPv6 (C y S)</button>
      <button class="btn-manual" onclick="runDiscoverDiag()">2. Sondear CoAPS (/.well-known/core y Status)</button>
    </div>

    <div style="display:flex; flex-wrap:wrap; gap:8px; align-items:center; margin-bottom:12px;">
      <input id="inp-psk-id" class="diag-inp" type="text" placeholder="PSK Identity (ej. Client_identity)" />
      <input id="inp-psk-key" class="diag-inp" type="text" placeholder="PSK Key (texto o hex:0102...)" />
      <input id="inp-path-c" class="diag-inp" type="text" placeholder="Ruta C (ej. /telemetry/status)" />
      <button class="btn-auto-on" onclick="updatePskDiag()">Aplicar PSK / Ruta y Reconectar</button>
    </div>

    <pre id="diag-console" class="diag-box">Listo para diagnóstico de red IPv6 y handshake DTLS-PSK.</pre>
  </div>
</div>

<script>
let autoEnabled = true;

const canvas = document.getElementById('weightChart');
const ctx = canvas.getContext('2d');
const chart = {
  data: { labels: [], datasets: [{ data: [] }, { data: [] }] },
  update() {
    const w = canvas.width = canvas.parentElement.clientWidth || 700;
    const h = canvas.height = canvas.parentElement.clientHeight || 220;
    ctx.clearRect(0, 0, w, h);
    const pad = { l: 44, r: 48, t: 14, b: 24 };
    const pw = w - pad.l - pad.r, ph = h - pad.t - pad.b;
    ctx.strokeStyle = 'rgba(148,163,184,0.18)';
    ctx.lineWidth = 1;
    for (let i = 0; i <= 4; i++) {
      const y = pad.t + (ph * i / 4);
      ctx.beginPath(); ctx.moveTo(pad.l, y); ctx.lineTo(w - pad.r, y); ctx.stroke();
    }
    const labels = this.data.labels || [];
    const d0 = this.data.datasets[0].data || [];
    const d1 = this.data.datasets[1].data || [];
    const drawLine = (arr, maxV, color) => {
      if (arr.length < 2) return;
      ctx.strokeStyle = color; ctx.lineWidth = 2.2; ctx.beginPath();
      arr.forEach((v, idx) => {
        const x = pad.l + (pw * idx / (arr.length - 1));
        const y = pad.t + ph - (Math.min(maxV, Math.max(0, v)) / maxV) * ph;
        idx === 0 ? ctx.moveTo(x, y) : ctx.lineTo(x, y);
      });
      ctx.stroke();
    };
    drawLine(d0, 1000, '#38bdf8');
    drawLine(d1, 2000, '#10b981');
    ctx.fillStyle = '#94a3b8'; ctx.font = '11px sans-serif';
    if (labels.length) {
      ctx.fillText(labels[0], pad.l, h - 6);
      ctx.fillText(labels[labels.length - 1], w - pad.r - 45, h - 6);
    }
    ctx.fillStyle = '#38bdf8'; ctx.fillText('Plato (g)', pad.l, 11);
    ctx.fillStyle = '#10b981'; ctx.fillText('Depósito (g)', pad.l + 70, 11);
  }
};

async function fetchState() {
  try {
    const res = await fetch('/api/state');
    const d = await res.json();

    document.getElementById('dot-c').className = 'dot ' + (d.c_online ? 'on' : 'off');
    document.getElementById('dot-s').className = 'dot ' + (d.s_online ? 'on' : 'off');

    const ab = document.getElementById('alert-box');
    ab.className = 'alert-banner alert-' + d.alert.color;
    document.getElementById('alert-title').textContent = d.alert.title;
    document.getElementById('alert-msg').textContent = d.alert.msg;

    document.getElementById('plate-val').textContent = d.plate_g.toFixed(1);
    document.getElementById('plate-bar').style.width = Math.min(100, (d.plate_g / d.plate_capacity_g) * 100) + '%';
    document.getElementById('hx-cal').textContent = d.hx711_cal ? 'Calibrado OK' : 'Sin calibrar';

    document.getElementById('tank-val').textContent = d.tank_g.toFixed(1);
    document.getElementById('tank-pct').textContent = '(' + d.tank_pct.toFixed(0) + '%)';
    document.getElementById('tank-bar').style.width = Math.min(100, d.tank_pct) + '%';
    document.getElementById('pot-ok').textContent = d.pot_ok ? 'OK (Simulación activa)' : 'Error lectura';

    document.getElementById('servo-state').textContent = d.servo_open ? 'ABIERTA · LED ON (Dispensando)' : 'CERRADA · LED OFF (Seguro)';
    document.getElementById('servo-state').style.color = d.servo_open ? '#38bdf8' : '#22c55e';

    autoEnabled = d.auto_enabled;
    document.getElementById('auto-state').textContent = autoEnabled ? 'HABILITADO' : 'DESHABILITADO';
    const btnAuto = document.getElementById('btn-auto');
    btnAuto.textContent = autoEnabled ? 'Modo Automático: ON' : 'Modo Automático: OFF';
    btnAuto.className = autoEnabled ? 'btn-auto-on' : 'btn-auto-off';

    document.getElementById('c-logic').textContent = d.c_state;
    document.getElementById('c-age').textContent = d.c_age_s !== null ? ('hace ' + d.c_age_s + 's') : 'sin datos';
    document.getElementById('s-age').textContent = d.s_age_s !== null ? ('hace ' + d.s_age_s + 's') : 'sin datos';
    document.getElementById('cd-rem').textContent = d.cooldown_rem_s > 0 ? (d.cooldown_rem_s + 's restantes') : 'Listo';

    if (d.hosts) {
      document.getElementById('diag-host-c').textContent = d.hosts.c || 'no configurada';
      document.getElementById('diag-host-s').textContent = d.hosts.s || 'no configurada';
    }
    if (d.diag_meta) {
      document.getElementById('diag-psk-id').textContent =
        d.diag_meta.psk_id + ' (len=' + d.diag_meta.psk_len + (d.diag_meta.psk_is_hex ? ', HEX' : ', ASCII') + ')';
    }
    document.getElementById('diag-last-err').textContent = d.last_error ? d.last_error : 'Ninguno (comunicación limpia)';

    chart.data.labels = d.series.map(p => p.t);
    chart.data.datasets[0].data = d.series.map(p => p.plate_g);
    chart.data.datasets[1].data = d.series.map(p => p.tank_g);
    chart.update();

    const tbody = document.getElementById('log-body');
    if (d.dispense_log.length > 0) {
      tbody.innerHTML = d.dispense_log.map(row => `
        <tr>
          <td>${row.time}</td>
          <td>${row.op_id}</td>
          <td>${row.initial_g} g</td>
          <td>${row.final_g} g</td>
          <td><strong>+${row.gained_g} g</strong></td>
          <td>${row.duration_s} s</td>
          <td style="color:${row.verified ? '#22c55e' : '#ef4444'}; font-weight:700;">${row.status}</td>
        </tr>
      `).join('');
    }
  } catch (e) {
    console.error(e);
  }
}

async function toggleAuto() {
  const res = await fetch('/api/control/auto', {
    method: 'POST', headers: {'Content-Type': 'application/json'},
    body: JSON.stringify({enabled: !autoEnabled})
  });
  const d = await res.json();
  document.getElementById('action-feedback').textContent = d.ok ? 'Modo automático actualizado.' : d.error;
  fetchState();
}

async function manualDispense() {
  const res = await fetch('/api/control/manual_dispense', { method: 'POST' });
  const d = await res.json();
  document.getElementById('action-feedback').textContent = d.ok ? d.msg : d.error;
  fetchState();
}

async function emergencyStop() {
  const res = await fetch('/api/control/emergency_stop', { method: 'POST' });
  const d = await res.json();
  document.getElementById('action-feedback').textContent = d.ok ? d.msg : d.error;
  fetchState();
}

async function forceRefresh() {
  await fetch('/api/control/refresh', { method: 'POST' });
  fetchState();
}

async function runPingDiag() {
  const out = document.getElementById('diag-console');
  out.textContent = 'Ejecutando ping6 hacia Cliente C y Servidor S a través del Border Router...';
  const res = await fetch('/api/diag/ping', { method: 'POST' });
  const d = await res.json();
  out.textContent = '[PING6 CLIENTE C] ' + (d.c.ok ? 'OK' : 'FALLO') + ' -> ' + d.c.summary + ' | [PING6 SERVIDOR S] ' + (d.s.ok ? 'OK' : 'FALLO') + ' -> ' + d.s.summary;
}

async function runDiscoverDiag() {
  const out = document.getElementById('diag-console');
  out.textContent = 'Ejecutando handshake DTLS-PSK y consultando /.well-known/core y recursos de estado...';
  const res = await fetch('/api/diag/discover', { method: 'POST' });
  const d = await res.json();
  out.textContent = JSON.stringify(d, null, 2);
  fetchState();
}

async function updatePskDiag() {
  const psk_id = document.getElementById('inp-psk-id').value;
  const psk_key = document.getElementById('inp-psk-key').value;
  const host_c = document.getElementById('inp-host-c').value;
  const host_s = document.getElementById('inp-host-s').value;
  const out = document.getElementById('diag-console');
  const res = await fetch('/api/diag/psk', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ psk_id, psk_key, host_c, host_s })
  });
  const d = await res.json();
  out.textContent = d.msg || JSON.stringify(d);
  fetchState();
}

setInterval(fetchState, 1000);
fetchState();
</script>
</body>
</html>
"""


@app.route("/")
def index():
    return render_template_string(HTML_PAGE)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Dashboard NutriPaw (PetFeed IoT)")
    parser.add_argument("--host-c", default="", help="IPv6 OMR del ESP32-C6 Cliente C (sensores)")
    parser.add_argument("--host-s", default="", help="IPv6 OMR del ESP32-C6 Servidor S (actuador)")
    parser.add_argument("--port", type=int, default=5684, help="Puerto UDP CoAPS (default: 5684)")
    parser.add_argument("--psk-id", default="soilsense-pilot", help="Identidad DTLS PSK")
    parser.add_argument("--psk", default="nutripaw-2026", help="Clave DTLS PSK (usa hex:... para clave hex)")
    parser.add_argument("--path-c", default="/telemetry/status", help="Ruta CoAPS GET en Cliente C")
    parser.add_argument("--web-port", type=int, default=8050, help="Puerto HTTP local del dashboard")
    parser.add_argument("--demo", action="store_true", help="Ejecutar en modo simulación")
    args = parser.parse_args()

    CONFIG["host_c"] = args.host_c.strip("[]")
    CONFIG["host_s"] = args.host_s.strip("[]")
    CONFIG["port"] = args.port
    CONFIG["psk_id"] = args.psk_id
    CONFIG["psk"] = args.psk
    CONFIG["path_c_status"] = args.path_c
    CONFIG["demo"] = args.demo

    t = threading.Thread(target=poller_worker, daemon=True)
    t.start()

    print(f"NutriPaw Dashboard listo en http://0.0.0.0:{args.web_port}")
    app.run(host="0.0.0.0", port=args.web_port, debug=False)