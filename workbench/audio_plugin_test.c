/*
 * Host tests of the audio server's plug-in (components/audio/audio_plugin.c), the file itself included here: what
 * it is given of CoreFoundation, CoreAudio and the Mach clock is this file's (just enough of each), and so are its
 * open(), read(), close(), ioctl() and write(), which reach no device; the HAL's calls are made through the plug-in's own table.
 * Darwin's headers are not on a Linux host: workbench/run.sh builds this against empty ones of the same names
 * (CoreFoundation/CoreFoundation.h, CoreFoundation/CFPlugInCOM.h, CoreAudioTypes/CoreAudioTypes.h, mach/mach_time.h,
 * sys/ioccom.h) in a directory of its own, with -Wno-multichar for the HAL's four-character constants.
 *
 *   audio_plugin_test               the scenarios' names
 *   audio_plugin_test SCENARIO      one scenario a process
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>                  /* (_IOW, for sys/board/audio.h: Darwin's sys/ioccom.h has it) */
#include <sys/types.h>
#include <unistd.h>

/* ---- what the plug-in needs of Darwin's headers ------------------------------------------------ */

#define __unused        __attribute__((unused))

typedef uint8_t UInt8;
typedef uint32_t UInt32;
typedef int32_t SInt32;
typedef uint64_t UInt64;
typedef float Float32;
typedef double Float64;
typedef unsigned char Boolean;
typedef SInt32 OSStatus;
typedef SInt32 HRESULT;
typedef UInt32 ULONG;
typedef void *LPVOID;
typedef const void *CFTypeRef;
typedef const struct test_cfstring *CFStringRef;       /* the characters themselves, NUL-terminated */
typedef const void *CFDictionaryRef, *CFAllocatorRef, *CFPropertyListRef;
typedef struct {
	UInt8 bytes[16];
} CFUUIDBytes;
typedef CFUUIDBytes REFIID;
typedef const CFUUIDBytes *CFUUIDRef;
#define S_OK                    0
#define E_NOINTERFACE           ((HRESULT)0x80000004)
#define kCFStringEncodingUTF8   0x08000100
#define CFSTR(s)                ((CFStringRef)(s))

typedef struct {
	Float64 mMinimum, mMaximum;
} AudioValueRange;
typedef struct {
	Float64 mSampleRate;
	UInt32 mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel,
	    mReserved;
} AudioStreamBasicDescription;
typedef struct {
	Float64 mSampleTime;
	UInt64 mHostTime;
	Float64 mRateScalar;
	UInt64 mWordClockTime;
	UInt8 mSMPTETime[24];
	UInt32 mFlags, mReserved;
} AudioTimeStamp;
#define kAudioFormatLinearPCM                   0x6c70636d      /* 'lpcm' */
#define kAudioFormatFlagIsSignedInteger         (1u << 2)
#define kAudioFormatFlagIsPacked                (1u << 3)

/* UUIDs: each one asked for kept here, so that CFEqual() can tell them from strings */
static CFUUIDBytes uuids[16];
static unsigned uuid_count;

static CFUUIDRef
uuid_of(const CFUUIDBytes *bytes)
{
	for (unsigned i = 0; i < uuid_count; i++) {
		if (memcmp(&uuids[i], bytes, sizeof(*bytes)) == 0) {
			return &uuids[i];
		}
	}
	if (uuid_count == sizeof(uuids) / sizeof(uuids[0])) {
		abort();
	}
	uuids[uuid_count] = *bytes;
	return &uuids[uuid_count++];
}

static CFUUIDRef
CFUUIDGetConstantUUIDWithBytes(CFAllocatorRef allocator, ...)
{
	CFUUIDBytes b;
	va_list ap;

	(void)allocator;
	va_start(ap, allocator);
	for (int i = 0; i < 16; i++) {
		b.bytes[i] = (UInt8)va_arg(ap, int);
	}
	va_end(ap);
	return uuid_of(&b);
}

