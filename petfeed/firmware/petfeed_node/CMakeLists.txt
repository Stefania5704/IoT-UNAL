cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(petfeed_node)

# main.c:      arranque, LED RGB y rol Thread en el log
# scale.c:     HX711 + celda de carga (peso del plato)
# hopper.c:    potenciómetro en el ADC (nivel simulado de la tolva)
# feeder.c:    lógica de dispensado simulado y comandos "petfeed" del shell
# coap_res.c:  servidor CoAPS (DTLS-PSK, UDP 5684): /status para el dashboard NutriPaw
# coaps_client.c: comando "coaps get" para probar otras placas (copiado de lab6_secure)
target_sources(app PRIVATE src/main.c src/scale.c src/hopper.c src/feeder.c src/coap_res.c
	       src/coaps_client.c)

# Junta los recursos CoAP del servicio "petfeed" en una sola lista (como en lab4_sensors)
zephyr_linker_sources(DATA_SECTIONS sections-ram.ld)
zephyr_iterable_section(NAME coap_resource_petfeed GROUP DATA_REGION ${XIP_ALIGN_WITH_INPUT})
