/*
 * Whether the AMFI stand-in lets a process map memory for a JIT: mmap(2) with MAP_JIT, which XNU puts to the MAC policies
 * as their map_anon check (kern_minimac.c). It is kept here, apart, so that workbench/amfi_jit_test.c runs it on the host.
 *
 * Darwin 26/27 user space is arm64e, and so is the code JavaScriptCore's JIT writes as it runs: returns and calls through
 * signed pointers (RETAB, BLRAB, BRAB), PACIB/AUTIB around the pointers it keeps, FJCVTZS for a double made an int32 --
 * whatever the processor has. arch/arm64/tools/pacstrip rewrites the code on disk, never code made at run time, so on a
 * processor without pointer authentication and JSCVT (a Cortex-A77/A55 such as SM8250's) each of those traps into
 * a64emu.c: the code works, at the price of a trip through the kernel for most of its calls and returns. So the JIT is
 * refused, as AMFI refuses it to a process without the dynamic-codesigning entitlement: JavaScriptCore then has no pool of
 * executable memory and runs its interpreter (LLInt, in the shared cache, which pacstrip has rewritten), as it does in
 * every application without that entitlement and in WebContent under Lockdown Mode. Safari and the web views still work;
 * scripts run more slowly than a JIT would on a processor with those instructions.
 */
#ifndef AMFI_JIT_H
#define AMFI_JIT_H

#define AMFI_JIT_MAP_JIT        0x0800  /* MAP_JIT of <sys/mman.h> (kern_minimac.c checks that it is) */
#define AMFI_JIT_SAID           16      /* refusals said: the first to each process, this many processes */

/* 1 when mmap(2) with FLAGS is to be refused: a region for a JIT (MAP_JIT), and ALLOWED (the boot-arg) is 0 */
static inline int
amfi_jit_refused(int flags, uint32_t allowed)
{
	return !allowed && (flags & AMFI_JIT_MAP_JIT) != 0;
}

/* the processes a refusal has been said to; kern_minimac.c holds a lock around amfi_jit_say() */
struct amfi_jit_said {
	uint32_t count;
	int      pid[AMFI_JIT_SAID];
};

/* 1 when the refusal to PID is to be said: the first to that process, while fewer than AMFI_JIT_SAID have been told */
static inline int
amfi_jit_say(struct amfi_jit_said *said, int pid)
{
	for (uint32_t i = 0; i < said->count && i < AMFI_JIT_SAID; i++) {
		if (said->pid[i] == pid) {
			return 0;
		}
	}
	if (said->count >= AMFI_JIT_SAID) {
		return 0;
	}
	said->pid[said->count++] = pid;
	return 1;
}

#endif /* AMFI_JIT_H */