static CFUUIDRef
CFUUIDCreateFromUUIDBytes(CFAllocatorRef allocator, CFUUIDBytes bytes)
{
	(void)allocator;
	return uuid_of(&bytes);
}

#define IUnknownUUID CFUUIDGetConstantUUIDWithBytes(NULL, 0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46)

static Boolean
CFEqual(CFTypeRef a, CFTypeRef b)
{
	bool a_uuid = (const CFUUIDBytes *)a >= uuids && (const CFUUIDBytes *)a < uuids + 16;
	bool b_uuid = (const CFUUIDBytes *)b >= uuids && (const CFUUIDBytes *)b < uuids + 16;

	return a_uuid || b_uuid ? a == b : strcmp(a, b) == 0;
}

static int retained;            /* CFRetain()s less CFRelease()s of strings */

static CFTypeRef
CFRetain(CFTypeRef object)
{
	retained++;
	return object;
}

static void
CFRelease(CFTypeRef object)
{
	bool uuid = (const CFUUIDBytes *)object >= uuids && (const CFUUIDBytes *)object < uuids + 16;

	retained -= !uuid;
}

static CFStringRef
CFStringCreateWithCString(CFAllocatorRef allocator, const char *text, UInt32 encoding)
{
	(void)allocator;
	(void)encoding;
	return (CFStringRef)strdup(text);
}

#ifdef HAKIOS_IOS27
/* The only CF dictionary used here is the codec's one numeric MCCs entry. */
typedef const int *CFNumberRef;
static const int kCFNumberIntType = 1, kCFTypeDictionaryKeyCallBacks = 2, kCFTypeDictionaryValueCallBacks = 3;

static CFNumberRef
CFNumberCreate(__unused CFAllocatorRef allocator, int type, const int *n)
{
	static int number;

	if (type != kCFNumberIntType) {
		abort();
	}
	number = *n;
	return CFRetain(&number);
}

static CFDictionaryRef
CFDictionaryCreate(__unused CFAllocatorRef allocator, const void **keys, const void **values, int count,
    __unused const void *key_callbacks, __unused const void *value_callbacks)
{
	static int channels;

	if (count != 1 || strcmp(keys[0], "MaxInputChannelCount") != 0) {
		abort();
	}
	channels = *(CFNumberRef)values[0];
	return &channels;
}
#endif

static const char *
CFStringGetCStringPtr(CFStringRef string, UInt32 encoding)
{
	(void)encoding;
	return (const char *)string;
}

/* the Mach clock: Apple's arm64 timebase (24 MHz: 125/3 ns a tick), at whatever the scenario says */
typedef struct {
	uint32_t numer, denom;
} mach_timebase_info_data_t;
static UInt64 now_ticks = 1000000;

static int
mach_timebase_info(mach_timebase_info_data_t *info)
{
	info->numer = 125;
	info->denom = 3;
	return 0;
}

static UInt64
mach_absolute_time(void)
{
	return now_ticks;
}

/* ---- the devices it opens: none; what it gives the kernel's audio device by ioctl, kept ------------ */

#define FAKE_SINK       1000    /* the file descriptor /dev/hakios-audio is given as */
static int ioctls;
static uint32_t ioctl_below, ioctl_muted;
static char said_text[16384];

#define kAudioTimeStampHostTimeValid 2u
#define FAKE_ACTUATOR 1002
static const char *startup = "";
static bool actuator_present, short_mix;
static int __unused
sysctlbyname(const char *name, void *out, size_t *size, void *in, size_t count)
{
	if (strcmp(name, "kern.bootargs") || in || count || *size <= strlen(startup)) return -1;
	*size = strlen(startup) + 1;
	memcpy(out, startup, *size);
	return 0;
}

#define FAKE_MIC        1001
static unsigned mic_opens, mic_reads, mic_closes;
static bool mic_opened;
static int mic_flags, mic_open_error, mic_read_error;
static size_t mic_available, mic_consumed;
#ifdef HAKIOS_IOS27
static const int16_t *mic_scratch;
#endif

