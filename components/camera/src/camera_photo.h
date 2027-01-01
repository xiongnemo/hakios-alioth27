/* Bounded photo timings. The service keys events by sample time and
 * CameraUI by request and capture result. No key is retained as an object, sent to
 * the other process or logged. Each process has its own ordinal numbers. */
#ifndef HAKIOS_CAMERA_PHOTO_H
#define HAKIOS_CAMERA_PHOTO_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

static bool
capture_trace_option(const char *args, const char *key)
{
	bool found = false;
	while (*args) {
		args += strspn(args, " \t");
		size_t n = strcspn(args, " \t"), k = strlen(key);
		if (n >= k && !memcmp(args, key, k) && (n == k || args[k] == '=')) {
			if (found || n != k + 2 || args[k] != '=' || args[k + 1] != '1') return false;
			found = true;
		}
		args += n;
	}
	return found;
}

static inline bool photo_trace_option(const char *args) { return capture_trace_option(args, "cam_photo_trace"); }
static inline bool video_trace_option(const char *args) { return capture_trace_option(args, "cam_video_trace"); }

#ifdef HAKIOS_IOS27
#include "camera_live_options.h"

static bool
capture_option_read(const char *key, bool (*asked)(const char *, const char *))
{
	char args[2048] = "";
	size_t n = sizeof(args) - 1;
	struct stat st;
	return !sysctlbyname("kern.bootargs", args, &n, NULL, 0) && asked(args, key) &&
	    !stat(HAKIOS_CAMERA_DEVICE, &st) && S_ISCHR(st.st_mode) &&
	    st.st_uid == HAKIOS_CAMERA_LOAN_UID && (st.st_mode & 0777) == 0600;
}
static inline bool capture_option_enabled(const char *key) { return capture_option_read(key, capture_trace_option); }
static inline bool capture_option_default(const char *key) { return capture_option_read(key, preview_live_word); }
static inline bool photo_trace_enabled(void) { return capture_option_enabled("cam_photo_trace"); }
static inline bool video_trace_enabled(void) { return capture_option_enabled("cam_video_trace"); }
#endif

/* At most eight timings per process. There is no oldest/nearest-frame
 * fallback. If the graph retimes a sample, skip the unmatched event.
 * Never hold this lock across a log, getter or another graph callback. */
enum photo_event { PHOTO_BEGIN, PHOTO_GNR, PHOTO_ENCODE, PHOTO_ENCODED, PHOTO_CAPTURED, PHOTO_LOCAL, PHOTO_CANCEL };
struct photo_time {
	uint64_t key, start, middle, cpu_us;
	uintptr_t capture;
	unsigned number;
	bool gnr, overlap;
};

static uint64_t photo_until;
#define PHOTO_WINDOW_NS UINT64_C(30000000000)

static struct photo_time
photo_record_at(enum photo_event event, uint64_t key, uint64_t now, uintptr_t capture, uint64_t cpu_us)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static struct photo_time shots[8];
	static unsigned count;
	struct photo_time result = { 0 };
	if (!key || !now) return result;
	pthread_mutex_lock(&lock);
	unsigned i = 0;
	while (i < count && shots[i].key != key) i++;
	/* The controller can receive a capture without the optional early notification. */
	if (i == count && count < sizeof(shots) / sizeof(*shots) &&
	    (event == PHOTO_BEGIN || event == PHOTO_CAPTURED || event == PHOTO_CANCEL)) {
		shots[i] = (struct photo_time){ .key = event == PHOTO_CANCEL ? 0 : key, .number = ++count,
		    .start = event == PHOTO_BEGIN ? now : 0, .middle = event == PHOTO_CAPTURED ? now : 0,
		    .capture = capture };
		result = shots[i];
	} else if (i < count) {
		struct photo_time *s = &shots[i];
		if (now >= s->start && now >= s->middle) {
			if (event == PHOTO_CANCEL || event == PHOTO_BEGIN) {
				/* A failed capture or a reused request address cannot yield a reliable save time. */
				if (event == PHOTO_CANCEL) result = *s;
				s->key = s->capture = 0;
			} else if (event == PHOTO_GNR && !s->gnr && !s->middle) {
				s->gnr = true;
				result = *s;
			} else if ((event == PHOTO_ENCODE || event == PHOTO_CAPTURED) && !s->middle) {
				s->middle = now;
				s->capture = capture;
				if (event == PHOTO_ENCODE) {
					s->cpu_us = cpu_us;
					for (unsigned j = 0; j < count; ++j) {
						struct photo_time *other = &shots[j];
						if (other != s && other->key && other->middle &&
						    now <= other->middle + PHOTO_WINDOW_NS)
							s->overlap = other->overlap = true;
					}
				}
				result = *s;
			} else if ((event == PHOTO_ENCODED && s->middle) ||
			    (event == PHOTO_LOCAL && capture && capture == s->capture)) {
				/* Another input can extend the global lookup window.
				 * Never revive this shot's expired encoder interval. */
				if (event != PHOTO_ENCODED || now - s->middle <= PHOTO_WINDOW_NS)
					result = *s;
				s->key = s->capture = 0;
			}
		}
	}
	if (result.number && (event == PHOTO_ENCODE || event == PHOTO_ENCODED)) {
		uint64_t latest = 0;
		for (i = 0; i < count; ++i)
			if (shots[i].key && shots[i].middle > latest) latest = shots[i].middle;
		__atomic_store_n(&photo_until, latest ? latest + PHOTO_WINDOW_NS : 0, __ATOMIC_RELEASE);
	}
	pthread_mutex_unlock(&lock);
	return result;
}

static inline struct photo_time
photo_record(enum photo_event event, uint64_t key, uint64_t now, uintptr_t capture)
{
	return photo_record_at(event, key, now, capture, UINT64_MAX);
}

static inline struct photo_time
photo_mark(enum photo_event event, uint64_t key, uint64_t now)
{
	return photo_record(event, key, now, 0);
}

static inline double
photo_ms(uint64_t now, uint64_t from)
{
	return (double)(now - from) / 1e6;
}

#endif
