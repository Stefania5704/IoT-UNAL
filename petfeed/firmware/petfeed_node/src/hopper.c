/* Tolva simulada: un potenciómetro hace de "sensor de nivel".
 *
 * El potenciómetro es un divisor de voltaje: sus patas de los extremos van a
 * 3V3 y GND, y la pata central (el cursor) entrega entre 0 V y 3.3 V según
 * cuánto lo gires. El ADC del ESP32-C6 convierte ese voltaje en un número, y
 * aquí lo pasamos a "% de comida en la tolva".
 */
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "app.h"

LOG_MODULE_REGISTER(hopper, LOG_LEVEL_INF);

/* Voltajes que corresponden a "tolva vacía" y "tolva llena". Gira el pot a
 * cada extremo, mira los mV con "petfeed stats" y ajusta si no llega a 0/100 %.
 */
#define POT_MV_EMPTY      100
#define POT_MV_FULL       3200
/* Capacidad simulada de la tolva */
#define HOPPER_CAPACITY_G 2000.0f
/* Muestras del ADC promediadas por lectura (quita el ruido del cursor) */
#define N_AVG             8

static const struct adc_dt_spec pot = ADC_DT_SPEC_GET(DT_PATH(zephyr_user));

static struct k_spinlock lock;
static struct hopper last;

int hopper_init(void)
{
	int rc;

	if (!adc_is_ready_dt(&pot)) {
		LOG_ERR("ADC no disponible");
		return -ENODEV;
	}
	rc = adc_channel_setup_dt(&pot);
	if (rc < 0) {
		LOG_ERR("No se pudo configurar el canal %d del ADC (%d)", pot.channel_id, rc);
	}
	return rc;
}

int hopper_sample(void)
{
	uint16_t buf;
	struct adc_sequence seq = {
		.buffer = &buf,
		.buffer_size = sizeof(buf),
	};
	int32_t sum = 0, mv;
	float pct;
	int rc;

	adc_sequence_init_dt(&pot, &seq);

	for (int i = 0; i < N_AVG; i++) {
		rc = adc_read_dt(&pot, &seq);
		if (rc < 0) {
			LOG_WRN("Lectura del ADC falló (%d)", rc);
			K_SPINLOCK(&lock) {
				last.ok = false;
			}
			return rc;
		}
		sum += buf;
	}

	/* Cuentas del ADC -> milivoltios (el driver ya aplica la calibración de fábrica) */
	mv = sum / N_AVG;
	rc = adc_raw_to_millivolts_dt(&pot, &mv);
	if (rc < 0) {
		K_SPINLOCK(&lock) {
			last.ok = false;
		}
		return rc;
	}

	/* Regla de tres entre "vacía" y "llena", recortada a 0..100 % */
	pct = 100.0f * (float)(mv - POT_MV_EMPTY) / (float)(POT_MV_FULL - POT_MV_EMPTY);
	pct = CLAMP(pct, 0.0f, 100.0f);

	K_SPINLOCK(&lock) {
		last.valid = true;
		/* Plausible: el cursor solo puede estar entre 0 y 3.3 V (con margen) */
		last.ok = mv >= 0 && mv <= 3500;
		last.mv = mv;
		last.percent = pct;
		last.grams = pct * HOPPER_CAPACITY_G / 100.0f;
	}
	return 0;
}

struct hopper hopper_get(void)
{
	struct hopper h;

	K_SPINLOCK(&lock) {
		h = last;
	}
	return h;
}
