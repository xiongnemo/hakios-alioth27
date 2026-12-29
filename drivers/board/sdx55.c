/*
 * The Redmi K40's modem, an SDX55 outside the SoC, behind a PCIe port of its own: started, given its programs and served,
 * for the GNSS receiver in it. No telephony: the modem is held in its low power mode (Android's airplane mode), its radio
 * for the cellular network off, only the separate mdm_probe trial asks whether cards are present.
 *
 *   mdm=0     (the default) nothing: nothing mapped, read or written
 *   mdm=N     steps 1 to N, on a thread beside the system's start; every step stops at the first thing that is not as it
 *             should be, and says what
 *
 *   1  reads   the arbiter's channel for the power-on block of the modem's own PMIC and what that says it is; the port's
 *              switches in the clock controller; the modem's pins; whether RPMh knows the supplies; the SMMU's match registers;
 *              whether the modem's files are in the image. Nothing is written
 *   2  writes  that block's warm reset of the modem, as Xiaomi's kernel makes it, and the two pins that tell the modem that
 *              we run. mdm=2 alone then watches the modem's own two pins for two seconds
 *   3  writes  the port's supplies, clocks and PHY; the link trained, the modem behind it asked who it is. It reaches no memory
 *   4  writes  a context of the SMMU for the modem's stream, with tables of ours that show it 64 MB of its addresses and in
 *              them only what it is given; its interrupts' address; its first program through its boot ROM; MHI up to M0
 *   5  talks   Sahara: the programs the first one asks for, 94 MB, until the modem's own system runs
 *   6  talks   the IPC router's messages over MHI, the modem's files over TFTP, its file system's copies taken and thrown away;
 *              the modem's services are told of, and it stays on until the run ends
 *   7  talks   QMI: the modem into its low power mode, and the location service: kern.hakios.gnss* for gpsd's device
 *              (board/gnss.c). The receiver is on for the first quarter of an hour by itself, then while gpsd asks
 *
 * Steps 1 to 5 alone, and any step that fails, end with the modem in reset, the SMMU's match register and context as they
 * were found, the port's clocks and domain as well. What stays asked for until the phone restarts is the supplies (the
 * Wi-Fi's port has the same two) and the clocks the two ports share.
 *
 * WHAT THE MODEM MAY REACH: what mdm_allocate() gave it, through the SMMU, and the page of the GIC's register its interrupts
 * are written to. When the run ends -- in order (hakios_sdx55_stop()) or on a panic's way back to the loader
 * (hakios_sdx55_quiesce(), one processor, no lock, no sleep) -- its requests are cut off at the port and it is put into
 * reset before that memory is anybody else's.
 *
 * FILES, in the image's fw/ (the board's modem { } firmware and files), which are the phone's own and in no public image:
 * sahara.txt says which file each program the modem asks for is ("bhi FILE" the first one, then "NUMBER FILE" a line, '#' to a
 * line's end). Three of them are copies of the modem's file systems, with the phone's identity and calibration: they are
 * given from memory, what the modem writes stays in memory and goes with the run, nothing of theirs is ever said or written
 * anywhere. The modem's own files (its hardware's and carriers' configurations) are read by it over TFTP: without them it
 * stays offline and its receiver off.
 *
 * NEVER SAID: a position, the modem's serial numbers, the contents of a file. How good a fix is and the satellites, only.
 *
 * All of it is the 16.5 port's for this phone (bsd/dev/alioth_mdm.c and alioth_mhi.c there), which has had fixes through
 * this modem since November 2026: the order, the values and the waits are kept as they are there. The boot was found out
 * with the OnePlus 8 Pro port of github.com/dekefake, the same SoC and modem. With this kernel all seven steps passed on a
 * Redmi K40 on 2026-12-28, each at its first run: the modem's system 2.7 s after the reset, indoors a first position after
 * four minutes from cold and without help.
 */
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <vm/memory_types.h>
#include <vm/vm_kern.h>
#include <vm/vm_kern_xnu.h>  /* xnu-12377: the KMA flags and kmem_alloc moved to the internal header */
#include <sys/board/gnss.h>
#include <sys/board/input.h>
#include <sys/board/qrtr.h>

#include "kernel.h"
#include "board.h"
#include "log.h"

static bool leaving;                    /* on the way back to the loader: no locks, no sleep, no console */
static volatile bool ending;            /* the run ends: no step more, no wait goes on */

/* every line to the loader's log as well (and to the console when that may be written) */
HAKIOS_DEFINE_SAY(!leaving && ml_get_interrupts_enabled())

#define HAKIOS_MMIO_EXACT               /* (the SMMU is the hypervisor's imitation of one: board/mmio.h) */
#include "mmio.h"
#include "time.h"
#include "smmu.h"

static vm_offset_t tlmm;
#define HAKIOS_TLMM             tlmm
#include "tlmm.h"
#include "qcom_vreg.h"
#include "qcom_icc.h"
#include "sdx55_pcie.h"
#include "mhi_sdx55.h"
#include "qrtr_frame.h"

extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
extern lck_mtx_t hakios_smmu_lock;      /* (board/soc.c: the SMMU's match registers and contexts, for all of us) */

const struct hakios_qrtr_ops *hakios_sdx55_qrtr(void);
void hakios_sdx55_init(void);
extern int board_baseband_probe(void);
extern int board_baseband_snapshot(unsigned mode, unsigned revision_bytes, unsigned slots, unsigned present);
void hakios_sdx55_stop(void);
void hakios_sdx55_quiesce(void);

#define STEPS                   7u

static LCK_GRP_DECLARE(mdm_group, "hakios-sdx55");
static LCK_MTX_DECLARE(mdm_dma_lock, &mdm_group);       /* what of the modem's addresses is handed out */
static LCK_MTX_DECLARE(mdm_mhi_lock, &mdm_group);       /* MHI's rings, one caller at a time */

static uint32_t last_step;
static volatile bool runs;              /* the thread is on its way, or serves the modem */
static bool touched;                    /* something of the modem's was written: there is something to stop */
static uint64_t reset_at;               /* now_us() of the modem's reset */

static uint64_t
since_reset_ms(void)
{
	return reset_at == 0 ? 0 : (now_us() - reset_at) / 1000;
}

static void
rest_us(uint32_t us)
{
	if (leaving || !ml_get_interrupts_enabled()) {
		spin_us(us);
	} else {
		sleep_us(us);
	}
}

/* Text of the modem's (a file's name, a lookup's), fit for the log: printable characters, cut to the room there is. */
static const char *
printable(char *to, size_t room, const char *from, size_t length)
{
	size_t n = 0;

	for (; n < length && n + 1 < room && from[n] != 0; n++) {
		to[n] = from[n] >= 0x20 && from[n] <= 0x7e ? from[n] : '?';
	}
	to[n] = 0;
	return to;
}

/* ---- the modem's files ----------------------------------------------------------------------------------- */

#define PROGRAMS_MOST           32u
#define PROGRAM_NAME            40u

static struct {
	uint32_t number;
	char name[PROGRAM_NAME];
} programs[PROGRAMS_MOST];
static unsigned program_count;
static char first_name[PROGRAM_NAME];   /* what the boot ROM is given */

static const uint8_t *
program_file(const char *name, uint64_t *size)
{
	const uint8_t *data;

	*size = 0;
	data = hakios_image_file(WIRED.firmware, name, size, NULL);
	return *size != 0 ? data : NULL;
}

/* sahara.txt: "bhi FILE" and "NUMBER FILE", '#' to a line's end. The text has no end but its size. */
static bool
programs_read(void)
{
	uint64_t size = 0;
	const char *text = (const char *)program_file("sahara.txt", &size), *end;

	program_count = 0;
	first_name[0] = 0;
	if (text == NULL) {
		return false;
	}
	end = text + size;
	for (const char *p = text; p < end;) {
		const char *stop = p, *name;
		char word[8];
		unsigned n = 0, length = 0;

		while (stop < end && *stop != '\n') {
			stop++;
		}
		while (p < stop && (*p == ' ' || *p == '\t')) {
			p++;
		}
		while (p < stop && *p != ' ' && *p != '\t' && *p != '#' && n < sizeof(word) - 1) {
			word[n++] = *p++;
		}
		word[n] = 0;
		while (p < stop && (*p == ' ' || *p == '\t')) {
			p++;
		}
		for (name = p; p < stop && *p != ' ' && *p != '\t' && *p != '#' && *p != '\r'; p++) {
			length++;
		}
		if (n != 0 && length != 0 && length < PROGRAM_NAME) {
			if (strcmp(word, "bhi") == 0) {
				memcpy(first_name, name, length);
				first_name[length] = 0;
			} else if (word[0] >= '0' && word[0] <= '9' && program_count < PROGRAMS_MOST) {
				programs[program_count].number = (uint32_t)strtoul(word, NULL, 10);
				memcpy(programs[program_count].name, name, length);
				programs[program_count++].name[length] = 0;
			}
		}
		p = stop + 1;
	}
	return first_name[0] != 0;
}

static const uint8_t *first_program;
static uint64_t first_size;
static bool files_good;

/* Whether what the boot ROM is given is there, and a program; what of the rest is missing is said. */
static bool
programs_there(void)
{
	unsigned missing = 0;
	uint64_t size;

	if (!programs_read()) {
		say("mdm: files: %s/sahara.txt is not in the image, or names no first program: the modem cannot be started\n", WIRED.firmware);
		return false;
	}
	for (unsigned i = 0; i < program_count; i++) {
		if (program_file(programs[i].name, &size) == NULL) {
			missing++;
			say("mdm: files: %s (%u) is NOT IN THE IMAGE\n", programs[i].name, programs[i].number);
		}
	}
	first_program = program_file(first_name, &first_size);
	say("mdm: files: the first program %s: %llu bytes; %u more by number, %u of them missing\n", first_name, first_size, program_count, missing);
	if (first_program == NULL || first_size < 0x1000 || first_size > (8u << 20) || memcmp(first_program, "\177ELF", 4) != 0) {
		say("mdm: files: %s/%s is not there, or no program\n", WIRED.firmware, first_name);
		return false;
	}
	return true;
}

/* (for Sahara) the program of that number */
static const uint8_t *
program_wanted(uint64_t number, uint64_t *size)
{
	for (unsigned i = 0; i < program_count; i++) {
		if (programs[i].number == number) {
			const uint8_t *data = program_file(programs[i].name, size);

			say("mdm: 5: the modem asks for program %llu: %s, %llu bytes%s\n", number, programs[i].name, *size, data ? "" : ": NOT IN THE IMAGE");
			return data;
		}
	}
	say("mdm: 5: the modem asks for program %llu, which sahara.txt does not name\n", number);
	return NULL;
}

/* ---- step 1: what is there -------------------------------------------------------------------------------- */

#define PON_TYPE                0x04            /* 0x01: a power-on block */
#define PON_SUBTYPE             0x05
#define PON_SW_RST_S2_CTL       0x62            /* what the reset is to be: */
#define PON_WARM_RESET          0x01
#define PON_SW_RST_S2_CTL2      0x63            /* bit 7: it may be given */
#define PON_SW_RST_GO           0x64            /* it is given: */
#define PON_GO                  0xa5

static struct hakios_spmi arbiter;
static int pon_channel = -1;
static bool pon_ours;
static vm_offset_t rsc;
static const struct cmd_db_header *cmd_db;
static struct hakios_vreg rails[8];
static struct hakios_icc_bcm bus;               /* the port's way to the memory */
static bool rails_known;

/* RPMh's words for the port's supplies and for its way to the memory: looked up in the database, nothing asked for */
static void
supplies_look(void)
{
	const struct hakios_board *b = hakios_board();

	cmd_db = (const struct cmd_db_header *)ml_io_map_wcomb(b->rpmh.cmd_db, b->rpmh.cmd_db_size);
	rsc = ml_io_map(b->rpmh.rsc, 0x10000);
	rails_known = rsc != 0 && hakios_cmd_db_valid(cmd_db) && WIRED.rail_count != 0;
	for (unsigned i = 0; i < WIRED.rail_count && rails_known; i++) {
		rails_known = hakios_vreg_find(&rails[i], cmd_db, b->rpmh.cmd_db_size, WIRED.rail[i], CMD_DB_VRM);
	}
	if (rails_known) {
		(void)hakios_icc_find(&bus, cmd_db, b->rpmh.cmd_db_size, WIRED.bus, 0);
	}
	say("mdm: 1: RPMh %s the port's %u supplies; the bus to the memory, %s, is %#x\n", rails_known ? "knows" : "DOES NOT KNOW", WIRED.rail_count,
	    WIRED.bus, bus.address);
}

