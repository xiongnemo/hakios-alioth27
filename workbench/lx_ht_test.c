/* Exercise the bytes in the actual association request. */
#include <assert.h>
#include <stdio.h>
#include "../kernel/lx/src/lx_ht.h"

int
main(void)
{
	unsigned n = 0;
	for (unsigned cap = 0; cap <= UINT16_MAX; cap++) {
		uint8_t element[4] = { 0, 0, 0, 0xab };
		uint8_t masks[2] = { 0xff, 0xff };
		lx_ht_encode(element, cap, 0, 0, masks, 0, 0);
		assert(element[0] == (cap & 255) && element[1] == cap >> 8 && element[2] == 0);
		lx_ht_encode(element, cap, 0, 0, masks, 1, 3);
		assert(element[0] == ((cap & 255) | 12) && element[1] == cap >> 8 && element[2] == 3);
		assert(element[3] == 0xab);
		n++;
	}
	for (unsigned chains = 0; chains < 4; chains++) {
		uint8_t masks[2] = { chains & 1, chains & 2 };
		for (unsigned m = 0; m <= 2; m++) {
			for (unsigned request = 0; request <= 5; request++) {
				for (unsigned orig = 0; orig < 32; orig++) {
					uint8_t out[3];
					lx_ht_encode(out, 0x8101, orig & 3, orig >> 2, masks, m, request);
					assert(out[0] == (chains == 3 && m == 1 ? 13 : 1));
					assert(out[1] == 0x81 && (out[2] >> 2) == orig >> 2);
					assert((out[2] & 3) == (request && request < 4 ? request : orig & 3));
					n++;
				}
			}
		}
	}
	printf("HT capabilities: %u cases passed\n", n);
	return 0;
}