/* Distinct, entirely synthetic samples, including both signs. */
static int16_t
test_sample(size_t index)
{
	return (int16_t)((int)(index % 257) - 128);
}

static int
test_open(const char *path, int flags, ...)
{
	if (actuator_present && !strcmp(path, "/dev/hakios-haptic")) return FAKE_ACTUATOR;
	if (strcmp(path, "/dev/hakios-mic") == 0) {
		mic_opens++;
		mic_flags = flags;
		if (mic_open_error || mic_opened) {
			errno = mic_open_error ? mic_open_error : EBUSY;
			return -1;
		}
		mic_opened = true;
		return FAKE_MIC;
	}
	if (strcmp(path, "/dev/hakios-audio") == 0) {
		return FAKE_SINK;
	}
	errno = ENOENT;
	return -1;
}

static ssize_t
test_read(int fd, void *data, size_t size)
{
	int16_t *samples = data;
	size_t n = size / sizeof(*samples);

	mic_reads++;
	if (fd != FAKE_MIC || !mic_opened || size % sizeof(*samples) != 0) {
		abort();
	}
#ifdef HAKIOS_IOS27
	mic_scratch = samples;
#endif
	if (mic_read_error) {
		errno = mic_read_error;
		return -1;
	}
	if (n > mic_available) {
		n = mic_available;
	}
	for (size_t i = 0; i < n; i++) {
		samples[i] = test_sample(mic_consumed++);
	}
	mic_available -= n;
	return (ssize_t)(n * sizeof(*samples));
}

static int
test_close(int fd)
{
	if (fd != FAKE_MIC || !mic_opened) {
		abort();
	}
	mic_closes++;
	mic_opened = false;
	return 0;
}

static int
test_ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	const uint32_t *v;

	va_start(ap, request);
	v = va_arg(ap, const uint32_t *);
	va_end(ap);
	if (fd != FAKE_SINK) {
		errno = EBADF;
		return -1;
	}
	ioctls++;
	ioctl_below = v[0];
	ioctl_muted = v[1];
	/* (the kernel's own check: drivers/board/audio.c) */
	return v[0] > 120 * 8 ? (errno = EINVAL, -1) : 0;
}

static ssize_t
test_write(int fd, const void *data, size_t size)
{
	if (fd == 2) {
		size_t have = strlen(said_text);

		if (have + size < sizeof(said_text)) {
			memcpy(said_text + have, data, size);
			said_text[have + size] = 0;
		}
		return write(2, data, size);
	}
	if (fd == FAKE_ACTUATOR) return short_mix ? (ssize_t)size - 2 : (ssize_t)size;
	return fd == FAKE_SINK ? (ssize_t)size : (errno = EBADF, -1);
}

#define open            test_open
#define read            test_read
#define close           test_close
#define ioctl           test_ioctl
#define write           test_write
#include "../components/audio/audio_plugin.c"
#undef open
#undef read
#undef close
#undef ioctl
#undef write

/* ---- the HAL's side ----------------------------------------------------------------------------- */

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

static int changes;             /* the PropertiesChanged() the plug-in told */

static OSStatus
properties_changed(AudioServerPlugInHostRef the_host, AudioObjectID object, UInt32 count,
    const AudioObjectPropertyAddress *addresses)
{
	(void)the_host;
	(void)object;
	(void)addresses;
	changes += (int)count;
	return 0;
}

static const AudioServerPlugInHostInterface host_interface = { .PropertiesChanged = properties_changed };

/* the plug-in as the HAL has it: the factory's answer, and Initialize() called */
static AudioServerPlugInDriverRef
plugin(void)
{
	AudioServerPlugInDriverRef d = HakiosAudio_Create(NULL, kAudioServerPlugInTypeUUID);

	if (d == NULL || (*d)->Initialize(d, &host_interface) != 0) {
		printf("FAIL: the plug-in does not start\n");
		exit(1);
	}
	return d;
}

