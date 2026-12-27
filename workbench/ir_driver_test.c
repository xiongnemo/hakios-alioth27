/*
 * The infrared LED's driver itself (drivers/board/ir.c), run as a host program against a model of what it touches: the clock
 * controller's votes, branches and presets, the four pins, the serial engine with its DMA, and the SMMU the engine reads memory
 * through. The model checks as it goes: a look writes nothing but the votes; the wrapper's votes are never taken back; the
 * engine is touched only with its clocks on and only in its first page; the pins are the engine's only around a transfer, and
 * at rest again before its status is read; what the engine reads is the waveform and nothing else can be reached by it.
 *
 *   ir_driver_test SCENARIO      one scenario a process: the driver keeps its state in statics
 */
#include <pthread.h>
#include <unistd.h>

#include "fakekernel.h"

extern char log_text[];

uint32_t hakios_test_rd(vm_offset_t address);
void hakios_test_wr(vm_offset_t address, uint32_t value);

#define KERNEL 1
#define HAKIOS_MMIO_TEST 1
#include "board/board.c"
#include "board/ir.c"

LCK_MTX_DECLARE(hakios_smmu_lock, NULL);

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
	fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)
#define WAIT_FOR(cond, ms) do { for (int waited = 0; !(cond) && waited < (ms); waited += 2) usleep(2000); } while (0)

/* ---- the model ------------------------------------------------------------------------------------------------ */

#define FOUND_VOTE      0x4104340u              /* what the K40 has: bits 6, 8, 9, 14, 20, 26 */
#define FOUND_PIN       0x1u                    /* a GPIO, an input pulled down */

enum { ENDS, NEVER_ENDS, BUS_ERROR, NEVER_STOPS };
enum { SLOT_FREE, NO_MATCH_REGISTER, NO_CONTEXT, SOMEBODY_PASSES_IT, SOMEBODY_TRANSLATES_IT, SMMU_OFF };

static struct {
	/* what is wrong with this phone */
	bool not_mapped, bus_clock_off, engine_clock_off, uart, no_dma, busy, no_rate, old_wrapper, no_presets, deaf_context;
	int transfer, smmu;
	/* its registers */
	uint32_t gcc[0x60000 / 4], pin[4], se[0x1000 / 4], smmu0[0x400], smmu1[0x400], context[128][0x400];
	uint32_t found0[0x400], found1[0x400], found_context[128][0x400];
	uint32_t se_status, m_irq, dma_status;
	bool running, may_write;
	uint64_t started;
	uint32_t sent[IR_WAVE_WORDS], words;
	uint64_t address;
	unsigned transfers, engine_touches, writes;
} phone;

#define GCC(offset)     phone.gcc[(offset) / 4]
#define SE(offset)      phone.se[(offset) / 4]

static void
branches_follow(void)
{
	uint32_t vote = GCC(GCC_VOTE);

	GCC(WIRES.clocks[CBCR_M_AHB]) = (vote & VOTE(CBCR_M_AHB)) && !phone.bus_clock_off ? 0 : CBCR_OFF;
	GCC(WIRES.clocks[CBCR_CORE]) = vote & VOTE(CBCR_CORE) ? 0 : CBCR_OFF;
	GCC(WIRES.clocks[CBCR_CORE_2X]) = vote & VOTE(CBCR_CORE_2X) ? 0 : CBCR_OFF;
	GCC(WIRES.clocks[CBCR_S_AHB]) = CBCR_OFF | CBCR_HW_GATING;      /* (gated by the hardware: "off" whatever the vote) */
	GCC(WIRES.clocks[CBCR_ENGINE]) = (vote & VOTE_ENGINE) && !phone.engine_clock_off ? 0 : CBCR_OFF;
}

static void
preset(unsigned l, uint32_t source, uint32_t m, uint32_t n)
{
	GCC(RCG_PERF_CFG(l)) = source << 8 | 1 | (m != 0 ? 2u << 12 : 0);
	GCC(RCG_PERF_M(l)) = m;
	GCC(RCG_PERF_N(l)) = m != 0 ? ~(n - m) & 0xffff : 0;
}

