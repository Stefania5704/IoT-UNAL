/* El "cerebro" del dispensador.
 *
 * Un hilo (sampler) lee cada 500 ms el plato (HX711) y la tolva (potenciómetro)
 * y, si hay un dispensado en curso, decide cuándo termina:
 *
 *   petfeed dispense 50   ->  el LED se pone BLANCO ("motor encendido").
 *                             Tú echas comida en el plato a mano (simulación).
 *                             Cuando el plato subió 50 g, el LED se apaga del blanco
 *                             y el log dice cuánto se sirvió y en cuánto tiempo.
 *
 * También registra los comandos "petfeed ..." del shell.
 */
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>

#include "app.h"

LOG_MODULE_REGISTER(feeder, LOG_LEVEL_INF);

#define SAMPLE_MS        500
#define SCALE_AVG        4       /* conversiones del HX711 por lectura (~400 ms) */
#define TARE_AVG         10      /* conversiones para tara y calibración (~1 s) */
#define BOWL_MAX_G       550.0f  /* la celda es de 500 g: por encima, sobrecarga */
#define HOPPER_MIN_PCT   10.0f   /* por debajo, la tolva se considera vacía */
#define DISPENSE_MAX_G   400.0f
#define DISPENSE_TOL_G   2.0f    /* margen para dar por cumplida la porción */
#define DISPENSE_TIMEOUT_S 60    /* si en 60 s no cae la comida: atasco o tolva vacía */

static struct k_spinlock lock;
static enum feeder_state state = FEEDER_IDLE;
static float target_g, start_g;
static float last_served_g;   /* gramos servidos en el último dispensado */
static int64_t start_ms;
static bool log_samples;

/* Resultado de un dispensado, para imprimirlo fuera del spinlock */
struct result {
	const char *why;
	float served, target, secs;
};

/* Termina un dispensado; llamar con "lock" tomado */
static struct result finish(const char *why, float served, int64_t now)
{
	struct result r = { why, served, target_g, (now - start_ms) / 1000.0f };

	state = FEEDER_IDLE;
	last_served_g = served;
	return r;
}

static void log_result(const struct result *r)
{
	if (r->why != NULL) {
		LOG_INF("Dispensado %s: %.1f g de %.1f g en %.1f s", r->why, (double)r->served,
			(double)r->target, (double)r->secs);
	}
}

static void step_dispense(const struct bowl *b, const struct hopper *h)
{
	int64_t now = k_uptime_get();
	struct result r = { 0 };
	enum feeder_state st;

	K_SPINLOCK(&lock) {
		if (state == FEEDER_DISPENSING && b->valid) {
			float served = b->grams - start_g;

			if (served >= target_g - DISPENSE_TOL_G) {
				r = finish("completo", served, now);
			} else if (now - start_ms > DISPENSE_TIMEOUT_S * MSEC_PER_SEC) {
				r = finish("INCOMPLETO (tiempo agotado: ¿atasco o tolva vacía?)",
					   served, now);
			}
		}
		st = state;
	}

	log_result(&r);
	led_show(st, h->valid ? h->percent : 0.0f);
}

static void sampler(void *p1, void *p2, void *p3)
{
	int64_t next;

	if (scale_init() < 0 || hopper_init() < 0) {
		LOG_ERR("Fallo al iniciar los sensores; revisa el overlay y el cableado");
	}

	/* Tara automática al arrancar: el plato debe estar VACÍO al encender */
	if (scale_tare(TARE_AVG) == 0) {
		LOG_INF("Tara automática hecha (deja el plato vacío al encender)");
	}
	if (scale_get_factor() == 0.0f) {
		LOG_WRN("Báscula SIN calibrar: \"grams\" muestra cuentas. Usa: petfeed cal <g>");
	}

	next = k_uptime_get();
	while (true) {
		scale_sample(SCALE_AVG);
		hopper_sample();

		struct bowl b = scale_get();
		struct hopper h = hopper_get();

		if (b.valid && b.grams > BOWL_MAX_G && scale_get_factor() != 0.0f) {
			LOG_WRN("Sobrecarga: %.0f g supera la capacidad de la celda", (double)b.grams);
		}

		step_dispense(&b, &h);

		if (log_samples) {
			/* Sin calibrar, el "peso" son cuentas sobre la tara, no gramos */
			LOG_INF("plato: %7.1f %s (raw %d) | tolva: %5.1f %% = %6.0f g (%d mV)",
				(double)b.grams, scale_get_factor() != 0.0f ? "g" : "cuentas",
				b.raw, (double)h.percent, (double)h.grams, h.mv);
		}

		next += SAMPLE_MS;
		k_sleep(K_TIMEOUT_ABS_MS(next));
	}
}

