/*
 * LCX and LMX, the two supply rails an SM8250's audio DSP and its sensor DSP both run from. Each DSP's driver asks RPMh
 * for them while its DSP starts and gives them back once the DSP has asked for its own, and RPMh knows the two drivers as
 * one, the application processor: the last request stands. So that one DSP's "given back" does not take the rails from
 * under the other's start, each driver's level is kept here, and what is asked is the higher of the two.
 *
 * Under hakios_rpmh_lock(), like the request itself (on the way back to the loader, where nobody else runs, without it).
 */
#ifndef HAKIOS_DSP_RAILS_H
#define HAKIOS_DSP_RAILS_H

#include <stdint.h>

enum { DSP_RAILS_AUDIO, DSP_RAILS_SENSORS, DSP_RAILS_USERS };
extern uint32_t hakios_dsp_rails_asked[DSP_RAILS_USERS];        /* board/soc.c */

/* The user asks for that level (0: gives its request back): the level to ask RPMh for. */
static inline uint32_t
dsp_rails_level(unsigned user, uint32_t level)
{
	uint32_t highest = 0;

	hakios_dsp_rails_asked[user] = level;
	for (unsigned u = 0; u < DSP_RAILS_USERS; u++) {
		highest = hakios_dsp_rails_asked[u] > highest ? hakios_dsp_rails_asked[u] : highest;
	}
	return highest;
}

#endif /* HAKIOS_DSP_RAILS_H */
