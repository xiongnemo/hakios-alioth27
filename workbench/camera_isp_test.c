/*
 * Host tests of the cameras' picture processor (components/camera/src/camera_isp.c), as libhakios-media builds it: the
 * frames it takes and the photograph's rendering, which the capture device runs in pieces on dispatch's worker
 * threads. Its allocations are counted (malloc, calloc and free are this file's for it), and one of them can be
 * refused.
 *
 *   camera_isp_test                 the scenarios' names
 *   camera_isp_test SCENARIO        one scenario a process
 */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static pthread_mutex_t counted_lock = PTHREAD_MUTEX_INITIALIZER;
static long outstanding;        /* the processor's allocations not given back */
static int allocations;         /* made (or refused) since the scenario began */
static int refuse;              /* the allocation (from 1) to refuse; 0: none */

static void *
counted(void *p, bool asked)
{
	pthread_mutex_lock(&counted_lock);
	allocations += asked;
	if (asked && allocations == refuse) {
		free(p);
		p = NULL;
	}
	outstanding += p != NULL;
	pthread_mutex_unlock(&counted_lock);
	return p;
}

static void *
counted_malloc(size_t n)
{
	return counted(malloc(n), true);
}

static void *
counted_calloc(size_t n, size_t size)
{
	return counted(calloc(n, size), true);
}

static void
counted_free(void *p)
{
	if (p != NULL) {
		pthread_mutex_lock(&counted_lock);
		outstanding--;
		pthread_mutex_unlock(&counted_lock);
	}
	free(p);
}

#define malloc(n)       counted_malloc(n)
#define calloc(n, s)    counted_calloc(n, s)
#define free(p)         counted_free(p)
#define ISP_GPU_REFERENCE
#include "../components/camera/src/camera_isp.c"
#undef malloc
#undef calloc
#undef free

static int failures, checks;

#define CHECK(cond, ...) do { \
	checks++; \
	if (!(cond)) { \
		failures++; \
		printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

/* a frame as the kernel's header describes one, its RAW10 lines a grey ramp, in a buffer of exactly its size */
struct frame {
	struct hakios_camera_frame f;
	uint8_t *raw;
};

static void
frame_make(struct frame *fr, uint32_t width, uint32_t height, uint32_t stride)
{
	memset(fr, 0, sizeof(*fr));
	fr->f.header_bytes = sizeof(fr->f);
	fr->f.format = 1;
	fr->f.width = width;
	fr->f.height = height;
	fr->f.stride = stride;
	fr->f.black = 64;
	fr->f.gain = fr->f.gain_unity = 256;
	fr->raw = malloc((size_t)stride * height);
	for (size_t i = 0; i < (size_t)stride * height; i++) {
		fr->raw[i] = (uint8_t)(40 + i % 151);
	}
}

/* a picture's planes, each in a buffer of exactly its size, filled with a mark nothing renders over by chance */
struct picture {
	uint32_t width, height;
	size_t y_stride, uv_stride;
	uint8_t *y, *uv;
};

static void
picture_make(struct picture *p, uint32_t width, uint32_t height)
{
	p->width = width;
	p->height = height;
	p->y_stride = width;
	p->uv_stride = ((size_t)width + 1) / 2 * 2;
	p->y = malloc(p->y_stride * height);
	p->uv = malloc(p->uv_stride * ((height + 1) / 2));
	memset(p->y, 0xa5, p->y_stride * height);
	memset(p->uv, 0xa5, p->uv_stride * ((height + 1) / 2));
}

static bool
picture_untouched(const struct picture *p)
{
	for (size_t i = 0; i < p->y_stride * p->height; i++) {
		if (p->y[i] != 0xa5) {
			return false;
		}
	}
	for (size_t i = 0; i < p->uv_stride * ((p->height + 1) / 2); i++) {
		if (p->uv[i] != 0xa5) {
			return false;
		}
	}
	return true;
}

static void
picture_free(struct picture *p)
{
	free(p->y);
	free(p->uv);
}

static struct isp isp;

static void
still(const struct frame *fr, struct picture *p, uint32_t first, uint32_t end)
{
	isp_render_still_nv12(&isp, &fr->f, fr->raw, p->y, p->y_stride, p->uv, p->uv_stride, p->width, p->height, first, end, false);
}

/* ---- scenarios ---------------------------------------------------------------------------------- */

/*
 * The frames the processor takes: RAW10 only, at least 4x4, and lines of at least five bytes for every four pixels,
 * the last group's whole. Everything a stride one byte shorter would have read past is refused, the widths one
 * more than a multiple of 4 among them, which need a group more than half the width's cells do.
 */
static void
scenario_frames_taken(void)
{
	struct hakios_camera_frame f = { .format = 1, .width = 4000, .height = 3000, .stride = 5008 };

	CHECK(isp_frame_readable(&f), "the kernel's 4000x3000 frame, 16-byte lines");
	f.format = 0;
	CHECK(!isp_frame_readable(&f), "format 0");
	f.format = 2;
	CHECK(!isp_frame_readable(&f), "format 2");
	f.format = 1;
	for (uint32_t width = 1; width <= 4003; width += width < 40 ? 1 : 997) {
		uint32_t least = (width + 3) / 4 * 5;

		f.width = width;
		f.stride = least;
		CHECK(isp_frame_readable(&f) == (width >= 4), "width %u, stride %u", width, least);
		f.stride = least - 1;
		CHECK(!isp_frame_readable(&f), "width %u, stride %u (one short)", width, least - 1);
	}
	f.width = 4001;
	f.stride = ((4001 / 2 - 1) / 2) * 5 + 5;    /* (what cell() alone reads: unpack_line() reads one group further) */
	CHECK(!isp_frame_readable(&f), "width 4001, stride %u", f.stride);
	f.width = 4000;
	f.stride = 5000;
	for (uint32_t height = 0; height < 6; height++) {
		f.height = height;
		CHECK(isp_frame_readable(&f) == (height >= 4), "height %u", height);
	}
	f.height = 3000;
	f.width = 0;
	CHECK(!isp_frame_readable(&f), "no width");
	f.width = 0xffffffffu;
	f.stride = 0xffffffffu;
	CHECK(!isp_frame_readable(&f), "a width whose lines would not fit 32 bits");
}

/*
 * A refused frame is not read and nothing is drawn of it (the buffers are exactly the frame's and the picture's:
 * under the sanitizers a read past them fails the scenario); the smallest of every shape the processor takes,
 * odd widths and heights among them, at the least stride, is drawn whole, still and full, and every allocation
 * is given back.
 */
static void
scenario_odd_frames(void)
{
	static const uint32_t refused[][3] = {
		{ 4000, 3000, 4000 }, { 4001, 3000, 5000 }, { 4000, 1, 5008 }, { 4000, 3, 5008 }, { 3, 8, 5 }, { 64, 64, 79 },
	};
	struct frame fr;
	struct picture p;

	isp_init(&isp);
	for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
		frame_make(&fr, refused[i][0], refused[i][1], refused[i][2]);
		picture_make(&p, 64, 48);
		still(&fr, &p, 0, p.height);
		CHECK(picture_untouched(&p), "%ux%u, stride %u: drawn", refused[i][0], refused[i][1], refused[i][2]);
		picture_free(&p);
		picture_make(&p, refused[i][0] < 64 ? refused[i][0] : 64, refused[i][1] < 48 ? refused[i][1] : 48);
		isp_render_full_nv12(&isp, &fr.f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride, 0, p.height, false);
		CHECK(picture_untouched(&p), "%ux%u, stride %u: drawn in full", refused[i][0], refused[i][1], refused[i][2]);
		picture_free(&p);
		free(fr.raw);
	}
	for (uint32_t width = 4; width <= 13; width++) {
		for (uint32_t height = 4; height <= 7; height++) {
			frame_make(&fr, width, height, (width + 3) / 4 * 5);
			picture_make(&p, 2 * width + 1, 2 * height + 1);
			still(&fr, &p, 0, p.height);
			CHECK(!picture_untouched(&p), "%ux%u: not drawn", width, height);
			picture_free(&p);
			picture_make(&p, width, height);
			isp_render_full_nv12(&isp, &fr.f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride, 0, height, false);
			CHECK(!picture_untouched(&p), "%ux%u: not drawn in full", width, height);
			picture_free(&p);
			free(fr.raw);
		}
	}
	CHECK(outstanding == 0, "%ld allocations not given back", outstanding);
}