static void
smmu_look(void)
{
	vm_offset_t smmu = ml_io_map(hakios_board()->smmu.apps, 0x1000);
	uint32_t matches = rd(smmu + SMMU_IDR0) & 0xff, used = 0, stream = hakios_board()->smmu.modem_stream[0];
	int covers = -1;

	for (uint32_t n = 0; n < matches && SMMU_SMR(n) < 0xc00; n++) {
		uint32_t smr = rd(smmu + SMMU_SMR(n));

		if (smr >> 31) {
			used++;
			if ((((smr & 0x7fff) ^ stream) & ~(smr >> 16 & 0x7fff)) == 0) {
				covers = (int)n;
			}
		}
	}
	say("mdm: 1: the SMMU: %u of %u match registers in use, %s stream %#x; a stream nobody matches %s\n", used, matches,
	    covers < 0 ? "none has the modem's" : "ONE HAS THE MODEM'S ALREADY,", stream, rd(smmu + SMMU_SCR0) & BIT32(10) ? "faults" : "PASSES");
}

static bool
step_look(void)
{
	static const char *const clocks[6] = { "slave Q2A", "slave AXI", "master AXI", "configuration AHB", "auxiliary", "PIPE" };
	const char *problem;
	uint8_t kind[2] = { 0, 0 };

	if (!hakios_spmi_map(&arbiter)) {
		say("mdm: 1: no PMIC arbiter this knows (version %#x)\n", arbiter.version);
		return false;
	}
	pon_channel = hakios_spmi_find(&arbiter, WIRED.pon, &pon_ours);
	if (pon_channel < 0) {
		say("mdm: 1: NO CHANNEL of the arbiter is the power-on block of the modem's PMIC (%#x)\n", WIRED.pon);
		return false;
	}
	hakios_spmi_lock();
	problem = hakios_spmi_read(hakios_spmi_observer(&arbiter, (uint32_t)pon_channel), PON_TYPE, kind, 2);
	hakios_spmi_unlock();
	say("mdm: 1: the power-on block of the modem's PMIC (%#x) is the arbiter's channel %d, %s to write; type 0x%02x subtype 0x%02x: %s\n", WIRED.pon,
	    pon_channel, pon_ours ? "ours" : "NOT OURS", kind[0], kind[1], problem != NULL ? problem : kind[0] == 0x01 ? "a power-on block" :
	    "NOT A POWER-ON BLOCK");
	if (problem != NULL || kind[0] != 0x01 || !pon_ours) {
		return false;
	}
	say("mdm: 1: the port: its domain %#x (bit 31: power), its reset %#x, its PHY's %#x, the votes for its clocks %#x\n",
	    rd(port.gcc + PORT.gdscr), rd(port.gcc + PORT.reset), rd(port.gcc + PORT.phy_reset), rd(port.gcc + PORT.vote_register));
	for (unsigned i = 0; i < 6; i++) {
		uint32_t branch = rd(port.gcc + PORT.branch[i]);

		say("mdm: 1: the port's %s clock %#x: %s\n", clocks[i], branch, branch & BIT32(31) ? "stands still" : "runs");
	}
	say("mdm: 1: the modem's pins: its status %u and its failure %u; ours to it: status %#x, failure %#x; its reset %#x, reading %u\n",
	    rd(GPIO_IO(WIRED.status_in)) & 1, rd(GPIO_IO(WIRED.error_in)) & 1, rd(GPIO_CFG(WIRED.status_out)), rd(GPIO_CFG(WIRED.error_out)),
	    rd(GPIO_CFG(WIRED.perst)), rd(GPIO_IO(WIRED.perst)) & 1);
	supplies_look();
	smmu_look();
	files_good = programs_there();
	return true;
}

/* ---- step 2: the modem's reset ----------------------------------------------------------------------------- */

static bool
pon_write(vm_offset_t channel, uint8_t reg, uint8_t value)
{
	const char *problem;

	hakios_spmi_lock();
	problem = hakios_spmi_write(channel, reg, value);
	hakios_spmi_unlock();
	if (problem != NULL) {
		say("mdm: 2: the modem's PMIC, register 0x%02x <- 0x%02x: %s\n", reg, value, problem);
	}
	return problem == NULL;
}

/* Xiaomi's sdx55m_toggle_soft_reset() and its first power-on (esoc-mdm-pon.c, qpnp_pon_modem_pwr_off()), in their times. */
static bool
step_reset(void)
{
	vm_offset_t channel = hakios_spmi_map_write(&arbiter, (uint32_t)pon_channel);

	if (channel == 0) {
		return false;
	}
	touched = true;
	pin_drive(WIRED.error_out, false, PULL_NONE);
	pin_drive(WIRED.status_out, false, PULL_NONE);
	rest_us(1000);
	say("mdm: 2: the modem's warm reset through its PMIC, then the word to it that we run\n");
	if (!pon_write(channel, PON_SW_RST_S2_CTL2, 0)) {
		return false;
	}
	rest_us(500);
	if (!pon_write(channel, PON_SW_RST_S2_CTL, PON_WARM_RESET) || !pon_write(channel, PON_SW_RST_S2_CTL2, 0x80)) {
		return false;
	}
	rest_us(500);
	if (!pon_write(channel, PON_SW_RST_GO, PON_GO)) {
		return false;
	}
	reset_at = now_us();
	rest_us(150 * 1000);
	pin_input(WIRED.status_in, 0);                  /* (no pull: the modem drives them) */
	pin_input(WIRED.error_in, 0);
	pin_drive(WIRED.error_out, false, PULL_NONE);
	pin_drive(WIRED.status_out, true, PULL_NONE);
	if (last_step == 2) {
		for (unsigned ms = 0; ms <= 2000 && !ending; ms += 250) {
			say("mdm: 2: %u ms: the modem's status %u, its failure %u\n", ms, pin_high(WIRED.status_in), pin_high(WIRED.error_in));
			rest_us(250 * 1000);
		}
	} else {
		rest_us(200 * 1000);                    /* (as Android goes on: its boot ROM is given the program some 0.3 s after) */
	}
	say("mdm: 2: %llu ms after the reset: the modem's status %u, its failure %u\n", since_reset_ms(), pin_high(WIRED.status_in),
	    pin_high(WIRED.error_in));
	return true;
}

/* ---- step 3: the link ---------------------------------------------------------------------------------------- */

/* The supplies asked for, each at the board's voltage and on; the mode is left as it is, some feed others too. Asked for until
 * the phone restarts, as the Wi-Fi's are: a supply taken from under somebody else's part is worse than one that stays on. */
static bool
supplies_on(void)
{
	if (!rails_known) {
		say("mdm: 3: a supply of the port's is not RPMh's: none is asked for\n");
		return false;
	}
	for (unsigned i = 0; i < WIRED.rail_count; i++) {
		struct hakios_vreg_request request = { 0 };
		const char *problem;

		if (!hakios_vreg_add(&request, &rails[i], VRM_VOLTAGE, WIRED.rail_mv[i], true) ||
		    !hakios_vreg_add(&request, &rails[i], VRM_ENABLE, 1, true)) {
			return false;
		}
		hakios_rpmh_lock();
		problem = hakios_vreg_send(rsc, hakios_board()->rpmh.tcs_offset, &request);
		hakios_rpmh_unlock();
		if (problem != NULL) {
			say("mdm: 3: RPMh does not give %s at %u mV: %s\n", WIRED.rail[i], WIRED.rail_mv[i], problem);
			return false;
		}
	}
	say("mdm: 3: the port's %u supplies are asked for\n", WIRED.rail_count);
	return true;
}

static bool
step_link(void)
{
	uint32_t link, bhi;

	modem_reset(true);
	rest_us(1000);
	if (!supplies_on() || !port_train()) {
		return false;
	}
	link = get32(port.dbi + 0x80);
	say("mdm: 3: THE LINK IS UP %llu ms after the reset: Gen%u, %u lanes (status %#x)\n", since_reset_ms(), link >> 16 & 0xf, link >> 20 & 0x3f, link);
	if (!port_find_modem()) {
		port_errors();
		return false;
	}
	bhi = get32(port.bar + BHIOFF);
	say("mdm: 3: its window is open, %u KB: MHI's version %#x, what runs in it %u (0 its boot ROM)\n", port.bar_size >> 10,
	    get32(port.bar + MHIVER), bhi <= 0x1000 - 0x40 && !(bhi & 3) ? get32(port.bar + bhi + SBHI_EXECENV) : 99);
	return true;
}

/* ---- step 4: the modem's view of memory ------------------------------------------------------------------------ */

#define SMMU_SCTLR_ON           (1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 8 | 1u << 12)    /* faults recorded, no interrupt */
/* a page of ours: for requests of either privilege, uncached, outer shareable, accessed, not global (what the Wi-Fi's are) */
#define MDM_PTE                 (3ull | 1ull << 6 | 2ull << 8 | 1ull << 10 | 1ull << 11)
#define MDM_PTE_DEVICE          (MDM_PTE | 2ull << 2 | 1ull << 53 | 1ull << 54)         /* ... a device's registers, never executed */
#define WINDOW                  ((uint64_t)WIRED.window)
#define WINDOW_SIZE             ((uint64_t)WIRED.window_size)
#define THIRDS                  (WIRED.window_size >> 21)       /* tables of the last level, 2 MB each */
#define MSI_PAGE                (WINDOW_SIZE - 4096)            /* the window's last page: the GIC's register */

static struct {
	vm_offset_t global, second, context, tables;
	uint32_t match, context_n;              /* the match register and the context taken */
	uint32_t old_smr, old_s2cr;
	bool taken;                             /* the match register is written: to be put back */
	bool on;                                /* the context translates */
	uint64_t next;                          /* of the window, the first byte not handed out */
} space;

static vm_offset_t smmu_contexts[128];          /* (each looked at once is mapped once) */

/* A free match register and a context that no match register sends anything to, off and without a fault. Under the lock;
 * reads only. */
static bool
space_find(void)
{
	bool used[256] = { false };
	uint32_t idr0, idr1, contexts, page, pages, stream = hakios_board()->smmu.modem_stream[0];
	bool free = false;

	if (space.global == 0) {
		space.global = ml_io_map(hakios_board()->smmu.apps, 0x1000);
	}
	idr0 = get32(space.global + SMMU_IDR0);
	idr1 = get32(space.global + SMMU_IDR1);
	contexts = idr1 & 0xff;
	page = idr1 >> 31 ? 0x10000 : 0x1000;
	pages = 2u << (idr1 >> 28 & 7);
	if (2 * pages * page != 0x100000 || contexts > 128 || (get32(space.global + SMMU_SCR0) & BIT32(3))) {
		say("mdm: 4: the SMMU is not laid out as this knows it (%#x, %#x)\n", idr1, get32(space.global + SMMU_SCR0));
		return false;
	}
	for (uint32_t n = 0; n < (idr0 & 0xff) && SMMU_SMR(n) < 0xc00; n++) {
		uint32_t smr = get32(space.global + SMMU_SMR(n)), s2cr = get32(space.global + SMMU_S2CR(n));

		if (smr >> 31) {
			used[s2cr & 0xff] = true;
			if ((((smr & 0x7fff) ^ stream) & ~(smr >> 16 & 0x7fff)) == 0) {
				say("mdm: 4: MATCH REGISTER %u HAS THE MODEM'S STREAM ALREADY (%#x, %#x): it is somebody's, and left alone\n", n, smr, s2cr);
				return false;
			}
		} else if (!free) {
			free = true;
			space.match = n;
			space.old_smr = smr;
			space.old_s2cr = s2cr;
		}
	}
	if (!free) {
		say("mdm: 4: the SMMU has no match register left\n");
		return false;
	}
	space.second = ml_io_map(hakios_board()->smmu.apps + page, 0x1000);
	for (uint32_t c = 0; c < contexts; c++) {
		if (used[c]) {
			continue;
		}
		if (smmu_contexts[c] == 0) {
			smmu_contexts[c] = ml_io_map(hakios_board()->smmu.apps + (uint64_t)(pages + c) * page, 0x1000);
		}
		space.context = smmu_contexts[c];
		if (!(get32(space.context + SMMU_CB_SCTLR) & 1) && !(get32(space.context + SMMU_CB_FSR) & SMMU_FSR_ALL)) {
			space.context_n = c;
			return space.second != 0;
		}
	}
	say("mdm: 4: the SMMU has no context left\n");
	return false;
}