/* Prioridad 10, como el sampler del lab 4 */
K_THREAD_DEFINE(sampler_tid, 3072, sampler, NULL, NULL, NULL, 10, 0, 0);

/* ====================== API usada por el shell y por CoAP ====================== */

int feeder_dispense(float g)
{
	struct bowl b = scale_get();
	struct hopper h = hopper_get();
	int rc = 0;

	if (g <= 0.0f || g > DISPENSE_MAX_G) {
		return -EINVAL;      /* porción fuera de rango */
	}
	if (scale_get_factor() == 0.0f || !b.valid) {
		return -EAGAIN;      /* báscula sin calibrar o sin lectura */
	}
	if (!h.valid || h.percent < HOPPER_MIN_PCT) {
		return -ENODATA;     /* tolva vacía */
	}

	K_SPINLOCK(&lock) {
		if (state == FEEDER_DISPENSING) {
			rc = -EBUSY;  /* ya hay uno en curso */
		} else {
			state = FEEDER_DISPENSING;
			target_g = g;
			start_g = b.grams;
			start_ms = k_uptime_get();
		}
	}
	if (rc == 0) {
		led_show(FEEDER_DISPENSING, h.percent);
		LOG_INF("Dispensando %.1f g (plato en %.1f g)", (double)g, (double)b.grams);
	}
	return rc;
}

void feeder_status(enum feeder_state *st, float *last_g)
{
	K_SPINLOCK(&lock) {
		*st = state;
		*last_g = last_served_g;
	}
}

/* ============================ Comandos de shell ============================ */

static int parse_float(const char *s, float *out)
{
	char *end;

	*out = strtof(s, &end);
	return (end == s || *end != '\0') ? -EINVAL : 0;
}

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	struct bowl b = scale_get();
	struct hopper h = hopper_get();
	float f = scale_get_factor();
	uint32_t reads, failed;
	enum feeder_state st;

	scale_stats(&reads, &failed);
	K_SPINLOCK(&lock) {
		st = state;
	}

	if (b.valid) {
		shell_print(sh, "plato:    %.1f %s (raw %d, offset %d, hace %lld ms)",
			    (double)b.grams, f != 0.0f ? "g" : "cuentas", b.raw,
			    scale_get_offset(), k_uptime_get() - b.at_ms);
	} else {
		shell_print(sh, "plato:    sin lectura todavía");
	}
	shell_print(sh, "factor:   %.3f cuentas/g%s", (double)f, f != 0.0f ? "" : " (SIN calibrar)");
	shell_print(sh, "lecturas: %u, fallidas %u", reads, failed);
	if (h.valid) {
		shell_print(sh, "tolva:    %.1f %% = %.0f g (%d mV)", (double)h.percent,
			    (double)h.grams, h.mv);
	}
	shell_print(sh, "estado:   %s", st == FEEDER_DISPENSING ? "DISPENSANDO" : "en espera");
	return 0;
}

static int cmd_tare(const struct shell *sh, size_t argc, char **argv)
{
	shell_print(sh, "Tarando (~1 s), no toques el plato...");
	if (scale_tare(TARE_AVG) < 0) {
		shell_error(sh, "El HX711 no respondió");
		return -EIO;
	}
	shell_print(sh, "Listo: el plato ahora marca 0");
	return 0;
}