static void
phone_found(void)
{
	GCC(GCC_VOTE) = FOUND_VOTE;
	branches_follow();
	GCC(RCG_DFSR) = !phone.no_presets;
	GCC(RCG_CFG) = 1;                       /* (without presets: the crystal) */
	preset(0, 6, 384, 15625), preset(1, 6, 768, 15625), preset(2, 0, 0, 0), preset(3, 6, 1536, 15625);
	preset(4, 6, 8, 75), preset(5, 6, 4, 25), preset(6, 6, 16, 75), preset(7, 6, 8, 25);    /* gcc-kona.c's table */
	if (phone.no_rate) {
		preset(2, 6, 1536, 15625), preset(5, 6, 1536, 15625), preset(7, 6, 1536, 15625);
	}
	for (unsigned i = 0; i < 4; i++) {
		phone.pin[i] = FOUND_PIN;
	}
	SE(GENI_FW_REVISION_RO) = phone.uart ? 0x201 : 0x101;
	SE(SE_DMA_IF_EN_RO) = !phone.no_dma;
	SE(SE_HW_PARAM_0) = 0x20102864;
	phone.se_status = phone.busy ? GENI_M_ACTIVE : 0;
	phone.smmu0[SMMU_SCR0 / 4] = 0x2e0406 | (phone.smmu == SMMU_OFF ? SCR0_CLIENTPD : 0);
	phone.smmu0[SMMU_IDR0 / 4] = 0x08000080;        /* 128 match registers */
	phone.smmu0[SMMU_IDR1 / 4] = 0x60000000 | 96;   /* 4 KB pages, 96 contexts */
	for (uint32_t n = 0; n < (phone.smmu == NO_MATCH_REGISTER ? 128u : 40u); n++) {
		phone.smmu0[SMMU_SMR(n) / 4] = 1u << 31 | (0x1000 + n);
		phone.smmu0[SMMU_S2CR(n) / 4] = n % 96;
		phone.context[n % 96][SMMU_CB_SCTLR / 4] = SMMU_SCTLR_ON;
	}
	phone.context[40][SMMU_CB_SCTLR / 4] = SMMU_SCTLR_ON;   /* somebody's, though no match register sends to it */
	phone.context[41][SMMU_CB_FSR / 4] = 2;                 /* a fault left behind */
	phone.context[42][SMMU_CB_TCR / 4] = 0x1234;            /* free: what it holds must come back */
	phone.smmu1[SMMU_CBAR(42) / 4] = 0xabc;
	for (unsigned c = 40; phone.smmu == NO_CONTEXT && c < 96; c++) {
		phone.context[c][SMMU_CB_SCTLR / 4] = SMMU_SCTLR_ON;
	}
	if (phone.smmu == SOMEBODY_PASSES_IT) {
		phone.smmu0[SMMU_SMR(5) / 4] = 1u << 31 | WIRES.stream;
		phone.smmu0[SMMU_S2CR(5) / 4] = 1u << 16;
	} else if (phone.smmu == SOMEBODY_TRANSLATES_IT) {
		phone.smmu0[SMMU_SMR(7) / 4] = 1u << 31 | 0xfu << 16 | (WIRES.stream & ~0xfu);   /* (a mask that covers it) */
	}
	memcpy(phone.found0, phone.smmu0, sizeof(phone.found0));
	memcpy(phone.found1, phone.smmu1, sizeof(phone.found1));
	memcpy(phone.found_context, phone.context, sizeof(phone.found_context));
}

static uint64_t *
table(uint64_t entry)
{
	return (uint64_t *)(uintptr_t)(entry & 0x0000fffffffff000ull);
}

static unsigned
entries(const uint64_t *t)
{
	unsigned n = 0;

	for (unsigned i = 0; i < 512; i++) {
		n += t[i] & 1;
	}
	return n;
}