static OSStatus
set_float(AudioServerPlugInDriverRef d, UInt32 selector, Float32 value)
{
	AudioObjectPropertyAddress a = { selector, kAudioObjectPropertyScopeGlobal, 0 };

	return (*d)->SetPropertyData(d, OBJECT_SPEAKER_VOLUME, 0, &a, 0, NULL, sizeof(value), &value);
}

static Float32
get_float(AudioServerPlugInDriverRef d, UInt32 selector, Float32 in)
{
	AudioObjectPropertyAddress a = { selector, kAudioObjectPropertyScopeGlobal, 0 };
	Float32 value = in;
	UInt32 size = 0;

	if ((*d)->GetPropertyData(d, OBJECT_SPEAKER_VOLUME, 0, &a, 0, NULL, sizeof(value), &size, &value) != 0 ||
	    size != sizeof(value)) {
		return -1000;
	}
	return value;
}

/* ---- scenarios ---------------------------------------------------------------------------------- */

/*
 * The speaker's volume: what is set reaches the kernel in eighths of a dB under the loudest, 48 dB from top to
 * bottom, 0 as silence. A value that is not a number -- as a scalar, in decibels, or to be converted -- is
 * silence, not the loudest the kernel allows, and what is read back is then a number.
 */
static void
scenario_volume(void)
{
	AudioServerPlugInDriverRef d = plugin();
	Float32 v;

	CHECK(set_float(d, kAudioLevelControlPropertyScalarValue, 0.5f) == 0, "scalar 0.5");
	CHECK(ioctls == 1 && ioctl_below == 192 && !ioctl_muted, "0.5: %d ioctls, below %u, muted %u", ioctls, ioctl_below,
	    ioctl_muted);
	CHECK(set_float(d, kAudioLevelControlPropertyDecibelValue, -100) == 0, "-100 dB");
	CHECK(ioctl_below == 384 && ioctl_muted, "-100 dB: below %u, muted %u", ioctl_below, ioctl_muted);
	CHECK(set_float(d, kAudioLevelControlPropertyDecibelValue, INFINITY) == 0, "+inf dB");
	CHECK(ioctl_below == 0 && !ioctl_muted, "+inf dB: below %u, muted %u", ioctl_below, ioctl_muted);

	CHECK(set_float(d, kAudioLevelControlPropertyScalarValue, NAN) == 0, "scalar NaN");
	CHECK(ioctl_muted && ioctl_below == 384, "scalar NaN: below %u, muted %u (the loudest is below 0, not muted)",
	    ioctl_below, ioctl_muted);
	v = get_float(d, kAudioLevelControlPropertyScalarValue, 0);
	CHECK(v == 0, "scalar NaN: read back as %f", v);
	v = get_float(d, kAudioLevelControlPropertyDecibelValue, 0);
	CHECK(v == -48, "scalar NaN: read back as %f dB", v);

	CHECK(set_float(d, kAudioLevelControlPropertyScalarValue, 1) == 0, "scalar 1");
	CHECK(ioctl_below == 0 && !ioctl_muted, "1: below %u, muted %u", ioctl_below, ioctl_muted);
	CHECK(set_float(d, kAudioLevelControlPropertyDecibelValue, NAN) == 0, "NaN dB");
	CHECK(ioctl_muted && ioctl_below == 384, "NaN dB: below %u, muted %u", ioctl_below, ioctl_muted);
	v = get_float(d, kAudioLevelControlPropertyScalarValue, 0);
	CHECK(v == 0, "NaN dB: read back as %f", v);

	v = get_float(d, kAudioLevelControlPropertyConvertScalarToDecibels, NAN);
	CHECK(v == -48, "NaN converted to %f dB", v);
	v = get_float(d, kAudioLevelControlPropertyConvertDecibelsToScalar, NAN);
	CHECK(v == 0, "NaN dB converted to %f", v);
	v = get_float(d, kAudioLevelControlPropertyConvertDecibelsToScalar, -24);
	CHECK(v == 0.5f, "-24 dB converted to %f", v);
	CHECK(changes == 2 * 6, "%d properties said changed", changes);
}

