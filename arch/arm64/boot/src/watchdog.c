/* Part of the loader (included by loader.c, not compiled alone): the hypervisor's watchdog, and the SoC's own. */
/* ------------------------------------------------------------------------ */
/* Hypervisor watchdog (Qualcomm "Haven" virtual watchdog, SMC interface as  */
/* used by Linux drivers/virt/haven/hh_virt_wdt.c). Armed for the whole stay */
/* in the loader and the kernel: any hang ends in a reset without a human.   */

#define VIRT_WDT_CONTROL   0x86000005u
#define VIRT_WDT_STATUS    0x86000006u
#define VIRT_WDT_PET       0x86000007u
#define VIRT_WDT_SET_TIME  0x86000008u
#define WDT_BITE_MS        30000u

static const struct platform *PLAT;
/* 0: nothing resets a phone that hangs; the hypervisor's (all of the stay here), or the SoC's ("oem watchdog" only) */
#define WDT_HYPERVISOR     1
#define WDT_SOC            2
static int wdt_armed;

static uint64_t smc_x3;             /* the fourth argument register, for the one call that has one */

#ifndef smc_call                    /* (workbench/loader_watchdog_test.c has its own) */
static uint64_t
smc_call(uint64_t id, uint64_t a1, uint64_t a2, uint64_t *r1, uint64_t *r2)
{
	register uint64_t x0 __asm__("x0") = id;
	register uint64_t x1 __asm__("x1") = a1;
	register uint64_t x2 __asm__("x2") = a2;
	register uint64_t x3 __asm__("x3") = smc_x3;

	__asm__ volatile ("smc #0" : "+r" (x0), "+r" (x1), "+r" (x2), "+r" (x3)
                : : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17");
	if (r1 != NULL) {
		*r1 = x1;
	}
	if (r2 != NULL) {
		*r2 = x2;
	}
	return x0;
}
#endif

/*
 * The application processors' own watchdog (Qualcomm's KPSS timer block, as Linux's drivers/watchdog/qcom-wdt.c drives it), for
 * a phone whose hypervisor has none: a Snapdragon 870's answers every call above with -1. Only where the SoC file names its
 * registers (platform { watchdog }) and only when the host asks ("oem watchdog"): the loader's core feeds it while a kernel
 * runs on the others, so a phone that stands still as a whole, this core with it, is reset and comes back up in Android.
 * The kernel does not know of it: one that takes this very core goes without.
 */
#ifndef WDT_REG
#define WDT_REG(offset)    (*(volatile uint32_t *)(uintptr_t)(PLAT->watchdog + (offset)))
#endif
#define SOC_WDT_RST        0x04
#define SOC_WDT_EN         0x08
#define SOC_WDT_STS        0x0c
#define SOC_WDT_BARK       0x10
#define SOC_WDT_BITE       0x14
#define SOC_WDT_HZ         32765u          /* the sleep clock */
#define SOC_WDT_MAX_MS     30000u          /* the counter has 20 bits: 32 s */

static void
soc_wdt_time(uint64_t ms)
{
	uint32_t ticks = (uint32_t)((ms > SOC_WDT_MAX_MS ? SOC_WDT_MAX_MS : ms) * SOC_WDT_HZ / 1000);

	WDT_REG(SOC_WDT_EN) = 0;
	WDT_REG(SOC_WDT_RST) = 1;
	WDT_REG(SOC_WDT_BARK) = ticks;          /* (its interrupt: nobody listens) */
	WDT_REG(SOC_WDT_BITE) = ticks;
	WDT_REG(SOC_WDT_EN) = 1;
}

static void
soc_wdt_off(void)
{
	if (wdt_armed == WDT_SOC) {
		WDT_REG(SOC_WDT_EN) = 0;
		(void)WDT_REG(SOC_WDT_EN);
		wdt_armed = 0;
		print("watchdog: the SoC's is off: nobody would feed it\n");
	}
}

/* NULL: it counts, and is ours to feed. Otherwise why not, and it is off. */
static const char *
soc_wdt_on(void)
{
	uint32_t before, after;

	if (wdt_armed == WDT_HYPERVISOR) {
		return "the hypervisor's watchdog is on already";
	}
	if (PLAT->watchdog == 0) {
		return "the SoC file names no watchdog (platform { })";
	}
	print("watchdog: the SoC's at %x: on %x, status %x, bark %x, bite %x\n", PLAT->watchdog, (uint64_t)WDT_REG(SOC_WDT_EN),
	    (uint64_t)WDT_REG(SOC_WDT_STS), (uint64_t)WDT_REG(SOC_WDT_BARK), (uint64_t)WDT_REG(SOC_WDT_BITE));
	soc_wdt_time(WDT_BITE_MS);
	before = WDT_REG(SOC_WDT_STS);
	BS->stall(20000);
	after = WDT_REG(SOC_WDT_STS);
	print("watchdog: the SoC's: on %x, status %x, 20 ms later %x, bite %x\n", (uint64_t)WDT_REG(SOC_WDT_EN), (uint64_t)before,
	    (uint64_t)after, (uint64_t)WDT_REG(SOC_WDT_BITE));
	if ((WDT_REG(SOC_WDT_EN) & 1) == 0 || before == after ||
	    WDT_REG(SOC_WDT_BITE) != (uint32_t)((uint64_t)WDT_BITE_MS * SOC_WDT_HZ / 1000)) {
		WDT_REG(SOC_WDT_EN) = 0;
		return "it does not count (oem log)";
	}
	wdt_armed = WDT_SOC;
	host_last_cmd = READ_SYSREG(CNTVCT_EL0);
	return NULL;
}

/* A timed, RAM-only observation on alioth. The usual 180 s silent-host
 * cutoff is shorter than the measurement. Replace only that cutoff and
 * only for this run, never the 30 s stall watchdog. Even repeated USB
 * commands cannot renew the deadline. */
static uint64_t wall_start, wall_seconds;

static int
wall_request(const char *args, uint64_t budget, int ready)
{
	unsigned seen = 0;
	int invalid = 0;
	for (const char *p = args; *p;) {
		if (*p == ' ') { p++; continue; }
		const char *s = p;
		while (*p && *p != ' ') p++;
		size_t len = (size_t)(p - s);
#define WALL_PREFIX(k) (len >= sizeof(k) - 1 && !memcmp(s, k, sizeof(k) - 1))
#define WALL_WORD(k) (len == sizeof(k) - 1 && WALL_PREFIX(k))
#define WALL_KEY(k) (WALL_WORD(k) || WALL_PREFIX(k "="))
		unsigned bit = 0;
		if (WALL_KEY("alioth_wall")) {
			if (WALL_WORD("alioth_wall=0")) bit = 64;
			else { bit = 1; invalid |= !WALL_WORD("alioth_wall=1"); }
		} else if (WALL_KEY("rd")) {
			bit = 2;
			invalid |= !WALL_WORD("rd=md0");
		} else if (WALL_KEY("battery")) {
			bit = 4;
			invalid |= !WALL_WORD("battery=1");
		} else if (WALL_KEY("charger_look")) {
			bit = 8;
			invalid |= !WALL_WORD("charger_look=1");
		} else if (WALL_KEY("bootcpu")) {
			bit = 16;
			invalid |= !WALL_WORD("bootcpu=7");
		} else if (WALL_KEY("loader_return_after")) {
			bit = 32;
			unsigned value = 0;
			const char *digits = s + sizeof("loader_return_after") - 1;
			if (digits == p || *digits++ != '=' || digits == p || *digits == '0') invalid = 1;
			for (; digits < p; digits++) {
				if (*digits < '0' || *digits > '9' || value > 120) { invalid = 1; break; }
				value = value * 10 + *digits - '0';
			}
			invalid |= value != budget;
		} else if (WALL_KEY("ufs") || WALL_PREFIX("ufs_") || WALL_KEY("root_apfs") ||
		    WALL_KEY("var_apfs") || WALL_KEY("var_store") || WALL_KEY("return_panic") ||
		    WALL_KEY("return_cpu") || WALL_PREFIX("dsu_")) {
			invalid = 1;
		}
		invalid |= (seen & bit) != 0;
		seen |= bit;
#undef WALL_KEY
#undef WALL_WORD
#undef WALL_PREFIX
	}
	if (!(seen & 1)) return 0;
	if (invalid || seen != 63 || !ready || !PLAT || !PLAT->name ||
	    !str_eq(PLAT->name, "alioth") || PLAT->watchdog != 0x17c10000 ||
	    wdt_armed != WDT_SOC || budget < 60 || budget > 1200) return -1;
	wall_start = READ_SYSREG(CNTVCT_EL0);
	wall_seconds = budget + 60;  /* same exit allowance as run_on_other_cpu */
	print("alioth-wall: armed return=%d s feed-limit=%d s bite=30 s cold reset on return\n",
	    budget, wall_seconds);
	return 1;
}

static int
wall_reset_needed(void)
{
	if (!wall_seconds) return 0;
	/* A returning EFI reset must not leave the watchdog being fed. */
	wall_seconds = 0;
	return 1;
}

static void
wdt_pet(void)
{
	uint64_t freq = READ_SYSREG(CNTFRQ_EL0);

	if (wdt_armed && (wall_seconds ?
	    READ_SYSREG(CNTVCT_EL0) - wall_start < wall_seconds * freq :
	    READ_SYSREG(CNTVCT_EL0) - host_last_cmd < HOST_SILENCE_SECONDS * freq)) {
		if (wdt_armed == WDT_SOC) {
			WDT_REG(SOC_WDT_RST) = 1;
		} else {
			smc_call(VIRT_WDT_PET, 0, 0, NULL, NULL);
		}
	}
}

/* Change the time to the bite, and start counting again. The hypervisor takes 16 bits of milliseconds. */
static void
wdt_set_ms(uint64_t ms)
{
	if (ms > 65000) {
		ms = 65000;
	}
	if (wdt_armed == WDT_SOC) {
		soc_wdt_time(ms);
	} else if (wdt_armed) {
		smc_call(VIRT_WDT_SET_TIME, ms, ms, NULL, NULL);
		smc_call(VIRT_WDT_PET, 0, 0, NULL, NULL);
	}
}

static void
wdt_arm(void)
{
	uint64_t ctl = 0, since = 0;

	if (PLAT == &platform_qemu_virt) {
		return; /* SMC is not routed anywhere useful on QEMU virt */
	}
	uint64_t st = smc_call(VIRT_WDT_STATUS, 0, 0, &ctl, &since);
	uint64_t r_time = smc_call(VIRT_WDT_SET_TIME, WDT_BITE_MS, WDT_BITE_MS, NULL, NULL);
	uint64_t r_ctl = smc_call(VIRT_WDT_CONTROL, 3, 0, NULL, NULL);
	uint64_t r_pet = smc_call(VIRT_WDT_PET, 0, 0, NULL, NULL);
	print("watchdog: status ret=%x ctl=%x since_pet=%x; set_time=%x enable=%x pet=%x\n", st, ctl, since, r_time,
	    r_ctl, r_pet);
	wdt_armed = r_pet == 0 ? WDT_HYPERVISOR : 0;
	host_last_cmd = READ_SYSREG(CNTVCT_EL0);
}