/* where the engine's address leads, as the SMMU would take it; NULL: a fault */
static const uint32_t *
engine_reads(uint64_t address)
{
	const uint32_t *context;
	uint64_t *l1, *l2, *l3;
	uint32_t n, s2cr, c;

	if (phone.smmu0[SMMU_SCR0 / 4] & SCR0_CLIENTPD) {
		return (const uint32_t *)(uintptr_t)address;
	}
	for (n = 0; n < 128; n++) {
		uint32_t smr = phone.smmu0[SMMU_SMR(n) / 4];

		if (smr >> 31 && (((smr & 0x7fff) ^ WIRES.stream) & ~(smr >> 16 & 0x7fff)) == 0) {
			break;
		}
	}
	CHECK(n < 128, "nobody matches the stream");
	s2cr = phone.smmu0[SMMU_S2CR(n % 128) / 4];
	if ((s2cr >> 16 & 3) == 1) {
		return (const uint32_t *)(uintptr_t)address;
	}
	c = s2cr & 0x7f;
	context = phone.context[c];
	CHECK((s2cr >> 16 & 3) == 0 && (context[SMMU_CB_SCTLR / 4] & 1) && (phone.smmu1[SMMU_CBAR(c) / 4] >> 16 & 3) == 1 &&
	    context[SMMU_CB_TCR / 4] == SMMU_TCR_39_BITS && context[SMMU_CB_MAIR0 / 4] == SMMU_MAIR0 &&
	    context[SMMU_CB_TTBR0 / 4 + 1] >> 16 == c, "context %u is set up", c);
	l1 = table(context[SMMU_CB_TTBR0 / 4] | (uint64_t)context[SMMU_CB_TTBR0 / 4 + 1] << 32);
	l2 = table(l1[address >> 30 & 0x1ff]);
	CHECK(entries(l1) == 1 && l2 != NULL, "one entry in the first table");
	l3 = table(l2[address >> 21 & 0x1ff]);
	CHECK(entries(l2) == 1 && l3 != NULL && entries(l3) == IR_WAVE_PAGES, "and in the second; the waveform's pages in the third");
	for (unsigned i = 0; i < 512; i++) {
		CHECK(!(l3[i] & 1) || ((l3[i] & 0xfff) == IR_PTE_READ_ONLY && table(l3[i]) == (uint64_t *)((uintptr_t)wave + 4096ul * i)),
		    "page %u: read-only, and the waveform's", i);
	}
	return (const uint32_t *)((uintptr_t)table(l3[address >> 12 & 0x1ff]) + (address & 0xfff));
}

static void
transfer_starts(uint32_t bytes)
{
	const uint32_t *from;

	for (unsigned i = 0; i < 4; i++) {
		CHECK((phone.pin[i] & 0x3ff) == 0x84, "pin %u is the engine's: %#x", i, phone.pin[i]);
	}
	CHECK(SE(SPI_TX_TRANS_LEN) * 4 == bytes && SE(GENI_M_CMD0) == SPI_TX_ONLY && SE(SE_DMA_TX_ATTR) == 1 && (SE(GENI_DMA_MODE_EN) & 1) &&
	    SE(SPI_WORD_LEN) == 28 && SE(GENI_TX_PACKING_CFG0) == 0xbfbfe && SE(GENI_TX_PACKING_CFG1) == 0x3fdfe && SE(GENI_BYTE_GRAN) == 2 &&
	    !(SE(SPI_TRANS_CFG) & 3) && !SE(SPI_CPHA) && !SE(SPI_CPOL) && !SE(SPI_LOOPBACK) && !SE(SPI_DEMUX_SEL) && !SE(SE_GSI_EVENT_EN),
	    "words of 32 bits by DMA");
	CHECK(SE(GENI_CLK_SEL) == (phone.no_presets ? 0 : 2) && SE(GENI_SER_M_CLK_CFG) == ((phone.old_wrapper ? 5u : 10u) << 4 | 1),
	    "1.92 MHz: preset %u, %#x", SE(GENI_CLK_SEL), SE(GENI_SER_M_CLK_CFG));
	phone.address = SE(SE_DMA_TX_PTR_L) | (uint64_t)SE(SE_DMA_TX_PTR_H) << 32;
	from = engine_reads(phone.address);
	CHECK(from == wave, "the engine's address is the waveform's");
	CHECK(bytes <= IR_WAVE_BYTES, "%u bytes", bytes);
	if (from == wave && bytes <= IR_WAVE_BYTES) {
		memcpy(phone.sent, from, bytes);
	}
	phone.words = bytes / 4;
	phone.started = now_us();
	phone.running = true;
	phone.se_status |= GENI_M_ACTIVE;
	phone.transfers++;
}

static void
time_passes(void)
{
	if (phone.running && phone.transfer != NEVER_ENDS && phone.transfer != NEVER_STOPS &&
	    now_us() >= phone.started + (uint64_t)phone.words * 50 / 3) {
		phone.running = false;
		phone.se_status &= ~GENI_M_ACTIVE;
		phone.dma_status |= DMA_TX_DONE | (phone.transfer == BUS_ERROR ? DMA_TX_BUS_ERROR : 0);
		phone.m_irq |= M_IRQ_DONE;
	}
}

