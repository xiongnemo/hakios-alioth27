/* K40 command-mode OLED. Same two packets as the original K40 loader,
 * once per menu. Do not power the block, change clocks or force an idle. */
static int
pick_dim_packet(volatile uint32_t *d, uint32_t header, uint32_t payload)
{
	enum {
		version = 0, ctrl = 1, status = 2, dma = 0x3c / 4, length = 0x4c / 4,
		trigger = 0x84 / 4, start = 0x90 / 4, intr = 0x110 / 4,
		tpg = 0x15c / 4, fifo = 0x17c / 4, reset = 0x1ec / 4
	};
	if ((d[version] >> 28) != 2 || (d[ctrl] & 7) != 5) return 0;
	for (unsigned i = 0; i < 1000 && (d[status] & 6); i++) PICK_PAUSE(20);
	if ((d[status] & 6) || (d[intr] & 1) || d[tpg] || d[reset]) return 0;
	uint32_t saved_dma = d[dma], saved_trig = d[trigger], saved_len = d[length];
	d[trigger] = (saved_trig & ~15u) | 4;
	d[tpg] = (3u << 16) | 6;
	d[fifo] = header;
	d[fifo] = payload;
	d[dma] = (saved_dma & ~(3u << 30)) | (1u << 28) | (1u << 26);
	d[length] = payload ? 8 : 4;
	PICK_BARRIER();
	d[start] = 1;
	PICK_BARRIER();
	for (unsigned i = 0; i < 1250 && !(d[intr] & 1); i++) PICK_PAUSE(20);
	int done = (d[intr] & 1) != 0;
	d[intr] = (d[intr] & 0xaaaaaaaau) | 1;
	d[tpg] = 0;
	d[reset] = 1;
	PICK_BARRIER();
	PICK_PAUSE(1);
	d[reset] = 0;
	d[length] = saved_len;
	d[dma] = saved_dma;
	d[trigger] = saved_trig;
	PICK_BARRIER();
	return done;
}

static int
pick_dim(volatile uint32_t *d)
{
	/* Display control and DBV 175, big-endian value in a DCS long write. */
	return pick_dim_packet(d, 0x80152053, 0) && pick_dim_packet(d, 0xc0390003, 0xaf0051);
}