/* a register written, and the bits of `check' read back as they were written */
static bool
space_put(vm_offset_t block, uint32_t offset, uint32_t value, uint32_t check)
{
	put32(block + offset, value);
	if ((get32(block + offset) & check) != (value & check)) {
		say("mdm: 4: THE SMMU DOES NOT TAKE WHAT IS WRITTEN: %#x <- %#x reads %#x\n", offset, value, get32(block + offset));
		return false;
	}
	return true;
}

static void
space_forget_translations(void)
{
	put32(space.context + SMMU_CB_TLBIASID, space.context_n);
	put32(space.context + SMMU_CB_TLBSYNC, 1);
	for (unsigned i = 0; i < 10000 && (get32(space.context + SMMU_CB_TLBSTATUS) & 1); i++) {
		spin_us(1);
	}
}

static uint64_t *
space_page(uint64_t offset)
{
	return (uint64_t *)(space.tables + (2 + (offset >> 21)) * 4096) + (offset >> 12 & 0x1ff);
}

/* Tables of ours for the window, empty, in a context of the modem's own, and its stream through that. */
static bool
space_on(void)
{
	uint32_t stream = hakios_board()->smmu.modem_stream[0], mask = hakios_board()->smmu.modem_stream[1];
	vm_size_t bytes = round_page((2 + THIRDS) * 4096);
	uint64_t *root, *second, table_root;
	bool ok;

	if ((WINDOW >> 21 & 0x1ff) + THIRDS > 512 || (WINDOW | WINDOW_SIZE) & 0x1fffff || THIRDS == 0) {
		say("mdm: 4: the board's window for the modem (%#llx, %#llx) is not one these tables can have\n", WINDOW, WINDOW_SIZE);
		return false;
	}
	lck_mtx_lock(&hakios_smmu_lock);
	ok = space_find();
	if (ok && space.tables == 0) {
		ok = kmem_alloc(kernel_map, &space.tables, bytes, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) == KERN_SUCCESS;
	}
	if (ok) {
		root = (uint64_t *)space.tables;
		second = (uint64_t *)(space.tables + 4096);
		root[WINDOW >> 30 & 0x1ff] = kvtophys((vm_offset_t)second) | 3;
		for (uint32_t n = 0; n < THIRDS; n++) {
			second[(WINDOW >> 21 & 0x1ff) + n] = kvtophys(space.tables + (2 + n) * 4096) | 3;
		}
		hakios_cache_flush(space.tables, space.tables + bytes);
		table_root = kvtophys(space.tables) | (uint64_t)space.context_n << 48;
		space.taken = true;
		ok = space_put(space.context, SMMU_CB_SCTLR, 0, ~0u) && space_put(space.second, SMMU_CBA2R(space.context_n), SMMU_CBA2R_64_BIT, 1) &&
		    space_put(space.second, SMMU_CBAR(space.context_n), SMMU_CBAR_STAGE_1, 0x30000) &&
		    space_put(space.context, SMMU_CB_TCR2, SMMU_TCR2, 0) && space_put(space.context, SMMU_CB_TCR, SMMU_TCR_39_BITS, ~0u) &&
		    space_put(space.context, SMMU_CB_TTBR0, (uint32_t)table_root, ~0u) &&
		    space_put(space.context, SMMU_CB_TTBR0 + 4, (uint32_t)(table_root >> 32), ~0u) &&
		    space_put(space.context, SMMU_CB_TTBR1, 0, ~0u) && space_put(space.context, SMMU_CB_TTBR1 + 4, 0, ~0u) &&
		    space_put(space.context, SMMU_CB_MAIR0, SMMU_MAIR0, ~0u) && space_put(space.context, SMMU_CB_MAIR1, 0, ~0u);
	}
	if (ok) {
		put32(space.context + SMMU_CB_FSR, SMMU_FSR_ALL);
		space_forget_translations();
		space.on = true;
		ok = space_put(space.context, SMMU_CB_SCTLR, SMMU_SCTLR_ON, 1) &&
		    space_put(space.global, SMMU_S2CR(space.match), space.context_n, 0x300ff) &&
		    space_put(space.global, SMMU_SMR(space.match), 1u << 31 | mask << 16 | stream, ~0u);
	}
	lck_mtx_unlock(&hakios_smmu_lock);
	if (ok) {
		say("mdm: 4: the modem's stream %#x goes through context %u of the SMMU (match register %u): it sees %llu MB of addresses from %#llx, "
		    "and in them what it is given\n", stream, space.context_n, space.match, WINDOW_SIZE >> 20, WINDOW);
	}
	return ok;
}

/* What the SMMU has refused the modem. */
static void
space_faults(void)
{
	uint32_t status;

	if (!space.on || ((status = get32(space.context + SMMU_CB_FSR)) & SMMU_FSR_ALL) == 0) {
		return;
	}
	say("mdm: THE SMMU HAS REFUSED A REQUEST OF THE MODEM'S: context %u, status %#x, address %#llx, syndrome %#x\n", space.context_n, status,
	    (uint64_t)get32(space.context + SMMU_CB_FAR + 4) << 32 | get32(space.context + SMMU_CB_FAR), get32(space.context + SMMU_CB_FSYNR0));
}

/* The match register and the context as they were found. The modem is in reset already. */
static void
space_off(void)
{
	if (!space.taken) {
		return;
	}
	if (!leaving) {
		space_faults();
		lck_mtx_lock(&hakios_smmu_lock);
	}
	put32(space.global + SMMU_SMR(space.match), space.old_smr);
	put32(space.global + SMMU_S2CR(space.match), space.old_s2cr);
	put32(space.context + SMMU_CB_SCTLR, 0);
	if (space.on) {
		uint32_t status = get32(space.context + SMMU_CB_FSR) & SMMU_FSR_ALL;

		space_forget_translations();
		if (status != 0) {
			put32(space.context + SMMU_CB_FSR, status);
		}
	}
	space.on = space.taken = false;
	if (!leaving) {
		lck_mtx_unlock(&hakios_smmu_lock);
	}
}

/*
 * Memory for the modem: in one piece, at the next addresses of its window, and ours through an uncached mapping, so that
 * neither side's caches stand between. Handed out upwards and never taken back: the modem may still use what it was given.
 */
static int
mdm_allocate(size_t size, struct modem_dma *dma)
{
	vm_offset_t cached = 0, uncached = 0;
	uint64_t physical;
	int error = 0;

	size = round_page(size);
	lck_mtx_lock(&mdm_dma_lock);
	if (!space.on || size == 0 || size > MSI_PAGE - space.next) {
		error = ENOMEM;
	} else if (kmem_alloc_contig(kernel_map, &cached, size, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) !=
	    KERN_SUCCESS) {
		say("mdm: no %lu KB of memory in one piece\n", (unsigned long)(size >> 10));
		error = ENOMEM;
	} else {
		physical = kvtophys(cached);
		hakios_cache_flush(cached, cached + size);
		uncached = ml_io_map_unmappable(physical, size, VM_WIMG_WCOMB);
		if (uncached == 0) {
			kmem_free(kernel_map, cached, size);
			error = ENOMEM;
		}
	}
	if (error == 0) {
		for (uint64_t offset = 0; offset < size; offset += 4096) {
			*space_page(space.next + offset) = (physical + offset) | MDM_PTE;
		}
		hakios_cache_flush(space.tables, space.tables + (2 + THIRDS) * 4096);
		space_forget_translations();
		*dma = (struct modem_dma){ (void *)uncached, WINDOW + space.next, size };
		space.next += size;
	}
	lck_mtx_unlock(&mdm_dma_lock);
	return error;
}

/* The page of the GIC's register that raises an interrupt, at the window's end, as a device's; where that register is there. */
static uint64_t
msi_shown(void)
{
	*space_page(MSI_PAGE) = ((uint64_t)PORT.msi_register & ~4095ull) | MDM_PTE_DEVICE;
	hakios_cache_flush((uintptr_t)space_page(MSI_PAGE), (uintptr_t)space_page(MSI_PAGE) + 8);
	space_forget_translations();
	return WINDOW + MSI_PAGE + (PORT.msi_register & 4095);
}

/* The port's way to the memory voted for at its most, or not at all any more: nothing else keeps that bus's clock up. Not
 * fatal: the modem has run without. */
static void
bus_vote(bool on)
{
	struct hakios_icc_bcm *one[1] = { &bus };
	const char *problem;

	if (bus.address == 0 || (!on && !bus.voted)) {
		return;
	}
	hakios_icc_raw(&bus, on ? BCM_TCS_CMD_VOTE_MASK : 0, on ? BCM_TCS_CMD_VOTE_MASK : 0);
	hakios_rpmh_lock();
	problem = hakios_icc_send(rsc, hakios_board()->rpmh.tcs_offset, one, 1);
	hakios_rpmh_unlock();
	say("mdm: 4: the bus vote for the port's way to the memory (%s) %s: %s\n", WIRED.bus, on ? "cast" : "taken back", problem ? problem : "done");
}

/* ---- MHI over it -------------------------------------------------------------------------------------------------- */

static struct modem_mhi mhi;

static uint32_t
mhi_read(uint32_t offset)
{
	return offset < port.bar_size && !(offset & 3) ? get32(port.bar + offset) : NOBODY;
}

static void
mhi_write(uint32_t offset, uint32_t value)
{
	if (offset < port.bar_size && !(offset & 3)) {
		put32(port.bar + offset, value);
	}
}

static void
mhi_say(const char *what, uint64_t a, uint64_t b, uint64_t c)
{
	say("mdm: %s %#llx %#llx %#llx\n", what, a, b, c);
}

static struct modem_mhi_io mhi_io = { .read32 = mhi_read, .write32 = mhi_write, .allocate = mdm_allocate, .rest_us = rest_us, .say = mhi_say,
	                              .ending = &ending };

/* the channels, as the phone's own set-up has them: the loader's (Sahara 2 and 3, its log 25), the file system's and the router's */
#define EFS_OUT                 10u
#define EFS_IN                  11u
#define EFS_RING                1u
#define IPCR_OUT                20u
#define IPCR_IN                 21u
#define IPCR_RING               2u
#define SLOT                    0x2000u
static const struct modem_known known[] = {
	{ SAHARA_OUT, MODEM_TO_DEVICE, 1 }, { SAHARA_IN, MODEM_FROM_DEVICE, 1 }, { 25, MODEM_FROM_DEVICE, 1 },
	{ EFS_OUT, MODEM_TO_DEVICE, EFS_RING }, { EFS_IN, MODEM_FROM_DEVICE, EFS_RING },
	{ IPCR_OUT, MODEM_TO_DEVICE, IPCR_RING }, { IPCR_IN, MODEM_FROM_DEVICE, IPCR_RING },
};

static bool
step_boot(void)
{
	int error;

	if (!space_on() || !port_route(hakios_board()->smmu.modem_stream[0])) {
		return false;
	}
	bus_vote(true);
	if (!port_let_go()) {
		return false;
	}
	/* (32 vectors: the first is the port's first SPI by the GIC's own numbers, which are 32 on from the device tree's) */
	if (!port_msi(msi_shown(), PORT.msi_spi + 32)) {
		return false;
	}
	mhi_io.bar_size = port.bar_size;
	mhi_io.window_first = WINDOW;
	mhi_io.window_last = WINDOW + WINDOW_SIZE - 1;
	error = modem_mhi_probe(&mhi, &mhi_io);
	if (error == 0) {
		say("mdm: 4: %s to the modem's boot ROM, %llu ms after its reset\n", first_name, since_reset_ms());
		error = modem_mhi_boot(&mhi, first_program, (size_t)first_size, 2000);
	}
	if (error == 0) {
		error = modem_mhi_ready(&mhi, known, sizeof(known) / sizeof(known[0]), 5000);
	}
	say("mdm: 4: %s (%d): what runs %u, MHI's state %u; the modem's status %u, its failure %u\n", error ? "THE MODEM'S BOOT STOPPED" :
	    "THE MODEM'S FIRST PROGRAM RUNS, MHI IN M0", error, mhi.environment, mhi.state, pin_high(WIRED.status_in), pin_high(WIRED.error_in));
	if (error != 0) {
		port_errors();
	}
	space_faults();
	return error == 0;
}