struct piece {
	const struct frame *fr;
	struct picture *p;
	uint32_t first, end;
};

static void *
piece(void *context)
{
	struct piece *pc = context;

	still(pc->fr, pc->p, pc->first, pc->end);
	return NULL;
}

/*
 * A photograph drawn in eight pieces, each on a thread of its own that then ends, as dispatch's workers come and
 * go: the same picture as drawn in one piece, and nothing of the processor's left allocated once each piece is
 * done -- the lines it works in were the thread's, kept when the thread ended, some 96 KB a thread at 4032.
 */
static void
scenario_still_in_pieces(void)
{
	struct frame fr;
	struct picture whole, pieces;
	pthread_t threads[8];
	struct piece pc[8];

	isp_init(&isp);
	isp.zoom = 1.5f;
	isp.turned = true;
	frame_make(&fr, 4032, 64, 5040);
	picture_make(&whole, 4032, 48);
	picture_make(&pieces, 4032, 48);
	still(&fr, &whole, 0, whole.height);
	CHECK(outstanding == 0, "%ld allocations not given back by a picture drawn whole", outstanding);
	for (int i = 0; i < 8; i++) {
		pc[i] = (struct piece){ &fr, &pieces, (uint32_t)i * 6, (uint32_t)i * 6 + 6 };
		CHECK(pthread_create(&threads[i], NULL, piece, &pc[i]) == 0, "thread %d", i);
	}
	for (int i = 0; i < 8; i++) {
		pthread_join(threads[i], NULL);
	}
	CHECK(outstanding == 0, "%ld allocations not given back once the pieces' threads ended", outstanding);
	CHECK(memcmp(whole.y, pieces.y, whole.y_stride * whole.height) == 0, "the pieces' luma is not the whole's");
	CHECK(memcmp(whole.uv, pieces.uv, whole.uv_stride * (whole.height / 2)) == 0, "the pieces' chroma is not the whole's");
	picture_free(&whole);
	picture_free(&pieces);
	free(fr.raw);
}

/* each of a render's allocations refused in turn: nothing drawn, nothing written through a null, nothing left allocated */
static void
scenario_no_memory(void)
{
	struct frame fr;
	struct picture p;
	int made;

	isp_init(&isp);
	frame_make(&fr, 64, 32, 80);
	picture_make(&p, 48, 32);
	allocations = 0;
	still(&fr, &p, 0, p.height);
	made = allocations;
	CHECK(made >= 1 && outstanding == 0, "a still: %d allocations, %ld not given back", made, outstanding);
	picture_free(&p);
	for (refuse = 1; refuse <= made; refuse++) {
		picture_make(&p, 48, 32);
		allocations = 0;
		still(&fr, &p, 0, p.height);
		CHECK(picture_untouched(&p), "a still, its allocation %d refused: drawn", refuse);
		CHECK(outstanding == 0, "a still, its allocation %d refused: %ld not given back", refuse, outstanding);
		picture_free(&p);
	}
	refuse = 0;
	picture_make(&p, 64, 32);
	allocations = 0;
	isp_render_full_nv12(&isp, &fr.f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride, 0, p.height, false);
	made = allocations;
	CHECK(made >= 1 && outstanding == 0, "in full: %d allocations, %ld not given back", made, outstanding);
	picture_free(&p);
	for (refuse = 1; refuse <= made; refuse++) {
		picture_make(&p, 64, 32);
		allocations = 0;
		isp_render_full_nv12(&isp, &fr.f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride, 0, p.height, false);
		CHECK(picture_untouched(&p), "in full, its allocation %d refused: drawn", refuse);
		CHECK(outstanding == 0, "in full, its allocation %d refused: %ld not given back", refuse, outstanding);
		picture_free(&p);
	}
	refuse = 0;
	free(fr.raw);
}

/* A full IMX582 lease layout with synthetic RAW10, including clipped blacks,
 * underflow and saturation. Each ISP piece owns whole pairs of rows. */
