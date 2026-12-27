/* The first three octets of an HT Capabilities element, after the width
 * decision. Only the association request changes. Keep the driver's copy. */
#ifndef HAKIOS_LX_HT_H
#define HAKIOS_LX_HT_H

#include <stdint.h>

static inline void
lx_ht_encode(uint8_t *at, uint16_t cap, uint8_t factor, uint8_t density,
    const uint8_t *rx_mask, unsigned mimo, unsigned ampdu)
{
	/* SM Power Save (bits 2..3) is a station choice. The K40 has both
	 * chains on. Require the radio to advertise MCS for both streams. */
	if (mimo == 1 && rx_mask[0] && rx_mask[1]) {
		cap |= 3u << 2;
	}
	/* ath11k_create_ht_cap chooses IEEE80211_HT_MAX_AMPDU_64K. In
	 * LinuxKPI's one-member enum it is 0, the wire value for 8 KiB.
	 * Factor 3 is 64 KiB on the wire. Leave the minimum spacing alone. */
	if (ampdu >= 1 && ampdu <= 3) {
		factor = (uint8_t)ampdu;
	}
	at[0] = (uint8_t)cap;
	at[1] = (uint8_t)(cap >> 8);
	at[2] = (uint8_t)(factor | density << 2);
}
#endif