/* ---- step 5 ------------------------------------------------------------------------------------------------------- */

static bool
step_programs(void)
{
	int error = modem_mhi_images(&mhi, program_wanted, 5000);

	say("mdm: 5: %s (%d), %llu ms after the reset: what runs %u; the modem's status %u, its failure %u\n", error ? "THE MODEM'S PROGRAMS STOPPED" :
	    "THE MODEM IS IN MISSION MODE", error, since_reset_ms(), mhi.environment, pin_high(WIRED.status_in), pin_high(WIRED.error_in));
	space_faults();
	return error == 0;
}

/* ---- step 6: what comes on the two channels --------------------------------------------------------------------- */

struct mdm_packet {
	struct mdm_packet *next;
	uint32_t length;
	uint8_t data[];
};

#define PACKETS_MOST            256u            /* of a channel, waiting */
#define PACKET_LONGEST          0x4000u         /* put together from several buffers */

static struct mdm_queue {
	struct mdm_packet *first, *last;
	unsigned waiting, dropped;
	uint32_t partial;                       /* of the packet that is coming: PACKET_LONGEST + 1 once it is too long */
	uint8_t *whole;
} from_router, from_files;

/* (from the poll, under mdm_mhi_lock) */
static void
packets_put(struct mdm_queue *q, const uint8_t *bytes, uint32_t length, bool end)
{
	struct mdm_packet *packet;

	if (q->partial <= PACKET_LONGEST && length <= PACKET_LONGEST - q->partial) {
		memcpy(q->whole + q->partial, bytes, length);
		q->partial += length;
	} else {
		q->partial = PACKET_LONGEST + 1;
	}
	if (!end) {
		return;
	}
	length = q->partial;
	q->partial = 0;
	packet = length == 0 || length > PACKET_LONGEST || q->waiting >= PACKETS_MOST ? NULL : kalloc_data(sizeof(*packet) + length, Z_WAITOK);
	if (packet == NULL) {
		q->dropped++;
		return;
	}
	packet->next = NULL;
	packet->length = length;
	memcpy(packet->data, q->whole, length);
	if (q->last != NULL) {
		q->last->next = packet;
	} else {
		q->first = packet;
	}
	q->last = packet;
	q->waiting++;
}

static void
router_received(const uint8_t *bytes, uint32_t length, bool end)
{
	packets_put(&from_router, bytes, length, end);
}

/* (what the modem's file system sends is looked at a buffer at a time: a region's bytes go on over many) */
static void
files_received(const uint8_t *bytes, uint32_t length, __unused bool end)
{
	packets_put(&from_files, bytes, length, true);
}

static struct mdm_packet *
packets_take(struct mdm_queue *q)
{
	struct mdm_packet *packet;

	lck_mtx_lock(&mdm_mhi_lock);
	packet = q->first;
	if (packet != NULL) {
		q->first = packet->next;
		q->last = q->first == NULL ? NULL : q->last;
		q->waiting--;
	}
	lck_mtx_unlock(&mdm_mhi_lock);
	return packet;
}

static void
packets_free(struct mdm_packet *packet)
{
	kfree_data(packet, sizeof(*packet) + packet->length);
}

static void
packets_end(struct mdm_queue *q)
{
	struct mdm_packet *packet;

	while ((packet = packets_take(q)) != NULL) {
		packets_free(packet);
	}
	if (q->whole != NULL) {
		kfree_data(q->whole, PACKET_LONGEST);
		q->whole = NULL;
	}
}

static bool
packets_begin(struct mdm_queue *q)
{
	*q = (struct mdm_queue){ 0 };
	q->whole = kalloc_data(PACKET_LONGEST, Z_WAITOK);
	return q->whole != NULL;
}

/* ---- the IPC router: ports of ours for the kernel's QMI clients (sys/board/qrtr.h) ---------------------------------- */

#define ROUTER_MESSAGE_MOST     8192u
#define ROUTER_ALL              0xffffffffu     /* every node */
#define TFTP_SERVICE            4096u
#define TFTP_PORT               0x4002u         /* our files' server; the ports handed out begin after it */
#define FIRST_PORT              0x4003u
#define SERVERS_MOST            128u

struct hakios_qrtr_port {
	uint32_t number;                        /* 0: free */
	hakios_qrtr_receive_t receive;
	hakios_qrtr_server_t server;
	void *context;
	struct {
		uint32_t service, instance;     /* the instance as on the wire: version | instance << 8; 0: any */
		bool asked;
		bool fresh;                     /* not yet told of the services that were there before it */
	} lookups[4];
};

static LCK_MTX_DECLARE(router_lock, &mdm_group);        /* the tables below */
static LCK_MTX_DECLARE(router_calling, &mdm_group);     /* held by our thread around a callback */
static struct hakios_qrtr_port router_ports[8];
static struct {
	uint32_t service, instance, node, port;
	bool there;
} router_servers[SERVERS_MOST];
static uint32_t router_peer, router_next_port = FIRST_PORT, router_in, router_out, router_hellos, router_unheard;
static volatile bool router_up;
static thread_t mdm_thread_is;

/* One datagram out, of any type. */
static int
router_send(uint32_t type, uint32_t from_port, uint32_t to_node, uint32_t to_port, const void *data, uint32_t length)
{
	uint32_t padded = (length + 3) & ~3u;
	struct qrtr_header *packet;
	int error;

	if (length == 0 || length > ROUTER_MESSAGE_MOST) {
		return EMSGSIZE;
	}
	if (!router_up) {
		return ENOTCONN;
	}
	packet = kalloc_data(sizeof(*packet) + padded, Z_WAITOK | Z_ZERO);
	if (packet == NULL) {
		return ENOMEM;
	}
	*packet = (struct qrtr_header){ .version = 1, .type = type, .from_node = QRTR_US, .from_port = from_port, .size = length,
		                        .to_node = to_node, .to_port = to_port };
	memcpy(packet + 1, data, length);
	lck_mtx_lock(&mdm_mhi_lock);
	error = modem_mhi_send(&mhi, IPCR_OUT, packet, (uint32_t)sizeof(*packet) + padded, 2000);
	lck_mtx_unlock(&mdm_mhi_lock);
	kfree_data(packet, sizeof(*packet) + padded);
	router_out += error == 0;
	return error;
}

static int
router_control(uint32_t type, uint32_t to_node, uint32_t to_port, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
	struct qrtr_control control = { .command = type, .words = { a, b, c, d } };

	return router_send(type, QRTR_CONTROL, to_node, to_port, &control, sizeof(control));
}

static int
router_hello(void)
{
	return router_control(QRTR_HELLO, ROUTER_ALL, QRTR_CONTROL, 0, 0, 0, 0);
}

/*
 * The one service of ours the modem looks for: its files over TFTP. Told to both of its processors' nodes, under every
 * instance one of them was found to ask for ("could not resolve remote host" otherwise): 0 to 5 as they are, and with
 * version 1.
 */
static int
router_announce(void)
{
	const uint32_t nodes[3] = { 2, 3, router_peer };
	unsigned count = router_peer != 0 && router_peer != 2 && router_peer != 3 ? 3 : 2;
	int error = 0;

	for (unsigned n = 0; n < count && error == 0; n++) {
		for (uint32_t i = 0; i <= 5 && error == 0; i++) {
			error = router_control(QRTR_NEW_SERVER, nodes[n], QRTR_CONTROL, TFTP_SERVICE, i, QRTR_US, TFTP_PORT);
			if (error == 0 && i != 0) {
				error = router_control(QRTR_NEW_SERVER, nodes[n], QRTR_CONTROL, TFTP_SERVICE, 1u | i << 8, QRTR_US, TFTP_PORT);
			}
		}
	}
	return error;
}

/* Everybody who looked a service up is told that it has come, or gone. */
static void
router_tell(uint32_t service, uint32_t instance, uint32_t node, uint32_t number, bool arrived)
{
	for (unsigned p = 0; p < sizeof(router_ports) / sizeof(router_ports[0]); p++) {
		for (unsigned l = 0; l < 4; l++) {
			hakios_qrtr_server_t server = NULL;
			void *context;

			lck_mtx_lock(&router_lock);
			if (router_ports[p].number != 0 && router_ports[p].lookups[l].asked && !router_ports[p].lookups[l].fresh &&
			    router_ports[p].lookups[l].service == service &&
			    (router_ports[p].lookups[l].instance == 0 || router_ports[p].lookups[l].instance == instance)) {
				server = router_ports[p].server;
			}
			context = router_ports[p].context;
			lck_mtx_unlock(&router_lock);
			if (server != NULL) {
				server(context, arrived, service, instance & 0xff, instance >> 8, node, number);
			}
		}
	}
}

/* Lookups made since the last look are told of the services that were there before them. */
static void
router_fresh(void)
{
	for (unsigned p = 0; p < sizeof(router_ports) / sizeof(router_ports[0]); p++) {
		for (unsigned l = 0; l < 4; l++) {
			hakios_qrtr_server_t server;
			uint32_t service, instance;
			void *context;

			lck_mtx_lock(&router_lock);
			if (router_ports[p].number == 0 || !router_ports[p].lookups[l].fresh) {
				lck_mtx_unlock(&router_lock);
				continue;
			}
			router_ports[p].lookups[l].fresh = false;
			server = router_ports[p].server;
			service = router_ports[p].lookups[l].service;
			instance = router_ports[p].lookups[l].instance;
			context = router_ports[p].context;
			lck_mtx_unlock(&router_lock);
			for (unsigned i = 0; i < SERVERS_MOST && server != NULL; i++) {
				if (router_servers[i].there && router_servers[i].service == service &&
				    (instance == 0 || router_servers[i].instance == instance)) {
					server(context, true, service, router_servers[i].instance & 0xff, router_servers[i].instance >> 8,
					    router_servers[i].node, router_servers[i].port);
				}
			}
		}
	}
}

/* The modem's list comes again and again: each service is kept, said and told of once. */
static void
router_server_new(const struct qrtr_control *control)
{
	int place = -1;

	if (control->words[0] == 0 && control->words[2] == 0 && control->words[3] == 0) {
		return;                                 /* (the end of a list) */
	}
	lck_mtx_lock(&router_lock);
	for (unsigned i = 0; i < SERVERS_MOST; i++) {
		if (router_servers[i].there && router_servers[i].service == control->words[0] && router_servers[i].instance == control->words[1] &&
		    router_servers[i].node == control->words[2] && router_servers[i].port == control->words[3]) {
			lck_mtx_unlock(&router_lock);
			return;
		}
		place = !router_servers[i].there && place < 0 ? (int)i : place;
	}
	if (place >= 0) {
		router_servers[place].service = control->words[0];
		router_servers[place].instance = control->words[1];
		router_servers[place].node = control->words[2];
		router_servers[place].port = control->words[3];
		router_servers[place].there = true;
	}
	lck_mtx_unlock(&router_lock);
	if (place < 0) {
		return;                                 /* (more than anybody here asks for) */
	}
	say("mdm: 6: a service: %u (%#x), version %u, instance %u, at node %u port %u%s\n", control->words[0], control->words[0], control->words[1] & 0xff,
	    control->words[1] >> 8, control->words[2], control->words[3], control->words[0] == 0x10 ? ": LOCATION" : "");
	router_tell(control->words[0], control->words[1], control->words[2], control->words[3], true);
}

static void qm_withdrawn(uint32_t service, uint32_t node, uint32_t number);

/* A server gone (service, node, port), or with `node_gone' every one of a node's. */
static void
router_server_gone(const struct qrtr_control *control, bool node_gone, uint32_t node)
{
	for (unsigned i = 0; i < SERVERS_MOST; i++) {
		bool gone;

		lck_mtx_lock(&router_lock);
		gone = router_servers[i].there && (node_gone ? node == ROUTER_ALL || router_servers[i].node == node :
		    router_servers[i].service == control->words[0] && router_servers[i].node == control->words[2] &&
		    router_servers[i].port == control->words[3]);
		router_servers[i].there = router_servers[i].there && !gone;
		lck_mtx_unlock(&router_lock);
		if (gone) {
			qm_withdrawn(router_servers[i].service, router_servers[i].node, router_servers[i].port);
			router_tell(router_servers[i].service, router_servers[i].instance, router_servers[i].node, router_servers[i].port, false);
		}
	}
}

