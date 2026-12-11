/* Servidor CoAPS del nodo C (sensores) para el dashboard NutriPaw, al estilo de
 * lab6_secure: CoAP sobre DTLS 1.2 con clave precompartida (PSK) en UDP 5684.
 * La identidad y la clave PSK vienen de CONFIG_LAB_PSK_ID y CONFIG_LAB_PSK (Kconfig).
 *
 * Recurso para el dashboard (payload CBOR, Content-Format 60):
 *
 *   /status, /telemetry/status   GET (+Observe)
 *       {"plate_g": float, "tank_g": float, "hx711_cal": bool,
 *        "pot_ok": bool, "dispensing": bool}
 *
 * Recursos del diseño original (docs/arquitectura.md), siguen disponibles:
 *
 *   /pet/bowl      GET (+Observe)  {"w": float16}           gramos en el plato
 *   /pet/hopper    GET (+Observe)  {"p": uint}              % de la tolva (0..100)
 *   /act/dispense  GET (+Observe)  {"s": uint, "r": float16} estado (0 espera, 1 dispensando)
 *                                                           y gramos del último dispensado
 *                  PUT             {"g": uint} en CBOR, o el texto "50" (el shell
 *                                  de OpenThread no puede mandar binario)
 *
 * GET /.well-known/core (descubrimiento, RFC 6690) lo responde el servidor de Zephyr.
 *
 * Observe (RFC 7641): cada segundo se revisa si hay que avisar a los observadores.
 *   status:   si cambia algún booleano, el plato más de 2 g o la tolva más de 50 g,
 *             o un "sigo vivo" cada 45 s
 *   bowl:     si el peso cambió más de 2 g, o un "sigo vivo" cada 45 s
 *   hopper:   si el nivel cambió 5 puntos o más, o cada 45 s
 *   dispense: cuando cambia el estado (empieza o termina un dispensado)
 */
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/coap_service.h>
#include <zephyr/net/coap_link_format.h>
#include <zephyr/net/tls_credentials.h>
#include <zephyr/sys/util.h>
#include <zcbor_decode.h>
#include <zcbor_encode.h>

#include "app.h"

LOG_MODULE_REGISTER(coap_res, LOG_LEVEL_INF);

#define BOWL_THRESHOLD_G   2.0f
#define HOPPER_THRESHOLD_P 5
#define HEARTBEAT_S        45
#define TANK_THRESHOLD_G   50.0f
/* Si el HX711 no entrega una lectura en este tiempo, se considera caído */
#define HX711_STALE_MS     3000

#define PSK_TAG 1

static uint16_t coaps_port = 5684;
static const sec_tag_t sec_tags[] = { PSK_TAG };

/* Se arranca desde coaps_server_start(), después de registrar la PSK (como lab6_secure) */
COAPS_SERVICE_DEFINE(petfeed, NULL, &coaps_port, 0, sec_tags, sizeof(sec_tags));

int coaps_server_start(void)
{
	/* tls_credential_add(tag, tipo, valor, longitud): la clave y la identidad PSK */
	int r = tls_credential_add(PSK_TAG, TLS_CREDENTIAL_PSK, CONFIG_LAB_PSK,
				   strlen(CONFIG_LAB_PSK));

	if (r == 0) {
		r = tls_credential_add(PSK_TAG, TLS_CREDENTIAL_PSK_ID, CONFIG_LAB_PSK_ID,
				       strlen(CONFIG_LAB_PSK_ID));
	}
	if (r == 0) {
		r = coap_service_start(&petfeed);
	}
	if (r < 0) {
		LOG_ERR("Servidor CoAPS no arrancó (%d)", r);
	} else {
		LOG_INF("CoAPS en UDP %u, identidad PSK \"%s\"", coaps_port, CONFIG_LAB_PSK_ID);
	}
	return r;
}

/* ----------------------------- utilidades ----------------------------- */

