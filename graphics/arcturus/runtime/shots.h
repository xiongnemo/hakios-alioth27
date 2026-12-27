/* SPDX-License-Identifier: MIT
 *
 * metal_shots=PROCESS (a diagnostic): the pictures a process makes, step by step, as files beside its shader cache for
 * init/to_bench.c. Alone: colour attachment 0 as each render pass left it. With metal_shots_cb=FROM[-TO]: every draw of
 * those command buffers (numbered as they are made; the others' passes as before) -- what it was given (the bound buffers' bytes, the fragment
 * textures) and every colour attachment after it. A copy after a draw ends the pass and the next draw loads what is
 * there, so a pass drawn in tiles must be kept out of it: metal_fb=sysmem:PROCESS beside this.
 * Each file: "ARCSHOT1", the text's length (32 bits), the text, then a blob per "blob" line of it: its bytes and its
 * packed bytes (32 bits each) and the packed bytes, runs of 64-bit words (darwin/tools/arc-shots.py).
 */
#ifndef HAKIOS_SHOTS_H
#define HAKIOS_SHOTS_H

#define HM_SHOT_SIDE    1024
#define HM_SHOT_BLOBS   48
#define HM_SHOT_BUFFER  65536u

struct hm_shot {
	unsigned enc, draw, count;
	char text[6000];
	size_t used;
	struct { arcturus_engine_texture *tex; id<MTLBuffer> buffer; uint64_t offset; uint32_t length; } blob[HM_SHOT_BLOBS];
};

static int hm_shots;                    /* 0 off, 1 each pass, 2 besides the draws of command buffers hm_shot_from to hm_shot_to */
static unsigned hm_shot_from, hm_shot_to, hm_shot_cbs;

/* RenderBox's own words for what it was asked to draw: every display list handed to an RBDrawable, beside the pictures
 * (list-N.txt, N in the order asked) */
static void
hm_shot_list(id drawable, SEL sel, id list)
{
	static unsigned asked;
	const char *dir = getenv("ARCTURUS_ENGINE_CACHE");
	char path[512];
	const unsigned n = __atomic_add_fetch(&asked, 1, __ATOMIC_RELAXED);
	FILE *f;

	if (dir == NULL || n > 600 || list == nil) return;
	snprintf(path, sizeof(path), "%s/list-%05u.txt", dir, n);
	if ((f = fopen(path, "w")) == NULL) return;
	@autoreleasepool {
		NSString *what = nil, *label = [drawable respondsToSelector:@selector(label)] ? [drawable label] : nil;

		@try {
			what = [list debugDescription];
		} @catch (id e) {
			what = @"(raised)";
		}
		fprintf(f, "%s label=%s next command buffer %u\n%s\n", sel_getName(sel), label != nil ? [[label description] UTF8String] : "-",
			__atomic_load_n(&hm_shot_cbs, __ATOMIC_RELAXED) + 1, what != nil ? [what UTF8String] : "(nil)");
	}
	fclose(f);
}

static void
hm_shot_hook(void)
{
	Class c = objc_getClass("RBDrawable");
	SEL two = sel_getUid("renderDisplayList:flags:"), four = sel_getUid("renderDisplayList:sourceRect:destinationOffset:flags:"),
	    items = sel_getUid("renderItems:flags:");
	Method m;

	if (c == Nil) {
		hm_print("metal-shots: no RBDrawable here\n");
		return;
	}
	if ((m = class_getInstanceMethod(c, two)) != NULL) {
		void (*was)(id, SEL, id, unsigned long) = (void *)method_getImplementation(m);
		method_setImplementation(m, imp_implementationWithBlock(^(id self, id list, unsigned long flags) {
			hm_shot_list(self, two, list);
			was(self, two, list, flags);
		}));
	}
	if ((m = class_getInstanceMethod(c, four)) != NULL) {
		void (*was)(id, SEL, id, CGRect, CGPoint, unsigned long) = (void *)method_getImplementation(m);
		method_setImplementation(m, imp_implementationWithBlock(^(id self, id list, CGRect source, CGPoint offset, unsigned long flags) {
			hm_shot_list(self, four, list);
			was(self, four, list, source, offset, flags);
		}));
	}
	if ((m = class_getInstanceMethod(c, items)) != NULL) {
		void (*was)(id, SEL, id, unsigned long) = (void *)method_getImplementation(m);
		method_setImplementation(m, imp_implementationWithBlock(^(id self, id list, unsigned long flags) {
			for (id item in list) {
				if ([item respondsToSelector:sel_getUid("displayList")])
					hm_shot_list(self, items, ((id (*)(id, SEL))objc_msgSend)(item, sel_getUid("displayList")));
			}
			was(self, items, list, flags);
		}));
	}
	hm_print("metal-shots: RBDrawable's display lists are written down\n");
}

