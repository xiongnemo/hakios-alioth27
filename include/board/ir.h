/*
 * sys/board/ir.h -- /dev/hakios-ir, an infrared LED for remote controls on a SPI engine's data line (bsd/dev/board/ir.c, the
 * board's "ir-geni-spi", boot-arg ir=N). Shared by the kernel and the programs that use it.
 *
 * A caller gives a carrier and the light's on and off times; what they mean to a television is the caller's business.
 * The kernel makes the waveform (1.92 MHz, one bit per sample) and returns when the last of it has been sent.
 *
 *   HAKIOS_IR_SEND    one frame. EPERM: ir=1 (probe and status only); EINVAL: a carrier, count or time outside the
 *                     limits below; EMSGSIZE: a mark longer than HAKIOS_IR_MARK_MAX or a frame longer than
 *                     HAKIOS_IR_TOTAL_MAX; ETIMEDOUT: the engine did not finish; EIO: any other failure (`step');
 *                     ENOMEM: no memory for the waveform
 *   HAKIOS_IR_STATUS  the numbers of the last probe or frame (no hardware touched)
 *   HAKIOS_IR_PROBE   clocks on, the engine and the SMMU looked at (nothing written to either), clocks off: no light
 *
 * The frame and the first 28 words of the status have the layout of the REDMI K90 port's /dev/annibale-ir
 * (iola1999's annibale_ir.h), so remote-control code written for it
 * builds against this header with the names changed; our own fields follow them. The same as the 16.5 port's /dev/hakios-ir.
 */
#ifndef _SYS_BOARD_IR_H_
#define _SYS_BOARD_IR_H_

#include <stdint.h>
#include <sys/ioccom.h>

#define HAKIOS_IR_DEVICE        "/dev/hakios-ir"

#define HAKIOS_IR_CARRIER_MIN   30000u          /* Hz */
#define HAKIOS_IR_CARRIER_MAX   56000u
#define HAKIOS_IR_TIMES_MAX     512u
#define HAKIOS_IR_TIME_MIN      6u              /* us */
#define HAKIOS_IR_MARK_MAX      10000u          /* us: the longest the light may stay on (NEC opens with 9000) */
#define HAKIOS_IR_TOTAL_MAX     600000u         /* us */

struct hakios_ir_frame {
	uint32_t carrier_hz;
	uint32_t count;                         /* times used */
	uint32_t times_us[HAKIOS_IR_TIMES_MAX]; /* on, off, on, ... */
};

/* Why the last probe or frame ended (hakios_ir_status.step). 1-12 are the K90's; 13 is ours. */
enum hakios_ir_step {
	HAKIOS_IR_STEP_NONE,                    /* not tried yet */
	HAKIOS_IR_STEP_OK,
	HAKIOS_IR_STEP_MAP,                     /* a block's registers could not be mapped */
	HAKIOS_IR_STEP_BUS_CLOCK,               /* the wrapper's bus clocks (m_ahb, s_ahb, core, core_2x) stay off */
	HAKIOS_IR_STEP_PROTOCOL,                /* the serial engine's firmware is not SPI */
	HAKIOS_IR_STEP_DMA,                     /* the engine's own DMA interface is off */
	HAKIOS_IR_STEP_BUSY,                    /* the engine is running somebody else's command */
	HAKIOS_IR_STEP_RATE,                    /* no source clock divides exactly into the sample rate */
	HAKIOS_IR_STEP_ENGINE_CLOCK,            /* the engine's own clock stays off */
	HAKIOS_IR_STEP_MEMORY,                  /* no memory for the waveform */
	HAKIOS_IR_STEP_TIMEOUT,                 /* the transfer did not end (the engine was stopped) */
	HAKIOS_IR_STEP_TRANSFER,                /* the engine or its DMA reported an error */
	HAKIOS_IR_STEP_STUCK,                   /* ... or would not stop: no more sending until the next boot */
	HAKIOS_IR_STEP_SMMU,                    /* no way through the SMMU for the engine's stream */
};

#define HAKIOS_IR_STEP_NAMES { "none", "ok", "map", "bus clock", "protocol", "dma", "busy", "rate", "engine clock", \
	                       "memory", "timeout", "transfer", "stuck", "smmu" }