/* Respuesta a req: ACK si la petición era CON, NON si no */
static int response_init(struct coap_packet *rsp, uint8_t *buf, size_t size,
			 const struct coap_packet *req, uint8_t code)
{
	uint8_t token[COAP_TOKEN_MAX_LEN];
	uint8_t tkl = coap_header_get_token(req, token);
	bool con = coap_header_get_type(req) == COAP_TYPE_CON;

	return coap_packet_init(rsp, buf, size, COAP_VERSION_1,
				con ? COAP_TYPE_ACK : COAP_TYPE_NON_CON, tkl, token, code,
				con ? coap_header_get_id(req) : coap_next_id());
}

static const char *peer_str(const struct net_sockaddr *addr, char *buf, size_t size)
{
	return net_addr_ntop(NET_AF_INET6, &net_sin6(addr)->sin6_addr, buf, size);
}

/* Opciones en orden de número: Observe (6) y luego Content-Format (12) */
static int append_cbor(struct coap_packet *pkt, int observe_seq, const uint8_t *cbor, size_t n)
{
	int r = 0;

	if (n == 0) {
		return -ENOMEM;
	}
	if (observe_seq >= 0) {
		r = coap_append_option_int(pkt, COAP_OPTION_OBSERVE, observe_seq);
	}
	if (r == 0) {
		r = coap_append_option_int(pkt, COAP_OPTION_CONTENT_FORMAT,
					   COAP_CONTENT_FORMAT_APP_CBOR);
	}
	if (r == 0) {
		r = coap_packet_append_payload_marker(pkt);
	}
	if (r == 0) {
		r = coap_packet_append_payload(pkt, cbor, n);
	}
	return r;
}

/* Responde a un GET con el CBOR dado; registra o cancela la observación si la piden */
static int reply_get(struct coap_resource *res, struct coap_packet *req,
		     struct net_sockaddr *addr, net_socklen_t addr_len, const uint8_t *cbor,
		     size_t n, const char *name)
{
	uint8_t buf[CONFIG_COAP_SERVER_MESSAGE_SIZE];
	struct coap_packet rsp;
	char peer[NET_IPV6_ADDR_LEN];
	char hex[2 * 16 + 1];
	int obs = coap_resource_parse_observe(res, req, addr);
	int r = response_init(&rsp, buf, sizeof(buf), req, COAP_RESPONSE_CODE_CONTENT);

	if (r == 0) {
		r = append_cbor(&rsp, obs == 0 ? res->age : -1, cbor, n);
	}
	if (r < 0) {
		return r;
	}
	bin2hex(cbor, MIN(n, 16), hex, sizeof(hex));
	LOG_INF("GET %s desde %s%s: 2.05 (CBOR %s)", name, peer_str(addr, peer, sizeof(peer)),
		obs == 0 ? " (observe)" : obs == 1 ? " (cancela)" : "", hex);
	return coap_resource_send(res, &rsp, addr, addr_len, NULL);
}

/* 5.03 cuando todavía no hay lectura del sensor */
static int reply_unavailable(struct coap_resource *res, struct coap_packet *req,
			     struct net_sockaddr *addr, net_socklen_t addr_len)
{
	uint8_t buf[CONFIG_COAP_SERVER_MESSAGE_SIZE];
	struct coap_packet rsp;
	int r = response_init(&rsp, buf, sizeof(buf), req,
			      COAP_RESPONSE_CODE_SERVICE_UNAVAILABLE);

	if (r < 0) {
		return r;
	}
	return coap_resource_send(res, &rsp, addr, addr_len, NULL);
}

