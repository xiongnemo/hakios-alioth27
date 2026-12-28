/*
 * An Awinic AW8697 where board/haptic.c's first chip is an AW86927 (feature haptic-aw8697): the same bus address, the
 * same RAM data port and interrupt flags, everything else at other registers. Part of board/haptic.c, whose limits all
 * hold here too: Android's own waveforms, no gain above Android's, no waveform longer than HAPTIC_MAX_MS, the chip into
 * reset on a fault.
 *
 * From the 16.5 port of the Redmi K40, which has it from the Mi 10's stock device tree and driver (9X path) and from what
 * the K40's own Android leaves in the chip: the gain 0x80 and the boost's output setting 0x11. There taps play waveform 2,
 * whose end dies out, each at the full gain; one waveform at a gain nobody feels goes first, since a strong first one
 * straight out of the chip's first activation made it report a boost short circuit. After such a report alone the chip is
 * set up again with the gain's limit a step lower, three times a run at most.
 */
#ifndef HAKIOS_HAPTIC_AW8697_H
#define HAKIOS_HAPTIC_AW8697_H

#define AW97_ID                 0x00            /* reads 0x97; 0xaa written: a soft reset */
#define AW97_SYSST              0x01            /* [5] the supply is low */
#define AW97_SYSINTM            0x03
#define AW97_SYSCTRL            0x04            /* [5] the RAM open, [3:2] 0: play from the RAM, [1] bypass, [0] standby */
#define AW97_GO                 0x05            /* [0] play */
#define AW97_WAVSEQ1            0x07            /* the first waveform to play */
#define AW97_WAVSEQ2            0x08
#define AW97_WAVLOOP1           0x0f            /* [7:4] how often it is repeated, 15: until told to stop */
#define AW97_BASE_ADDR          0x21            /* ... 0x26: the RAM's base and its FIFO's thresholds */
#define AW97_PWMDBG             0x2e            /* [6:5] the waveforms' rate, 2: 24 kHz */
#define AW97_GAIN               0x39
#define AW97_BSTDBG4            0x3a            /* [5:1] the boost's output setting */
#define AW97_STATE              0x46            /* [3:0] 0: standby */
#define AW97_TRIM_LRA           0x5b            /* the motor's calibration */
#define AW97_DETCTRL            0x5f            /* [1] measure the supply, [0] calibrate the offset: each clears itself */
#define AW97_VBATDET            0x62

#define AW97_CHIP               0x97
#define AW97_BOOST              0x11
#define AW97_WARM_GAIN          0x08
#define AW97_RECOVERIES         3

static uint8_t aw97_most = 0x80;                /* the most gain now: Android's, less after a boost short circuit */
static unsigned aw97_recovered;

/* what is to stay of a register, and what is to be set in it: read, written, read back */
static bool
aw97_update(uint8_t reg, uint8_t keep, uint8_t value)
{
	uint8_t old;

	return get(reg, &old) && put(reg, (uint8_t)((old & keep) | value));
}

static bool
aw97_answers(void)
{
	uint8_t id = 0;

	if (!regs_read(AW97_ID, &id, 1)) {
		say("haptic: nobody answers at %#x on the bus of gpio%u/%u\n", AW_ADDRESS, PIN_SDA, PIN_SCL);
		return false;
	}
	say("haptic: the chip at %#x is 0x%02x%s\n", AW_ADDRESS, id, id == AW97_CHIP ? ", an AW8697" : ": NOT THE AW8697 EXPECTED");
	return id == AW97_CHIP;
}

static void
aw97_show_registers(void)
{
	static const uint8_t shown[] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x07, 0x08, 0x0f, 0x21, 0x22, 0x2e, 0x34, 0x39, 0x3a, 0x46, 0x5b };

	for (unsigned i = 0; i < sizeof(shown); i++) {
		uint8_t value = 0;

		if (!regs_read(shown[i], &value, 1)) {
			say("haptic: 0x%02x NOT READ\n", shown[i]);
			return;
		}
		say("haptic: 0x%02x = 0x%02x\n", shown[i], value);
	}
}

/* The chip's own reset. No register is as written before after it, the RAM's contents neither. */
static bool
aw97_soft_reset(void)
{
	uint8_t command = 0xaa, id = 0;

	if (!regs_write(AW97_ID, &command, 1)) {
		say("haptic: the soft reset was not acknowledged\n");
		return false;
	}
	wait_ms(2);
	if (!regs_read(AW97_ID, &id, 1) || id != AW97_CHIP) {
		say("haptic: after the soft reset the chip is 0x%02x\n", id);
		return false;
	}
	wait_ms(15);                    /* (its supply and its registers) */
	return true;
}