static void
scenario_preview4(void)
{
	struct frame fr;
	struct picture a, b;
	frame_make(&fr, 4000, 3000, 5008);
	isp_init(&isp);
	CHECK(!isp.preview4, "preview optimization is opt-in");
	uint32_t state = 7;
	for (size_t n = 0; n < 5008 * 3000; ++n) {
		state = state * 1664525 + 1013904223;
		fr.raw[n] = (uint8_t)(state >> 24);
	}
	picture_make(&a, 1536, 1128);
	picture_make(&b, 1536, 1128);
	isp.wb[0] = 1.72f;
	isp.wb[2] = 2.37f;
	isp_set_ccm(&isp, (const float[9]){ 1.8f,-0.6f,-0.2f, -0.4f,1.6f,-0.2f, 0.1f,-0.8f,1.7f });
	for (unsigned c = 0; c < 3; ++c)
		for (unsigned y = 0; y < LSC_H; ++y)
			for (unsigned x = 0; x < LSC_W; ++x)
				isp.lsc.gain[c][y][x] = 0.9f + ((13 * x + 19 * y + 47 * c) % 71) / 50.f;
	for (int pass = 0; pass < 5; ++pass) {
		isp.turned = !!(pass & 1);
		isp.lsc.on = pass != 2;
		isp.digital = pass == 1 ? 2.64f : 0.42f;
		isp.preview4 = false;
		memset(a.y, 0xa5, a.y_stride * a.height);
		memset(a.uv, 0xa5, a.uv_stride * a.height / 2);
		memset(b.y, 0xa5, b.y_stride * b.height);
		memset(b.uv, 0xa5, b.uv_stride * b.height / 2);
		CHECK(isp_render_nv12(&isp, &fr.f, fr.raw, a.y, a.y_stride, a.uv, a.uv_stride, 1504, 1128, 0, 1128, false) == ISP_NEAREST,
		    "disabled path");
		isp.preview4 = true;
		for (unsigned i = 0; i < 8; ++i) {
			unsigned first = (i * 141) & ~1u, end = ((i + 1) * 141) & ~1u;
			bool oom = i == 3 && pass >= 3;
			if (oom) refuse = allocations + (pass == 3 ? 1 : 4);
			enum isp_path path = isp_render_nv12(&isp, &fr.f, fr.raw, b.y, b.y_stride, b.uv, b.uv_stride, 1504, 1128, first, end, false);
			refuse = 0;
			CHECK(path == (oom ? ISP_REFERENCE : ISP_FOUR) && outstanding == 0, "piece %d/%u route and lifetime", pass, i);
		}
		if (pass < 3) {
			CHECK(!memcmp(a.y, b.y, a.y_stride * a.height) && !memcmp(a.uv, b.uv, a.uv_stride * a.height / 2),
			    "full result and stride padding %d", pass);
		}
	}
	for (int i = 0; i < 6; ++i) {
		fr.f.bayer = i < 3 ? 1 + i : 0;
		isp.zoom = i == 3 ? 2 : 1;
		CHECK(isp_render_nv12(&isp, &fr.f, fr.raw, b.y, b.y_stride, b.uv, b.uv_stride,
		    i == 4 ? 1503 : 1504, 1128, 0, 2, i == 5) == (i == 3 ? ISP_BILINEAR : ISP_NEAREST), "non-qualifying format or zoom %d", i);
	}
	picture_free(&a);
	picture_free(&b);
	free(fr.raw);
}

/* Frame headers trail the exposure command. Supply the green level of a
 * fixed scene in sensor units, before digital gain. */
static unsigned
continuous_scene(struct isp *v, struct hakios_camera_frame *f, double ms)
{
	unsigned changes = 0;
	for (unsigned i = 0; i < 24; ++i) {
		double measured = (double)f->line_ns * f->exposure_lines * f->gain / f->gain_unity / 1e6;
		struct isp_stats stats = { .mean = {0, 0.15 * WHITE * measured / ms, 0} };
		struct hakios_camera_command c;
		if (!isp_ae(v, f, &stats, &c)) continue;
		++changes;
		CHECK(c.command == HAKIOS_CAMERA_EXPOSURE && c.c >= f->frame_lines_min && c.c <= 2 * f->frame_lines_min &&
		    c.a >= 4 && c.a + f->margin <= c.c && c.b >= f->gain_unity && c.b <= f->gain_max, "safe exposure");
		CHECK(10 * abs((int)c.c - (int)f->frame_lines) <= (int)f->frame_lines &&
		    v->pending_digital >= 1 && v->pending_digital <= 3.2f, "bounded step and digital");
		float applied = v->digital;
		isp_ae_feedback(v, f);
		CHECK(v->pending_digital && v->digital == applied && !isp_ae(v, f, &stats, &c), "old frame holds gain");
		f->gain = c.b;
		f->exposure_lines = c.a;
		f->frame_lines = c.c;
		isp_ae_feedback(v, f);
		CHECK(!v->asked && !v->pending_digital, "acknowledged");
	}
	return changes;
}

static void
scenario_continuous(void)
{
	struct isp v;
	isp_init(&v);
	v.ae30 = 3;
	struct hakios_camera_frame f = { .exposure_lines = 6068, .gain_unity = 256, .gain = 4096,
	    .gain_max = 4096, .frame_lines_min = 3054, .frame_lines_max = 65535, .margin = 40,
	    .frame_lines = 6108, .line_ns = 10907 };
	v.digital = 1652e6 / (f.line_ns * 6068. * 16.);
	unsigned changes = continuous_scene(&v, &f, 1652);
	double fps = 1e9 / (f.frame_lines * f.line_ns);
	CHECK(fps >= 29 && changes >= 7 && changes <= 9, "cg3 needs at least 29 fps, got %.2f in %u steps", fps, changes);
	CHECK(f.gain == 4096 && v.digital > 3.1 && v.digital <= 3.2f, "16x before digital");
	CHECK(!continuous_scene(&v, &f, 1652), "no more writes at constant brightness");

	changes = continuous_scene(&v, &f, 2450);
	CHECK(changes && changes < 12 && f.frame_lines > 4000 && f.frame_lines < 4580, "intermediate cadence");
	CHECK(!continuous_scene(&v, &f, 2400) && !continuous_scene(&v, &f, 2500), "no hunting on small changes");
	changes = continuous_scene(&v, &f, 3304);
	CHECK(changes && changes < 10 && f.frame_lines >= 5550 && f.frame_lines <= 6108, "half light");
	continuous_scene(&v, &f, 12000);
	CHECK(f.frame_lines == 6108 && v.digital == 3.2f, "dark end stops at budget");
	continuous_scene(&v, &f, 220);
	CHECK(f.frame_lines == 3054 && f.exposure_lines == 3014 && v.digital == 1 && f.gain < 4096, "analog range");
	continuous_scene(&v, &f, 7);
	CHECK(f.frame_lines == 3054 && f.exposure_lines < 800 && f.gain == 256 && v.digital == 1, "bright light");

	struct hakios_camera_command c;
	struct isp_stats stats = { .mean = {0, 92, 0} };
	f.exposure_lines = 6068;
	f.frame_lines = 6108;
	f.gain = 4096;
	v.digital = 1.56f;
	f.margin = 39;
	CHECK(!isp_ae(&v, &f, &stats, &c), "other sensor geometry");
	f.margin = 40;
	v.ae30 = 2;
	CHECK(!isp_ae(&v, &f, &stats, &c), "two-step mode remains slow at cg3 brightness");
	v.ae30 = 3;
	CHECK(isp_ae(&v, &f, &stats, &c), "shorten the exposure");
	isp_ae_refused(&v);
	CHECK(v.digital == 1.56f && isp_ae(&v, &f, &stats, &c), "retry refusal from actual gain");

	/* Steady total, first shortening then lengthening from either end.
	 * The old policy skipped all these intermediate periods. */
	for (unsigned ms = 1652; ms <= 3360; ms += 23) {
		for (unsigned end = 0; end < 2; ++end) {
			isp_init(&v);
			v.ae30 = 3;
			f.frame_lines = end ? 6108 : 3054;
			f.exposure_lines = f.frame_lines - 40;
			f.gain = 4096;
			v.digital = fmin(3.2, ms * 1e6 / (f.line_ns * f.exposure_lines * 16.));
			unsigned n = continuous_scene(&v, &f, ms);
			double got = f.line_ns * (double)f.exposure_lines * 16 * v.digital / 1e6;
			CHECK(n <= 9 && !continuous_scene(&v, &f, ms), "settles from end %u at %u", end, ms);
			CHECK(f.gain == 4096 && fabs(got / ms - 1) < .061, "brightness: %.1f near %u", got, ms);
			CHECK(f.frame_lines == f.exposure_lines + 40 && f.frame_lines >= 3054 && f.frame_lines <= 6108,
			    "frame follows exposure");
		}
	}
}

