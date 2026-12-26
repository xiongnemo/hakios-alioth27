// SPDX-License-Identifier: MIT
// All clock readings are monotonic microseconds. Analyse after the queue drains.
#ifndef ARC_CHECK_CADENCE_H
#define ARC_CHECK_CADENCE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

enum { WarmSeconds = 1, SampleSeconds = 6, MaxTicks = 2048 };
enum Result { Pending, Busy, NoDrawable, Failed, Completed };

typedef struct {
	uint64_t arrival, stamp, target, duration, submit, complete;
	enum Result result;
} Tick;

typedef struct {
	unsigned count;
	uint32_t values[MaxTicks];
} Series;

typedef struct {
	unsigned callbacks, busy, noDrawable, failed, submitted, completed, submitInWindow, completeInWindow;
	unsigned gaps, skippedSlots;
	Series interval, linkInterval, targetSpan, duration, missed, submitLag, completionLag;
} Cadence;

static inline int
compare_sample(const void *lhs, const void *rhs)
{
	uint32_t a = *(const uint32_t *)lhs, b = *(const uint32_t *)rhs;
	return (a > b) - (a < b);
}

static inline void
add_sample(Series *s, uint64_t value)
{
	s->values[s->count++] = value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
}

static inline void
sort_samples(Series *s)
{
	qsort(s->values, s->count, sizeof(s->values[0]), compare_sample);
}

static inline unsigned
quantile(const Series *s, unsigned pct)
{
	return s->count ? s->values[(s->count * pct + 99) / 100 - 1] : 0;
}

static inline bool
cadence(Cadence *s, const Tick *ticks, unsigned n, uint64_t start)
{
	uint64_t end = start + SampleSeconds * 1000000;
	const Tick *last = NULL;
	*s = (Cadence){0};
	if (n > MaxTicks) return false;
	for (unsigned i = 0; i < n; ++i) {
		const Tick *t = &ticks[i];
		if (t->arrival < start || t->arrival >= end) continue;
		++s->callbacks;
		if (t->target > t->stamp) add_sample(&s->targetSpan, t->target - t->stamp);
		if (t->duration) add_sample(&s->duration, t->duration);
		if (last) {
			if (t->arrival < last->arrival) return false;
			add_sample(&s->interval, t->arrival - last->arrival);
			if (t->stamp > last->stamp) {
				uint64_t delta = t->stamp - last->stamp;
				add_sample(&s->linkInterval, delta);
				// Estimate extra slots on the display link's own timeline.
				// A policy change can also make a gap. No physical scan count here.
				if (last->target > last->stamp) {
					uint64_t span = last->target - last->stamp;
					uint64_t slots = (delta + span / 2) / span;
					unsigned missed = slots > 1 ? (unsigned)(slots - 1) : 0;
					add_sample(&s->missed, missed);
					s->gaps += missed != 0;
					s->skippedSlots += missed;
				}
			}
		}
		last = t;
		if (t->submit) {
			if (t->submit < t->arrival) return false;
			++s->submitted;
			s->submitInWindow += t->submit < end;
			add_sample(&s->submitLag, t->submit - t->arrival);
		}
		switch (t->result) {
		case Busy: ++s->busy; break;
		case NoDrawable: ++s->noDrawable; break;
		case Completed:
			if (!t->submit || t->complete < t->submit) return false;
			++s->completed;
			s->completeInWindow += t->complete < end;
			add_sample(&s->completionLag, t->complete - t->submit);
			break;
		default: ++s->failed; break;
		}
	}
	return s->callbacks >= 3 && s->completed >= 3 && s->completed == s->submitted &&
	    s->failed == 0 && s->linkInterval.count > 0 && s->targetSpan.count > 0;
}
#endif
