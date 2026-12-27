/*
 * The clock controller's vote register is one word for every driver: a bit for each shared branch, changed by reading the
 * word, adding or taking bits and writing it. The touch screen, Bluetooth, the infrared LED and the PCIe port of the Wi-Fi
 * radio all do that on the K40, on threads of their own: two at once, and one's bits are lost. And the bus clocks of a QUP
 * wrapper are several drivers' at a time: whoever voted first took them away again under the others when it stopped.
 *
 * So the word is changed under one lock (board/soc.c), and a bit that one of our drivers set is counted: it is cleared when
 * the last that asked for it has let go. A bit the firmware had set is nobody's of ours and never cleared.
 *
 * On the way back to the loader the other processors have been stopped where they were, one of them perhaps with the lock:
 * it is waited for a millisecond and then gone on without.
 */
#ifndef HAKIOS_GCC_VOTES_H
#define HAKIOS_GCC_VOTES_H

#include <kern/locks.h>
#include <mach/mach_types.h>
#include <stdbool.h>
#include <stdint.h>

#include "time.h"

extern lck_spin_t hakios_gcc_vote_lock;
extern uint32_t hakios_gcc_vote_ours;           /* the bits our drivers set */
extern uint8_t hakios_gcc_vote_users[32];       /* ... and how many of them each is held by */

static inline bool __attribute__((unused))
hakios_gcc_votes_take(void)
{
	for (unsigned waited = 0; waited < 1000; waited++) {
		if (lck_spin_try_lock(&hakios_gcc_vote_lock)) {
			return true;
		}
		spin_us(1);
	}
	return false;
}

static inline void __attribute__((unused))
hakios_gcc_votes_give(bool taken)
{
	if (taken) {
		lck_spin_unlock(&hakios_gcc_vote_lock);
	}
}

/* bits set and cleared, without being counted: a driver that looks after its own bits alone */
static inline void __attribute__((unused))
hakios_gcc_votes_change(vm_offset_t vote, uint32_t set, uint32_t clear)
{
	bool taken = hakios_gcc_votes_take();
	uint32_t was = rd(vote), now = (was & ~clear) | set;

	if (now != was) {
		wr(vote, now);
	}
	hakios_gcc_votes_give(taken);
}

/* (with the lock) `mask' is asked for, the word read `was': which bits of it are to be let go again */
static inline uint32_t __attribute__((unused))
hakios_gcc_votes_held(uint32_t was, uint32_t mask)
{
	uint32_t held;

	hakios_gcc_vote_ours |= mask & ~was;
	held = mask & hakios_gcc_vote_ours;
	for (unsigned bit = 0; bit < 32; bit++) {
		if ((held >> bit & 1) && hakios_gcc_vote_users[bit] < 255) {
			hakios_gcc_vote_users[bit]++;
		}
	}
	return held;
}

/* (with the lock) `mask' let go: which bits of it nobody holds any more, to be cleared */
static inline uint32_t __attribute__((unused))
hakios_gcc_votes_let_go(uint32_t mask)
{
	uint32_t free = 0;

	for (unsigned bit = 0; bit < 32; bit++) {
		if ((mask >> bit & 1) && (hakios_gcc_vote_users[bit] == 0 || --hakios_gcc_vote_users[bit] == 0)) {
			free |= 1u << bit;
		}
	}
	hakios_gcc_vote_ours &= ~free;
	return free;
}

#endif /* HAKIOS_GCC_VOTES_H */