static void tftp_input(uint32_t node, uint32_t from, const uint8_t *data, uint32_t length);

/* A datagram of the modem's. From our thread. */
static void
router_input(const uint8_t *data, uint32_t length)
{
	struct qrtr_header header;
	struct qrtr_control control = { 0 };
	hakios_qrtr_receive_t receive = NULL;
	void *context = NULL;
	uint32_t at = 0;

	if (qrtr_frame(data, length, &header, &at) != QRTR_FRAME_OK) {
		if (router_unheard++ < 16) {
			say("mdm: 6: %u bytes from the modem that are no datagram (they begin %#x)\n", length, data[0]);
		}
		return;
	}
	router_in++;
	memcpy(&control, data + at, header.size < sizeof(control) ? header.size : sizeof(control));
	switch (header.type) {
	case QRTR_HELLO:
		if (router_hellos++ < 4) {
			say("mdm: 6: HELLO FROM NODE %u, %llu ms after the reset\n", header.from_node, since_reset_ms());
		}
		router_peer = header.from_node;
		(void)router_announce();
		return;
	case QRTR_NEW_SERVER:
	case QRTR_DEL_SERVER:
		if (header.size < sizeof(control) || control.command != header.type) {
			return;
		}
		if (header.type == QRTR_NEW_SERVER) {
			router_server_new(&control);
		} else {
			say("mdm: 6: service %u at node %u port %u has gone\n", control.words[0], control.words[2], control.words[3]);
			router_server_gone(&control, false, 0);
		}
		return;
	case QRTR_BYE:
		say("mdm: 6: NODE %u SAYS GOODBYE\n", header.from_node);
		router_server_gone(NULL, true, header.from_node);
		return;
	case QRTR_NEW_LOOKUP:
		/* (what we have it was told of with every hello: the empty answer that ends one, as Linux's name service ends it) */
		(void)router_control(QRTR_NEW_SERVER, header.from_node, header.from_port, 0, 0, 0, 0);
		return;
	case QRTR_DATA:
		break;
	default:
		return;
	}
	if (header.to_port == TFTP_PORT) {
		tftp_input(header.from_node, header.from_port, data + at, header.size);
	} else {
		lck_mtx_lock(&router_lock);
		for (unsigned p = 0; p < sizeof(router_ports) / sizeof(router_ports[0]); p++) {
			if (router_ports[p].number != 0 && router_ports[p].number == header.to_port) {
				receive = router_ports[p].receive;
				context = router_ports[p].context;
			}
		}
		lck_mtx_unlock(&router_lock);
		if (receive != NULL) {
			receive(context, header.from_node, header.from_port, data + at, header.size);
		} else if (router_unheard++ < 16) {
			say("mdm: 6: %u bytes from %u:%u to our port %#x, where nobody listens\n", header.size, header.from_node, header.from_port,
			    header.to_port);
		}
	}
	if (header.confirm) {
		/* (its sender counts what it has sent to that port, and waits for this before it sends many more) */
		control = (struct qrtr_control){ .command = QRTR_RESUME_TX, .words = { QRTR_US, header.to_port } };
		(void)router_send(QRTR_RESUME_TX, header.to_port, header.from_node, header.from_port, &control, sizeof(control));
	}
}

static struct hakios_qrtr_port *
qrtr_open(hakios_qrtr_receive_t receive, hakios_qrtr_server_t server, void *context)
{
	struct hakios_qrtr_port *found = NULL;

	lck_mtx_lock(&router_lock);
	for (unsigned p = 0; p < sizeof(router_ports) / sizeof(router_ports[0]) && found == NULL; p++) {
		if (router_ports[p].number == 0) {
			found = &router_ports[p];
			*found = (struct hakios_qrtr_port){ .number = router_next_port++, .receive = receive, .server = server, .context = context };
		}
	}
	lck_mtx_unlock(&router_lock);
	return found;
}

static int
qrtr_send(struct hakios_qrtr_port *from, uint32_t node, uint32_t to, const void *data, size_t length)
{
	if (from == NULL || from->number == 0 || length > ROUTER_MESSAGE_MOST) {
		return EINVAL;
	}
	return router_send(QRTR_DATA, from->number, node, to, data, (uint32_t)length);
}

static int
qrtr_lookup(struct hakios_qrtr_port *from, uint32_t service, uint32_t version, uint32_t instance)
{
	int error = ENOSPC;

	lck_mtx_lock(&router_lock);
	for (unsigned l = 0; l < 4 && error != 0 && from != NULL && from->number != 0; l++) {
		if (!from->lookups[l].asked) {
			from->lookups[l].service = service;
			from->lookups[l].instance = instance != 0 ? (version & 0xff) | instance << 8 : 0;
			from->lookups[l].asked = from->lookups[l].fresh = true;
			error = 0;
		}
	}
	lck_mtx_unlock(&router_lock);
	return error;
}

static void
qrtr_close(struct hakios_qrtr_port *of)
{
	bool outside = current_thread() != mdm_thread_is;
	uint32_t number;

	if (of == NULL || of->number == 0) {
		return;
	}
	if (outside) {
		lck_mtx_lock(&router_calling);          /* (a callback of the port's that is running ends first) */
	}
	lck_mtx_lock(&router_lock);
	number = of->number;
	of->number = 0;
	lck_mtx_unlock(&router_lock);
	if (outside) {
		lck_mtx_unlock(&router_calling);
	}
	if (router_peer != 0) {
		struct qrtr_control gone = { .command = QRTR_DEL_CLIENT, .words = { QRTR_US, number } };

		(void)router_send(QRTR_DEL_CLIENT, number, router_peer, QRTR_CONTROL, &gone, sizeof(gone));
	}
}

static const struct hakios_qrtr_ops qrtr_ops = { .open = qrtr_open, .send = qrtr_send, .lookup = qrtr_lookup, .close = qrtr_close };

/* The modem's router for the rest of the kernel (hakios_qmi_handle_init_transport()); NULL while there is none. */
const struct hakios_qrtr_ops *
hakios_sdx55_qrtr(void)
{
	return router_up ? &qrtr_ops : NULL;
}

/* ---- the modem's files over TFTP -------------------------------------------------------------------------------------- */

/*
 * The modem's two processors read files of its firmware's partition and keep some of their own, by TFTP (RFC 1350) in the
 * router's datagrams, as Android's tftp_server serves them: a request to our port, whose answers come from that port too.
 *
 *   /readonly/firmware/image/...  read from the image, the board's modem { } files, where they lie: the hardware's and the
 *                                 carriers' configurations. In lower case; a path of more than 80 characters is the file
 *                                 h/XXXXXXXX there, the path's FNV-1a (32 bits)
 *   /readwrite/...                kept in memory, sixteen files of 128 KB at most, gone with the run
 *   anything else                 read: "file not found"; written: taken and thrown away
 *
 * Options (RFC 2347): blksize, timeoutms, tsize, Qualcomm's rsize (how much of the file) and seek (from where), and wsize,
 * which must be answered (1) or the modem waits for ten blocks at a time.
 */
#define TFTP_BLOCK_MOST         7680u           /* what the modem asks for */
#define TFTP_NAME               192u
#define TFTP_DIRECT             80u
#define TFTP_KEPT               16u
#define TFTP_KEPT_SIZE          (128u << 10)
#define TFTP_SESSIONS           8u

static struct {
	char name[96];
	uint8_t *data;                          /* TFTP_KEPT_SIZE of them; NULL: free */
	uint32_t length;
} tftp_kept[TFTP_KEPT];

static struct {
	bool used, writing, last_sent;
	uint32_t node, port, blksize, size, block;
	int kept;                               /* tftp_kept's number, -1: none */
	const uint8_t *data;                    /* a read's bytes, from where it begins */
} tftp_sessions[TFTP_SESSIONS];

static unsigned tftp_reads, tftp_writes, tftp_missing, tftp_said;

static void
tftp_reply(uint32_t node, uint32_t to, const void *data, uint32_t length)
{
	(void)router_send(QRTR_DATA, TFTP_PORT, node, to, data, length);
}

static void
tftp_refuse(uint32_t node, uint32_t to, uint8_t code, const char *text)
{
	uint8_t packet[64] = { 0, 5, 0, code };

	strlcpy((char *)packet + 4, text, sizeof(packet) - 4);
	tftp_reply(node, to, packet, (uint32_t)(5 + strlen((const char *)packet + 4)));
}

static const uint8_t *
tftp_image_file(const char *path, uint32_t *size)
{
	static const char *const prefixes[] = { "/readonly/firmware/image/", "/readonly/vendor/firmware_mnt/image/" };
	char lower[TFTP_NAME];
	uint64_t length = 0;
	const uint8_t *data;
	size_t n = 0;

	for (unsigned i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]) && n == 0; i++) {
		if (strncmp(path, prefixes[i], strlen(prefixes[i])) == 0) {
			n = strlen(prefixes[i]);
		}
	}
	path += n;
	if (n == 0 || path[0] == 0 || strnstr(path, "..", strlen(path)) != NULL || (n = strlcpy(lower, path, sizeof(lower))) >= sizeof(lower)) {
		return NULL;
	}
	for (size_t i = 0; i < n; i++) {
		lower[i] = lower[i] >= 'A' && lower[i] <= 'Z' ? (char)(lower[i] + 32) : lower[i];
	}
	if (n > TFTP_DIRECT) {
		uint32_t hash = 2166136261u;

		for (size_t i = 0; i < n; i++) {
			hash = (hash ^ (uint8_t)lower[i]) * 16777619u;
		}
		snprintf(lower, sizeof(lower), "h/%08x", hash);
	}
	data = hakios_image_file(WIRED.files, lower, &length, NULL);
	if (data == NULL || length > UINT32_MAX) {
		return NULL;
	}
	*size = (uint32_t)length;
	return data;
}

/* The kept file of that name; made, if asked for and there is room. -1: none. */
static int
tftp_kept_file(const char *name, bool make)
{
	int place = -1;

	if (strncmp(name, "/readwrite/", 11) != 0 || strlen(name) >= sizeof(tftp_kept[0].name)) {
		return -1;
	}
	for (unsigned i = 0; i < TFTP_KEPT; i++) {
		if (tftp_kept[i].data != NULL && strcmp(tftp_kept[i].name, name) == 0) {
			return (int)i;
		}
		place = tftp_kept[i].data == NULL && place < 0 ? (int)i : place;
	}
	if (!make || place < 0 || (tftp_kept[place].data = kalloc_data(TFTP_KEPT_SIZE, Z_WAITOK | Z_ZERO)) == NULL) {
		return -1;
	}
	strlcpy(tftp_kept[place].name, name, sizeof(tftp_kept[place].name));
	tftp_kept[place].length = 0;
	return place;
}

static int
tftp_session(uint32_t node, uint32_t from, bool make)
{
	int place = -1;

	for (unsigned i = 0; i < TFTP_SESSIONS; i++) {
		if (tftp_sessions[i].used && tftp_sessions[i].node == node && tftp_sessions[i].port == from) {
			place = (int)i;
			break;
		}
		place = !tftp_sessions[i].used && make && place < 0 ? (int)i : place;
	}
	if (make) {
		place = place < 0 ? 0 : place;          /* (all taken: the modem has let go of one without a word) */
		bzero(&tftp_sessions[place], sizeof(tftp_sessions[place]));
		tftp_sessions[place].used = true;
		tftp_sessions[place].node = node;
		tftp_sessions[place].port = from;
		tftp_sessions[place].kept = -1;
	}
	return place;
}

/* the block a read is at */
static void
tftp_block(int s)
{
	uint32_t blksize = tftp_sessions[s].blksize, block = tftp_sessions[s].block, n = 0;
	uint64_t offset = (uint64_t)(block - 1) * blksize;
	uint8_t *packet = kalloc_data(4 + blksize, Z_WAITOK);

	if (packet == NULL) {
		return;
	}
	if (offset < tftp_sessions[s].size) {
		n = tftp_sessions[s].size - (uint32_t)offset < blksize ? tftp_sessions[s].size - (uint32_t)offset : blksize;
		memcpy(packet + 4, tftp_sessions[s].data + offset, n);
	}
	packet[0] = 0;
	packet[1] = 3;
	packet[2] = (uint8_t)(block >> 8);
	packet[3] = (uint8_t)block;
	tftp_sessions[s].last_sent = n < blksize;
	tftp_reply(tftp_sessions[s].node, tftp_sessions[s].port, packet, 4 + n);
	kfree_data(packet, 4 + blksize);
}