#define HAKIOS_IR_STEPS         14u

/* hakios_ir_status.smmu_route */
#define HAKIOS_IR_ROUTE_NONE    0u              /* not set up (yet) */
#define HAKIOS_IR_ROUTE_OURS    1u              /* a free match register and context of ours: only the waveform mapped */
#define HAKIOS_IR_ROUTE_BYPASS  2u              /* somebody's match register already passes the stream untranslated,
						   or the SMMU passes everything: physical addresses */

struct hakios_ir_status {
	/* ---- the K90's layout (112 bytes) ---- */
	uint32_t step;
	uint32_t frames, errors;                /* frames sent; probes and frames that failed on the hardware */
	/* the hardware as found, before anything was changed */
	uint32_t pins[4];                       /* data in, data out = the LED, clock, chip select: control registers */
	uint32_t clock_vote;                    /* the clock controller's vote register */
	uint32_t firmware;                      /* GENI_FW_REVISION_RO ([15:8] protocol, 1 = SPI) */
	uint32_t fifo_off, dma_on;              /* GENI_IF_DISABLE_RO bit 0, DMA_IF_EN_RO bit 0 */
	uint32_t source_hz[8];                  /* the engine clock's presets (DFS levels; [0] the one rate without DFS) */
	/* the last frame (the probe: the rate it would use) */
	uint32_t engine_hz, divider;
	uint32_t period, high;                  /* samples of a carrier cycle, and of its lit part */
	uint32_t samples, words;
	uint32_t dma_status, irq_status;        /* SE_DMA_TX_IRQ_STAT, SE_GENI_M_IRQ_STATUS at the frame's end */
	uint32_t elapsed_us;
	/* ---- ours (144 bytes) ---- */
	uint32_t level;                         /* ir= as the kernel uses it (1 or 2) */
	uint32_t fifo_depth, fifo_width;        /* SE_HW_PARAM_0: TX FIFO words, bits per word */
	uint32_t se_status;                     /* SE_GENI_STATUS at the last probe or frame's start */
	uint32_t clk_sel, m_clk_cfg;            /* SE_GENI_CLK_SEL, GENI_SER_M_CLK_CFG as found */
	uint32_t preset, dfs;                   /* the DFS level chosen (~0: none); 1 = the clock runs from presets */
	uint32_t qup_version;                   /* the wrapper's QUPV3_HW_VER ([31:28] major, [27:16] minor) */
	uint32_t oversampling;                  /* 2 on QUP v1.0, else 1 */
	uint32_t cbcr[5];                       /* as found: m_ahb, s_ahb, core, core_2x, the engine's (bit 31 = off) */
	uint32_t clock_vote_after;              /* the vote register once the engine's own bit was put back */
	uint32_t pins_after[4];                 /* the pins at the last probe or frame's end */
	uint32_t pins_io[4];                    /* their IO registers as found */
	uint32_t smmu_scr0;
	uint32_t smmu_match;                    /* a match register somebody set for the stream (~0: none) */
	uint32_t smmu_match_s2cr;               /* ... and where it sends the stream */
	uint32_t smmu_slot;                     /* the free match register ours would take / took (~0: none) */
	uint32_t smmu_context;                  /* the free context ours would take / took (~0: none) */
	uint32_t smmu_fsr;                      /* our context's fault status after the last frame */
	uint32_t smmu_route;                    /* HAKIOS_IR_ROUTE_* */
	uint32_t reserved[5];
};

#define HAKIOS_IR_SEND          _IOW('i', 1, struct hakios_ir_frame)
#define HAKIOS_IR_STATUS        _IOR('i', 2, struct hakios_ir_status)
#define HAKIOS_IR_PROBE         _IOR('i', 3, struct hakios_ir_status)

#ifdef KERNEL
void hakios_ir_init(void);              /* boot-arg ir=N: the infrared LED (bsd/dev/board/ir.c) */
void hakios_ir_quiesce(void);           /* the light off and the hardware as found: at the run's end and on a panic's way out */
#endif

#endif /* _SYS_BOARD_IR_H_ */