static unsigned
times_said(const char *what)
{
	unsigned n = 0;

	for (const char *p = said_text; (p = strstr(p, what)) != NULL; p += strlen(what)) {
		n++;
	}
	return n;
}

/*
 * The speaker plays; the actuator (the haptics, a device of its own with an output of its own) starts and stops in
 * the middle of it. What the speaker has played is still counted from its own start, and the line at its stop says
 * so; only the speaker is said to play.
 */
static void
scenario_speaker_and_actuator(void)
{
	AudioServerPlugInDriverRef d = plugin();
	static int16_t samples[2 * 4800];

	CHECK(mic_opens == 0, "initialization must leave the microphone closed");
	CHECK((*d)->StartIO(d, OBJECT_SPEAKER, 1) == 0, "the speaker starts");
	for (int i = 0; i < 10; i++) {
		CHECK((*d)->DoIOOperation(d, OBJECT_SPEAKER, OBJECT_SPEAKER_OUTPUT, 1, kAudioServerPlugInIOOperationWriteMix, 4800, NULL,
		    samples, NULL) == 0, "the speaker's mix");
	}
	CHECK((*d)->StartIO(d, OBJECT_ACTUATOR, 2) == 0, "the actuator starts");
	CHECK((*d)->DoIOOperation(d, OBJECT_ACTUATOR, OBJECT_ACTUATOR_OUTPUT, 2, kAudioServerPlugInIOOperationWriteMix, 4800, NULL,
	    samples, NULL) == 0, "the actuator's mix");
	CHECK((*d)->StopIO(d, OBJECT_ACTUATOR, 2) == 0, "the actuator stops");
	for (int i = 0; i < 10; i++) {
		CHECK((*d)->DoIOOperation(d, OBJECT_SPEAKER, OBJECT_SPEAKER_OUTPUT, 1, kAudioServerPlugInIOOperationWriteMix, 4800, NULL,
		    samples, NULL) == 0, "the speaker's mix");
	}
	CHECK(written == 20 * 4800 && refused == 0, "the speaker: %llu frames written, %llu refused", (unsigned long long)written,
	    (unsigned long long)refused);
	CHECK((*d)->StopIO(d, OBJECT_SPEAKER, 1) == 0, "the speaker stops");
	CHECK(mic_opens == 0 && mic_reads == 0 && mic_closes == 0, "playback must not access the microphone");
	CHECK(strstr(said_text, "stopped after 2.00 s (0 frames") != NULL, "the speaker's line at its stop");
	CHECK(times_said("hakios: audio: playing\n") == 1, "said to play %u times", times_said("hakios: audio: playing\n"));
}

/* The HAL asks for interleaved frames. Verify every channel and the entire
 * silent tail, including a short read after the 4096-frame scratch boundary. */
static void
check_input(AudioServerPlugInDriverRef d, UInt32 client, UInt32 frames, UInt32 expected)
{
	static int16_t samples[4099 * CODEC_CHANNELS];
	size_t from = mic_consumed;
	bool correct = true;

	memset(samples, 0x55, sizeof(samples));
	CHECK((*d)->DoIOOperation(d, OBJECT_CODEC, OBJECT_CODEC_INPUT, client, kAudioServerPlugInIOOperationReadInput,
	    frames, NULL, samples, NULL) == 0, "the HAL reads the codec");
	CHECK(mic_consumed - from == expected, "expected %u frames from the device", expected);
	for (UInt32 i = 0; i < frames; i++) {
		int16_t want = i < expected ? test_sample(from + i) : 0;

		for (UInt32 c = 0; c < CODEC_CHANNELS; c++) {
			correct &= samples[i * CODEC_CHANNELS + c] == want;
		}
	}
	CHECK(correct, "the same mono input on all channels, silence after the last available frame");
#ifdef HAKIOS_IOS27
	if (mic_scratch != NULL) {
		bool cleared = true;

		for (size_t i = 0; i < 4096; i++) {
			cleared &= mic_scratch[i] == 0;
		}
		CHECK(cleared, "the mono scratch must not retain samples between I/O calls");
	}
#endif
}

