#include <zephyr/linker/iterable_sections.h>

/* Lista en RAM donde se juntan los COAP_RESOURCE_DEFINE(..., petfeed, ...) */
ITERABLE_SECTION_RAM(coap_resource_petfeed, Z_LINK_ITERABLE_SUBALIGN)