/* one option of an answer: its name and a number, each with its end; where the next goes */
static uint32_t
tftp_option(uint8_t *packet, uint32_t at, uint32_t room, const char *name, uint32_t value)
{
	at += (uint32_t)snprintf((char *)packet + at, room - at, "%s", name) + 1;
	at += (uint32_t)snprintf((char *)packet + at, room - at, "%u", value) + 1;
	return at;
}

/* a string of a request's: where it is, with its end inside the datagram; NULL: none */
static const char *
tftp_string(const uint8_t **at, const uint8_t *end)
{
	const uint8_t *from = *at, *p = from;

	while (p < end && *p != 0) {
		p++;
	}
	if (p >= end) {
		return NULL;
	}
	*at = p + 1;
	return (const char *)from;
}

static void
tftp_request(uint32_t node, uint32_t from, bool reading, const uint8_t *at, const uint8_t *end)
{
	const char *name = tftp_string(&at, end), *mode = name != NULL ? tftp_string(&at, end) : NULL, *option, *value;
	uint32_t blksize = 512, timeout = 0, seek = 0, rsize = UINT32_MAX, tsize = 0, length = 0, n = 2;
	bool options = false, has_timeout = false, has_window = false, has_size = false;
	uint8_t answer[160] = { 0, 6 };
	const uint8_t *data = NULL;
	char shown[TFTP_NAME];
	int s, kept;

	if (mode == NULL || strlen(name) >= TFTP_NAME) {
		tftp_refuse(node, from, 1, "File not found");
		return;
	}
	while ((option = tftp_string(&at, end)) != NULL && (value = tftp_string(&at, end)) != NULL) {
		uint32_t number = (uint32_t)strtoul(value, NULL, 10);

		if (strcmp(option, "blksize") == 0) {
			blksize = number < 8 ? 8 : number > TFTP_BLOCK_MOST ? TFTP_BLOCK_MOST : number;
		} else if (strcmp(option, "wsize") == 0) {
			has_window = true;
		} else if (strcmp(option, "tsize") == 0) {
			has_size = true;
			tsize = number;
		} else if (strcmp(option, "timeoutms") == 0) {
			has_timeout = true;
			timeout = number;
		} else if (strcmp(option, "seek") == 0) {
			seek = number;
		} else if (strcmp(option, "rsize") == 0) {
			rsize = number;
		} else {
			continue;                       /* (one nobody knows is not answered) */
		}
		options = true;
	}
	printable(shown, sizeof(shown), name, strlen(name));
	kept = tftp_kept_file(name, !reading);
	if (reading) {
		tftp_reads++;
		if (kept >= 0) {
			data = tftp_kept[kept].data;
			length = tftp_kept[kept].length;
		} else {
			data = tftp_image_file(name, &length);
		}
	} else {
		tftp_writes++;
	}
	tftp_missing += reading && data == NULL;
	if (tftp_said++ < 80) {
		say("mdm: 6: files: the modem %s \"%s\": %s\n", reading ? "reads" : "writes", shown, !reading ? kept >= 0 ? "kept in memory" :
		    "taken and thrown away" : data == NULL ? "NOT HERE" : kept >= 0 ? "from memory" : "from the image");
	}
	if (reading && data == NULL) {
		tftp_refuse(node, from, 1, "File not found");
		return;
	}
	s = tftp_session(node, from, true);
	tftp_sessions[s].writing = !reading;
	tftp_sessions[s].kept = kept;
	tftp_sessions[s].blksize = blksize;
	if (reading) {
		seek = seek < length ? seek : length;
		tftp_sessions[s].data = data + seek;
		tftp_sessions[s].size = length - seek < rsize ? length - seek : rsize;
	} else if (kept >= 0) {
		tftp_kept[kept].length = 0;             /* (a write replaces the file) */
	}
	if (!options) {
		if (reading) {
			tftp_sessions[s].block = 1;
			tftp_block(s);
		} else {
			tftp_reply(node, from, "\0\4\0\0", 4);
		}
		return;
	}
	/* the options as taken; the modem's acknowledgement of block 0 then asks for the first */
	n = tftp_option(answer, n, sizeof(answer), "blksize", blksize);
	if (has_size) {
		n = tftp_option(answer, n, sizeof(answer), "tsize", reading ? tftp_sessions[s].size : tsize);
	}
	if (has_timeout) {
		n = tftp_option(answer, n, sizeof(answer), "timeoutms", timeout);
	}
	if (has_window) {
		n = tftp_option(answer, n, sizeof(answer), "wsize", 1);
	}
	if (reading && rsize != UINT32_MAX) {
		n = tftp_option(answer, n, sizeof(answer), "rsize", rsize);
	}
	if (reading && seek != 0) {
		n = tftp_option(answer, n, sizeof(answer), "seek", seek);
	}
	tftp_reply(node, from, answer, n);
}

static void
tftp_input(uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
	uint32_t opcode = length >= 4 ? (uint32_t)(data[0] << 8 | data[1]) : 0, block = length >= 4 ? (uint32_t)(data[2] << 8 | data[3]) : 0;
	int s;

	if (opcode == 1 || opcode == 2) {
		tftp_request(node, from, opcode == 1, data + 2, data + length);
		return;
	}
	s = tftp_session(node, from, false);
	if (opcode == 3) {                              /* a block of a write: acknowledged whether or not it is kept */
		const uint8_t ack[4] = { 0, 4, data[2], data[3] };
		uint32_t n = length - 4;

		if (s >= 0 && tftp_sessions[s].writing && tftp_sessions[s].kept >= 0 && block >= 1) {
			uint64_t offset = (uint64_t)(block - 1) * tftp_sessions[s].blksize;
			int kept = tftp_sessions[s].kept;

			if (offset <= TFTP_KEPT_SIZE && n <= TFTP_KEPT_SIZE - offset) {
				memcpy(tftp_kept[kept].data + offset, data + 4, n);
				tftp_kept[kept].length = MAX(tftp_kept[kept].length, (uint32_t)offset + n);
			}
		}
		if (s >= 0 && n < tftp_sessions[s].blksize) {
			tftp_sessions[s].used = false;
		}
		tftp_reply(node, from, ack, sizeof(ack));
	} else if (opcode == 4 && s >= 0 && !tftp_sessions[s].writing) {        /* a read's block taken: the next, or the end */
		if (block >= 1 && block == tftp_sessions[s].block && tftp_sessions[s].last_sent) {
			tftp_sessions[s].used = false;
			return;
		}
		tftp_sessions[s].block = block + 1;
		tftp_block(s);
	} else if (opcode == 5 && s >= 0) {             /* (it ends a session itself, one that only asked for a size as well) */
		tftp_sessions[s].used = false;
	}
}

static void
tftp_end(void)
{
	bzero(tftp_sessions, sizeof(tftp_sessions));
	for (unsigned i = 0; i < TFTP_KEPT; i++) {
		if (tftp_kept[i].data != NULL) {
			kfree_data(tftp_kept[i].data, TFTP_KEPT_SIZE);
			tftp_kept[i].data = NULL;
		}
	}
}

/* ---- the modem's file system ------------------------------------------------------------------------------------------- */

/*
 * Some 75 to 100 s after it starts, the modem hands the host its file systems for safe keeping (Android's "ks -m" writes them
 * back to the partitions): Sahara once more, on channels of their own, with the modem's memory to be read by us. Left
 * unanswered the modem gives up and restarts ("remotefs_sahara.c:850"). So it is answered: a table, then each region it
 * lists read in pieces, counted and thrown away -- it is the phone's identity, and nothing of it is kept, said or written.
 */
#define EFS_ELEMENTS            16u
#define EFS_PIECE               0x1000u
#define EFS_REGIONS             16u
#define EFS_MOST                (64ull << 20)   /* a table that asks for more than that is no table of file systems */

static struct {
	bool open, wide;                        /* wide: the 64-bit form of the messages */
	enum { EFS_IDLE, EFS_TABLE, EFS_REGION } state;
	uint32_t want, got;                     /* of what was asked for last */
	uint8_t table[1024];
	uint64_t from[EFS_REGIONS], length[EFS_REGIONS], done;
	uint64_t bytes;
	unsigned regions, region, sessions;
} efs;

static int
efs_send(const uint32_t *words, uint32_t length)
{
	uint8_t bytes[SAHARA_HELLO_LENGTH];
	int error;

	for (uint32_t i = 0; i < length / 4; i++) {
		sahara_put32(bytes + 4 * i, words[i]);
	}
	lck_mtx_lock(&mdm_mhi_lock);
	error = modem_mhi_send(&mhi, EFS_OUT, bytes, length, 2000);
	lck_mtx_unlock(&mdm_mhi_lock);
	return error;
}

static void
efs_ask(uint64_t from, uint32_t length)
{
	const uint32_t narrow[4] = { 0x0a, 0x10, (uint32_t)from, length };
	const uint32_t wide[8] = { 0x11, 0x20, (uint32_t)from, (uint32_t)(from >> 32), length, 0, 0, 0 };

	efs.want = length;
	efs.got = 0;
	(void)efs_send(efs.wide ? wide : narrow, efs.wide ? 0x20 : 0x10);
}

/* the next piece, of this region or the next one that has any, or the end */
static void
efs_next(void)
{
	static const uint32_t reset[2] = { SAHARA_RESET, 0x08 };

	while (efs.region < efs.regions && efs.done == efs.length[efs.region]) {
		efs.region++;
		efs.done = 0;
	}
	if (efs.region < efs.regions && efs.bytes < EFS_MOST) {
		uint64_t left = efs.length[efs.region] - efs.done;

		efs.state = EFS_REGION;
		efs_ask(efs.from[efs.region] + efs.done, left > EFS_PIECE ? EFS_PIECE : (uint32_t)left);
		return;
	}
	efs.state = EFS_IDLE;
	say("mdm: 6: the modem's file systems, time %u: %u regions, %llu bytes read and thrown away\n", efs.sessions, efs.regions, efs.bytes);
	(void)efs_send(reset, 8);
}

static void
efs_input(const uint8_t *p, uint32_t length)
{
	uint32_t command;

	if (efs.state != EFS_IDLE) {
		uint32_t n = length < efs.want - efs.got ? length : efs.want - efs.got;

		if (efs.state == EFS_TABLE) {
			memcpy(efs.table + efs.got, p, n);      /* (want is the table's room at most) */
		} else {
			efs.bytes += n;
			efs.done += n;
		}
		efs.got += n;
		if (efs.got < efs.want) {
			return;
		}
		if (efs.state == EFS_TABLE) {
			uint32_t entry = efs.wide ? 64 : 52;

			efs.regions = efs.want / entry > EFS_REGIONS ? EFS_REGIONS : efs.want / entry;
			for (unsigned i = 0; i < efs.regions; i++) {
				const uint8_t *e = efs.table + i * entry;

				efs.from[i] = efs.wide ? sahara_le64(e + 8) : sahara_le32(e + 4);
				efs.length[i] = efs.wide ? sahara_le64(e + 16) : sahara_le32(e + 8);
			}
			efs.region = 0;
			efs.done = 0;
		}
		efs_next();
		return;
	}
	if (length < 8) {
		return;
	}
	command = sahara_le32(p);
	if (command == SAHARA_HELLO) {
		const uint32_t answer[12] = { SAHARA_HELLO_RESP, SAHARA_HELLO_LENGTH, SAHARA_VERSION, 1, 0, length >= 24 ? sahara_le32(p + 20) : 0 };

		(void)efs_send(answer, SAHARA_HELLO_LENGTH);
	} else if ((command == SAHARA_MEM_DEBUG && length >= 16) || (command == SAHARA_MEM_DEBUG64 && length >= 24)) {
		uint64_t from, size;

		efs.wide = command == SAHARA_MEM_DEBUG64;
		from = efs.wide ? sahara_le64(p + 8) : sahara_le32(p + 8);
		size = efs.wide ? sahara_le64(p + 16) : sahara_le32(p + 12);
		if (size == 0) {
			return;
		}
		efs.sessions++;
		efs.bytes = 0;
		efs.state = EFS_TABLE;
		efs_ask(from, size > sizeof(efs.table) ? (uint32_t)sizeof(efs.table) : (uint32_t)size);
	}
}

/* ---- step 7: the modem's mode, and the receiver ------------------------------------------------------------------------- */