/* S5K3T2 mode 1, 30.130 Hz. Its linear gain register is in 32nds. */
static void
scenario_front(void)
{
	struct isp v;
	isp_init(&v);
	struct hakios_camera_frame f = { .sensor = 1, .darwin_front = 1, .chip = "S5K3T2", .focus = HAKIOS_CAMERA_NO_FOCUS,
	    .upside_down = 1, .width = 2592, .height = 1940, .stride = 3248, .bayer = 2, .black = 64, .format = 1,
	    .exposure_lines = 4088, .gain_unity = 32, .gain = 512, .gain_max = 512, .frame_lines_min = 2064,
	    .frame_lines_max = 0xfff0, .margin = 40, .frame_lines = 4128, .line_ns = 16080 };
	v.digital = 1652e6 / (f.line_ns * 4088. * 16.);
	struct isp_stats steady = { .mean = {0, 0.15 * WHITE / v.digital, 0} };
	struct hakios_camera_command c = {0};
	for (v.ae30 = 0; v.ae30 < 3; ++v.ae30)
		CHECK(!isp_ae(&v, &f, &steady, &c), "only continuous mode on front");
	for (unsigned i = 0; i < 6; ++i) {
		struct hakios_camera_frame other = f;
		switch (i) {
		case 0: other.sensor = 0; break;
		case 1: other.chip[3] = '4'; break;
		case 2: other.line_ns--; break;
		case 3: other.gain_unity = 256; break;
		case 4: other.darwin_front = HAKIOS_CAMERA_NONE; break;
		case 5: other.frame_lines_min = 1996; break; /* mode 2 */
		}
		CHECK(!isp_ae(&v, &other, &steady, &c), "reject a different header %u", i);
	}
	float prior = v.digital;
	CHECK(isp_ae(&v, &f, &steady, &c) && c.c < 4128 && c.b == 512, "shorten at fixed brightness");
	for (int i = 0; i < 2; ++i) {
		isp_ae_feedback(&v, &f);
		CHECK(v.pending_digital && v.digital == prior && !isp_ae(&v, &f, &steady, &c), "two old frames");
	}
	isp_ae_refused(&v);
	CHECK(!v.asked && !v.pending_digital && v.digital == prior, "failed write leaves current gain");
	unsigned changes = continuous_scene(&v, &f, 1652);
	CHECK(changes && changes <= 9 && f.frame_lines == 2064 && f.gain == 512 &&
	    v.digital > 3.1f && v.digital <= 3.2f, "front retries at 30 Hz, got %u lines", f.frame_lines);
	continuous_scene(&v, &f, 2450);
	CHECK(f.frame_lines > 2900 && f.frame_lines < 3200 && !continuous_scene(&v, &f, 2400) &&
	    !continuous_scene(&v, &f, 2500), "intermediate rate, no hunting");
	continuous_scene(&v, &f, 12000);
	CHECK(f.frame_lines == 4128 && v.digital == 3.2f, "dark end");
	continuous_scene(&v, &f, 220);
	CHECK(f.frame_lines == 2064 && f.exposure_lines == 2024 && v.digital == 1 && f.gain < 512, "analog range");
	continuous_scene(&v, &f, 7);
	CHECK(f.frame_lines == 2064 && f.exposure_lines < 500 && f.gain == 32 && v.digital == 1, "bright end");

	/* Without a module file only the front keeps neutral gains, even
	 * after an earlier matrix or an intensely coloured scene. */
	isp_init(&v);
	struct isp_stats blue = { .mean = {40, 100, 200} };
	isp_awb(&v, &blue);
	CHECK(v.wb[0] > 1 && v.wb[2] < 1, "old grey world for the other cameras");
	v.neutral_if_untuned = true;
	v.ccm[0][1] = -0.2f;
	v.lsc.on = true;
	isp_awb_begin(&v);
	for (unsigned i = 0; i < 30; i++) isp_awb(&v, &blue);
	isp_tune(&v, 300, 5000);
	CHECK(v.wb[0] == 1 && v.wb[1] == 1 && v.wb[2] == 1 && !v.lsc.on, "no guessed gains");
	struct pipe pipe;
	pipe_init(&v, &pipe);
	CHECK(pipe.identity, "no stale matrix");

	/* Four quadrants in GBRG order. Red, green / white, blue become
	 * blue, white / green, red, before iOS mirrors the preview. */
	struct frame fr;
	frame_make(&fr, f.width, f.height, f.stride);
	fr.f = f;
	for (unsigned y = 0; y < f.height; ++y) {
		uint8_t *row = fr.raw + y * f.stride;
		for (unsigned x = 0; x < f.width; x += 4) {
			unsigned quadrant = 2 * (y >= f.height / 2) + (x >= f.width / 2);
			static const unsigned site[] = {1, 3, 0, 1};
			for (unsigned k = 0; k < 4; ++k)
				row[k] = quadrant == 2 || quadrant == site[(y & 1) * 2 + (k & 1)] ? 255 : 16;
			row[4] = 0;
			row += 5;
		}
	}
	v.turned = f.upside_down;
	for (int shot = 0; shot < 2; ++shot) {
		struct picture p;
		picture_make(&p, shot ? 64 : 1504, shot ? 48 : 1128);
		if (shot) isp_render_still_nv12(&v, &f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride, p.width, p.height, 0, p.height, false);
		else CHECK(isp_render_nv12(&v, &f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride,
		    p.width, p.height, 0, p.height, false) == ISP_BILINEAR, "front runs the bilinear CPU path");
		for (unsigned i = 0; i < 4; ++i) {
			static const int luma[] = {29, 255, 150, 76};
			uint32_t x = p.width / 4 * (i & 1 ? 3 : 1), y = p.height / 4 * (i & 2 ? 3 : 1);
			CHECK(abs(p.y[y * p.y_stride + x] - luma[i]) <= 1, "turned quadrant %u of %s", i, shot ? "still" : "preview");
		}
		picture_free(&p);
	}
	free(fr.raw);
	CHECK(!outstanding, "no outstanding frames");
	struct isp_tuning t = { .refs = 2, .ref = { { .5f, .75f, 5000 }, { .6f, .5f, 7000 } } };
	v.tuning = &t;
	isp_awb_begin(&v);
	CHECK(v.wb[0] == 2 && v.wb[2] > 1, "use tuning when present");
}