static void
scenario_codec(void)
{
	AudioServerPlugInDriverRef d = plugin();
	AudioObjectPropertyAddress a = { kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, 0 };
	AudioStreamBasicDescription format = { 0 };
	UInt32 size = 0;

	CHECK((*d)->GetPropertyData(d, OBJECT_CODEC_INPUT, 0, &a, 0, NULL, sizeof(format), &size, &format) == 0 &&
	    size == sizeof(format) && format.mSampleRate == 48000 && format.mBitsPerChannel == 16 &&
	    format.mChannelsPerFrame == CODEC_CHANNELS && format.mBytesPerFrame == 2 * CODEC_CHANNELS, "codec PCM format");
#ifdef HAKIOS_IOS27
	CFDictionaryRef channels = NULL;

	a.mSelector = CUSTOM_MAX_INPUT_CHANNELS;
	CHECK((*d)->GetPropertyData(d, OBJECT_CODEC, 0, &a, 0, NULL, sizeof(channels), &size, &channels) == 0 &&
	    size == sizeof(channels) && channels && *(const int *)channels == 4 && CODEC_CHANNELS == 4,
	    "MCCs and the stream must both advertise four channels");
	if (channels) {
		CFRelease(channels);
	}
#else
	CHECK(CODEC_CHANNELS == 1, "legacy codec stays mono");
#endif
	CHECK(!mic_opens, "property queries do not open input");
	CHECK((*d)->StartIO(d, OBJECT_CODEC, 11) == 0 && mic_opened && mic_opens == 1, "first input opens");
	CHECK((mic_flags & O_ACCMODE) == O_RDONLY && (mic_flags & O_NONBLOCK), "read-only, nonblocking input");
#ifdef HAKIOS_IOS27
	CHECK(mic_flags & O_CLOEXEC, "the microphone descriptor must not survive exec");
#endif
	CHECK((*d)->StartIO(d, OBJECT_CODEC, 12) == 0 && mic_opens == 1, "second input shares the open");
	mic_available = 4097;
	check_input(d, 11, 4099, 4097);
	CHECK((*d)->StopIO(d, OBJECT_CODEC, 11) == 0 && !mic_closes && mic_opened, "one client is still listening");
	mic_available = 3;
	check_input(d, 12, 8, 3);
	check_input(d, 12, 8, 0);
	mic_read_error = EAGAIN;
	check_input(d, 12, 8, 0);
	CHECK((*d)->StopIO(d, OBJECT_CODEC, 12) == 0 && !mic_opened && mic_closes == 1, "last input closes");
#ifdef HAKIOS_IOS27
	CHECK(times_said("the microphone stops:") == 1 && !strstr(said_text, "peak "),
	    "the microphone reports stopping without logging audio levels");
#endif
}

static void
scenario_codec_denied(void)
{
	AudioServerPlugInDriverRef d = plugin();

	mic_open_error = EACCES;
	mic_available = 8;
	CHECK((*d)->StartIO(d, OBJECT_CODEC, 11) == 0 && mic_opens == 1 && !mic_opened, "denied device");
	check_input(d, 11, 8, 0);
	CHECK((*d)->StopIO(d, OBJECT_CODEC, 11) == 0 && !mic_reads && !mic_closes, "no descriptor to read or close");
	mic_open_error = 0;
	CHECK((*d)->StartIO(d, OBJECT_CODEC, 12) == 0 && mic_opens == 2 && mic_opened, "new session retries");
	check_input(d, 12, 8, 8);
	CHECK((*d)->StopIO(d, OBJECT_CODEC, 12) == 0 && mic_closes == 1 && !mic_opened, "successful session closed");
	check_input(d, 12, 8, 0);
	CHECK(mic_reads == 1, "no further device read after close");
}