static void
engine_clocks(vm_offset_t offset)
{
	uint32_t vote = GCC(GCC_VOTE);

	phone.engine_touches++;
	CHECK((vote & VOTE_WRAPPER) == VOTE_WRAPPER && (vote & VOTE_ENGINE) && !(GCC(WIRES.clocks[CBCR_ENGINE]) & CBCR_OFF),
	    "the engine's %#lx with its clocks off", (unsigned long)offset);
}

#define AT(start, size) (address >= (start) && address < (start) + (size))
#define SMMU            (hakios_board()->smmu.apps)

static int
pin_at(vm_offset_t address)
{
	for (int i = 0; i < 4; i++) {
		if (address == PIN_CFG(i)) {
			return i;
		}
	}
	return -1;
}

static bool
locked(void)
{
	if (leaving) {
		return true;
	}
	if (pthread_mutex_trylock(&hakios_smmu_lock.mutex) == 0) {
		pthread_mutex_unlock(&hakios_smmu_lock.mutex);
		return false;
	}
	return true;
}

uint32_t
hakios_test_rd(vm_offset_t address)
{
	time_passes();
	if (AT(hakios_board()->clocks.gcc, GCC_SIZE)) {
		return GCC(address - hakios_board()->clocks.gcc);
	}
	if (AT(WIRES.serial_engine, SE_SIZE)) {
		uint32_t offset = (uint32_t)(address - WIRES.serial_engine);

		engine_clocks(offset);
		if (offset == SE_DMA_TX_IRQ_STAT || offset == GENI_M_IRQ_STATUS) {
			CHECK((phone.pin[1] & 0x3ff) != 0x84, "its status read while the LED may be lit");
		}
		return offset == GENI_STATUS ? phone.se_status : offset == GENI_M_IRQ_STATUS ? phone.m_irq :
		       offset == SE_DMA_TX_IRQ_STAT ? phone.dma_status : SE(offset);
	}
	if (AT(WIRES.wrapper, 0x1000)) {
		CHECK((GCC(GCC_VOTE) & VOTE_WRAPPER) == VOTE_WRAPPER, "the wrapper with its clocks off");
		return phone.old_wrapper ? 0x10000000 : 0x20000000;
	}
	if (AT(SMMU, 0x1000)) {
		CHECK(address < SMMU + 0x800 || locked(), "the match registers without the lock");
		return phone.smmu0[(address - SMMU) / 4];
	}
	if (AT(SMMU + 0x1000, 0x1000)) {
		return phone.smmu1[(address - SMMU - 0x1000) / 4];
	}
	if (AT(SMMU + 0x80000, 0x80000)) {
		return phone.context[(address - SMMU - 0x80000) / 0x1000][address % 0x1000 / 4];
	}
	for (unsigned i = 0; i < 4; i++) {
		if (address == PIN_CFG(i) || address == PIN_IO(i)) {
			return address == PIN_CFG(i) ? phone.pin[i] : 0;
		}
	}
	CHECK(false, "a read of %#lx", (unsigned long)address);
	return 0;
}

void
hakios_test_wr(vm_offset_t address, uint32_t value)
{
	int pin = pin_at(address);

	time_passes();
	if (address == hakios_board()->clocks.gcc + GCC_VOTE) {
		CHECK((GCC(GCC_VOTE) & VOTE_WRAPPER & ~value) == 0, "a vote of the wrapper's taken back: %#x", value);
		CHECK(((GCC(GCC_VOTE) ^ value) & ~(VOTE_WRAPPER | VOTE_ENGINE)) == 0, "somebody else's vote changed: %#x", value);
		GCC(GCC_VOTE) = value;
		branches_follow();
		return;
	}
	phone.writes++;
	CHECK(phone.may_write, "a look wrote %#lx", (unsigned long)address);
	if (pin >= 0) {
		phone.pin[pin] = value;
	} else if (AT(WIRES.serial_engine, SE_SIZE)) {
		uint32_t offset = (uint32_t)(address - WIRES.serial_engine);

		engine_clocks(offset);
		if (offset == GENI_M_IRQ_CLEAR) {
			phone.m_irq &= ~value;
		} else if (offset == SE_DMA_TX_IRQ_CLR) {
			phone.dma_status &= ~value;
		} else if (offset == GENI_M_CMD_CTRL) {
			if (phone.transfer != NEVER_STOPS) {
				phone.running = false;
				phone.se_status &= ~GENI_M_ACTIVE;
				phone.m_irq |= value & M_CMD_CTRL_CANCEL ? M_IRQ_CANCEL : M_IRQ_ABORT;
			}
		} else if (offset == SE_DMA_TX_FSM_RST) {
			phone.dma_status |= phone.transfer != NEVER_STOPS ? DMA_TX_RESET_DONE : 0;
		} else {
			SE(offset) = value;
			if (offset == SE_DMA_TX_LEN) {
				transfer_starts(value);
			}
		}
	} else if (AT(SMMU, 0x1000)) {
		CHECK(locked(), "the match registers without the lock");
		phone.smmu0[(address - SMMU) / 4] = value;
	} else if (AT(SMMU + 0x1000, 0x1000)) {
		phone.smmu1[(address - SMMU - 0x1000) / 4] = value;
	} else if (AT(SMMU + 0x80000, 0x80000)) {
		uint32_t *context = phone.context[(address - SMMU - 0x80000) / 0x1000], offset = (uint32_t)(address % 0x1000);

		if (offset == SMMU_CB_FSR) {
			context[offset / 4] &= ~value;
		} else if (offset != SMMU_CB_TLBIASID && offset != SMMU_CB_TLBSYNC && !(offset == SMMU_CB_TCR && phone.deaf_context)) {
			context[offset / 4] = value;
		}
	} else {
		CHECK(false, "a write to %#lx", (unsigned long)address);
	}
}

