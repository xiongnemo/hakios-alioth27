/* Part of the loader (included by loader.c, not compiled alone): the K40's power votes looked at (alioth_tcs=1).
 * Optional diagnostics at the loader's two handoffs. The K40's
 * apps_rsc DRV2 page contains both ACTIVE banks' control registers.
 * Do not follow command addresses or access any of the other banks. */
static int starts_with(const char *s, const char *prefix);

#define ALIOTH_DRV2 0x18220000ull
#ifndef ALIOTH_TCS_READ
#define ALIOTH_TCS_READ(off) (*(const volatile uint32_t *)(uintptr_t)(ALIOTH_DRV2 + (off)))

static uint64_t
alioth_tcs_translation(void)
{
	uint64_t par, saved;
	if (READ_SYSREG(CurrentEL) != 4 || !(READ_SYSREG(SCTLR_EL1) & 1)) {
		return 1;
	}
	__asm__ volatile ("mrs %0, par_el1\n\tat s1e1r, %2\n\tisb\n\tmrs %1, par_el1\n\tmsr par_el1, %0\n\tisb"
	    : "=&r" (saved), "=&r" (par) : "r" (ALIOTH_DRV2) : "memory");
	return par;
}
#endif

static int
alioth_tcs_wanted(const char *args)
{
	int seen = 0;
	const char key[] = "alioth_tcs=";

	if (!PLAT || !PLAT->name || !starts_with(PLAT->name, "alioth") || PLAT->name[6] ||
	    PLAT->fb_base != 0x9c000000 || PLAT->watchdog != 0x17c10000 || wdt_armed != WDT_SOC) {
		return 0;
	}
	for (const char *c = args; *c; c++) {
		if ((c == args || c[-1] == ' ') && starts_with(c, key)) {
			const char *v = c + sizeof(key) - 1;
			if (seen || *v != '1' || (v[1] && v[1] != ' ')) {
				return 0;
			}
			seen = 1;
		}
	}
	return seen;
}

struct alioth_tcs_sample {
	uint32_t enabled, pending;
	uint32_t active[2][4];
};

static void
alioth_tcs_sample(struct alioth_tcs_sample *s)
{
	s->enabled = ALIOTH_TCS_READ(0xd00);
	s->pending = ALIOTH_TCS_READ(0xd04);
	for (unsigned i = 0; i < 2; ++i) {
		/* Wait mask, AMC control, idle status, command enable mask. */
		for (unsigned n = 0; n < 4; ++n) {
			s->active[i][n] = ALIOTH_TCS_READ(0xd10 + i * 0x2a0 + n * 4);
		}
	}
}

/* A register snapshot is evidence about the sequencer at this instant.
 * An idle channel may retain AMC_EN. Neither that bit nor the last
 * command in an inactive slot says which rail votes are still in effect. */
static int
alioth_tcs_log(const char *phase)
{
	struct alioth_tcs_sample a, b;
	uint64_t par = alioth_tcs_translation();
	/* Only an existing, identity-mapped Device page at EL1. Never map it
	 * here. Translation alone cannot establish that the bus responds. */
	if ((par & 1) || (par & 0x000ffffffffff000ull) != ALIOTH_DRV2 || ((par >> 56) & ~0x0cull)) {
		print("alioth-tcs: %s skipped mapping\n", phase);
		return 0;
	}
	/* Exact DRV2 version, solver and parent/child configuration observed
	 * on alioth (eight normal sets with sixteen commands each). */
	if (ALIOTH_TCS_READ(0) != 0x20000 || ALIOTH_TCS_READ(4) != 0x4010100 ||
	    ALIOTH_TCS_READ(0xc) != 0x800c8104) {
		print("alioth-tcs: %s skipped geometry\n", phase);
		return 0;
	}
	alioth_tcs_sample(&a);
	alioth_tcs_sample(&b);
	int stable = memcmp(&a, &b, sizeof(a)) == 0;
	int valid = b.enabled != ~0u && b.pending != ~0u;
	for (unsigned i = 0; i < 2; i++) {
		for (unsigned n = 0; n < 4; n++) {
			valid &= b.active[i][n] != ~0u;
		}
	}
	print("alioth-tcs: %s irq_en=%x irq_status=%x stable=%u valid=%u\n", phase,
	    (uint64_t)b.enabled, (uint64_t)b.pending, (unsigned)stable, (unsigned)valid);
	for (unsigned i = 0; i < 2; ++i) {
		const uint32_t *v = b.active[i];
		print("alioth-tcs: %s active=%u wait=%x control=%x status=%x cmd_en=%x\n",
		    phase, i, (uint64_t)v[0], (uint64_t)v[1], (uint64_t)v[2], (uint64_t)v[3]);
	}
	return valid;
}