/*
 * The device management service (QMI 2), by hand: a byte of flags (0 a request, 2 an answer), a transaction, a message's
 * number and the length of the rest, then TLVs. The modem comes up offline (3), its radio dark, and with it the receiver:
 * low power (1) is Android's airplane mode, the receiver on and the cellular radio off. Refused ("not ready", 52) until the
 * modem has read its configurations, so asked for again every twenty seconds until it is there. 0, online, is never asked for.
 */
#define DMS_SERVICE             2u
#define DMS_GET_OPERATING_MODE  0x002du
#define DMS_SET_OPERATING_MODE  0x002eu
#define DMS_LOW_POWER           1u
#define DMS_ANSWER_MS           2000u
#define DMS_AGAIN_MS            20000u
#define RECEIVER_ON_S           900u            /* the receiver's first time, asked for by nobody: a cold start without help took 12 minutes */

static struct {
	struct hakios_qrtr_port *port;
	uint32_t node, number;
	uint16_t transaction, waiting;          /* the message whose answer is waited for; 0: none */
	uint64_t sent_at, again_at;             /* since_reset_ms() */
	uint32_t mode;                          /* UINT32_MAX: not said */
	unsigned tries;
	bool there, settled;                    /* settled: asked, whatever came of it: the receiver can be spoken to */
} dms;

static bool gnss_open;

static void
dms_ask(uint16_t message)
{
	uint8_t q[11] = { 0, 0, 0, (uint8_t)message, (uint8_t)(message >> 8), 0, 0, 1, 1, 0, DMS_LOW_POWER };
	uint32_t length = message == DMS_SET_OPERATING_MODE ? 11 : 7;

	dms.transaction = dms.transaction == UINT16_MAX ? 1 : (uint16_t)(dms.transaction + 1);
	q[1] = (uint8_t)dms.transaction;
	q[2] = (uint8_t)(dms.transaction >> 8);
	q[5] = (uint8_t)(length - 7);
	dms.waiting = message;
	dms.sent_at = since_reset_ms();
	(void)qrtr_send(dms.port, dms.node, dms.number, q, length);
}

static void
dms_receive(__unused void *context, uint32_t node, uint32_t from, const void *data, size_t length)
{
	const uint8_t *d = data;
	uint32_t result = 1, error = 0;
	uint16_t message;

	if (length < 7 || node != dms.node || from != dms.number || d[0] != 2 || (d[1] | d[2] << 8) != dms.transaction) {
		return;
	}
	message = (uint16_t)(d[3] | d[4] << 8);
	if (message != dms.waiting) {
		return;
	}
	dms.waiting = 0;
	for (size_t at = 7; length - at >= 3;) {
		size_t size = (size_t)(d[at + 1] | d[at + 2] << 8);

		if (size > length - at - 3) {
			break;
		}
		if (d[at] == 2 && size >= 4) {
			result = (uint32_t)(d[at + 3] | d[at + 4] << 8);
			error = (uint32_t)(d[at + 5] | d[at + 6] << 8);
		} else if (d[at] == 1 && size >= 1 && message == DMS_GET_OPERATING_MODE) {
			dms.mode = d[at + 3];
		}
		at += 3 + size;
	}
	if (message == DMS_GET_OPERATING_MODE) {
		if (dms.tries < 3 || dms.tries % 15 == 0 || dms.mode == DMS_LOW_POWER) {
			say("mdm: 7: the modem's mode is %u (1 low power, 3 offline), %llu ms after the reset\n", dms.mode, since_reset_ms());
		}
		if (dms.mode != DMS_LOW_POWER) {
			dms.tries++;
			dms_ask(DMS_SET_OPERATING_MODE);
			return;
		}
	} else {
		if (result == 0 || dms.tries <= 3 || dms.tries % 15 == 0) {
			say("mdm: 7: low power asked for (time %u): %s (QMI error %u)\n", dms.tries, result == 0 ? "TAKEN" : "refused", error);
		}
		dms.mode = result == 0 ? DMS_LOW_POWER : dms.mode;
	}
	dms.settled = true;
}

/* A bounded inventory on its own QRTR port. Do not turn a successful SET, a
 * missing UIM service, or a card error into a statement about a SIM slot.
 * Only the modem thread touches this port, including on service withdrawal.
 * Wire layout: QMI DMS Get Revision and UIM Get Card Status, like the K40
 * 16.5 port's hakios.uim_status.h. No request for identity or card files. */
#define PROBE_UIM               11u
#define PROBE_CARD_STATUS       0x002fu
#define PROBE_REVISION          0x0023u

static struct {
	struct hakios_qrtr_port *port;
	uint32_t node, number;
	uint64_t began, sent;
	uint16_t request, sequence;
	unsigned revision, slots;
	bool enabled, done, match, publish, qmux, serial;
} inventory;

static void
inventory_fail(const char *why)
{
	inventory.done = true;
	say("mdm-probe: stopped (%s), card state unknown\n", why);
}

static void
inventory_server(__unused void *context, bool arrived, uint32_t service, __unused uint32_t version, uint32_t instance,
    uint32_t node, uint32_t number)
{
	if (inventory.done || service != PROBE_UIM || instance != 0 || !number) {
		return;
	}
	if (arrived && !inventory.number) {
		inventory.node = node;
		inventory.number = number;
	} else if (!arrived && node == inventory.node && number == inventory.number) {
		inventory_fail("UIM withdrawn");
	}
}

/* A result TLV and one requested field, each exactly once, with no short
 * tail. Ignore unrelated TLVs, including any bytes after a version. */
static const uint8_t *
inventory_field(const uint8_t *p, size_t n, uint8_t tag, size_t *length)
{
	const uint8_t *found = NULL;
	bool ok = false;

	while (n) {
		if (n < 3) {
			return NULL;
		}
		size_t size = p[1] | (size_t)p[2] << 8;
		if (size > n - 3) {
			return NULL;
		}
		if (*p == 2) {
			if (ok || size != 4 || p[3] || p[4] || p[5] || p[6]) {
				return NULL;
			}
			ok = true;
		} else if (*p == tag) {
			if (found || !size) {
				return NULL;
			}
			found = p + 3;
			*length = size;
		}
		p += 3 + size;
		n -= 3 + size;
	}
	return ok ? found : NULL;
}

static bool
inventory_cards(const uint8_t *field, size_t n, unsigned *present)
{
	size_t at = 9;

	if (n < at || !field[8] || field[8] > 2) {
		return false;
	}
	unsigned count = 0;
	for (unsigned i = 0; i < field[8]; i++) {
		if (n - at < 6 || field[at] > 1) {
			return false;
		}
		unsigned apps = field[at + 5];
		if (!field[at] && apps) {
			return false;
		}
		count += field[at];
		at += 6;
		for (unsigned j = 0; j < apps; j++) {
			if (n - at < 14 || field[at + 6] > n - at - 14) {
				return false;
			}
			at += 14 + field[at + 6];
		}
	}
	*present = count;
	return at == n;
}

static bool
inventory_revision(const uint8_t *field, size_t size)
{
	if (!size || size > 255) {
		return false;
	}
	for (size_t i = 0; i < size; i++) {
		if (field[i] < 0x20 || field[i] > 0x7e) {
			return false;
		}
	}
	return true;
}

static void
inventory_receive(__unused void *context, uint32_t node, uint32_t from, const void *data, size_t length)
{
	const uint8_t *p = data;
	bool card = inventory.request == PROBE_CARD_STATUS;
	size_t size = 0;

	if (inventory.done || !inventory.request || length < 7 || *p != 2 ||
	    node != (card ? inventory.node : dms.node) || from != (card ? inventory.number : dms.number) ||
	    (p[1] | p[2] << 8) != inventory.sequence || (p[3] | p[4] << 8) != inventory.request) {
		return;
	}
	const uint8_t *field = NULL;
	if (length - 7 == (size_t)(p[5] | p[6] << 8)) {
		field = inventory_field(p + 7, length - 7, card ? 0x10 : 1, &size);
	}
	if (!field) {
		inventory_fail(card ? "card reply" : "management reply");
		return;
	}
	if (inventory.request == DMS_GET_OPERATING_MODE) {
		if (size != 1 || *field != DMS_LOW_POWER) {
			say("mdm-probe: mode_bytes=%u mode=%u serial=%u\n", (unsigned)size,
			    size == 1 ? (unsigned)*field : UINT32_MAX, (unsigned)inventory.serial);
			inventory_fail("low power not confirmed");
			return;
		}
		say("mdm-probe: low power read back (1)\n");
	} else if (inventory.request == PROBE_REVISION) {
		if (!inventory_revision(field, size)) {
			inventory_fail("revision size or encoding");
			return;
		}
		inventory.revision = (unsigned)size;
		say("mdm-probe: revision present (%u bytes)\n", inventory.revision);
	} else {
		unsigned present;
		if (!inventory_cards(field, size, &present)) {
			inventory_fail("invalid card status");
			return;
		}
		inventory.done = true;
		inventory.slots = field[8];
		inventory.publish = inventory.match && !present;
		if (inventory.match && present) {
			say("mdm-match: skipped, empty slots required\n");
		}
		say("mdm-probe: slots=%u present=%u low_power=1 done\n", field[8], present);
	}
	inventory.request = 0;
}

static void
inventory_tick(uint64_t now)
{
	if (inventory.done) {
		if (inventory.port) {
			qrtr_close(inventory.port);
			inventory.port = NULL;
		}
		return;
	}
	if (now - inventory.began >= DMS_AGAIN_MS) {
		inventory_fail("service or low power timeout");
		return;
	}
	if (!dms.there || !dms.settled || dms.mode != DMS_LOW_POWER || dms.waiting) {
		if (inventory.sequence) {
			inventory_fail("management service changed");
		}
		return;
	}
	if (inventory.request) {
		if (now - inventory.sent >= DMS_ANSWER_MS) {
			inventory_fail("response timeout");
		}
		return;
	}
	bool card = inventory.sequence == 2;
	if (card && !inventory.number) {
		return;
	}
	inventory.request = card ? PROBE_CARD_STATUS : inventory.sequence == 1 ? PROBE_REVISION : DMS_GET_OPERATING_MODE;
	inventory.sequence++;
	inventory.sent = now;
	const uint8_t q[7] = { 0, (uint8_t)inventory.sequence, 0, (uint8_t)inventory.request, 0, 0, 0 };
	if (qrtr_send(inventory.port, card ? inventory.node : dms.node, card ? inventory.number : dms.number, q, sizeof(q))) {
		inventory_fail("send failed");
	}
}

#include "sdx55_qmux.h"

static void
dms_server(__unused void *context, bool arrived, __unused uint32_t service, __unused uint32_t version, __unused uint32_t instance, uint32_t node,
    uint32_t number)
{
	if (arrived && !dms.there) {
		dms.node = node;
		dms.number = number;
		dms.there = true;
	} else if (!arrived && dms.there && node == dms.node && number == dms.number) {
		if (inventory.enabled && !inventory.done) {
			inventory_fail("management service withdrawn");
		}
		dms.there = false;
		dms.waiting = 0;
	}
}

/* What is due of step 7. From our thread, every look; `now': since_reset_ms(). */
static void
receiver_tick(uint64_t now)
{
	static uint64_t gnss_at;

	/* A GET reply can start the SET in this poll's receive callback.
	 * Its timestamp can therefore be newer than this poll's "now". */
	if (dms.there && dms.waiting != 0 && now >= dms.sent_at && now - dms.sent_at >= DMS_ANSWER_MS) {
		say("mdm: 7: the modem's management service does not answer %#x\n", dms.waiting);
		dms.waiting = 0;
		dms.settled = true;
	}
	if (dms.there && dms.waiting == 0 && dms.mode != DMS_LOW_POWER && now >= dms.again_at) {
		dms.again_at = now + DMS_AGAIN_MS;
		dms_ask(DMS_GET_OPERATING_MODE);
	}
	/* A SET acknowledgement alone does not confirm low power. The serial
	 * trial keeps the LOC lookup, but leaves its poke pending until a
	 * validated inventory (including the independent GET) is available. */
	if (gnss_open && dms.settled && (!inventory.serial || inventory.slots) &&
	    (hakios_gnss_poked() || now >= gnss_at)) {
		gnss_at = now + 2000;
		hakios_gnss_advance();
	}
}

static void
gnss_line(const char *line)
{
	say("%s", line);
}