vm_offset_t
ml_io_map(vm_offset_t phys, vm_size_t size)
{
	CHECK(phys != WIRES.serial_engine || size <= 0x1000, "the engine's first page only, not %#lx", (unsigned long)size);
	return phone.not_mapped && phys == WIRES.serial_engine ? 0 : phys;
}

uint64_t kvtophys(vm_offset_t va) { return va; }

/* ---- running it ------------------------------------------------------------------------------------------------ */

static void
start(const char *arguments)
{
	board = "alioth";
	boot_args = arguments;
	phone_found();
	phone.may_write = strstr(arguments, "ir_test=1") != NULL;
	hakios_ir_init();
	WAIT_FOR(logged("ir: done:"), 5000);
	CHECK(logged("ir: done:"), "its thread ends: %s", log_text);
	lck_mtx_lock(&ir_lock);                 /* (and has let go) */
	lck_mtx_unlock(&ir_lock);
	phone.may_write = true;
}

static int
send(uint32_t carrier, const uint32_t *times, uint32_t count)
{
	static struct hakios_ir_frame frame;

	memset(&frame, 0, sizeof(frame));
	frame.carrier_hz = carrier;
	frame.count = count;
	memcpy(frame.times_us, times, (count <= HAKIOS_IR_TIMES_MAX ? count : HAKIOS_IR_TIMES_MAX) * 4);
	return ir_ioctl(0, HAKIOS_IR_SEND, (caddr_t)&frame, 0, NULL);
}

static const uint32_t three[] = { 100, 100, 100 };

static void
as_found(const char *when)
{
	for (unsigned i = 0; i < 4; i++) {
		CHECK(phone.pin[i] == FOUND_PIN, "%s: pin %u %#x", when, i, phone.pin[i]);
	}
	CHECK((GCC(GCC_VOTE) & VOTE_ENGINE) == 0, "%s: the engine's vote is back", when);
	CHECK((GCC(GCC_VOTE) | VOTE_WRAPPER) == (FOUND_VOTE | VOTE_WRAPPER), "%s: nobody else's vote changed: %#x", when, GCC(GCC_VOTE));
}

static void
smmu_as_found(const char *when)
{
	CHECK(memcmp(phone.found0, phone.smmu0, sizeof(phone.found0)) == 0 && memcmp(phone.found1, phone.smmu1, sizeof(phone.found1)) == 0 &&
	    memcmp(phone.found_context, phone.context, sizeof(phone.found_context)) == 0, "%s: the SMMU as it was found", when);
}

static void
run_ends(void)
{
	hakios_ir_quiesce();
	as_found("at the run's end");
	smmu_as_found("at the run's end");
}

/* a frame that is refused by what is wrong with the phone, at that step */
static void
refused(uint32_t looked, uint32_t step, int error)
{
	int got;

	start("ir=2");
	CHECK(st.step == looked, "the look: step %u (%s)", st.step, step_name(st.step));
	got = send(38000, three, 3);
	CHECK(got == error && st.step == step, "%d, step %u (%s): %s", got, st.step, step_name(st.step), log_text);
	CHECK(phone.transfers == 0 && st.frames == 0, "nothing went out");
	run_ends();
}