/* A measurement the chip makes by itself with the RAM's block open: BIT of DETCTRL set, and waited for until it is clear. */
static bool
aw97_measure(uint8_t bit, const char *what, uint8_t *supply)
{
	uint8_t control = 0;
	bool done = false;

	if (!aw97_update(AW97_SYSCTRL, 0xdf, 0x20)) {
		return false;
	}
	if (get(AW97_DETCTRL, &control)) {
		control = (uint8_t)((control & 0xfc) | bit);
		if (regs_write(AW97_DETCTRL, &control, 1)) {
			for (unsigned i = 0; i < 100 && !done; i++) {
				wait_ms(1);
				if (!get(AW97_DETCTRL, &control)) {
					break;
				}
				done = (control & bit) == 0;
			}
		}
	}
	if (!done) {
		say("haptic: %s did not end\n", what);
	} else if (supply != NULL) {
		done = get(AW97_VBATDET, supply);
	}
	return aw97_update(AW97_DETCTRL, (uint8_t)~bit, 0x00) && aw97_update(AW97_SYSCTRL, 0xdf, 0x00) && done;
}

static bool
aw97_configure(void)
{
	/* the stock driver's settings: what is kept of each register, what is set in it */
	static const uint8_t settings[][3] = {
		{ AW97_SYSINTM, 0x00, 0xff },   /* no interrupts: the flags are asked for */
		{ AW97_SYSCTRL, 0xf0, 0x03 },   /* the RAM's waveforms, in standby */
		{ AW97_PWMDBG, 0x9f, 0x40 },    /* 24 kHz */
		{ AW97_DETCTRL, 0xdf, 0x20 }, { 0x2d, 0x7f, 0x00 }, { 0x3e, 0x7f, 0x00 },  /* the protections' modes */
		{ 0x66, 0xbf, 0x40 },           /* the drive made up for the supply by the chip */
		{ 0x31, 0x00, 0x30 }, { 0x32, 0x00, 0xeb }, { 0x33, 0x00, 0xd4 },          /* the boost (vib_bstdbg) */
		{ 0x4d, 0x00, 0x12 }, { 0x5d, 0x00, 0x68 },                                /* (vib_tset, vib_r_spare) */
		{ 0x35, 0xf3, 0x0c }, { 0x34, 0xf8, 0x05 },     /* the peak current 4.65 A, its limit 3.5 A */
		{ 0x47, 0xfb, 0x00 },           /* the boost as set here, not by the chip */
	};
	static const uint8_t thresholds[][2] = { { 0x74, 0x00 }, { 0x75, 0x08 }, { 0x76, 0x03 }, { 0x77, 0xf8 } };
	uint8_t supply = 0;

	say("haptic: the stock driver's configuration is written\n");
	if (!wait_standby(250) || !aw97_measure(0x02, "measuring the supply", &supply)) {
		return false;
	}
	say("haptic: the chip's supply is at %u mV\n", 6100u * supply / 256u);
	for (unsigned i = 0; i < sizeof(settings) / sizeof(settings[0]); i++) {
		if (!aw97_update(settings[i][0], settings[i][1], settings[i][2])) {
			return false;
		}
	}
	if (!aw97_measure(0x01, "the offset's calibration", NULL) || !aw97_update(AW97_BSTDBG4, 0xc1, AW97_BOOST << 1) ||
	    !put(AW97_TRIM_LRA, hakios_board()->haptic.f0_calibration)) {
		return false;
	}
	for (unsigned i = 0; i < sizeof(thresholds) / sizeof(thresholds[0]); i++) {
		if (!put(thresholds[i][0], thresholds[i][1])) {
			return false;
		}
	}
	return true;                    /* (the flags of standby are cleared, and looked at, once it is active: aw97_activate()) */
}

