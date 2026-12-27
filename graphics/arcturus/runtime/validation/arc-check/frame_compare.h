// SPDX-License-Identifier: MIT
// Optional 60 Hz A/B/A comparison. Keep raw ticks, including warm-up, without
// printing one line per callback or depending on the app's writable container.
#include <zlib.h>

typedef struct {
	uint64_t acquire, acquired, enqueue, returned;
} Timing;

enum { RawColumns = 11, Chunk = 240 };

// iOS arm64e. Columns of little-endian uint64_t compress better than rows.
// Only called after the worker AND all completion handlers have finished.
static NSString *
raw_ticks(const Tick *ticks, const Timing *times, unsigned count)
{
	if (!count || count > MaxTicks) return nil;
	NSMutableData *data = [NSMutableData dataWithLength:count * RawColumns * sizeof(uint64_t)];
	uint64_t *out = data.mutableBytes;
	if (!out) return nil;
	for (unsigned i = 0; i < count; ++i) {
		const Tick *t = &ticks[i];
		const Timing *m = &times[i];
		uint64_t row[RawColumns] = {t->arrival, t->stamp, t->target, t->duration, m->acquire, m->acquired,
		    m->enqueue, t->submit, m->returned, t->complete, t->result};
		for (unsigned j = 0; j < RawColumns; ++j) out[j * count + i] = row[j];
	}
	uLongf length = compressBound(data.length);
	NSMutableData *payload = [NSMutableData dataWithLength:length];
	if (!payload || compress2(payload.mutableBytes, &length, data.bytes, data.length, Z_BEST_SPEED) != Z_OK) return nil;
	payload.length = length;
	return [payload base64EncodedStringWithOptions:0];
}

static void
dump_ticks(unsigned phase, NSString *payload)
{
	for (NSUInteger i = 0; i < payload.length; i += Chunk) {
		NSRange range = NSMakeRange(i, MIN((NSUInteger)Chunk, payload.length - i));
		report("CMP %c block=%u %s", 'A' + phase, (unsigned)(i / Chunk), [payload substringWithRange:range].UTF8String);
	}
}
