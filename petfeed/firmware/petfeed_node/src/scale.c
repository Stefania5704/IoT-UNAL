/* Báscula del plato: celda de carga de 500 g + amplificador/ADC HX711.
 *
 * Zephyr no trae driver para el HX711, así que aquí está el protocolo completo
 * (datasheet HX711, "Serial Interface"):
 *
 *   1. Mientras el HX711 está convirtiendo, DT está en ALTO.
 *   2. Cuando tiene un dato listo, baja DT a BAJO (a 10 muestras/s: cada 100 ms).
 *   3. El micro da 24 pulsos en SCK. En cada pulso sale un bit por DT,
 *      empezando por el más significativo (MSB). El dato es de 24 bits en
 *      complemento a dos (puede ser negativo).
 *   4. Un pulso extra (el 25) elige la siguiente conversión: canal A, ganancia 128.
 *   5. SCK NUNCA debe quedarse en alto más de 60 us: el HX711 lo interpreta como
 *      "apágate". Por eso los 25 pulsos se dan con las interrupciones bloqueadas.
 */
#include <errno.h>
#include <math.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "app.h"

LOG_MODULE_REGISTER(scale, LOG_LEVEL_INF);

/* Pines declarados en boards/esp32c6_devkitc_hpcore.overlay (nodo zephyr,user) */
#define USER_NODE DT_PATH(zephyr_user)
static const struct gpio_dt_spec dout = GPIO_DT_SPEC_GET(USER_NODE, hx711_dout_gpios);
static const struct gpio_dt_spec sck = GPIO_DT_SPEC_GET(USER_NODE, hx711_sck_gpios);

/* Cuentas del HX711 por gramo. 0 = sin calibrar (se muestran cuentas crudas).
 * Después de "petfeed cal <g>" copia aquí el número que imprime, para que la
 * calibración sobreviva a un reinicio.
 */
#define CAL_COUNTS_PER_G 0.0f

/* A 10 SPS sale un dato cada 100 ms; si en 500 ms no hay dato, algo está mal */
#define READY_TIMEOUT_MS 500

static K_MUTEX_DEFINE(bus);      /* un solo hilo a la vez hablando con el HX711 */
static struct k_spinlock lock;   /* protege "last", offset y factor */
static struct bowl last;
static int32_t offset;
static float factor = CAL_COUNTS_PER_G;
static uint32_t n_reads, n_failed;

int scale_init(void)
{
	if (!gpio_is_ready_dt(&dout) || !gpio_is_ready_dt(&sck)) {
		LOG_ERR("GPIO no disponible para el HX711");
		return -ENODEV;
	}
	gpio_pin_configure_dt(&dout, GPIO_INPUT);
	/* SCK en bajo = HX711 encendido y convirtiendo */
	gpio_pin_configure_dt(&sck, GPIO_OUTPUT_INACTIVE);

	/* El HX711 necesita ~400 ms tras encender para dar datos estables */
	k_msleep(500);
	return 0;
}

/* Una conversión cruda de 24 bits con signo */
static int hx711_read_once(int32_t *out)
{
	int64_t deadline = k_uptime_get() + READY_TIMEOUT_MS;
	uint32_t v = 0;
	unsigned int key;

	/* Paso 2: esperar a que DT baje (dato listo) */
	while (gpio_pin_get_dt(&dout) == 1) {
		if (k_uptime_get() > deadline) {
			return -ETIMEDOUT;
		}
		k_msleep(1);
	}

	/* Pasos 3 y 4: 24 pulsos para leer + 1 pulso para "canal A, ganancia 128" */
	key = irq_lock();
	for (int i = 0; i < 24; i++) {
		gpio_pin_set_dt(&sck, 1);
		k_busy_wait(1);
		v = (v << 1) | (uint32_t)gpio_pin_get_dt(&dout);
		gpio_pin_set_dt(&sck, 0);
		k_busy_wait(1);
	}
	gpio_pin_set_dt(&sck, 1);
	k_busy_wait(1);
	gpio_pin_set_dt(&sck, 0);
	irq_unlock(key);

	/* El HX711 satura en 0x7FFFFF / 0x800000: señal fuera de rango */
	if (v == 0x7FFFFF || v == 0x800000) {
		return -ERANGE;
	}

	/* Extender el signo de 24 a 32 bits (complemento a dos) */
	*out = (int32_t)(v << 8) >> 8;
	return 0;
}

