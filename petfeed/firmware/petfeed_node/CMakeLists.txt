cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(petfeed_node)

# main.c:    arranque y LED RGB
# scale.c:   HX711 + celda de carga (peso del plato)
# hopper.c:  potenciómetro en el ADC (nivel simulado de la tolva)
# feeder.c:  lógica de dispensado simulado y comandos "petfeed" del shell
target_sources(app PRIVATE src/main.c src/scale.c src/hopper.c src/feeder.c)