/* ---- scenarios ------------------------------------------------------------------------------------------------ */

static void
off_by_default(void)
{
	board = "alioth";
	boot_args = "ir_test=1";
	phone_found();
	hakios_ir_init();
	usleep(50000);
	CHECK(log_text[0] == 0 && phone.writes == 0 && phone.engine_touches == 0 && GCC(GCC_VOTE) == FOUND_VOTE, "nothing: %s", log_text);
	hakios_ir_quiesce();
	CHECK(phone.writes == 0 && ir_open(0, 0, 0, NULL) == ENODEV, "nor at the run's end");
}

static void
not_listed(void)
{
	board = "qemu-virt";
	boot_args = "ir=2";
	hakios_ir_init();
	usleep(50000);
	CHECK(logged("ir: disabled: this board's board.dts lists no \"ir-geni-spi\"") && level == 0, "said: %s", log_text);
	hakios_ir_quiesce();
}

static void
looks_only(void)
{
	start("ir=1 ir_test=1");
	CHECK(st.step == HAKIOS_IR_STEP_OK && logged("ir: probe: step 1 (ok)"), "%s", log_text);
	CHECK(logged("19200000 Hz / 10") && logged("free match register 40, free context 42"), "%s", log_text);
	CHECK(send(38000, three, 3) == EPERM && phone.transfers == 0 && phone.writes == 0, "it sends nothing");
	run_ends();
}

static void
sends(void)
{
	int error;

	start("ir=2");
	CHECK(phone.writes == 0 && phone.transfers == 0, "the look at the start wrote nothing");
	error = send(38000, three, 3);
	CHECK(error == 0 && st.frames == 1 && phone.address == IR_IOVA, "%d: %s", error, log_text);
	CHECK(phone.words == 18 && phone.sent[0] == 0xfffff000 && phone.sent[1] == 0x00001fff && phone.sent[2] == 0xfe000000,
	    "%u words, %08x %08x %08x", phone.words, phone.sent[0], phone.sent[1], phone.sent[2]);
	CHECK(st.elapsed_us >= 300 && st.period == 51 && st.high == 20, "%u us", st.elapsed_us);
	as_found("after a frame");
	CHECK(st.smmu_route == HAKIOS_IR_ROUTE_OURS && st.smmu_slot == 40 && st.smmu_context == 42, "through a way of its own");
	error = send(38000, three, 3);
	CHECK(error == 0 && st.frames == 2 && phone.transfers == 2, "and again: %d", error);
	run_ends();
}

static void
test_frame(void)
{
	start("ir=2 ir_test=1");
	CHECK(logged("ir: ir_test=1: A FRAME WENT OUT") && phone.transfers == 1 && phone.words == 18, "%s", log_text);
	as_found("after the test's frame");
	run_ends();
}

static void
never_ends(void)
{
	int error;

	phone.transfer = NEVER_ENDS;
	start("ir=2");
	error = send(38000, three, 3);
	CHECK(error == ETIMEDOUT && st.step == HAKIOS_IR_STEP_TIMEOUT && !phone.running, "stopped: %d, step %u", error, st.step);
	as_found("after it");
	run_ends();
}

static void
bus_error(void)
{
	int error;

	phone.transfer = BUS_ERROR;
	start("ir=2");
	error = send(38000, three, 3);
	CHECK(error == EIO && st.step == HAKIOS_IR_STEP_TRANSFER && st.errors == 1, "%d, step %u", error, st.step);
	as_found("after it");
	run_ends();
}

/* an engine that does not stop: its clock stays on while it may run, the light is off, and nobody touches it again */
static void
never_stops(void)
{
	unsigned touches;
	int error;

	phone.transfer = NEVER_STOPS;
	start("ir=2");
	error = send(38000, three, 3);
	CHECK(error == EIO && st.step == HAKIOS_IR_STEP_STUCK && (GCC(GCC_VOTE) & VOTE_ENGINE), "%d, step %u", error, st.step);
	for (unsigned i = 0; i < 4; i++) {
		CHECK(phone.pin[i] == FOUND_PIN, "the light is off");
	}
	touches = phone.engine_touches;
	CHECK(send(38000, three, 3) == EIO, "no more frames");
	probe_locked();
	CHECK(phone.engine_touches == touches && phone.transfers == 1, "not touched again");
	hakios_ir_quiesce();
	smmu_as_found("at the run's end");
	CHECK((GCC(GCC_VOTE) & VOTE_ENGINE) == 0, "the vote back at the run's end");
}