/* Notificación Observe con el CBOR dado */
static void send_notify(struct coap_resource *res, struct coap_observer *obs, uint8_t type,
			const uint8_t *cbor, size_t n)
{
	uint8_t buf[CONFIG_COAP_SERVER_MESSAGE_SIZE];
	struct coap_packet pkt;
	int r = coap_packet_init(&pkt, buf, sizeof(buf), COAP_VERSION_1, type, obs->tkl,
				 obs->token, COAP_RESPONSE_CODE_CONTENT, coap_next_id());

	if (r == 0) {
		r = append_cbor(&pkt, res->age, cbor, n);
	}
	if (r == 0) {
		r = coap_resource_send(res, &pkt, net_sad(&obs->addr),
				       net_family2size(obs->addr.ss_family), NULL);
	}
	if (r < 0) {
		LOG_WRN("Notificación fallida (%d)", r);
	}
}

/* ------------------------------ codificadores ------------------------------ */

/* A1 61 77 F9 hh ll = {"w": <float16>} */
static size_t encode_bowl(float w, uint8_t *buf, size_t size)
{
	ZCBOR_STATE_E(zs, 1, buf, size, 1);

	if (!(zcbor_map_start_encode(zs, 1) && zcbor_tstr_put_lit(zs, "w") &&
	      zcbor_float16_put(zs, w) && zcbor_map_end_encode(zs, 1))) {
		return 0;
	}
	return zs->payload - buf;
}

/* A1 61 70 .. = {"p": <uint>} */
static size_t encode_hopper(uint32_t p, uint8_t *buf, size_t size)
{
	ZCBOR_STATE_E(zs, 1, buf, size, 1);

	if (!(zcbor_map_start_encode(zs, 1) && zcbor_tstr_put_lit(zs, "p") &&
	      zcbor_uint32_put(zs, p) && zcbor_map_end_encode(zs, 1))) {
		return 0;
	}
	return zs->payload - buf;
}

/* A2 61 73 0X 61 72 F9 hh ll = {"s": <0|1>, "r": <float16>} */
static size_t encode_dispense(uint32_t s, float r_g, uint8_t *buf, size_t size)
{
	ZCBOR_STATE_E(zs, 1, buf, size, 1);

	if (!(zcbor_map_start_encode(zs, 2) && zcbor_tstr_put_lit(zs, "s") &&
	      zcbor_uint32_put(zs, s) && zcbor_tstr_put_lit(zs, "r") &&
	      zcbor_float16_put(zs, r_g) && zcbor_map_end_encode(zs, 2))) {
		return 0;
	}
	return zs->payload - buf;
}

static uint32_t hopper_pct(const struct hopper *h)
{
	return (uint32_t)lroundf(h->percent);
}

/* ------------------------- /status y /telemetry/status ------------------------- */

struct status {
	float plate_g;
	float tank_g;
	bool hx711_cal;
	bool pot_ok;
	bool dispensing;
};

static struct status status_now(void)
{
	struct bowl b = scale_get();
	struct hopper h = hopper_get();
	enum feeder_state st;
	float last_g;
	bool hx711_alive = b.valid && k_uptime_get() - b.at_ms < HX711_STALE_MS;

	feeder_status(&st, &last_g);

	return (struct status){
		/* Sin calibrar, plate_g son cuentas sobre la tara (hx711_cal = false lo indica) */
		.plate_g = b.valid ? b.grams : 0.0f,
		.tank_g = h.valid ? h.grams : 0.0f,
		.hx711_cal = hx711_alive && scale_get_factor() != 0.0f,
		.pot_ok = h.valid && h.ok,
		.dispensing = st == FEEDER_DISPENSING,
	};
}

/* Mapa CBOR de 5 pares (A5 ...), con las llaves exactas que espera el dashboard */
static size_t encode_status_map(const struct status *s, uint8_t *buf, size_t size)
{
	ZCBOR_STATE_E(zs, 1, buf, size, 1);

	if (!(zcbor_map_start_encode(zs, 5) &&
	      zcbor_tstr_put_lit(zs, "plate_g") && zcbor_float32_put(zs, s->plate_g) &&
	      zcbor_tstr_put_lit(zs, "tank_g") && zcbor_float32_put(zs, s->tank_g) &&
	      zcbor_tstr_put_lit(zs, "hx711_cal") && zcbor_bool_put(zs, s->hx711_cal) &&
	      zcbor_tstr_put_lit(zs, "pot_ok") && zcbor_bool_put(zs, s->pot_ok) &&
	      zcbor_tstr_put_lit(zs, "dispensing") && zcbor_bool_put(zs, s->dispensing) &&
	      zcbor_map_end_encode(zs, 5))) {
		return 0;
	}
	return zs->payload - buf;
}

