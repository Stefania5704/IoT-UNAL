/* PetFeed — nodo sensor en la ESP32-C6, fase 1: sensores sin radio.
 *
 * main() solo prepara el LED RGB y saluda; el trabajo lo hace el hilo
 * "sampler" de feeder.c.
 *
 * Colores del LED:
 *   verde    tolva > 50 %
 *   amarillo tolva 20..50 %
 *   rojo     tolva < 20 %
 *   blanco   dispensando ("motor encendido")
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/led_strip.h>
#include <openthread.h>
#include <openthread/thread.h>

#include "app.h"

LOG_MODULE_REGISTER(petfeed, LOG_LEVEL_INF);

static const struct device *const strip = DEVICE_DT_GET(DT_ALIAS(led_strip));

static const struct led_rgb green = { .r = 0x00, .g = 0x20, .b = 0x00 };
static const struct led_rgb yellow = { .r = 0x20, .g = 0x18, .b = 0x00 };
static const struct led_rgb red = { .r = 0x20, .g = 0x00, .b = 0x00 };
static const struct led_rgb white = { .r = 0x30, .g = 0x30, .b = 0x30 };

static atomic_t shown = ATOMIC_INIT(-1);   /* color mostrado: no reescribir si no cambia */
static atomic_t wanted;

static void led_work_handler(struct k_work *work)
{
	static const struct led_rgb *const colors[] = { &green, &yellow, &red, &white };
	int c = atomic_get(&wanted);
	struct led_rgb pixel = *colors[c];

	if (led_strip_update_rgb(strip, &pixel, 1) == 0) {
		atomic_set(&shown, c);
	}
}

static K_WORK_DEFINE(led_work, led_work_handler);

void led_show(enum feeder_state st, float hopper_percent)
{
	int c;

	if (st == FEEDER_DISPENSING) {
		c = 3;
	} else if (hopper_percent > 50.0f) {
		c = 0;
	} else if (hopper_percent >= 20.0f) {
		c = 1;
	} else {
		c = 2;
	}

	atomic_set(&wanted, c);
	if (atomic_get(&shown) != c && device_is_ready(strip)) {
		k_work_submit(&led_work);
	}
}

/* Avisa en el log cada vez que cambia el rol en la red Thread
 * (disabled -> detached -> child / router / leader)
 */
static void ot_state_changed(otChangedFlags flags, void *user_data)
{
	if (flags & OT_CHANGED_THREAD_ROLE) {
		otDeviceRole r = otThreadGetDeviceRole(openthread_get_default_instance());

		LOG_INF("Rol Thread: %s", otThreadDeviceRoleToString(r));
	}
}

static struct openthread_state_changed_callback ot_state_cb = {
	.otCallback = ot_state_changed,
};

int main(void)
{
	if (!device_is_ready(strip)) {
		LOG_ERR("LED RGB no disponible");
	}
	openthread_state_changed_callback_register(&ot_state_cb);
	coaps_server_start();

	LOG_INF("PetFeed nodo sensor listo. Comandos: \"petfeed stats\", \"petfeed log on\", "
		"\"petfeed cal <g>\", \"petfeed dispense <g>\"");
	LOG_INF("Nodo C NutriPaw: CoAPS /status y /telemetry/status (también /pet/bowl, "
		"/pet/hopper, /act/dispense). La red Thread se configura con \"ot ...\"");
	return 0;
}