/* IMX355, its one mode, 30.020 Hz: a Sony's gain in 256ths, mounted as the main module is. */
static void
scenario_wide(void)
{
	struct isp v;
	isp_init(&v);
	struct hakios_camera_frame f = { .sensor = 2, .darwin_front = HAKIOS_CAMERA_NONE, .chip = "IMX355", .focus = HAKIOS_CAMERA_NO_FOCUS,
	    .width = 3280, .height = 2464, .stride = 4112, .bayer = 0, .black = 64, .format = 1,
	    .exposure_lines = 4972, .gain_unity = 256, .gain = 4096, .gain_max = 4096, .frame_lines_min = 2506,
	    .frame_lines_max = 0xfff0, .margin = 40, .frame_lines = 5012, .line_ns = 13292 };
	v.digital = (float)(1652e6 / (f.line_ns * 4972. * 16.));
	struct isp_stats steady = { .mean = {0, 0.15 * WHITE / v.digital, 0} };
	struct hakios_camera_command c = {0};
	for (v.ae30 = 0; v.ae30 < 3; ++v.ae30)
		CHECK(!isp_ae(&v, &f, &steady, &c), "only continuous mode on the ultra-wide");
	for (unsigned i = 0; i < 7; ++i) {
		struct hakios_camera_frame other = f;
		switch (i) {
		case 0: other.sensor = 1; break;
		case 1: other.chip[3] = '5'; break;
		case 2: other.line_ns++; break;
		case 3: other.gain_max = 2048; break;
		case 4: other.frame_lines_min = 2505; break;
		case 5: other.stride = 4100; break;
		case 6: other.bayer = 3; break;
		}
		CHECK(!isp_ae(&v, &other, &steady, &c), "reject a different header %u", i);
	}
	float prior = v.digital;
	CHECK(isp_ae(&v, &f, &steady, &c) && c.c < 5012 && c.b == 4096, "shorten at fixed brightness");
	for (int i = 0; i < 2; ++i) {
		isp_ae_feedback(&v, &f);
		CHECK(v.pending_digital && v.digital == prior && !isp_ae(&v, &f, &steady, &c), "two old frames");
	}
	isp_ae_refused(&v);
	unsigned changes = continuous_scene(&v, &f, 1652);
	CHECK(changes && changes <= 9 && f.frame_lines == 2506 && f.gain == 4096 && v.digital > 3.1f && v.digital <= 3.2f,
	    "30 Hz in a room, got %u lines after %u changes", f.frame_lines, changes);
	continuous_scene(&v, &f, 2450);
	CHECK(f.frame_lines > 3500 && f.frame_lines < 3800 && !continuous_scene(&v, &f, 2400) &&
	    !continuous_scene(&v, &f, 2500), "intermediate rate, no hunting, got %u", f.frame_lines);
	continuous_scene(&v, &f, 12000);
	CHECK(f.frame_lines == 5012 && v.digital == 3.2f, "dark end");
	continuous_scene(&v, &f, 220);
	CHECK(f.frame_lines == 2506 && f.exposure_lines == 2466 && v.digital == 1 && f.gain < 4096, "analog range");
	continuous_scene(&v, &f, 7);
	CHECK(f.frame_lines == 2506 && f.exposure_lines < 600 && f.gain == 256 && v.digital == 1, "bright end");

	/* Four quadrants in RGGB order: red, green / white, blue, and so they stay. The viewfinder has a cell for every pixel, a
	 * 1080p movie has not; the photograph is larger than the sensor and takes the same field. */
	isp_init(&v);
	struct frame fr;
	frame_make(&fr, f.width, f.height, f.stride);
	fr.f = f;
	for (unsigned y = 0; y < f.height; ++y) {
		uint8_t *row = fr.raw + y * f.stride;
		for (unsigned x = 0; x < f.width; x += 4) {
			unsigned quadrant = 2 * (y >= f.height / 2) + (x >= f.width / 2);
			static const unsigned site[] = {0, 1, 1, 3};
			for (unsigned k = 0; k < 4; ++k)
				row[k] = quadrant == 2 || quadrant == site[(y & 1) * 2 + (k & 1)] ? 255 : 16;
			row[4] = 0;
			row += 5;
		}
	}
	v.turned = f.upside_down;
	static const struct { unsigned width, height; enum isp_path path; } shots[] = {
		{ 1504, 1128, ISP_NEAREST }, { 1920, 1080, ISP_BILINEAR }, { 4032, 3024, 0 } };
	for (unsigned shot = 0; shot < 3; ++shot) {
		struct picture p;
		picture_make(&p, shots[shot].width, shots[shot].height);
		if (!shots[shot].path) isp_render_still_nv12(&v, &f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride, p.width, p.height, 0, p.height, false);
		else CHECK(isp_render_nv12(&v, &f, fr.raw, p.y, p.y_stride, p.uv, p.uv_stride,
		    p.width, p.height, 0, p.height, false) == shots[shot].path, "%u wide: another way", p.width);
		for (unsigned i = 0; i < 4; ++i) {
			static const int luma[] = {76, 150, 255, 29};
			uint32_t x = p.width / 4 * (i & 1 ? 3 : 1), y = p.height / 4 * (i & 2 ? 3 : 1);
			CHECK(abs(p.y[y * p.y_stride + x] - luma[i]) <= 1, "quadrant %u of the %u wide one is %u", i, p.width, p.y[y * p.y_stride + x]);
		}
		picture_free(&p);
	}
	free(fr.raw);
	CHECK(!outstanding, "no outstanding frames");
}