static void
somebody_passes_it(void)
{
	int error;

	phone.smmu = SOMEBODY_PASSES_IT;
	start("ir=2");
	error = send(38000, three, 3);
	CHECK(error == 0 && st.smmu_route == HAKIOS_IR_ROUTE_BYPASS && phone.address == (uintptr_t)wave, "%d", error);
	smmu_as_found("a match of somebody's is used as it is");
	run_ends();
}

static void
smmu_off(void)
{
	phone.smmu = SMMU_OFF;
	start("ir=2");
	CHECK(send(38000, three, 3) == 0 && phone.address == (uintptr_t)wave, "%s", log_text);
	smmu_as_found("off");
	run_ends();
}

static void
old_wrapper(void)
{
	phone.old_wrapper = true;
	start("ir=2");
	CHECK(st.oversampling == 2 && send(38000, three, 3) == 0, "every bit twice: %s", log_text);
	run_ends();
}

static void
no_presets(void)
{
	phone.no_presets = true;
	start("ir=2");
	CHECK(send(38000, three, 3) == 0 && st.preset == 0, "%s", log_text);
	run_ends();
}

static void not_mapped(void) { phone.not_mapped = true; refused(HAKIOS_IR_STEP_MAP, HAKIOS_IR_STEP_MAP, EIO); }
static void uart(void) { phone.uart = true; refused(HAKIOS_IR_STEP_PROTOCOL, HAKIOS_IR_STEP_PROTOCOL, EIO); }
static void no_dma(void) { phone.no_dma = true; refused(HAKIOS_IR_STEP_DMA, HAKIOS_IR_STEP_DMA, EIO); }
static void busy(void) { phone.busy = true; refused(HAKIOS_IR_STEP_BUSY, HAKIOS_IR_STEP_BUSY, EIO); }
static void no_rate(void) { phone.no_rate = true; refused(HAKIOS_IR_STEP_RATE, HAKIOS_IR_STEP_RATE, EIO); }
static void bus_clock(void) { phone.bus_clock_off = true; refused(HAKIOS_IR_STEP_BUS_CLOCK, HAKIOS_IR_STEP_BUS_CLOCK, EIO); }
static void engine_clock(void) { phone.engine_clock_off = true; refused(HAKIOS_IR_STEP_ENGINE_CLOCK, HAKIOS_IR_STEP_ENGINE_CLOCK, EIO); }
static void no_match_register(void) { phone.smmu = NO_MATCH_REGISTER; refused(HAKIOS_IR_STEP_SMMU, HAKIOS_IR_STEP_SMMU, EIO); }
static void no_context(void) { phone.smmu = NO_CONTEXT; refused(HAKIOS_IR_STEP_SMMU, HAKIOS_IR_STEP_SMMU, EIO); }
static void somebody_translates_it(void) { phone.smmu = SOMEBODY_TRANSLATES_IT; refused(HAKIOS_IR_STEP_SMMU, HAKIOS_IR_STEP_SMMU, EIO); }
static void deaf_context(void) { phone.deaf_context = true; refused(HAKIOS_IR_STEP_OK, HAKIOS_IR_STEP_SMMU, EIO); }

/* the waveform against one worked out another way: each sample's segment looked up, the carrier by its phase from the segment's
 * first sample */
static void
same_waveform(uint32_t carrier, const uint32_t *times, uint32_t count)
{
	static uint32_t got[IR_WAVE_WORDS + 1], ends[HAKIOS_IR_TIMES_MAX];
	static struct hakios_ir_frame frame;
	struct ir_plan plan;
	uint32_t total = 0, segment = 0, first = 0, bad = 0;
	int error;

	frame.carrier_hz = carrier;
	frame.count = count;
	memcpy(frame.times_us, times, count * 4);
	error = ir_plan(&frame, &plan);
	CHECK(error == 0 && plan.words <= IR_WAVE_WORDS, "%d, %u words", error, plan.words);
	if (error != 0 || plan.words > IR_WAVE_WORDS) {
		return;
	}
	got[plan.words] = 0xdeadbeef;
	ir_render(&frame, &plan, got);
	CHECK(got[plan.words] == 0xdeadbeef, "written past its end");
	for (uint32_t i = 0; i < count; i++) {
		ends[i] = (total += times[i]) - 5;
	}
	for (uint32_t i = 0; i < plan.words * 32; i++) {
		bool lit = false;

		if (i < plan.samples) {
			uint32_t s = segment;

			while (s + 1 < count && (uint64_t)i * 25 / 48 > ends[s]) {
				s++;
			}
			if (s != segment) {
				segment = s;
				first = i;
			}
			lit = !(segment & 1) && (i - first) % ((1920000 + carrier / 2) / carrier) < 10 * ((1920000 + carrier / 2) / carrier) / 25;
		}
		bad += ((got[i / 32] >> (31 - i % 32)) & 1) != lit;
	}
	CHECK(bad == 0, "%u Hz, %u times: %u samples differ", carrier, count, bad);
}