static void
hm_shot_setup(void)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		char v[96];

		if (!hm_boot_arg_value("metal_shots=", v, sizeof(v)) || getprogname() == NULL || strcmp(v, getprogname()) != 0) return;
		hm_shots = 1;
		if (hm_boot_arg_value("metal_shots_cb=", v, sizeof(v))) {
			const int n = sscanf(v, "%u-%u", &hm_shot_from, &hm_shot_to);

			if (n >= 1) hm_shots = 2;
			if (n == 1) hm_shot_to = hm_shot_from;
		}
		if (hm_shots == 2) hm_print("metal-shots: every draw of command buffers %u to %u, every pass of the others\n", hm_shot_from, hm_shot_to);
		else hm_print("metal-shots: every pass\n");
		hm_shot_hook();
	});
}

static void
hm_shot_say(struct hm_shot *s, const char *format, ...)
{
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(s->text + s->used, sizeof(s->text) - s->used, format, ap);
	va_end(ap);
	if (n > 0) s->used = MIN(s->used + (size_t)n, sizeof(s->text) - 1);
}

/* TEXTURE as it is at this point of CB, copied on the GPU */
static void
hm_shot_image(struct hm_shot *s, arcturus_engine_device *device, arcturus_engine_cb *cb, arcturus_engine_texture *texture, unsigned level,
    unsigned slice, const char *what, unsigned slot)
{
	arcturus_engine_texture *copy = NULL;

	if (texture == NULL) return;
	const unsigned w = arcturus_engine_texture_width(texture), h = arcturus_engine_texture_height(texture), f = arcturus_engine_texture_format(texture);

	if (s->count < HM_SHOT_BLOBS && level == 0 && slice == 0 && w <= HM_SHOT_SIDE && h <= HM_SHOT_SIDE && arcturus_engine_texture_samples(texture) == 1) {
		copy = arcturus_engine_texture_new(device, 2, f, w, h, 5);
		if (copy != NULL && arcturus_engine_cb_blit(cb, texture, 0, 0, 0, w, h, copy, 0, 0, 0, w, h, 0) != 0) {
			arcturus_engine_texture_free(copy);
			copy = NULL;
		}
	}
	hm_shot_say(s, "%s %s%u id=%llu %ux%u format=%u level=%u slice=%u\n", copy != NULL ? "blob texture" : "texture", what, slot,
		    (unsigned long long)arcturus_engine_texture_resource_id(texture), w, h, f, level, slice);
	if (copy != NULL) s->blob[s->count++].tex = copy;
}

static void
hm_shot_bytes(struct hm_shot *s, id<MTLBuffer> buffer, uint64_t offset, const char *what, unsigned slot)
{
	if (buffer == nil || s->count >= HM_SHOT_BLOBS || offset >= [buffer length] || [buffer contents] == NULL) return;
	const uint32_t length = (uint32_t)MIN((uint64_t)HM_SHOT_BUFFER, (uint64_t)[buffer length] - offset);

	hm_shot_say(s, "blob buffer %s%u offset=%llu bytes=%u of=%llu\n", what, slot, (unsigned long long)offset, length,
		    (unsigned long long)[buffer length]);
	s->blob[s->count].buffer = [buffer retain];
	s->blob[s->count].offset = offset;
	s->blob[s->count++].length = length;
}