static void
scenario_cadence(void)
{
	struct isp v;
	isp_init(&v);
	struct hakios_camera_frame f = { .exposure_lines = 6068, .gain_unity = 256, .gain = 1920,
	    .gain_max = 4096, .frame_lines_min = 3054, .frame_lines_max = 65535, .margin = 40,
	    .frame_lines = 6108, .line_ns = 10907 };
	struct hakios_camera_command c = {0};
	struct isp_stats stats = { .mean = {0, 144, 0}, .bright = 260 };
	CHECK(!isp_ae(&v, &f, &stats, &c), "old dead band unchanged");
	v.ae30 = 1;
	CHECK(isp_ae(&v, &f, &stats, &c) && c.a == 3014 && c.b <= 4096 &&
	    (c.c == 3054 || !c.c), "recover 30 when exposure fits even in the dead band");
	CHECK(c.b == 3865 && c.c == 3054 && v.pending_digital == 1, "matched exposure at 15.10x, gain %u", c.b);
	isp_ae_feedback(&v, &f);
	CHECK(v.asked && !isp_ae(&v, &f, &stats, &c), "do not queue another change while waiting");
	f.exposure_lines = c.a;
	f.gain = c.b;
	isp_ae_feedback(&v, &f);
	CHECK(v.asked, "frame length has not changed");
	f.frame_lines = c.c;
	isp_ae_feedback(&v, &f);
	CHECK(!v.asked && !isp_ae(&v, &f, &stats, &c), "settled fast");
	f.exposure_lines = 6068;
	f.frame_lines = 6108;
	f.gain = 4096;
	v.digital = 1.06f;
	stats.mean[1] = 138;
	stats.bright = 300;
	CHECK(!isp_ae(&v, &f, &stats, &c), "mode one cannot gain enough at CAM16 levels");
	v.ae30 = 2;
	CHECK(isp_ae(&v, &f, &stats, &c) && c.a == 3014 && c.b == 4096 && c.c == 3054, "fast with a digital allowance");
	CHECK(v.digital == 1.06f && fabs(v.pending_digital-2.1341) < 0.001, "no digital flash on the long frame");
	isp_ae_refused(&v);
	CHECK(!v.asked && !v.pending_digital && v.digital == 1.06f && isp_ae(&v, &f, &stats, &c), "write error allows retry");
	for (int i = 0; i < 3; ++i) {
		struct hakios_camera_frame mismatch = f;
		mismatch.exposure_lines = c.a + (i == 0);
		mismatch.gain = c.b - (i == 1);
		mismatch.frame_lines = c.c + (i == 2);
		isp_ae_feedback(&v, &mismatch);
		CHECK(v.asked && v.digital == 1.06f && !isp_ae(&v, &mismatch, &stats, &c), "waiting for feedback %d", i);
	}
	f.exposure_lines = c.a;
	f.frame_lines = c.c;
	f.gain = c.b;
	isp_ae_feedback(&v, &f);
	CHECK(!v.asked && !v.pending_digital && fabs(v.digital * f.exposure_lines - 6068*1.06) < 0.001, "same exposure after the change");
	stats.mean[1] *= 3014./6068;
	stats.bright *= 3014./6068;
	CHECK(!isp_ae(&v, &f, &stats, &c), "no chatter at equal brightness");
	stats.mean[1] = 61;
	CHECK(!isp_ae(&v, &f, &stats, &c) && v.digital > 2.25 && v.digital < 2.375, "digital-only adjustment in hysteresis band");
	stats.mean[1] = 22;
	CHECK(isp_ae(&v, &f, &stats, &c) && c.a == 6068 && c.b == 4096 && c.c == 6108, "back off in the dark");
	CHECK(v.digital > 2.25 && v.pending_digital > 1 && v.pending_digital < 2.25, "long frame gain is deferred");
	f.exposure_lines = 6068;
	f.frame_lines = 6108;
	isp_ae_feedback(&v, &f);
	v.digital = 2.64f;
	stats.mean[1] = 54;
	CHECK(!isp_ae(&v, &f, &stats, &c) && v.digital == 2.64f, "dark CAM14 frame keeps the slow exposure");
	v.digital = 1.06f;
	stats.mean[1] = 138;
	f.margin = 41;
	CHECK(!isp_ae(&v, &f, &stats, &c), "do not apply IMX582 policy to another mode");
	f.margin = 40;
	/* A state reachable through the ordinary slow branch. Brightening
	 * by 4% can leave the old programme just above the fast threshold. */
	f.exposure_lines = 3100;
	f.frame_lines = 3140;
	stats.mean[1] = 150;
	isp_init(&v);
	CHECK(!isp_ae(&v, &f, &stats, &c), "baseline stays slow within six percent");
	v.ae30 = 1;
	CHECK(isp_ae(&v, &f, &stats, &c) && c.c == 3054 && c.a == 3014 && c.b < 4096 &&
	    v.pending_digital == 1, "at target brightness the sensor has headroom");
	/* Sweep a range of slow frames under steady illumination. */
	for (unsigned mode = 1; mode <= 2; ++mode) {
		for (unsigned extra = 1; extra <= 3054; extra += 31) {
			isp_init(&v);
			v.ae30 = mode;
			f.frame_lines = 3054 + extra;
			f.exposure_lines = f.frame_lines - f.margin;
			f.gain = 4096;
			stats.mean[1] = 0.15 * WHITE;
			bool made = isp_ae(&v, &f, &stats, &c);
			CHECK(made == (mode == 2), "gain budget mode %u extra %u", mode, extra);
			if (made) {
				double effective = (double)c.a * c.b * v.pending_digital;
				CHECK(c.c == 3054 && c.a <= 3014 && c.b <= 4096 && v.pending_digital <= 2.25 &&
				    fabs(effective / (f.exposure_lines * f.gain) - 1) < 0.0003, "fast budget and exposure");
			}
		}
	}
	/* The old loop also shortens the frame when there is enough light.
	 * Feed the requested settings back with proportional sensor response. */
	for (int mode = 0; mode <= 2; mode++) {
		isp_init(&v);
		v.ae30 = mode;
		f.exposure_lines = 6068;
		f.frame_lines = 6108;
		f.gain = 4096;
		for (unsigned i = 0; i < 12; ++i) {
			isp_ae_feedback(&v, &f);
			double scale = (double)f.exposure_lines * f.gain / (6068. * 4096.);
			stats.mean[1] = 350 * scale;
			stats.bright = 500 * scale;
			if (!isp_ae(&v, &f, &stats, &c)) break;
			f.frame_lines = c.c ? c.c : f.frame_lines_min;
			f.exposure_lines = c.a;
			f.gain = c.b;
		}
		CHECK(f.frame_lines == 3054 && f.exposure_lines <= 3014 && f.gain <= 4096 && v.digital == 1, "bright scene converges %d",mode);
	}

}