static void
receiver_begin(void)
{
	int error;

	dms.mode = UINT32_MAX;
	dms.port = qrtr_open(dms_receive, dms_server, NULL);
	if (dms.port == NULL || qrtr_lookup(dms.port, DMS_SERVICE, 0, 0) != 0) {
		say("mdm: 7: no port for the modem's management service\n");
		return;
	}
	if (inventory.enabled) {
		if (inventory.serial) {
			say("mdm-probe: LOC waits for verified inventory\n");
		}
		inventory.began = since_reset_ms();
		inventory.port = qrtr_open(inventory_receive, inventory_server, NULL);
		if (!inventory.port || qrtr_lookup(inventory.port, PROBE_UIM, 0, 0)) {
			inventory_fail("no inventory port");
		} else {
			say("mdm-probe: waiting for low power, read only\n");
		}
	}
	error = hakios_gnss_open(&qrtr_ops, gnss_line, true);
	gnss_open = error == 0;
	say("mdm: 7: the location service is looked for (%d)\n", error);
	if (gnss_open) {
		hakios_gnss_keep_on(RECEIVER_ON_S);
	}
}

/* ---- the modem served ---------------------------------------------------------------------------------------------------- */

#define IPCR_ELEMENTS           32u
#define HELLO_MS                5000u
#define BUSY_MS                 60000u          /* looked at every millisecond for the first minute, */
#define QUIET_MS                20u             /* ... then only while something has come within so long, */
#define QUIET_REST_MS           10u             /* ... and else at this pace: 100 looks a second */

static unsigned
services_there(void)
{
	unsigned n = 0;

	for (unsigned i = 0; i < SERVERS_MOST; i++) {
		n += router_servers[i].there;
	}
	return n;
}

static void
serve_say(uint64_t up_ms)
{
	say("mdm: 6: up %llu s: %u services, %u datagrams in and %u out, %u dropped; files: %u read (%u not here), %u written; MHI %u events\n", up_ms / 1000,
	    services_there(), router_in, router_out, from_router.dropped + from_files.dropped, tftp_reads, tftp_missing, tftp_writes, mhi.events);
}

static bool
serve_begin(void)
{
	int error, files;

	if (!packets_begin(&from_router) || !packets_begin(&from_files)) {
		say("mdm: 6: no memory\n");
		return false;
	}
	error = modem_mhi_open(&mhi, IPCR_OUT, MODEM_TO_DEVICE, IPCR_RING, IPCR_ELEMENTS, SLOT, NULL);
	if (error == 0) {
		error = modem_mhi_open(&mhi, IPCR_IN, MODEM_FROM_DEVICE, IPCR_RING, IPCR_ELEMENTS, SLOT, router_received);
	}
	if (error == 0) {
		router_up = true;
		error = router_hello();
	}
	if (error == 0) {
		error = router_announce();
	}
	if (error != 0) {
		say("mdm: 6: THE ROUTER'S CHANNELS DID NOT OPEN, or hello could not be said (%d)\n", error);
		return false;
	}
	/* (without these the modem lasts a minute and a half: said, and gone on) */
	files = modem_mhi_open(&mhi, EFS_OUT, MODEM_TO_DEVICE, EFS_RING, EFS_ELEMENTS, SLOT, NULL);
	if (files == 0) {
		files = modem_mhi_open(&mhi, EFS_IN, MODEM_FROM_DEVICE, EFS_RING, EFS_ELEMENTS, SLOT, files_received);
	}
	efs.open = files == 0;
	say("mdm: 6: the router's channels are open and hello is said; the file system's %s (%d)\n", efs.open ? "are open too" : "DID NOT OPEN", files);
	return true;
}

/* Until the run ends, or the link does. */
static int
serve(void)
{
	uint64_t began = since_reset_ms(), hello_at = began + HELLO_MS, said_at = began + 10000, heard_at = began, now;
	int error = 0;

	while (!ending) {
		struct mdm_packet *packet;

		now = since_reset_ms();
		lck_mtx_lock(&mdm_mhi_lock);
		error = modem_mhi_poll(&mhi);
		lck_mtx_unlock(&mdm_mhi_lock);
		if (error != 0) {
			break;
		}
		lck_mtx_lock(&router_calling);
		while (!ending && (packet = packets_take(&from_router)) != NULL) {
			heard_at = now;
			router_input(packet->data, packet->length);
			packets_free(packet);
		}
		while (!ending && (packet = packets_take(&from_files)) != NULL) {
			heard_at = now;
			efs_input(packet->data, packet->length);
			packets_free(packet);
		}
		router_fresh();
		if (last_step >= 7) {
			receiver_tick(now);
			if (inventory.enabled) {
				inventory_tick(now);
				if (inventory.qmux) {
					qm_tick(now);
				}
			}
		}
		lck_mtx_unlock(&router_calling);
		/* Never call IOKit while holding the router lock. A single successful
		 * inventory may publish the diagnostic once, even if publication fails. */
		if (inventory.publish && !ending) {
			inventory.publish = false;
			int n = inventory.qmux ?
			    board_baseband_snapshot(qm_trial.mode, qm_trial.revision_bytes, qm_trial.slots, qm_trial.present) :
			    board_baseband_probe();
			say("mdm-match: %s nodes=%d transport=off\n", n ? "published" : "failed", n);
		}
		if (now >= hello_at) {
			(void)router_hello();
			hello_at = now + HELLO_MS;
		}
		if (now >= said_at) {
			serve_say(now - began);
			/* (at 10, 20, 40, 60 s ... a minute apart from the first, ten from the first quarter of an hour) */
			said_at = now + (now - began < 15000 ? 10000 : now - began < 60000 ? 20000 : now - began < 900000 ? 60000 : 600000);
		}
		sleep_ms(now - began < BUSY_MS || now - heard_at < QUIET_MS ? 1 : QUIET_REST_MS);
	}
	return error;
}

static void
serve_end(int error)
{
	uint64_t up = since_reset_ms();

	if (error != 0) {
		say("mdm: 6: THE MODEM'S LINK IS GONE %llu ms after the reset (%d); the modem's status %u, its failure %u\n", up, error,
		    pin_high(WIRED.status_in), pin_high(WIRED.error_in));
	}
	serve_say(up);
	if (qm_trial.running) {
		qm_end();
	}
	if (gnss_open) {
		hakios_gnss_close();
		gnss_open = false;
	}
	if (inventory.port) {
		qrtr_close(inventory.port);
		inventory.port = NULL;
	}
	if (dms.port != NULL) {
		qrtr_close(dms.port);
		dms.port = NULL;
	}
	if (error == 0) {
		rest_us(20000);                         /* (what was said last, the receiver's stop, has gone) */
	}
	router_up = false;
	lck_mtx_lock(&router_calling);
	router_server_gone(NULL, true, ROUTER_ALL);
	lck_mtx_unlock(&router_calling);
	router_peer = 0;
	tftp_end();
}

/* ---- the way out ----------------------------------------------------------------------------------------------------------- */

/* The modem stopped, wherever the steps got to, and what it was given taken back. On the way to the loader nothing here takes a
 * lock or sleeps, and the clocks and the bus's vote are left: the port's next owner finds a port that answers. */
static void
modem_stop(void)
{
	if (!touched) {
		return;
	}
	port_quiet(leaving);
	space_off();
	if (!leaving) {
		bus_vote(false);
		port_dark();
	}
	touched = false;
	say("mdm: the modem is in reset, its stream of the SMMU as it was found%s\n", leaving ? "" : ", the port's clocks and domain too");
}

static void
mdm_thread(__unused void *parameter, __unused wait_result_t result)
{
	static bool (*const steps[])(void) = { step_look, step_reset, step_link, step_boot, step_programs, serve_begin };
	uint32_t done = 0;
	int error = 0;

	mdm_thread_is = current_thread();
	for (uint32_t n = 1; n <= last_step && n <= 6 && !ending; n++) {
		if (n == 2 && last_step >= 4 && !files_good) {
			say("mdm: the modem is not reset: what it would be started with is not there\n");
			break;
		}
		if (!steps[n - 1]()) {
			say("mdm: step %u: STOPPED (see above)\n", n);
			break;
		}
		say("mdm: step %u: done\n", n);
		done = n;
	}
	if (done == 6) {
		if (last_step >= 7) {
			receiver_begin();
		}
		error = serve();
	}
	if (router_up) {
		serve_end(error);
	}
	modem_stop();
	packets_end(&from_router);                        /* (nothing comes on the channels any more) */
	packets_end(&from_files);
	say("mdm: over after step %u of %u\n", done == 6 && last_step >= 7 ? 7 : done, last_step);
	runs = false;
	thread_terminate(current_thread());
}

/* When a run ends in order: the receiver stopped, the modem off. Ten seconds at the most; hakios_sdx55_quiesce() is after it. */
void
hakios_sdx55_stop(void)
{
	if (!runs) {
		return;
	}
	ending = true;
	for (unsigned ms = 0; runs && ms < 10000; ms += 10) {
		sleep_ms(10);
	}
	if (runs) {
		say("mdm: THE MODEM'S THREAD DOES NOT END: it is stopped on the way out\n");
	}
}

/* On the way back to the loader, a panic's too: the other processors are stopped, interrupts are off. */
void
hakios_sdx55_quiesce(void)
{
	if (!touched) {
		return;
	}
	leaving = true;
	ending = true;
	modem_stop();
}

/* Called while the system starts: nothing is read or written unless the boot argument asks. */
void
hakios_sdx55_init(void)
{
	const struct hakios_board *b = hakios_board();
	thread_t thread;

	/* mdm=N: the external modem (an SDX55) up to step N of 7: 1 looks, 2 resets it, 3 its link, 4 its first program, 5 all of
	 * them, 6 its services, 7 the GNSS receiver; 0: not touched */
	if (!PE_parse_boot_argn("mdm", &last_step, sizeof(last_step)) || last_step == 0) {
		last_step = 0;
		return;
	}
	if (!hakios_board_has(HAKIOS_HAS_MODEM_SDX55)) {
		say("mdm: mdm=N is for a phone whose board.dts lists \"modem-sdx55\", and this is not one\n");
		return;
	}
	/* mdm_probe=1 with mdm=7: confirm low power, ask only for revision length and SIM slot counts, once. */
	uint32_t probe = 0;
	inventory.enabled = last_step == 7 && PE_parse_boot_argn("mdm_probe", &probe, sizeof(probe)) && probe == 1;
	/* mdm_probe_serial=1 during the inventory: defer the first location request until a successful inventory. */
	uint32_t serial = 0;
	inventory.serial = inventory.enabled && PE_parse_boot_argn("mdm_probe_serial", &serial, sizeof(serial)) && serial == 1;
	/* mdm_match=1: trace a bounded set of IOKit opens and method shapes after a verified empty inventory. No transport.
	 * dt_baseband=1: require the loader's SDX55 node for the match trial.
	 * cc_probe=1: select the launchd overlay on an md0 root with temporary data and permit the separate match trial. */
	uint32_t match = 0, dt = 0, cc = 0;
	inventory.match = inventory.enabled && PE_parse_boot_argn("mdm_match", &match, sizeof(match)) && match == 1 &&
	    PE_parse_boot_argn("dt_baseband", &dt, sizeof(dt)) && dt == 1 &&
	    PE_parse_boot_argn("cc_probe", &cc, sizeof(cc)) && cc == 1;
	/* mdm_qmux=1: after the confirmed no-card inventory, exercise the two local QMUX channels, DMS/UIM reads only. */
	uint32_t qm_mode = 0;
	inventory.qmux = inventory.match && PE_parse_boot_argn("mdm_qmux", &qm_mode, sizeof(qm_mode)) && qm_mode == 1;
	last_step = last_step > STEPS ? STEPS : last_step;
	tlmm = ml_io_map(b->pins.tlmm, TLMM_SIZE);
	if (tlmm == 0 || !port_map()) {
		say("mdm: the port's registers cannot be mapped\n");
		return;
	}
	say("mdm: the modem (an SDX55 on PCIe), up to step %u of %u, beside the system's start\n", last_step, STEPS);
	runs = true;
	if (kernel_thread_start(mdm_thread, NULL, &thread) != KERN_SUCCESS) {
		runs = false;
		say("mdm: no thread: nothing is done\n");
		return;
	}
	thread_set_thread_name(thread, "hakios-sdx55");
	thread_deallocate(thread);
}