/* runs of one 64-bit word and words as they are: a 32-bit count each, the top bit for a run. OUT holds SIZE + SIZE / 8 + 16 */
static uint32_t
hm_shot_pack(const uint8_t *in, uint32_t size, uint8_t *out)
{
	const uint32_t words = size / 8;
	uint32_t at = 0, n = 0;

	while (at < words) {
		uint32_t run = 1, c;

		while (at + run < words && memcmp(in + 8 * (size_t)at, in + 8 * (size_t)(at + run), 8) == 0) run++;
		if (run >= 3) {
			c = run | 0x80000000u;
			memcpy(out + n, &c, 4);
			memcpy(out + n + 4, in + 8 * (size_t)at, 8);
			n += 12;
			at += run;
			continue;
		}
		const uint32_t from = at;
		while (at < words && !(at + 2 < words && memcmp(in + 8 * (size_t)at, in + 8 * (size_t)(at + 1), 8) == 0 &&
				       memcmp(in + 8 * (size_t)at, in + 8 * (size_t)(at + 2), 8) == 0)) at++;
		c = at - from;
		memcpy(out + n, &c, 4);
		memcpy(out + n + 4, in + 8 * (size_t)from, 8 * (size_t)c);
		n += 4 + 8 * c;
	}
	memcpy(out + n, in + 8 * (size_t)words, size % 8);
	return n + size % 8;
}

static void
hm_shot_write(struct hm_shot *s, unsigned cb)
{
	const char *dir = getenv("ARCTURUS_ENGINE_CACHE");
	char path[512];
	FILE *f = NULL;

	if (dir != NULL) {
		snprintf(path, sizeof(path), "%s/shot-%05u-%02u-%04u.bin", dir, cb, s->enc, s->draw);
		f = fopen(path, "wb");
		if (f == NULL) {
			static unsigned told;
			if (told++ < 3) hm_print("metal-shots: no file (errno %d)\n", errno);
		}
	}
	const uint32_t text = (uint32_t)s->used;
	if (f != NULL) {
		fwrite("ARCSHOT1", 1, 8, f);
		fwrite(&text, 4, 1, f);
		fwrite(s->text, 1, text, f);
	}
	for (unsigned i = 0; i < s->count; i++) {
		uint32_t size = s->blob[i].length;
		const uint8_t *bytes = NULL;
		uint8_t *rows = NULL;

		if (s->blob[i].tex != NULL && f != NULL) {
			arcturus_engine_texture *t = s->blob[i].tex;
			const unsigned w = arcturus_engine_texture_width(t), h = arcturus_engine_texture_height(t);
			const uint32_t row = w * arcturus_engine_texture_bytes_per_pixel(t);

			size = row * h;
			rows = calloc(1, size);
			if (rows != NULL && arcturus_engine_texture_read(t, 0, 0, w, h, rows, row) != 0) {
				free(rows);
				rows = NULL;
			}
			bytes = rows;
		} else if (s->blob[i].buffer != nil) {
			bytes = (const uint8_t *)[s->blob[i].buffer contents] + s->blob[i].offset;
		}
		if (f != NULL) {
			uint8_t *packed = bytes != NULL ? malloc((size_t)size + size / 8 + 16) : NULL;
			const uint32_t sizes[2] = { packed != NULL ? size : 0, packed != NULL ? hm_shot_pack(bytes, size, packed) : 0 };

			fwrite(sizes, 4, 2, f);
			fwrite(packed, 1, sizes[1], f);
			free(packed);
		}
		free(rows);
		if (s->blob[i].tex != NULL) arcturus_engine_texture_free(s->blob[i].tex);
		[s->blob[i].buffer release];
	}
	if (f != NULL) fclose(f);
	free(s);
}
#endif