static uint8_t status_type = COAP_TYPE_NON_CON;
static struct status status_last;
static int64_t status_last_ms;

static int status_coap_get(struct coap_resource *res, struct coap_packet *req,
			   struct net_sockaddr *addr, net_socklen_t addr_len)
{
	struct status s = status_now();
	uint8_t cbor[64];

	return reply_get(res, req, addr, addr_len, cbor,
			 encode_status_map(&s, cbor, sizeof(cbor)), "/status");
}

static void status_coap_notify(struct coap_resource *res, struct coap_observer *obs)
{
	struct status s = status_now();
	uint8_t cbor[64];

	send_notify(res, obs, status_type, cbor, encode_status_map(&s, cbor, sizeof(cbor)));
}

/* Atributos que anuncia /.well-known/core: ct=60 (CBOR) y observable */
static const char *const status_attrs[] = { "ct=60", "obs", NULL };
static struct coap_core_metadata status_meta = { .attributes = status_attrs };

static const char *const status_path[] = { "status", NULL };
COAP_RESOURCE_DEFINE(status_res, petfeed, {
	.get = status_coap_get,
	.path = status_path,
	.notify = status_coap_notify,
	.user_data = &status_meta,
});

static const char *const telemetry_path[] = { "telemetry", "status", NULL };
COAP_RESOURCE_DEFINE(telemetry_res, petfeed, {
	.get = status_coap_get,
	.path = telemetry_path,
	.notify = status_coap_notify,
	.user_data = &status_meta,
});

/* -------------------------------- /pet/bowl -------------------------------- */

static uint8_t bowl_type = COAP_TYPE_NON_CON;
static float bowl_last;
static int64_t bowl_last_ms;

static int bowl_coap_get(struct coap_resource *res, struct coap_packet *req,
		    struct net_sockaddr *addr, net_socklen_t addr_len)
{
	struct bowl b = scale_get();
	uint8_t cbor[8];

	if (!b.valid) {
		return reply_unavailable(res, req, addr, addr_len);
	}
	return reply_get(res, req, addr, addr_len, cbor, encode_bowl(b.grams, cbor, sizeof(cbor)),
			 "/pet/bowl");
}

static void bowl_notify(struct coap_resource *res, struct coap_observer *obs)
{
	uint8_t cbor[8];

	send_notify(res, obs, bowl_type, cbor, encode_bowl(scale_get().grams, cbor, sizeof(cbor)));
}

static const char *const bowl_path[] = { "pet", "bowl", NULL };
COAP_RESOURCE_DEFINE(bowl_res, petfeed, {
	.get = bowl_coap_get,
	.path = bowl_path,
	.notify = bowl_notify,
});

/* ------------------------------- /pet/hopper ------------------------------- */

static uint8_t hopper_type = COAP_TYPE_NON_CON;
static uint32_t hopper_last;
static int64_t hopper_last_ms;

static int hopper_coap_get(struct coap_resource *res, struct coap_packet *req,
		      struct net_sockaddr *addr, net_socklen_t addr_len)
{
	struct hopper h = hopper_get();
	uint8_t cbor[8];

	if (!h.valid) {
		return reply_unavailable(res, req, addr, addr_len);
	}
	return reply_get(res, req, addr, addr_len, cbor,
			 encode_hopper(hopper_pct(&h), cbor, sizeof(cbor)), "/pet/hopper");
}