/* The RAM opened for BASE (its FIFO's two thresholds a quarter and three quarters of that, as the stock driver has them). */
static bool
aw97_open_ram(uint32_t base, uint32_t length)
{
	const uint32_t words[] = { base, base >> 2, base - (base >> 2) };

	if (base < 0x100 || (uint64_t)base + length > 0x2000) {
		say("haptic: %#x bytes at %#x do not fit the chip's RAM: not loaded\n", length, base);
		return false;
	}
	if (!wait_standby(250) || !aw97_update(AW97_SYSCTRL, 0xdf, 0x20)) {
		give_up("the RAM could not be opened");
		return false;
	}
	for (unsigned i = 0; i < 3; i++) {
		if (!put((uint8_t)(AW97_BASE_ADDR + 2 * i), (uint8_t)(words[i] >> 8)) ||
		    !put((uint8_t)(AW97_BASE_ADDR + 2 * i + 1), (uint8_t)words[i])) {
			return false;
		}
	}
	return true;
}

static bool
aw97_close_ram(void)
{
	return aw97_update(AW97_SYSCTRL, 0xdf, 0x00);
}

/*
 * Out of standby with the boost on. The flags the chip latched in standby are read away first, as the stock driver does
 * (its supply is always reported low there); what it says once active is meant.
 */
static bool
aw97_activate(void)
{
	uint8_t flags = 0, status = 0;

	if (haptic_trace == 1) hpt_activate_us = now_us();
	if (!aw97_update(AW97_SYSCTRL, 0xf2, 0x00)) {
		return false;
	}
	if (!get(AW_SYSINT, &flags)) {
		give_up("the flags of standby could not be cleared");
		return false;
	}
	wait_ms(3);
	if (!get(AW97_SYSST, &status) || (status & 0x20) != 0) {
		say("haptic: active, the chip's status is 0x%02x\n", status);
		give_up("its supply is low");
		return false;
	}
	if (!healthy("once active")) return false;
	if (haptic_trace == 1) hpt_active_us = now_us();
	return true;
}

static bool
aw97_start(unsigned waveform, bool forever, uint8_t gain)
{
	uint8_t go = 0x01;

	if (!wait_standby(250) || !put(AW97_WAVSEQ1, (uint8_t)waveform) || !put(AW97_WAVSEQ2, 0x00) ||
	    !put(AW97_WAVLOOP1, forever ? 0xf0 : 0x00) || !aw97_activate() || !aw97_update(AW97_BSTDBG4, 0xc1, AW97_BOOST << 1) ||
	    !put(AW97_GAIN, gain < aw97_most ? gain : aw97_most)) {
		if (!broken) {
			give_up("it does not come out of standby");
		}
		return false;
	}
	if (!regs_write(AW97_GO, &go, 1)) {
		give_up("the start was not acknowledged");
		return false;
	}
	return true;
}

static bool
aw97_stop(void)
{
	uint8_t stop = 0x00;

	if (!regs_write(AW97_GO, &stop, 1) || !wait_standby(100) || !aw97_update(AW97_SYSCTRL, 0xf0, 0x01) || !wait_standby(50)) {
		if (!broken) {
			give_up("it does not stop");
		}
		return false;
	}
	return true;
}

/* One waveform nobody feels, before the first that somebody does. */
static void
aw97_warm_up(void)
{
	if (aw97_start(11, false, AW97_WARM_GAIN) && !wait_standby(HAPTIC_MAX_MS)) {
		(void)aw97_stop();
	}
	if (!broken) {
		say("haptic: a waveform at gain 0x%02x played first, for the boost\n", AW97_WARM_GAIN);
	}
}

/* From the pin's reset or the chip's own to ready to play. */
static bool
aw97_ready(void)
{
	bool ready = aw97_soft_reset() && aw97_configure() && load_waveforms();

	if (!ready && !broken) {
		give_up("setting it up failed");
	}
	return ready;
}

static bool
aw97_recover(void)
{
	const uint8_t was = aw97_most;

	if (!boost_short || aw97_recovered >= AW97_RECOVERIES || leaving) {
		return false;
	}
	aw97_recovered++;
	boost_short = broken = false;
	aw97_most = aw97_most > 0x60 ? 0x60 : 0x40;
	say("haptic: after the boost short circuit the chip is set up again (%u of %u), the most gain 0x%02x where it was 0x%02x\n",
	    aw97_recovered, AW97_RECOVERIES, aw97_most, was);
	wait_ms(100);                   /* (in reset since the fault: the boost's charge gone) */
	reset_pin(true);
	wait_ms(8);
	if (!aw97_ready()) {
		return false;
	}
	aw97_warm_up();
	return !broken;
}

#endif /* HAKIOS_HAPTIC_AW8697_H */