static int cmd_cal(const struct shell *sh, size_t argc, char **argv)
{
	float g, f;
	int rc;

	if (parse_float(argv[1], &g) < 0 || g <= 0.0f) {
		shell_error(sh, "Uso: petfeed cal <gramos del peso conocido>");
		return -EINVAL;
	}
	shell_print(sh, "Midiendo %.1f g (~1 s), no toques el plato...", (double)g);
	rc = scale_calibrate(g, TARE_AVG, &f);
	if (rc < 0) {
		shell_error(sh, "No se pudo calibrar (%d). ¿Hiciste la tara con el plato vacío?", rc);
		return rc;
	}
	shell_print(sh, "Factor = %.3f cuentas/g", (double)f);
	shell_print(sh, "Para que no se pierda al reiniciar, pon en src/scale.c:");
	shell_print(sh, "  #define CAL_COUNTS_PER_G %.3ff", (double)f);
	if (f < 0.0f) {
		shell_warn(sh, "El factor es negativo: la celda está al revés o A+/A- cruzados "
			       "(funciona igual, pero conviene corregirlo)");
	}
	return 0;
}

static int cmd_factor(const struct shell *sh, size_t argc, char **argv)
{
	float f;

	if (parse_float(argv[1], &f) < 0 || f == 0.0f) {
		shell_error(sh, "Uso: petfeed factor <cuentas por gramo, distinto de 0>");
		return -EINVAL;
	}
	scale_set_factor(f);
	shell_print(sh, "Factor = %.3f cuentas/g", (double)f);
	return 0;
}

static int cmd_dispense(const struct shell *sh, size_t argc, char **argv)
{
	float g;
	int rc;

	if (parse_float(argv[1], &g) < 0) {
		g = -1.0f;
	}
	rc = feeder_dispense(g);

	switch (rc) {
	case 0:
		shell_print(sh, "Dispensando %.1f g. LED blanco = motor encendido.", (double)g);
		shell_print(sh, "Simulación: echa comida en el plato hasta que el LED cambie.");
		break;
	case -EINVAL:
		shell_error(sh, "Uso: petfeed dispense <gramos, 1..%.0f>", (double)DISPENSE_MAX_G);
		break;
	case -EAGAIN:
		shell_error(sh, "Primero calibra la báscula: petfeed cal <g>");
		break;
	case -ENODATA:
		shell_error(sh, "Tolva vacía: gira el potenciómetro para \"llenarla\"");
		break;
	case -EBUSY:
		shell_error(sh, "Ya hay un dispensado en curso (petfeed cancel para pararlo)");
		break;
	}
	return rc;
}

static int cmd_cancel(const struct shell *sh, size_t argc, char **argv)
{
	struct bowl b = scale_get();
	struct result r = { 0 };

	K_SPINLOCK(&lock) {
		if (state == FEEDER_DISPENSING) {
			r = finish("cancelado", b.grams - start_g, k_uptime_get());
		}
	}
	if (r.why == NULL) {
		shell_print(sh, "No hay ningún dispensado en curso");
	}
	log_result(&r);
	return 0;
}

static int cmd_log(const struct shell *sh, size_t argc, char **argv)
{
	if (strcmp(argv[1], "on") == 0) {
		log_samples = true;
	} else if (strcmp(argv[1], "off") == 0) {
		log_samples = false;
	} else {
		shell_error(sh, "Uso: petfeed log on|off");
		return -EINVAL;
	}
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(petfeed_cmds,
	SHELL_CMD_ARG(stats, NULL, "Peso del plato, nivel de la tolva y estado", cmd_stats, 1, 0),
	SHELL_CMD_ARG(log, NULL, "Imprimir cada lectura: log on|off", cmd_log, 2, 0),
	SHELL_CMD_ARG(tare, NULL, "Poner el plato en 0 g (plato vacío)", cmd_tare, 1, 0),
	SHELL_CMD_ARG(cal, NULL, "Calibrar con un peso conocido: cal <g>", cmd_cal, 2, 0),
	SHELL_CMD_ARG(factor, NULL, "Fijar el factor a mano: factor <cuentas/g>", cmd_factor, 2, 0),
	SHELL_CMD_ARG(dispense, NULL, "Servir una porción: dispense <g>", cmd_dispense, 2, 0),
	SHELL_CMD_ARG(cancel, NULL, "Cancelar el dispensado en curso", cmd_cancel, 1, 0),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(petfeed, &petfeed_cmds, "Dispensador PetFeed", NULL);