static int
planned(uint32_t carrier, const uint32_t *times, uint32_t count)
{
	static struct hakios_ir_frame frame;
	struct ir_plan plan;

	memset(&frame, 0, sizeof(frame));
	frame.carrier_hz = carrier;
	frame.count = count;
	memcpy(frame.times_us, times, (count <= HAKIOS_IR_TIMES_MAX ? count : HAKIOS_IR_TIMES_MAX) * 4);
	return ir_plan(&frame, &plan);
}
#define PLANNED(carrier, ...) planned(carrier, (const uint32_t[]){ __VA_ARGS__ }, sizeof((const uint32_t[]){ __VA_ARGS__ }) / 4)

static void
waveform(void)
{
	static uint32_t times[HAKIOS_IR_TIMES_MAX + 1];
	static const uint8_t nec[4] = { 0x20, 0xdf, 0x10, 0xef };
	unsigned n = 0;

	board = "alioth";
	times[n++] = 9000, times[n++] = 4500;
	for (unsigned bit = 0; bit < 32; bit++) {
		times[n++] = 560;
		times[n++] = nec[bit / 8] >> bit % 8 & 1 ? 1690 : 560;
	}
	times[n++] = 560;
	same_waveform(38000, times, n);
	same_waveform(38000, (const uint32_t[]){ 10000, 590000 }, 2);           /* the longest there is */
	same_waveform(30000, (const uint32_t[]){ 6 }, 1);
	srand(1228);
	for (unsigned round = 0; round < 200; round++) {
		n = 1 + (unsigned)rand() % 60;
		for (unsigned i = 0; i < n; i++) {
			times[i] = 6 + (unsigned)rand() % (i & 1 ? 9000 : 9900);
		}
		same_waveform(30000 + (unsigned)rand() % 26001, times, n);
	}
	for (unsigned i = 0; i <= HAKIOS_IR_TIMES_MAX; i++) {
		times[i] = 6;
	}
	same_waveform(56000, times, HAKIOS_IR_TIMES_MAX);
	CHECK(planned(38000, times, HAKIOS_IR_TIMES_MAX + 1) == EINVAL && planned(38000, times, 0) == EINVAL, "how many times");
	CHECK(PLANNED(29999, 100) == EINVAL && PLANNED(56001, 100) == EINVAL && PLANNED(0, 100) == EINVAL, "the carrier");
	CHECK(PLANNED(38000, 5) == EINVAL && PLANNED(38000, 100, 5) == EINVAL && PLANNED(38000, 0) == EINVAL, "too short");
	CHECK(PLANNED(38000, 10001) == EMSGSIZE && PLANNED(38000, 100, 100, 10001) == EMSGSIZE, "a light that is on too long");
	CHECK(PLANNED(38000, 10000, 590001) == EMSGSIZE && PLANNED(38000, 100, 0xffffffff) == EMSGSIZE && PLANNED(38000, 100, 0xfffffff0, 100) == EMSGSIZE,
	    "a frame that is too long");
	CHECK(sizeof(struct hakios_ir_frame) == 2056 && sizeof(struct hakios_ir_status) == 256, "what programs were built with");
}

int
main(int argc, char **argv)
{
#define S(name) { #name, name }
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		S(off_by_default), S(not_listed), S(looks_only), S(sends), S(test_frame), S(never_ends), S(bus_error), S(never_stops),
		S(somebody_passes_it), S(smmu_off), S(old_wrapper), S(no_presets), S(not_mapped), S(uart), S(no_dma), S(busy), S(no_rate),
		S(bus_clock), S(engine_clock), S(no_match_register), S(no_context), S(somebody_translates_it), S(deaf_context), S(waveform),
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			if (freopen("/dev/null", "w", stdout) == NULL) {
				return 2;
			}
			scenarios[i].run();
			fprintf(stderr, "%-24s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}