static void hopper_notify(struct coap_resource *res, struct coap_observer *obs)
{
	struct hopper h = hopper_get();
	uint8_t cbor[8];

	send_notify(res, obs, hopper_type, cbor, encode_hopper(hopper_pct(&h), cbor, sizeof(cbor)));
}

static const char *const hopper_path[] = { "pet", "hopper", NULL };
COAP_RESOURCE_DEFINE(hopper_res, petfeed, {
	.get = hopper_coap_get,
	.path = hopper_path,
	.notify = hopper_notify,
});

/* ------------------------------ /act/dispense ------------------------------ */

static enum feeder_state dispense_last_state = FEEDER_IDLE;

static size_t encode_status(uint8_t *buf, size_t size)
{
	enum feeder_state st;
	float last_g;

	feeder_status(&st, &last_g);
	return encode_dispense(st == FEEDER_DISPENSING ? 1 : 0, last_g, buf, size);
}

static int dispense_coap_get(struct coap_resource *res, struct coap_packet *req,
			struct net_sockaddr *addr, net_socklen_t addr_len)
{
	uint8_t cbor[12];

	return reply_get(res, req, addr, addr_len, cbor, encode_status(cbor, sizeof(cbor)),
			 "/act/dispense");
}

/* Lee los gramos pedidos: CBOR {"g": uint} o texto "50" */
static int decode_grams(const struct coap_packet *req, uint32_t *g)
{
	uint16_t len;
	const uint8_t *p = coap_packet_get_payload(req, &len);
	int format = coap_get_option_int(req, COAP_OPTION_CONTENT_FORMAT);

	if (p == NULL || len == 0) {
		return -EINVAL;
	}
	if (format == COAP_CONTENT_FORMAT_APP_CBOR) {
		ZCBOR_STATE_D(zs, 1, p, len, 1, 0);

		if (!(zcbor_map_start_decode(zs) && zcbor_tstr_expect_lit(zs, "g") &&
		      zcbor_uint32_decode(zs, g) && zcbor_map_end_decode(zs))) {
			return -EINVAL;
		}
		return 0;
	}
	if (format < 0 || format == COAP_CONTENT_FORMAT_TEXT_PLAIN) {
		char txt[8];
		char *end;

		if (len >= sizeof(txt)) {
			return -EINVAL;
		}
		memcpy(txt, p, len);
		txt[len] = '\0';
		*g = strtoul(txt, &end, 10);
		return (end == txt || *end != '\0') ? -EINVAL : 0;
	}
	return -EINVAL;
}

static int dispense_coap_put(struct coap_resource *res, struct coap_packet *req,
			struct net_sockaddr *addr, net_socklen_t addr_len)
{
	uint8_t buf[CONFIG_COAP_SERVER_MESSAGE_SIZE];
	struct coap_packet rsp;
	char peer[NET_IPV6_ADDR_LEN];
	uint8_t cbor[12];
	uint32_t g;
	uint8_t code;
	int rc;

	peer_str(addr, peer, sizeof(peer));

	if (decode_grams(req, &g) < 0) {
		LOG_WRN("PUT /act/dispense desde %s: payload no es {\"g\": n} ni \"n\" -> 4.00", peer);
		return COAP_RESPONSE_CODE_BAD_REQUEST;
	}

	rc = feeder_dispense((float)g);
	switch (rc) {
	case 0:
		code = COAP_RESPONSE_CODE_CHANGED;           /* 2.04: empezó */
		break;
	case -EINVAL:
		code = COAP_RESPONSE_CODE_BAD_REQUEST;       /* 4.00: fuera de 1..400 g */
		break;
	default:
		code = COAP_RESPONSE_CODE_SERVICE_UNAVAILABLE; /* 5.03: sin calibrar, tolva vacía u ocupado */
		break;
	}
	LOG_INF("PUT /act/dispense desde %s: %u g -> %d.%02d (%d)", peer, g, code >> 5, code & 0x1f,
		rc);

