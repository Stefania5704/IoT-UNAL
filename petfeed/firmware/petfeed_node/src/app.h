#ifndef APP_H_
#define APP_H_

#include <stdbool.h>
#include <stdint.h>

/* ===================== Plato (HX711 + celda de carga) ===================== */

struct bowl {
	bool valid;      /* false hasta la primera lectura buena */
	float grams;     /* peso en el plato, ya con tara y calibración */
	int32_t raw;     /* promedio crudo del HX711 (cuentas de 24 bits con signo) */
	int64_t at_ms;   /* uptime de la lectura */
};

int scale_init(void);
/* Lee el HX711 (promedia n conversiones) y actualiza el último valor */
int scale_sample(int n);
struct bowl scale_get(void);
/* Tara: lo que hay ahora en la celda pasa a ser 0 g */
int scale_tare(int n);
/* Calibración con un peso conocido; devuelve las cuentas por gramo */
int scale_calibrate(float known_g, int n, float *counts_per_g);
void scale_set_factor(float counts_per_g);
float scale_get_factor(void);
int32_t scale_get_offset(void);
void scale_stats(uint32_t *reads, uint32_t *failed);

/* ================== Tolva (potenciómetro en el ADC) ====================== */

struct hopper {
	bool valid;
	bool ok;         /* false si la última lectura del ADC falló */
	int32_t mv;      /* voltaje del cursor del potenciómetro */
	float percent;   /* 0..100 % de llenado simulado */
	float grams;     /* comida restante simulada (percent * capacidad) */
};

int hopper_init(void);
int hopper_sample(void);
struct hopper hopper_get(void);

/* ================== Dispensador (lógica + LED) =========================== */

enum feeder_state {
	FEEDER_IDLE,
	FEEDER_DISPENSING,
};

/* Pide al LED que muestre el estado actual */
void led_show(enum feeder_state st, float hopper_percent);

/* Empieza un dispensado de g gramos. 0 = empezó; -EINVAL fuera de rango (1..400 g);
 * -EAGAIN báscula sin calibrar; -ENODATA tolva vacía; -EBUSY ya hay uno en curso.
 * La usan el comando "petfeed dispense" y el recurso CoAP /act/dispense.
 */
int feeder_dispense(float g);

/* Estado actual y gramos servidos en el último dispensado */
void feeder_status(enum feeder_state *st, float *last_g);

/* Registra la PSK y arranca el servidor CoAPS (UDP 5684). Se llama desde main() */
int coaps_server_start(void);

#endif
