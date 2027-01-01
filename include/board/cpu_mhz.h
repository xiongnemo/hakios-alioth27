/* Read-only hw.thermal.cpu_mhz_v1. In board order, the EPSS domain limit
 * and the frequency requested by software. Both can change between reads. */
#ifndef _HAKIOS_CPU_MHZ_H
#define _HAKIOS_CPU_MHZ_H

#include <stdint.h>

#define HAKIOS_MHZ_GROUPS 4
struct hakios_cpu_mhz_v1 {
	uint32_t groups;
	uint32_t limit[HAKIOS_MHZ_GROUPS];
	uint32_t asked[HAKIOS_MHZ_GROUPS];
};

#endif