#include "../components/camera/src/camera_gpu_kernel.h"
#define ISP_GPU_HOST
#include "../components/camera/src/camera_gpu_kernel.h"

/* Both zoom programs use the full groups from the device. Every
 * thread of the last four padded rows must return before reading input.
 * Compare the complete NV12 allocation including both pitches. */
static void
try_pixels(const uint32_t *raw, const struct isp *isp, const struct hakios_camera_frame *f,
    const int *p, int *tables, const uint8_t *expected, uint8_t *out, int pitch)
{
	typedef void (*pair)(const uint32_t *, const int *, int, int, unsigned char *, unsigned char *, int);
	const pair variants[CAM_PIPELINES] = { [CAM_C] = cam_c, [CAM_E] = cam_e };
	CHECK(isp_gpu_tables(tables, isp, f, false), "texture views on shared storage");
	tables[11] = p[11];
	enum cam_program k = cam_program_for(isp->zoom);
	CHECK(k == (isp->zoom == 1 ? CAM_C : CAM_E), "program for zoom %d", (int)isp->zoom);
	size_t yn = CAM_H * pitch, total = yn + yn / 2;
	memset(out, 0xc2, total);
	for (int row = 0; row < 71*8; ++row)
		for (int x = 0; x < 47*16; ++x)
			variants[k](raw,tables,x*2,row*2,out,out+yn,pitch);
	CHECK(!memcmp(expected,out,total), "GPU zoom %d, card %d", (int)isp->zoom, p[11]);
	variants[k](NULL,NULL,0,1128,NULL,NULL,0);
}

static void
scenario_gpu(void)
{
	/* Check the actual command-side expression too. A macro argument
	 * named x once replaced the component selector of the R32 load. */
	CHECK(strstr(cam_c_source,"raw.read(uint2((a),(cy>>1))).x") &&
	    strstr(cam_c_source,"raw.read(uint2((a+1),(cy>>1))).x"), "two packed reads use the first channel");
	CHECK(strstr(cam_c_source,"tid.y >= 564u") && strstr(cam_c_source,"constant int *p") &&
	    strstr(cam_c_source,"lut.read") && !strstr(cam_c_source,"raw_two") && strstr(cam_e_source,"raw_two") &&
	    strstr(cam_e_source,"rows.read") && strstr(cam_e_source,"tid.y >= 564u"), "live texture paths");
	CHECK(cam_program_for(1.5f) == CAM_PIPELINES && cam_program_for(0) == CAM_PIPELINES &&
	    cam_program_for(NAN) == CAM_PIPELINES, "unsupported zoom stays on CPU");
	enum { pitch = 1536, yn = CAM_H*pitch, total = yn + yn/2 };
	struct hakios_camera_frame f = { .width=4000, .height=3000, .stride=5008, .format=1, .black=64 };
	uint32_t *raw = malloc(5008*3000);
	uint8_t *cpu = malloc(total), *gpu = malloc(total);
	int *params = malloc(CAM_WORDS*sizeof(int));
	int *tables = calloc(CAM_TEXTURE_WORDS,sizeof(int));
	if (!raw || !cpu || !gpu || !params || !tables) abort();
	unsigned seed = 729;
	for (int i = 0; i < 5008*750; ++i) raw[i] = seed = 1664525u*seed + 1013904223u;
	struct isp isp;
	isp_init(&isp);
	isp.digital = 1.25f;
	isp.wb[0] = 1.75f;
	isp.ccm[2][1] = -0.52f;
	for (int j = 0; j < 8; ++j) {
		isp.zoom = (j & 4) ? 2 : 1;
		isp.turned = j & 1;
		f.bayer = j & 3;
		isp.lsc.on = j % 3 != 0;
		for (int c = 0; c < 3; ++c)
			for (int y = 0; y < 13; ++y) for (int x = 0; x < 17; ++x)
				isp.lsc.gain[c][y][x] = (35 + x*3 + y*2 + c*13) / 60.0f;
		memset(cpu, 0xc2, total);
		memset(gpu, 0xc2, total);
		isp_render_nv12(&isp, &f, (void *)raw, cpu, pitch, cpu+yn, pitch, CAM_W, CAM_H, 0, CAM_H, false);
		CHECK(isp_gpu_params(params, &isp, &f), "parameters %d", j);
		for (int row = 0; row < CAM_H; row += 2)
			for (int x = 0; x < CAM_W; x += 2)
				isp_gpu_pair(raw,params,x,row,gpu,gpu+yn,pitch);
		CHECK(!memcmp(cpu,gpu,total), "RAW10 and both plane pitches, case %d", j);
		try_pixels(raw, &isp, &f, params, tables, cpu, gpu, pitch);
	}
	/* Match draw_card after a real preview conversion, including the short
	 * bar at frame 31, wrap at 32, both crops and untouched row padding. */
	const unsigned frames[] = { 0, 1, 31, 32, 94 };
	for (unsigned j = 0; j < sizeof(frames)/sizeof(*frames); ++j) {
		unsigned bar = frames[j] * 48 % CAM_W;
		isp.zoom = j & 1 ? 2 : 1;
		memset(cpu, 0xc2, total);
		memset(gpu, 0xc2, total);
		params[11] = 123;
		CHECK(isp_gpu_params(params, &isp, &f) && params[11] == 0, "no stale bar");
		params[11] = (int)bar + 1;
		for (unsigned row = 0; row < CAM_H; ++row) {
			for (unsigned x = 0; x < CAM_W; x += 64) {
				unsigned run = CAM_W-x < 64 ? CAM_W-x : 64;
				memset(cpu + row*pitch+x, 90+8*((x/64+5*(row/64))%16), run);
			}
			memset(cpu+row*pitch+bar, 250, CAM_W-bar < 48 ? CAM_W-bar : 48);
		}
		for (int row = 0; row < CAM_H/2; ++row)
			memset(cpu+yn+row*pitch, 128, CAM_W);
		for (int row = 0; row < CAM_H; row += 2)
			for (int x = 0; x < CAM_W; x += 2)
				isp_gpu_pair(raw,params,x,row,gpu,gpu+yn,pitch);
		CHECK(!memcmp(cpu,gpu,total), "grey card with frame %u, both planes and row padding", frames[j]);
		try_pixels(raw, &isp, &f, params, tables, cpu, gpu, pitch);
	}
	isp.zoom = 1.75f;
	CHECK(!isp_gpu_params(params, &isp, &f), "intermediate zoom");
	isp.zoom = 1;
	f.stride--;
	CHECK(!isp_gpu_params(params, &isp, &f), "unknown stride");
	free(tables);
	free(params);
	free(cpu);
	free(gpu);
	free(raw);
}