static void
scenario_tap_trace(void)
{
	startup = "haptic=5 haptic_trace=1";
	actuator_present = true;
	AudioServerPlugInDriverRef d = plugin();
	AudioServerPlugInIOCycleInfo cycle = {0};
	int16_t buf[96] = { -257 };
#define MIX() (*d)->DoIOOperation(d, OBJECT_ACTUATOR, OBJECT_ACTUATOR_OUTPUT, 7, \
	kAudioServerPlugInIOOperationWriteMix, 96, &cycle, buf, NULL)
	CHECK(MIX() == 0, "outside the session");
	CHECK((*d)->StartIO(d, OBJECT_ACTUATOR, 7) == 0 && (*d)->StopIO(d, OBJECT_ACTUATOR, 7) == 0, "no calls");
	CHECK(strstr(said_text, "hpt: run=1 mixes=0 zero=0 over256=0") &&
	    strstr(said_text, "outside_total=1 nonzero_outside_total=1"), "report a write before start separately");
	(*d)->StartIO(d, OBJECT_ACTUATOR, 7);
	buf[0] = 0;
	CHECK(MIX() == 0, "quiet mix");
	(*d)->StopIO(d, OBJECT_ACTUATOR, 7);
	CHECK(strstr(said_text, "hpt: run=2 mixes=1 zero=1 over256=0"), "silent callback");
	(*d)->StartIO(d, OBJECT_ACTUATOR, 7);
	(*d)->StartIO(d, OBJECT_ACTUATOR, 8);
	now_ticks += 24000;
	buf[0] = -256;
	CHECK(MIX() == 0, "under threshold");
	(*d)->StopIO(d, OBJECT_ACTUATOR, 8);
	CHECK(!strstr(said_text, "hpt: run=3"), "second client leaving does not end the run");
	now_ticks += 24000;
	buf[48] = -257;
	cycle.mOutputTime.mFlags = kAudioTimeStampHostTimeValid;
	cycle.mOutputTime.mHostTime = now_ticks + 120000;
	short_mix = true;
	CHECK(MIX() == 0, "first crossing");
	short_mix = false;
	CHECK(MIX() == 0, "another crossing");
	(*d)->StopIO(d, OBJECT_ACTUATOR, 7);
	CHECK(strstr(said_text, "hpt: run=3 mixes=3 zero=0 over256=2 nofd=0 short=1 err=0") &&
	    strstr(said_text, "mix_us=1000 nonzero_us=1000 over_us=2000 offset=48 valid=1 ahead_us=6000"), "first timing");
	(*d)->StartIO(d, OBJECT_ACTUATOR, 7);
	cycle.mOutputTime.mHostTime = now_ticks - 72000;
	CHECK(MIX() == 0, "late callback");
	(*d)->StopIO(d, OBJECT_ACTUATOR, 7);
	CHECK(strstr(said_text, "offset=48 valid=1 ahead_us=-2000"), "negative lead survives");
#undef MIX
}

static void
scenario_tap_off(void)
{
	startup = "foo_haptic_trace=1 haptic_trace=10";
	AudioServerPlugInDriverRef d = plugin();
	(*d)->StartIO(d, OBJECT_ACTUATOR, 7);
	(*d)->StopIO(d, OBJECT_ACTUATOR, 7);
	CHECK(!strstr(said_text, "hpt:"), "opt in by whole word only");
}

int
main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(void); } scenarios[] = {
		{ "volume", scenario_volume },
		{ "tap_trace", scenario_tap_trace }, { "tap_off", scenario_tap_off },
		{ "speaker_and_actuator", scenario_speaker_and_actuator },
		{ "codec", scenario_codec },
		{ "codec_denied", scenario_codec_denied },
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
			printf("audio_plugin_test %s: %d checks, %d failed\n", argv[1], checks, failures);
			return failures ? 1 : 0;
		}
	}
	fprintf(stderr, "no scenario %s\n", argv[1]);
	return 2;
}