	rc = response_init(&rsp, buf, sizeof(buf), req, code);
	if (rc == 0) {
		rc = append_cbor(&rsp, -1, cbor, encode_status(cbor, sizeof(cbor)));
	}
	if (rc < 0) {
		return rc;
	}
	return coap_resource_send(res, &rsp, addr, addr_len, NULL);
}

static void dispense_notify(struct coap_resource *res, struct coap_observer *obs)
{
	uint8_t cbor[12];

	send_notify(res, obs, COAP_TYPE_CON, cbor, encode_status(cbor, sizeof(cbor)));
}

static const char *const dispense_path[] = { "act", "dispense", NULL };
COAP_RESOURCE_DEFINE(dispense_res, petfeed, {
	.get = dispense_coap_get,
	.put = dispense_coap_put,
	.path = dispense_path,
	.notify = dispense_notify,
});

/* ------------------------- política Observe (1 s) ------------------------- */

static void policy(struct k_work *work)
{
	int64_t now = k_uptime_get();
	struct bowl b = scale_get();
	struct hopper h = hopper_get();
	enum feeder_state st;
	float last_g;

	if (b.valid && !sys_slist_is_empty(&bowl_res.observers)) {
		bool change = fabsf(b.grams - bowl_last) > BOWL_THRESHOLD_G;
		bool beat = now - bowl_last_ms >= HEARTBEAT_S * MSEC_PER_SEC;

		if (change || beat) {
			/* Los "sigo vivo" van CON: si el observador desapareció, se descarta */
			bowl_type = change ? COAP_TYPE_NON_CON : COAP_TYPE_CON;
			bowl_last = b.grams;
			bowl_last_ms = now;
			coap_resource_notify(&bowl_res);
		}
	}

	if (h.valid && !sys_slist_is_empty(&hopper_res.observers)) {
		uint32_t p = hopper_pct(&h);
		bool change = (p > hopper_last ? p - hopper_last : hopper_last - p) >=
			      HOPPER_THRESHOLD_P;
		bool beat = now - hopper_last_ms >= HEARTBEAT_S * MSEC_PER_SEC;

		if (change || beat) {
			hopper_type = change ? COAP_TYPE_NON_CON : COAP_TYPE_CON;
			hopper_last = p;
			hopper_last_ms = now;
			coap_resource_notify(&hopper_res);
		}
	}

	if (!sys_slist_is_empty(&status_res.observers) ||
	    !sys_slist_is_empty(&telemetry_res.observers)) {
		struct status now_s = status_now();
		bool change = now_s.hx711_cal != status_last.hx711_cal ||
			      now_s.pot_ok != status_last.pot_ok ||
			      now_s.dispensing != status_last.dispensing ||
			      fabsf(now_s.plate_g - status_last.plate_g) > BOWL_THRESHOLD_G ||
			      fabsf(now_s.tank_g - status_last.tank_g) > TANK_THRESHOLD_G;
		bool beat = now - status_last_ms >= HEARTBEAT_S * MSEC_PER_SEC;

		if (change || beat) {
			status_type = change ? COAP_TYPE_NON_CON : COAP_TYPE_CON;
			status_last = now_s;
			status_last_ms = now;
			coap_resource_notify(&status_res);
			coap_resource_notify(&telemetry_res);
		}
	}

	feeder_status(&st, &last_g);
	if (st != dispense_last_state) {
		dispense_last_state = st;
		if (!sys_slist_is_empty(&dispense_res.observers)) {
			coap_resource_notify(&dispense_res);
		}
	}

	k_work_schedule(k_work_delayable_from_work(work), K_SECONDS(1));
}

static K_WORK_DELAYABLE_DEFINE(policy_work, policy);

static int coap_res_init(void)
{
	bowl_last_ms = hopper_last_ms = status_last_ms = k_uptime_get();
	k_work_schedule(&policy_work, K_SECONDS(1));
	return 0;
}

SYS_INIT(coap_res_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