/* Promedio de n conversiones (reduce el ruido; n=4 tarda ~400 ms) */
static int hx711_read_avg(int n, int32_t *avg)
{
	int64_t sum = 0;
	int ok = 0, rc = 0;

	k_mutex_lock(&bus, K_FOREVER);
	for (int i = 0; i < n; i++) {
		int32_t v;

		rc = hx711_read_once(&v);
		if (rc == 0) {
			sum += v;
			ok++;
		} else if (rc == -ETIMEDOUT) {
			break;   /* no responde: no tiene sentido seguir esperando */
		}
	}
	k_mutex_unlock(&bus);

	K_SPINLOCK(&lock) {
		n_reads++;
		if (ok == 0) {
			n_failed++;
		}
	}

	if (ok == 0) {
		return rc;
	}
	*avg = (int32_t)(sum / ok);
	return 0;
}

int scale_sample(int n)
{
	int32_t raw;
	int rc = hx711_read_avg(n, &raw);

	if (rc == -ETIMEDOUT) {
		LOG_WRN("HX711 no responde: revisa VCC, GND, DT (GPIO%d) y SCK (GPIO%d)",
			dout.pin, sck.pin);
		return rc;
	}
	if (rc == -ERANGE) {
		LOG_WRN("HX711 saturado: revisa los 4 cables de la celda (E+, E-, A+, A-)");
		return rc;
	}
	if (rc < 0) {
		return rc;
	}

	K_SPINLOCK(&lock) {
		last.valid = true;
		last.raw = raw;
		/* Sin calibrar, "grams" muestra las cuentas sobre la tara */
		last.grams = factor != 0.0f ? (raw - offset) / factor : (float)(raw - offset);
		last.at_ms = k_uptime_get();
	}
	return 0;
}

struct bowl scale_get(void)
{
	struct bowl b;

	K_SPINLOCK(&lock) {
		b = last;
	}
	return b;
}

int scale_tare(int n)
{
	int32_t raw;
	int rc = hx711_read_avg(n, &raw);

	if (rc < 0) {
		return rc;
	}
	K_SPINLOCK(&lock) {
		offset = raw;
	}
	LOG_INF("Tara: offset = %d cuentas", raw);
	return 0;
}

int scale_calibrate(float known_g, int n, float *counts_per_g)
{
	int32_t raw;
	int32_t off;
	int rc;

	if (known_g <= 0.0f) {
		return -EINVAL;
	}
	rc = hx711_read_avg(n, &raw);
	if (rc < 0) {
		return rc;
	}
	K_SPINLOCK(&lock) {
		off = offset;
	}
	if (raw - off == 0) {
		return -EINVAL;
	}

	/* factor = (lectura con peso - lectura vacía) / gramos conocidos */
	*counts_per_g = (float)(raw - off) / known_g;
	scale_set_factor(*counts_per_g);
	return 0;
}

void scale_set_factor(float counts_per_g)
{
	K_SPINLOCK(&lock) {
		factor = counts_per_g;
	}
}

float scale_get_factor(void)
{
	float f;

	K_SPINLOCK(&lock) {
		f = factor;
	}
	return f;
}

int32_t scale_get_offset(void)
{
	int32_t o;

	K_SPINLOCK(&lock) {
		o = offset;
	}
	return o;
}

void scale_stats(uint32_t *reads, uint32_t *failed)
{
	K_SPINLOCK(&lock) {
		*reads = n_reads;
		*failed = n_failed;
	}
}