/* The video pool uses 16:9, video range and 60 x 68 complete groups.
 * The last four thread rows, and row padding in both planes, are untouched.
 * Use the actual CPU video path, not a rescaling of the full-range picture. */
static void
scenario_gpu_video(void)
{
	enum { pitch = 1984, yn = CAM_VIDEO_H*pitch, total = yn + yn/2 };
	struct hakios_camera_frame f = { .width=4000, .height=3000, .stride=5008, .format=1, .black=64 };
	uint32_t *raw = malloc(5008*3000);
	uint8_t *cpu = malloc(total), *gpu = malloc(total);
	int *tables = calloc(CAM_TEXTURE_WORDS, sizeof(int));
	if (!raw || !cpu || !gpu || !tables) abort();
	unsigned seed = 196;
	for (int i = 0; i < 5008*750; ++i) raw[i] = seed = 1664525u*seed + 1013904223u;
	struct isp isp;
	isp_init(&isp);
	isp.digital = 1.38f;
	isp.wb[2] = 2.32f;
	isp.ccm[0][2] = -0.26f;
	for (int c = 0; c < 3; ++c)
		for (int y = 0; y < 13; ++y) for (int x = 0; x < 17; ++x)
			isp.lsc.gain[c][y][x] = (87 + x*2 + y*3 + c*12) / 100.0f;
	CHECK(strstr(cam_vc_source,"tid.y >= 540u") && strstr(cam_vc_source,"16829*rgb") &&
	    !strstr(cam_vc_source,"raw_two") && strstr(cam_ve_source,"raw_two") &&
	    strstr(cam_ve_source,"tid.y >= 540u") && strstr(cam_ve_source,"-24103*sums"), "1080p programs");
	for (int j = 0; j < 10; ++j) {
		isp.zoom = (j & 4 || j == 9) ? 2 : 1;
		isp.turned = j & 1;
		isp.lsc.on = j % 3 != 0;
		f.bayer = j & 3;
		memset(cpu, 0xc2, total);
		memset(gpu, 0xc2, total);
		if (j < 8) {
			enum isp_path path = isp_render_nv12(&isp, &f, (void *)raw, cpu, pitch, cpu+yn, pitch,
			    CAM_VIDEO_W, CAM_VIDEO_H, 0, CAM_VIDEO_H, true);
			CHECK(path == (isp.zoom == 1 ? ISP_NEAREST : ISP_BILINEAR), "16:9 path %d", j);
		} else {
			unsigned bar = j == 8 ? 1872 : 0;
			for (int y = 0; y < CAM_VIDEO_H; ++y) for (unsigned x = 0; x < CAM_VIDEO_W; ++x)
				cpu[y*pitch+x] = x >= bar && x < bar+48 ? 250 : 90+8*((x/64+5*(y/64)) & 15);
			for (int y = 0; y < CAM_VIDEO_H/2; ++y) memset(cpu+yn+y*pitch, 128, CAM_VIDEO_W);
		}
		/* Alternate the layout on the single shared backing store. */
		CHECK(isp_gpu_tables(tables, &isp, &f, false) && isp_gpu_tables(tables, &isp, &f, true),
		    "1080p texture views, case %d", j);
		if (j >= 8) tables[11] = j == 8 ? 1873 : 1;
		void (*program)(const uint32_t *, const int *, int, int, unsigned char *, unsigned char *, int) =
		    cam_program_for(isp.zoom) == CAM_C ? cam_vc : cam_ve;
		for (int row = 0; row < 68*8; ++row) for (int x = 0; x < 60*16; ++x)
			program(raw,tables,x*2,row*2,gpu,gpu+yn,pitch);
		CHECK(!memcmp(cpu,gpu,yn), "420v luma and padding, case %d", j);
		CHECK(!memcmp(cpu+yn,gpu+yn,yn/2), "420v chroma and padding, case %d", j);
		program(NULL,NULL,0,1080,NULL,NULL,0);
	}
	free(tables);
	free(cpu);
	free(gpu);
	free(raw);
}

/* The first picture, and a room too dark to say anything about its light: daylight's gains of this very sensor, not none
 * (a raw picture without them is green). */
static void
scenario_first_white(void)
{
	static struct isp_tuning t = { .refs = 4, .ref = { { 0.9f, 0.4f, 2856 }, { 0.7f, 0.45f, 4000 }, { 0.58f, 0.5f, 5100 }, { 0.5f, 0.6f, 6500 } } };
	struct isp_stats dark = { .cells = 1000, .mean = { 1, 3, 1 } }, grey = { .cells = 1000, .mean = { 90, 100, 45 } };
	struct isp isp;

	isp_init(&isp);
	isp_awb_begin(&isp);
	CHECK(isp.wb[0] == 1 && isp.wb[1] == 1 && isp.wb[2] == 1, "no tuning, nothing known");
	isp.tuning = &t;
	isp_awb(&isp, &dark);
	isp_awb_begin(&isp);
	for (int i = 0; i < 100; i++) {
		CHECK(fabsf(isp.wb[0] - 1 / 0.58f) < 1e-3f && isp.wb[1] == 1 && fabsf(isp.wb[2] - 2) < 1e-3f, "the 5100 K light's gains, call %d", i);
		isp_awb(&isp, &dark);
	}
	for (int i = 0; i < 100; i++) isp_awb(&isp, &grey);
	CHECK(isp.wb[0] < 1.3f, "from there to a lamp's light as before (%.3f)", isp.wb[0]);
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "frames_taken", scenario_frames_taken },
		{ "odd_frames", scenario_odd_frames },
		{ "still_in_pieces", scenario_still_in_pieces },
		{ "no_memory", scenario_no_memory },
		{ "preview4", scenario_preview4 },
		{ "cadence", scenario_cadence },
		{ "continuous", scenario_continuous },
		{ "front", scenario_front },
		{ "wide", scenario_wide },
		{ "gpu", scenario_gpu },
		{ "gpu_video", scenario_gpu_video },
		{ "first_white", scenario_first_white },
	};

	if (argc < 2) {
		for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
			printf("%s\n", scenarios[i].name);
		}
		return 0;
	}
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (strcmp(argv[1], scenarios[i].name) == 0) {
			scenarios[i].run();
			printf("camera_isp_test %s: %d checks, %d failed\n", argv[1], checks, failures);
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
