/*
 * The phone's cameras as Darwin's capture stack wants them: a FigCaptureDevice with two FigCaptureStreams,
 * the wide camera as the back camera and the front one as the front camera, made for mediaserverd's
 * BWFigCaptureDeviceVendor in place of the device Apple's H10ISP.mediacapture makes of the iPhone's ISP
 * (part of libhakios-media.dylib; inject_media.c gives the vendor our device's create function when
 * the kernel has a camera: cam=5).
 *
 * Both are CoreMedia "derived objects" (CMDerivedObjectCreate): a table of functions for the base
 * class (properties) and one for the device or stream class, as H10ISP's are laid out in Darwin 16.5:
 *   device  RequestStreams, RelinquishStreams (and a processing session and Pearl calibration, not here)
 *   stream  Start, Stop, AddAttachmentsToSampleBuffer
 * A stream's frames go to the capture graph through the blocks it is given in its property
 * "VideoOutputHandlers" ({ output: { PixelBufferHandler: ^(CVPixelBufferRef, CMTime) } }), for the
 * outputs "VideoOutputConfigurations" describes (the graph's own buffer pools) and "VideoOutputsEnabled"
 * switches on. A frame: read from the kernel's /dev/hakios-camera (RAW10), made into a picture by
 * camera_isp.c (exposure, white balance kept to the sensor's reference lights, the colour matrix and
 * lens shading of the camera's own tuning, gamma, zoom), one pixel buffer for each output, with the
 * metadata the graph keeps its frame statistics and its zoom by. The kernel gives one sensor's frames
 * at a time: a stream that starts stops the other's frames and has the kernel change sensors.
 *
 * The formats the streams offer are named as the iPhone X's cameras' are in CMCapture's
 * D22/AVCaptureSession.plist (FigCaptureStreamFormats, by the sensor sizes and frame rates the plist
 * matches them by), so that their AVCaptureDevice formats and session presets resolve: the pictures
 * are scaled from the sensor's frames to whatever size is asked for.
 *
 * The shutter: StillImageCaptureNow asks for one frame of the whole sensor on the StillImage output
 * (the time machine's TimeMachineSuspendNow/ResumeNow are taken and ignored). Focus, where there is
 * a lens motor (the wide camera's): by contrast, continuous, and on the window a tap gives (af_frame()).
 *
 * Everything asked of the device and the streams that is not answered here is said in mediaserverd's
 * log ("hakios: camera: ..."), once per property.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <ctype.h>
#include <sys/stat.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "camera_isp.h"
#include "../../../include/board/camera_map.h"
#include "../../../include/board/cpu_mhz.h"
#ifdef HAKIOS_IOS27
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include "camera_zoom.h"
#include "camera_gpu_live.h"
extern void hakios_photo_given(CMTime pts, uint64_t requested);
#ifdef __APPLE__
extern void hakios_video_given(uint32_t, uint32_t, uint32_t, bool, CMTime);
#endif
#endif

void hakios_camera_say(const char *format, ...) __attribute__((format(printf, 1, 2)));

void
hakios_camera_say(const char *format, ...)
{
	char line[400];
	va_list ap;
	int n = snprintf(line, sizeof(line), "hakios: camera: ");

	va_start(ap, format);
	n += vsnprintf(line + n, sizeof(line) - (size_t)n, format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2) {
		n = sizeof(line) - 2;
	}
	line[n++] = '\n';
	write(2, line, (size_t)n);
}
#define say hakios_camera_say

/* ---- CoreMedia's derived objects, as Darwin 16.5 lays them out ---------------------------------------- */

typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef const void *CMBaseClassID;

struct base_class {
	uint64_t        version;
	uint64_t        storage_size;
	Boolean         (*equal)(CMBaseObjectRef, CMBaseObjectRef);
	OSStatus        (*invalidate)(CMBaseObjectRef);
	void            (*finalize)(CMBaseObjectRef);
	CFStringRef     (*copy_debug_description)(CMBaseObjectRef);
	OSStatus        (*copy_property)(CMBaseObjectRef, CFStringRef, CFAllocatorRef, void *);
	OSStatus        (*set_property)(CMBaseObjectRef, CFStringRef, CFTypeRef);
	OSStatus        (*notification_barrier)(CMBaseObjectRef);
	const void *    protocols;
	const void *    reserved;
};
struct device_class {
	uint64_t        version;                /* 3 */
	void *          processing_session_create;
	OSStatus        (*request_streams)(CMBaseObjectRef, CFArrayRef, CFDictionaryRef);
	OSStatus        (*relinquish_streams)(CMBaseObjectRef, CFArrayRef, CFDictionaryRef);
	void *          pearl_calibration;
};
struct stream_class {
	uint64_t        version;                /* 2 */
	OSStatus        (*start)(CMBaseObjectRef);
	OSStatus        (*stop)(CMBaseObjectRef);
	OSStatus        (*add_attachments)(CMBaseObjectRef, CMSampleBufferRef, CFDictionaryRef);
};
struct vtable {
	const void *    reserved;
	const struct base_class *base;
	const void *    derived;
};

#define ERR_PARAM               (-12780)
#define ERR_NOT_AVAILABLE       (-12783)
#define ERR_UNSUPPORTED         (-12782)

static OSStatus (*derived_create)(CFAllocatorRef, const struct vtable *, CMBaseClassID, CMBaseObjectRef *);
static void *(*derived_storage)(CMBaseObjectRef);
static CMBaseClassID (*device_class_id)(void);
static CMBaseClassID (*stream_class_id)(void);
static CFStringRef port_back;           /* kFigCapturePortType_BackFacingCamera */
static CFStringRef port_front;          /* kFigCapturePortType_FrontFacingCamera */
static CFStringRef port_wide;           /* kFigCapturePortType_BackFacingSuperWideCamera (the iPhones with one: else NULL) */

/*
 * The frames' metadata: what H10ISP's stream attaches to every frame (a dictionary under
 * kFigCaptureSampleBufferAttachmentKey_MetadataDictionary, through the stream's
 * AddAttachmentsToSampleBuffer when the graph defers it), and what the capture device keeps its frame
 * statistics of. -[BWFrameStatisticsByPortType updateWithFrameMetadata:updateFocusDistance:] counts
 * a frame only for a buffer that has it, and -[BWFigVideoCaptureDevice
 * _stillImageCaptureInProgressSubstateForFrameStatisticsByPortType:...] puts a standard photograph
 * off until more than four frames have been counted (then only while AFStatus is 2, a coarse focus
 * scan): without it the shutter's capture was put off on every frame (the retry in
 * _updateStateUsingVideoSampleBuffer:fromCaptureStream:), for ever, and StillImageCaptureNow never
 * came. The dictionary goes on the pixel buffer too, and mutable, as the ISP's does: FigImageControl_Focus
 * (the device's camera controls, on every frame once the sample buffer has metadata) reads it from
 * the pixel buffer with no check that it is there -- CFDictionaryGetValue(NULL, ...): mediaserverd
 * died of SIGSEGV -- and adds its own keys to it. The keys are CoreMedia's; the values come from the
 * frame's header and our ISP's levels, in Apple's units where they are known (the exposure in seconds,
 * gains with 256 for 1x); lux and SNR are rough.
 */
enum {
	MD_PORT, MD_PTS, MD_EXPOSURE, MD_AGC, MD_ISP_DGAIN, MD_SENSOR_DGAIN, MD_ISO_BASE, MD_FRAME_RATE, MD_LUX, MD_SNR,
	MD_AF_STATUS, MD_FOCUSING, MD_AE_STABLE, MD_AE_LOCKED, MD_AWB_STABLE, MD_AWB_LOCKED, MD_AF_LOCKED, MD_ZOOM, MD_KEYS
};
static const char *const md_names[MD_KEYS] = {
	"kFigCaptureStreamMetadata_PortType", "kFigCaptureSampleBufferAttachmentKey_OriginalPresentationTimeStamp",
	"kFigCaptureStreamMetadata_ExposureTime", "kFigCaptureStreamMetadata_AGC", "kFigCaptureStreamMetadata_ispDGain",
	"kFigCaptureStreamMetadata_sensorDGain", "kFigCaptureStreamMetadata_ISOBase", "kFigCaptureStreamMetadata_CurrentFrameRate",
	"kFigCaptureStreamMetadata_LuxLevel", "kFigCaptureStreamMetadata_NormalizedSNR", "kFigCaptureStreamMetadata_AFStatus",
	"kFigCaptureStreamMetadata_FocusingMethod", "kFigCaptureStreamMetadata_AEStable", "kFigCaptureStreamMetadata_AELocked",
	"kFigCaptureStreamMetadata_AWBStable", "kFigCaptureStreamMetadata_AWBLocked", "kFigCaptureStreamMetadata_AFLocked",
	"kFigCaptureStreamMetadata_ZoomFactor",
};
static CFStringRef md_key[MD_KEYS];
static CFStringRef md_attachment;       /* kFigCaptureSampleBufferAttachmentKey_MetadataDictionary */

static bool
find_functions(void)
{
	CFStringRef *port;

	derived_create = dlsym(RTLD_DEFAULT, "CMDerivedObjectCreate");
	derived_storage = dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
	device_class_id = dlsym(RTLD_DEFAULT, "FigCaptureDeviceGetClassID");
	stream_class_id = dlsym(RTLD_DEFAULT, "FigCaptureStreamGetClassID");
	port = dlsym(RTLD_DEFAULT, "kFigCapturePortType_BackFacingCamera");
	port_back = port != NULL ? *port : NULL;
	port = dlsym(RTLD_DEFAULT, "kFigCapturePortType_FrontFacingCamera");
	port_front = port != NULL ? *port : NULL;
	port = dlsym(RTLD_DEFAULT, "kFigCapturePortType_BackFacingSuperWideCamera");
	port_wide = port != NULL ? *port : NULL;
	port = dlsym(RTLD_DEFAULT, "kFigCaptureSampleBufferAttachmentKey_MetadataDictionary");
	md_attachment = port != NULL ? *port : NULL;
	for (int i = 0; i < MD_KEYS; i++) {
		port = dlsym(RTLD_DEFAULT, md_names[i]);
		md_key[i] = port != NULL ? *port : NULL;
		if (md_key[i] == NULL) {
			say("%s is not there: the frames' metadata go without it", md_names[i]);
		}
	}
	if (md_attachment == NULL || md_key[MD_PORT] == NULL) {
		say("kFigCaptureSampleBufferAttachmentKey_MetadataDictionary or the port's key is not there: frames without "
		    "metadata, and the shutter will wait for ever");
		md_attachment = NULL;
	}
	if (derived_create == NULL || derived_storage == NULL || device_class_id == NULL || stream_class_id == NULL || port_back == NULL ||
	    port_front == NULL) {
		say("CoreMedia's or CMCapture's functions are not there: no camera");
		return false;
	}
	return true;
}

/* ---- what is asked and not answered: said once per name ------------------------------------------- */

static CFMutableSetRef said_names;
static pthread_mutex_t said_lock = PTHREAD_MUTEX_INITIALIZER;

static void
say_value(const char *what, CFStringRef key, CFTypeRef value)
{
	char name[160] = "?", text[300] = "";

	CFStringGetCString(key, name, sizeof(name), kCFStringEncodingUTF8);
	if (value != NULL) {
		CFStringRef d = CFCopyDescription(value);

		CFStringGetCString(d, text, sizeof(text), kCFStringEncodingUTF8);
		CFRelease(d);
		for (char *c = text; *c; c++) {
			*c = *c == '\n' ? ' ' : *c;
		}
	}
	say("%s %s%s%s", what, name, value ? " = " : "", text);
}

static void
say_once(const char *what, CFStringRef key, CFTypeRef value)
{
	CFStringRef tag = CFStringCreateWithFormat(NULL, NULL, CFSTR("%s %@"), what, key);

	pthread_mutex_lock(&said_lock);
	if (said_names == NULL) {
		said_names = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
	}
	bool first = !CFSetContainsValue(said_names, tag);

	CFSetAddValue(said_names, tag);
	pthread_mutex_unlock(&said_lock);
	CFRelease(tag);
	if (first) {
		say_value(what, key, value);
	}
}

/* ---- numbers and dictionaries ---------------------------------------------------------------------- */

static CFNumberRef
number_i(int64_t v)
{
	return CFNumberCreate(NULL, kCFNumberSInt64Type, &v);
}

static CFNumberRef
number_f(double v)
{
	return CFNumberCreate(NULL, kCFNumberDoubleType, &v);
}

static void
put(CFMutableDictionaryRef d, const char *key, CFTypeRef value)
{
	CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);

	CFDictionarySetValue(d, k, value);
	CFRelease(k);
	CFRelease(value);
}

static CFDictionaryRef
new_dict(void)
{
	return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static bool
key_is(CFStringRef key, const char *name)
{
	char buffer[128];

	return CFStringGetCString(key, buffer, sizeof(buffer), kCFStringEncodingUTF8) && strcmp(buffer, name) == 0;
}

/* ---- what the device and the stream say they have ---------------------------------------------------- */

/*
 * The capture stack asks only for the properties an object lists in its "SupportedPropertiesDictionary"
 * ({ name: { PropertyType, ReadWriteStatus } }). Listed here: what is answered, and what is taken
 * (and, for now, mostly not acted on) without failing the graph that sets it.
 */
struct prop {
	const char *name, *type, *access;
};

static const struct prop stream_props[] = {
	{ "PortType", "String", "ReadOnly" }, { "UniqueID", "String", "ReadOnly" }, { "NonLocalizedName", "String", "ReadOnly" },
#ifdef HAKIOS_IOS27
	{ "ModuleInfo", "Collection", "ReadOnly" },             /* (cameras[].module_sensor_id) */
#endif
	{ "SupportedFormatsArray", "Collection", "ReadOnly" }, { "FocalLength", "Number", "ReadOnly" },
	{ "LensFNumber", "Number", "ReadOnly" }, { "PixelSize", "Number", "ReadOnly" },
	{ "MaxZoomFactor", "Number", "ReadOnly" }, { "SupportedColorSpaces", "Collection", "ReadOnly" },
	{ "HasAutoFocusPositionSensor", "Boolean", "ReadOnly" }, { "Clock", "Clock", "ReadOnly" },
	{ "FormatIndex", "Number", "ReadWrite" }, { "MinimumFrameRate", "Number", "ReadWrite" }, { "MaximumFrameRate", "Number", "ReadWrite" },
	{ "MaximumAllowedFrameRate", "Number", "ReadWrite" }, { "VideoOutputConfigurations", "Collection", "ReadWrite" },
	{ "VideoOutputsEnabled", "Collection", "ReadWrite" }, { "VideoOutputHandlers", "Collection", "WriteOnly" },
	{ "DeferAdditionOfAttachments", "Boolean", "ReadWrite" }, { "TorchLevel", "Number", "ReadWrite" },
	{ "HighCurrentTorchEnabled", "Boolean", "ReadWrite" }, { "ColorSpace", "Number", "ReadWrite" }, { "ZoomFactor", "Number", "ReadWrite" },
	{ "ExposureBias", "Number", "ReadWrite" }, { "DeviceOrientation", "Number", "ReadWrite" }, { "FlashMode", "Number", "ReadWrite" },
	{ "StillImageCaptureNow", "Collection", "WriteOnly" }, { "LockAENow", "Boolean", "WriteOnly" }, { "UnlockAENow", "Boolean", "WriteOnly" },
	{ "LockAWBNow", "Boolean", "WriteOnly" }, { "UnlockAWBNow", "Boolean", "WriteOnly" }, { "MaxIntegrationTime", "Number", "ReadWrite" },
	{ "AEMaxGain", "Number", "ReadWrite" }, { "AEMinGain", "Number", "ReadWrite" }, { "FaceDetectionEnabled", "Boolean", "ReadWrite" },
	{ "VideoRecordingInProgress", "Boolean", "ReadWrite" }, { "MemoryPoolID", "Number", "ReadWrite" },
	{ "ChromaNoiseReductionEnabled", "Boolean", "ReadWrite" }, { "TemporalNoiseReductionEnabled", "Boolean", "ReadWrite" },
	{ "MultipleOutputSupportEnabled", "Boolean", "ReadWrite" }, { "VideoOutputsColorInfo", "Collection", "ReadWrite" },
	{ "RegionOfInterestForCameraControls", "Collection", "ReadWrite" }, { "AEMeteringMode", "Number", "ReadWrite" },
	{ "MaxFrameCoalescingDuration", "Number", "ReadWrite" }, { "LimitAERange", "Boolean", "ReadWrite" },
	{ "TimeMachineSuspendNow", "Boolean", "WriteOnly" }, { "TimeMachineResumeNow", "Boolean", "WriteOnly" },
	/* focus (the wide camera's lens motor; see af_frame()) */
	{ "AutoFocusNow", "Collection", "WriteOnly" }, { "ContinuousAutoFocusNow", "Collection", "WriteOnly" },
	{ "FocusNow", "Collection", "WriteOnly" }, { "PeakTrackingFocusNow", "Collection", "WriteOnly" },
	{ "LockAFNow", "Boolean", "WriteOnly" }, { "ManualFocusNow", "Collection", "WriteOnly" },
	{ "AFWindowParams", "Collection", "ReadWrite" }, { "AutoFocusMode", "Number", "ReadWrite" },
}, device_props[] = {
	{ "StreamArray", "Collection", "ReadOnly" }, { "Clock", "Clock", "ReadOnly" }, { "ClientIsActive", "Boolean", "ReadWrite" },
	{ "SupportedSynchronizedStreamsGroups", "Collection", "ReadOnly" }, { "MemoryPoolID", "Number", "ReadWrite" },
};

static CFDictionaryRef
supported(const struct prop *p, size_t n)
{
	CFMutableDictionaryRef all = (CFMutableDictionaryRef)new_dict();

	for (size_t i = 0; i < n; i++) {
		CFMutableDictionaryRef one = (CFMutableDictionaryRef)new_dict();

		put(one, "PropertyType", CFStringCreateWithCString(NULL, p[i].type, kCFStringEncodingUTF8));
		put(one, "ReadWriteStatus", CFStringCreateWithCString(NULL, p[i].access, kCFStringEncodingUTF8));
		put(all, p[i].name, one);
	}
	return all;
}

/*
 * A stream format as the plist's matches it (csu_resolveFormatIndexForNamedStreamFormat): the sensor's
 * size, the frame rate ("MaxFrameRate", compared exactly), SIFR ("SIFREnabled", iOS 26/27), the front-end
 * scaler's output where the plist's format is an FES one; and the crop the picture is taken from (0: all
 * of the sensor), which the scalers' and the still image's native sizes are as well.
 */
struct fmt {
	int             width, height, fps;
	bool            sifr;
	int             fes_width, fes_height, crop_width, crop_height;
};
#define FORMATS 3

/* ---- the formats ----------------------------------------------------------------------------------- */

#define PF_420F         0x34323066      /* '420f' */
#define PF_420V         0x34323076      /* '420v' */
#define PF_BGRA         0x42475241      /* 'BGRA' */

static CFDictionaryRef
output_info(int width, int height)
{
	CFMutableDictionaryRef o = (CFMutableDictionaryRef)new_dict();
	CFNumberRef pf[3] = { number_i(PF_420F), number_i(PF_420V), number_i(PF_BGRA) };
	CFArrayRef pfs = CFArrayCreate(NULL, (const void **)pf, 3, &kCFTypeArrayCallBacks);

	for (int i = 0; i < 3; i++) {
		CFRelease(pf[i]);
	}
	put(o, "SupportedPixelFormats", pfs);
	put(o, "NativeWidth", number_i(width));
	put(o, "NativeHeight", number_i(height));
	put(o, "MaxDownscaleFactor", number_f(32));
	put(o, "MaxScaleFactor", number_f(1));
	put(o, "MinScaleFactor", number_f(1.0 / 32));
	put(o, "OutputWidthAlignmentRequirement", number_i(16));
	return o;
}

static CFDictionaryRef
format(const struct fmt *spec, bool binned, double fov)
{
	CFMutableDictionaryRef f = (CFMutableDictionaryRef)new_dict(), outputs = (CFMutableDictionaryRef)new_dict();
	CMVideoFormatDescriptionRef fd = NULL;
	int sensor_width = spec->width, sensor_height = spec->height, max_fps = spec->fps;
	int crop_width = spec->crop_width ? spec->crop_width : sensor_width;
	int crop_height = spec->crop_height ? spec->crop_height : sensor_height;
	int scaler_width = spec->fes_width ? spec->fes_width : crop_width;
	int scaler_height = spec->fes_height ? spec->fes_height : crop_height;

	CMVideoFormatDescriptionCreate(NULL, PF_420F, sensor_width, sensor_height, NULL, &fd);
	if (fd != NULL) {
		put(f, "FormatDescription", fd);
	}
	put(f, "VideoMinFrameRate", number_f(2));
	put(f, "VideoMaxFrameRate", number_f(max_fps));
	put(f, "VideoIsBinned", CFRetain(binned ? kCFBooleanTrue : kCFBooleanFalse));
	put(f, "VideoBinningFactorHorizontal", number_i(binned ? 2 : 1));
	put(f, "VideoBinningFactorVertical", number_i(binned ? 2 : 1));
	put(f, "VideoFieldOfView", number_f(fov));
	put(f, "VideoMinIntegrationTime", number_i(100));
	put(f, "VideoMaxIntegrationTime", number_i(1000000 / 15));
	put(f, "VideoRawBitDepth", number_i(10));
	put(f, "VideoMaxWidth", number_i(sensor_width));
	put(f, "VideoMaxHeight", number_i(sensor_height));
	put(f, "Experimental", CFRetain(kCFBooleanFalse));
	put(f, "SensorWidth", number_i(sensor_width));
	put(f, "SensorHeight", number_i(sensor_height));
	put(f, "ISOBase", number_f(32));
	put(f, "DefaultAEMaxGain", number_f(64));

	/*
	 * The sensor crop geometry the capture-graph builder reads off this format to resolve non-zero
	 * output dimensions (confirmed by a hook: -[FigCaptureSourceVideoFormat sensorCropDimensions] /
	 * postGDCCropDimensions] return these). Everything spans the full sensor: no GDC crop.
	 */
	put(f, "SensorCropWidth", number_i(crop_width));
	put(f, "SensorCropHeight", number_i(crop_height));
	put(f, "PreGDCSensorCropWidth", number_i(crop_width));
	put(f, "PreGDCSensorCropHeight", number_i(crop_height));
	put(f, "PostGDCCropWidth", number_i(crop_width));
	put(f, "PostGDCCropHeight", number_i(crop_height));
	put(f, "GeometricDistortionCorrectedNativeWidth", number_i(crop_width));
	put(f, "GeometricDistortionCorrectedNativeHeight", number_i(crop_height));
	/* (iOS 26/27: what the plist's format is matched on besides the sizes and the frame rate) */
	if (spec->sifr) {
		put(f, "SIFREnabled", CFRetain(kCFBooleanTrue));
	}
	if (spec->fes_width) {
		put(f, "FrontEndScalerOutputWidth", number_i(spec->fes_width));
		put(f, "FrontEndScalerOutputHeight", number_i(spec->fes_height));
	}

	put(outputs, "PrimaryScaler", output_info(scaler_width, scaler_height));
	put(outputs, "SecondaryScaler", output_info(scaler_width, scaler_height));
	put(outputs, "StillImage", output_info(crop_width, crop_height));
	put(f, "SupportedOutputs", outputs);
	return f;
}

/* ---- the stream ------------------------------------------------------------------------------------- */

#define HELD    3               /* the moving pictures kept from the pool after they are given (see deliver) */

struct output {
	const char *    name;
	CFDictionaryRef config;                 /* from VideoOutputConfigurations */
	bool            enabled;
	void *          handler;                /* a block: ^(CVPixelBufferRef, CMTime) */
	bool            said_shape;
	uint64_t        delivered, refused;
	CVPixelBufferRef held[HELD];            /* the pictures given last, kept from the pool (see deliver) */
	unsigned        held_next;
	bool            said_pool;
	bool            said_lock;
};

static void let_go(struct output *out);

#define OUTPUTS 3
static const char *const output_names[OUTPUTS] = { "PrimaryScaler", "SecondaryScaler", "StillImage" };

#define MAX_ZOOM        16              /* (the most the iPhone X's wide camera zooms digitally) */

/*
 * The device's cameras, a stream each, as the iPhone X's are in CMCapture's D22/AVCaptureSession.plist
 * (its devices' uniqueIDs, and the stream formats its formats and presets are matched to by sensor size
 * and frame rate). Which of the phone's sensors is the back camera and which the front one is the
 * board's (camera { } darwin-sensor and darwin-front), and so is whether a sensor's pictures are upside down:
 * the kernel says it in every frame's header. It gives one sensor's frames at a time; a stream's frames
 * start with its own sensor's (see worker()).
 */

static const struct camera {
	bool            front;          /* the front camera (else the back one) */
	const char      *name, *unique_id;
	double          focal_length, f_number, pixel_size, fov;
	struct fmt      formats[FORMATS];       /* those there are (width 0 after the last) */
	/*
	 * The camera module's sensor, as ModuleInfo's "sensorID" (0: not answered). cameracaptured looks it up
	 * in CMCapture.framework/<the identity's model>/CameraSetup.plist (TuningParameters, "0x0503") for the
	 * camera's tuning and its camera information. Without it the camera had no information at all: no
	 * BaseZoomFactor, read as 0, which the preview stitcher divides by, so the preview's crop was NaN, the
	 * Preview Scaler's picture 16x16 and every transfer -21774 (a dark preview).
	 */
	uint32_t        module_sensor_id;
	/*
	 * The zoom the camera's own picture is at, in the units the graph asks in (ZoomFactor). With the identity an
	 * iPhone 11, Camera.app sees a dual wide camera: 1.0 is the ultra-wide's picture, and its "1x" asks the wide
	 * camera for 2.0 -- which was taken as a digital zoom of 2 on the wide sensor: every picture, the photograph too,
	 * the middle quarter of the sensor, and the preview made the slow way, bilinearly between cells, at 9 a second
	 * (28.11). 0: 1.
	 */
	double          base_zoom;
	/* The K40's module behind it: its number in the kernel's frames (Android's: 0 main, 1 front, 2 ultra-wide), its chip. */
	uint32_t        sensor;
	const char      *chip;
} cameras[] = {
#ifdef HAKIOS_IOS27
	/*
	 * Darwin 26/27: the identity is an iPhone 11 (iPhone12,1), so the formats are N104's, from
	 * CMCapture.framework/N104/AVCaptureSession.plist: "Photo", "Video-FullSensor-FES-30" (1080p and 720p at
	 * 30 and the High preset), "Video-60" (back) or "Video-30" (front: UHD). None of D22's would match.
	 */
	{ false, "Back Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:0", 4.25, 1.8, 1.4, 68.0,
	  { { 4224, 3168, 60, true, 0, 0, 4032, 3024 }, { 4224, 3168, 30, true, 2304, 1728, 4224, 2376 },
	    { 4224, 2384, 60, true, 0, 0, 4224, 2376 } }, 0x0503, CAMERA_WIDE_BASE,  /* N104's DefaultSensorIDs; the ultra-wide's 0.5x */
	  0, "IMX582" },
	{ true, "Front Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:1", 2.71, 2.2, 1.0, 70.0,
	  { { 4032, 3024, 30, true, 0, 0, 4032, 3024 }, { 4032, 3024, 30, true, 2112, 1584, 4032, 2268 },
	    { 4032, 2272, 30, true, 0, 0, 4032, 2268 } }, 0x0514, 1.0, 1, "S5K3T2" },
	/*
	 * N104's second rear camera: the same plist's, whose "Back Ultra Wide Camera" has a sensor of 3024 lines in the
	 * formats it takes over from the back camera, and a front-end scaler of 1648. Lens 1 of sensor 0x0372, 1.54 mm, and no
	 * actuator (CameraSetup.plist). The field of view is the iPhone's too, 106 degrees across; the K40's own, by its maker's
	 * 119 corner to corner, is within a degree or two of it. Published on its own, never as a constituent of a dual
	 * camera: the device names no synchronized streams, and CMCapture disables the dual one for that.
	 */
	{ false, "Back Ultra Wide Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:5", 1.54, 2.4, 1.0, 106.0,
	  { { 4224, 3024, 30, true, 0, 0, 4032, 3024 }, { 4224, 3024, 30, true, 2304, 1648, 4224, 2376 },
	    { 4224, 2384, 60, true, 0, 0, 4224, 2376 } }, 0x0372, 1.0, 2, "IMX355" },
#else
	{ false, "Back Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:0", 4.0, 1.8, 1.22, 65.0,
	  { { 4032, 3024, 30 }, { 4224, 2376, 60 } } },        /* "Photo", "Video-60" */
	{ true, "Front Camera", "com.apple.avfoundation.avcapturedevice.built-in_video:1", 2.87, 2.2, 1.0, 70.0,
	  { { 3088, 2320, 30 }, { 3840, 2160, 30 } } },        /* "Photo", "Video-30" */
#endif
};

#define CAMERAS ((int)(sizeof(cameras) / sizeof(cameras[0])))

/* the kernel's sensor whose frames a camera shows: the board's; a phone with no front camera gives the back one's */
static uint32_t
sensor_of(const struct camera *camera, const struct hakios_camera_frame *head)
{
	return camera->front && head->darwin_front != HAKIOS_CAMERA_NONE ? head->darwin_front : head->darwin_back;
}

struct stream {
#ifdef HAKIOS_IOS27
	CFDictionaryRef other_configs;
	unsigned zoom_mode, zoom_lines, zoom_reads;
	bool photo_trace;
	bool video_trace, gpu_video;
	uint64_t photo_requested;
#endif
	CFArrayRef      formats;
	CFDictionaryRef supported;
	CFDictionaryRef colour_info;    /* from VideoOutputsColorInfo */
	CFDictionaryRef metadata;       /* the last frame's (frame_metadata()), for a buffer that has none of its own */
	pthread_mutex_t metadata_lock;  /* (not `lock': AddAttachmentsToSampleBuffer may come while a frame is given out) */
	unsigned        stills_wanted;  /* photographs asked for by StillImageCaptureNow, not yet given */
	int             format_index;
	double          min_fps, max_fps;
	float           zoom;           /* ZoomFactor: the picture is the middle 1/zoom of the sensor each way */
	float           zoom_asked;     /* ...and the ZoomFactor itself, in the graph's units (base_zoom) */
	double          base_zoom;      /* cameras[].base_zoom, but where the ultra-wide is a camera of its own: then each camera's is 1 */
	const struct camera *camera;
	CFStringRef     port;
	bool            preview4;
	unsigned        ae30, gpu_preview;
	uint64_t        render_wall, render_busy, render_cpu_ns;
	unsigned        render_four;    /* complete conversions during this timing window */
	bool            kona_live;      /* K40 private service, one leased sensor at a time */
	bool            switchable;     /* more than one module: one is asked for before the first read of every open */
	bool            af_now;         /* a focus asked for (AutoFocusNow and the like): a search at the next frame */
	bool            af_locked;      /* LockAFNow: no search but one asked for */
	float           af_window[4];   /* AFWindowParams: where to focus, as fractions of the frame (x0, y0, x1, y1) */
	struct output   out[OUTPUTS];
	pthread_mutex_t lock;
	pthread_t       worker;
	/* (running and worker_started change only under run_lock, in the starts and stops: see stream_begin()) */
	bool            running;        /* the worker is to go on: false asks it to end */
	bool            worker_started; /* there is a worker to be joined */
	bool            worker_done;    /* the worker has ended, by itself or asked to: set by the worker alone, as it ends */
	bool            refused;        /* the kernel has no such module in this run (K40: ENXIO): no worker is made for it again */
	volatile bool   graph_running;  /* the capture graph has started this stream: frames may be given out */
	int             torch;
	uint64_t        frames, stills_given;
	uint32_t        stills_pending;         /* photographs on their own queue, not made yet (still_queue) */
};

#ifdef HAKIOS_IOS27
/* The only mutable zoom value in mode 1 is the request in graph units.
 * One load per frame supplies both the crop and its attachment. */
static float
wide_request(const struct stream *s)
{
	float request;
	__atomic_load(&s->zoom_asked, &request, __ATOMIC_RELAXED);
	return request > 0 ? request : (float)s->base_zoom;
}

static float
wide_crop(const struct stream *s, float request)
{
	return request > s->base_zoom ? (float)(request / s->base_zoom) : 1;
}
#endif

static struct stream *
stream_of(CMBaseObjectRef o)
{
	return derived_storage(o);
}

static int
output_index(CFStringRef name)
{
	for (int i = 0; i < OUTPUTS; i++) {
		if (key_is(name, output_names[i])) {
			return i;
		}
	}
	return -1;
}

#ifdef HAKIOS_IOS27
/* The pool builder reads the requested formats back BEFORE it installs
 * pools. At this point a supported port can still have no videoFormat:
 * its request contains NSNumber(0). Choose our first advertised format,
 * as the builder does for that port. A subsequent pool-only update is
 * a delta, not a new format request. Do not change an explicit FourCC. */
static bool
format_code(CFTypeRef obj, int64_t *code)
{
	if (!obj) return true;
	if (CFGetTypeID(obj) == CFArrayGetTypeID()) {
		if (!CFArrayGetCount(obj)) return false;
		obj = CFArrayGetValueAtIndex(obj, 0);
	}
	return CFGetTypeID(obj) == CFNumberGetTypeID() && CFNumberGetValue(obj, kCFNumberSInt64Type, code);
}

static void
config_entry(const void *key, const void *value, void *dest)
{
	CFDictionarySetValue(dest, key, value);
}

static CFDictionaryRef
picture_config(struct output *out, CFDictionaryRef request, const char *chip)
{
	CFTypeRef pf = CFDictionaryGetValue(request, CFSTR("PixelFormat"));
	CFTypeRef pool = CFDictionaryGetValue(request, CFSTR("BufferPool"));
	CFDictionaryRef attrs = pool && CFGetTypeID(pool) == CVPixelBufferPoolGetTypeID() ?
	    CVPixelBufferPoolGetPixelBufferAttributes((CVPixelBufferPoolRef)pool) : NULL;
	int64_t format = 0, provided = 0, prior = 0;
	bool delta = !pf && out->config &&
	    (pool || CFDictionaryGetValue(request, CFSTR("GeometricDistortionCorrectionEnabled")));
	static unsigned reports;

	if (!format_code(pf, &format) ||
	    (attrs && !format_code(CFDictionaryGetValue(attrs, kCVPixelBufferPixelFormatTypeKey), &provided)) ||
	    (delta && !format_code(CFDictionaryGetValue(out->config, CFSTR("PixelFormat")), &prior))) return NULL;
	int64_t selected = format ? format : prior ? prior : provided ? provided : PF_420F;
	if ((selected != PF_420F && selected != PF_420V && selected != PF_BGRA) ||
	    (provided && provided != selected)) {
		say("%s %s: incompatible pixel format %llx pool %llx", chip, out->name, (long long)selected, (long long)provided);
		return NULL;
	}
	CFMutableDictionaryRef config = CFDictionaryCreateMutableCopy(NULL, 0, delta ? out->config : request);
	if (!config) return NULL;
	if (delta) CFDictionaryApplyFunction(request, config_entry, config);
	put(config, "PixelFormat", number_i(selected));
	if (__atomic_fetch_add(&reports, 1, __ATOMIC_RELAXED) < 32)
		say("%s %s: PixelFormat %s -> %c%c%c%c pool=%d", chip, out->name,
		    format ? "explicit" : pf ? "zero" : "absent", (int)(selected >> 24),
		    (int)(selected >> 16) & 255, (int)(selected >> 8) & 255, (int)selected & 255, !!pool);
	return config;
}

/* Commit the whole request together. Preserve opaque configuration
 * dictionaries (including nested Metadata) for the graph's own readback.
 * They never create a handler or add an entry to SupportedOutputs. */
static OSStatus
picture_configs(struct stream *s, CFIndex n, const void **keys, const void **values)
{
	CFDictionaryRef next[OUTPUTS] = { NULL };
	bool replace[OUTPUTS] = { false };
	CFMutableDictionaryRef other = (CFMutableDictionaryRef)new_dict();
	OSStatus status = ERR_PARAM;
	if (!other) return status;
	for (CFIndex i = 0; i < n; i++) {
		if (CFGetTypeID(keys[i]) != CFStringGetTypeID()) goto done;
		int k = output_index(keys[i]);
		if (k < 0) {
			if (CFGetTypeID(values[i]) == CFDictionaryGetTypeID())
				CFDictionarySetValue(other, keys[i], values[i]);
			continue;
		}
		replace[k] = true;
		if (CFGetTypeID(values[i]) != CFDictionaryGetTypeID()) continue;
		next[k] = picture_config(&s->out[k], values[i], s->camera->chip);
		if (!next[k]) goto done;
	}
	for (int k = 0; k < OUTPUTS; k++) {
		if (!replace[k]) continue;
		let_go(&s->out[k]);
		if (s->out[k].config) CFRelease(s->out[k].config);
		s->out[k].config = next[k];
		next[k] = NULL;
	}
	if (s->other_configs) CFRelease(s->other_configs);
	s->other_configs = other;
	return 0;
done:
	for (int k = 0; k < OUTPUTS; k++) if (next[k]) CFRelease(next[k]);
	CFRelease(other);
	return status;
}
#endif

static double
stream_maximum(struct stream *s)
{
	double fps;
	__atomic_load(&s->max_fps, &fps, __ATOMIC_RELAXED);
	return fps;
}

static unsigned
preview_cadence(struct stream *s, bool leased)
{
	return leased && s->kona_live && stream_maximum(s) >= 30 ? s->ae30 : 0;
}

static OSStatus
stream_copy_property(CMBaseObjectRef o, CFStringRef key, CFAllocatorRef allocator, void *out)
{
	struct stream *s = stream_of(o);
	CFTypeRef value = NULL;

	(void)allocator;
	if (key_is(key, "PortType")) {
		value = CFRetain(s->port);
	} else if (key_is(key, "ModuleInfo") && s->camera->module_sensor_id != 0) {
		CFMutableDictionaryRef info = (CFMutableDictionaryRef)new_dict();

		put(info, "sensorID", number_i(s->camera->module_sensor_id));
		/*
		 * With a sensor known, the motion processing (FigMotionProcessingUtilities) asks the module's lens,
		 * focus actuator and stabilisation integrator as well, and fails the stream's start without them
		 * ("lensIDcf && actuatorIDcf && integratorIDcf", -12783: the session never ran). The tuning's
		 * FocalLengthCharacterization knows lens 1 with actuator 1 on the back camera, and lens 1 with none
		 * (a fixed focus) on the front one, and so on the ultra-wide.
		 */
		put(info, "ModuleLensID", number_i(1));
		put(info, "ModuleActuatorID", number_i(s->camera->sensor || s->camera->front ? 0 : 1));
		put(info, "ModuleIntegratorID", number_i(1));
		value = info;
	} else if (key_is(key, "UniqueID") || key_is(key, "ModelID")) {
		value = CFStringCreateWithCString(NULL, s->camera->unique_id, kCFStringEncodingUTF8);
	} else if (key_is(key, "NonLocalizedName") || key_is(key, "LocalizedName")) {
		value = CFStringCreateWithCString(NULL, s->camera->name, kCFStringEncodingUTF8);
	} else if (key_is(key, "Manufacturer")) {
		value = CFRetain(CFSTR("Apple Inc."));
	} else if (key_is(key, "SupportedFormatsArray")) {
		value = CFRetain(s->formats);
	} else if (key_is(key, "FormatIndex")) {
		value = number_i(s->format_index);
	} else if (key_is(key, "MinimumFrameRate")) {
		value = number_f(s->min_fps);
	} else if (key_is(key, "MaximumFrameRate")) {
		value = number_f(stream_maximum(s));
	} else if (key_is(key, "Clock")) {
		value = CFRetain(CMClockGetHostTimeClock());
	} else if (key_is(key, "TorchLevel") || key_is(key, "ExposureBias")) {
		value = number_f(0);
	} else if (key_is(key, "VideoOutputConfigurations") || key_is(key, "VideoOutputsEnabled")) {
		/*
		 * ReadWrite, but the capture-graph builder READS these back while it builds the graph
		 * (BWMultiStreamCameraSourceNode's _updateOutputsStorage does a getProperty: for
		 * VideoOutputConfigurations, not IfSupported:), and a failed read tears the graph down. Return
		 * what each output holds now.
		 */
		bool configs = key_is(key, "VideoOutputConfigurations");
		CFMutableDictionaryRef d = (CFMutableDictionaryRef)new_dict();

		pthread_mutex_lock(&s->lock);
#ifdef HAKIOS_IOS27
		if (configs && s->other_configs) CFDictionaryApplyFunction(s->other_configs, config_entry, d);
#endif
		for (int i = 0; i < OUTPUTS; i++) {
			CFStringRef name = CFStringCreateWithCString(NULL, output_names[i], kCFStringEncodingUTF8);

			if (configs) {
				if (s->out[i].config != NULL) {
					CFDictionarySetValue(d, name, s->out[i].config);
				}
			} else {
				CFDictionarySetValue(d, name, s->out[i].enabled ? kCFBooleanTrue : kCFBooleanFalse);
			}
			CFRelease(name);
		}
		pthread_mutex_unlock(&s->lock);
		value = d;
	} else if (key_is(key, "VideoOutputsColorInfo")) {
		/*
		 * ReadWrite, and the capture graph READS it before it starts the session:
		 * -[BWMultiStreamCameraSourceNode _verifyColorSpacePropertiesForAllOutputs] does a
		 * getProperty:error: for it, and an error there fails the session's transition to running
		 * and tears the whole graph down again. For each output whose colour space the node has set
		 * (0 is "unset"; 1 is sRGB, Rec. 709 primaries and transfer with the 601 matrix), the
		 * pixel buffer attachments of that colour space must equal this property's entry for the
		 * output, key for key. On iOS 26/27 the still image output always has one (sRGB, the iPhone
		 * 11's 12 MP format uses packed 10-bit stills), and with no entry for it every start of the
		 * session failed there (BWMultiStreamCameraSourceNode.m:15630, err -12780: some 160 tries a
		 * run, the preview black, no photograph): H10ISP gives an entry for every output, as here --
		 * the attachments this stream's buffers carry (see deliver()), its only colour space.
		 */
		CFMutableDictionaryRef all = (CFMutableDictionaryRef)new_dict();
		const void *keys[] = { kCVImageBufferColorPrimariesKey, kCVImageBufferYCbCrMatrixKey, kCVImageBufferTransferFunctionKey };
		const void *values[] = { kCVImageBufferColorPrimaries_ITU_R_709_2, kCVImageBufferYCbCrMatrix_ITU_R_601_4,
					 kCVImageBufferTransferFunction_ITU_R_709_2 };
		CFDictionaryRef one = CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks,
		    &kCFTypeDictionaryValueCallBacks);

		for (int i = 0; i < OUTPUTS; i++) {
			put(all, output_names[i], CFRetain(one));
		}
		put(all, "IntermediateTap", CFRetain(one));
		CFRelease(one);
		value = all;
	} else if (key_is(key, "SupportedPropertiesDictionary")) {
		value = CFRetain(s->supported);
	} else if (key_is(key, "FocalLength")) {
		value = number_f(s->camera->focal_length);     /* (the iPhone X's cameras', in millimetres) */
	} else if (key_is(key, "LensFNumber")) {
		value = number_f(s->camera->f_number);
	} else if (key_is(key, "PixelSize")) {
		/*
		 * The capture-graph builder REQUIRES this of the stream: -[BWFigVideoCaptureStream
		 * initWithCaptureStream:...] does a getProperty: (not IfSupported:) for it, and without it the
		 * init fails, so FigVideoCaptureSourcesActivateAndCreateDevices errors and the graph is never
		 * built. The sensor's pixel pitch in micrometres (the iPhone X cameras'); any value in
		 * (0, 100) is accepted.
		 */
		value = number_f(s->camera->pixel_size);
	} else if (key_is(key, "MaxZoomFactor")) {
		value = number_f(MAX_ZOOM);
	} else if (key_is(key, "ZoomFactor")) {
		float answer = s->zoom;
#ifdef HAKIOS_IOS27
		if (s->zoom_mode == 1) answer = wide_request(s);
		if (s->zoom_mode && __atomic_fetch_add(&s->zoom_reads, 1, __ATOMIC_RELAXED) < 8)
			say("stream: %s zoom read=%.3f option=%u", s->camera->chip, answer, s->zoom_mode);
#endif
		value = number_f(answer);
	} else if (key_is(key, "SupportedColorSpaces")) {
		CFNumberRef srgb = number_i(0);

		value = CFArrayCreate(NULL, (const void **)&srgb, 1, &kCFTypeArrayCallBacks);
		CFRelease(srgb);
	} else if (key_is(key, "ColorSpace") || key_is(key, "DeviceOrientation") || key_is(key, "FlashMode")) {
		value = number_i(0);
	} else if (key_is(key, "HasAutoFocusPositionSensor") || key_is(key, "HighCurrentTorchEnabled") ||
	    key_is(key, "DeferAdditionOfAttachments")) {
		value = CFRetain(kCFBooleanFalse);
	} else if (key_is(key, "AEMaxGain")) {
		/*
		 * Listed in the supported properties, so asked for with IfSupported: at the stream's start, where an
		 * error is a failure (iOS 26/27). The format's own limits: 64x the most gain, 1x the least, the
		 * longest exposure a fifteenth of a second, and the frame rate the format's.
		 */
		value = number_f(64);
	} else if (key_is(key, "AEMinGain")) {
		value = number_f(1);
	} else if (key_is(key, "MaxIntegrationTime")) {
		value = number_i(1000000 / 15);
	} else if (key_is(key, "MaximumAllowedFrameRate")) {
		value = number_f(stream_maximum(s));
	} else {
		say_once("stream: no answer for", key, NULL);
		return ERR_NOT_AVAILABLE;
	}
	*(CFTypeRef *)out = value;
	return 0;
}

static void torch_set(struct stream *s, CFTypeRef value);

static double
dict_number(CFDictionaryRef d, const char *name, double otherwise)
{
	CFStringRef k = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
	CFTypeRef v = CFDictionaryGetValue(d, k);
	double n = otherwise;

	CFRelease(k);
	if (v != NULL && CFGetTypeID(v) == CFNumberGetTypeID()) {
		CFNumberGetValue(v, kCFNumberDoubleType, &n);
	}
	return n;
}

/* AFWindowParams: the first window, as fractions of the frame; none (or not one) is the middle */
static void
af_window(struct stream *s, CFTypeRef value)
{
	CFDictionaryRef w = NULL;
	double x0, y0, width, height;

	if (value != NULL && CFGetTypeID(value) == CFArrayGetTypeID() && CFArrayGetCount(value) > 0) {
		w = CFArrayGetValueAtIndex(value, 0);
	}
	if (w == NULL || CFGetTypeID(w) != CFDictionaryGetTypeID() || !((width = dict_number(w, "width", 0)) > 0) ||
	    !((height = dict_number(w, "height", 0)) > 0)) {
		s->af_window[0] = s->af_window[1] = 0.3f;
		s->af_window[2] = s->af_window[3] = 0.7f;
		return;
	}
	x0 = dict_number(w, "hStart", 0) / 1000;
	y0 = dict_number(w, "vStart", 0) / 1000;
	/* (at most the whole frame: isp_sharpness() takes fractions of it, and a NaN start is its left or top) */
	width = width > 1000 ? 1 : width / 1000;
	height = height > 1000 ? 1 : height / 1000;
	x0 = isnan(x0) ? 0 : x0;
	y0 = isnan(y0) ? 0 : y0;
	/* (at least a tenth of the frame each way, about the middle of what was asked) */
	if (width < 0.1) {
		x0 -= (0.1 - width) / 2;
		width = 0.1;
	}
	if (height < 0.1) {
		y0 -= (0.1 - height) / 2;
		height = 0.1;
	}
	x0 = x0 < 0 ? 0 : x0 + width > 1 ? 1 - width : x0;
	y0 = y0 < 0 ? 0 : y0 + height > 1 ? 1 - height : y0;
	s->af_window[0] = (float)x0;
	s->af_window[1] = (float)y0;
	s->af_window[2] = (float)(x0 + width);
	s->af_window[3] = (float)(y0 + height);
}

static OSStatus
stream_set_property(CMBaseObjectRef o, CFStringRef key, CFTypeRef value)
{
	struct stream *s = stream_of(o);

	if (key_is(key, "FormatIndex")) {
		int64_t i = 0;

		if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberSInt64Type, &i);
		}
		if (i < 0 || i >= CFArrayGetCount(s->formats)) {
			return ERR_PARAM;
		}
		s->format_index = (int)i;
		say("stream: format %lld", (long long)i);
		return 0;
	}
	if (key_is(key, "ZoomFactor")) {
		/*
		 * The zoom: the camera's pictures -- moving and still alike -- made of the middle of the sensor
		 * (src/camera_isp.c, crop()), as the iPhone's ISP crops for it. Digital: no more detail than
		 * that part of the sensor has.
		 */
		double zoom = 1;

		if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberDoubleType, &zoom);
		}
		/* (in the sensor's own terms: what the graph asked over the camera's base zoom, never less than the whole sensor;
		 * NaN: 1, not a NaN crop) */
		double base = s->base_zoom;

#ifdef HAKIOS_IOS27
		if (s->zoom_mode) {
			float request = !isfinite(zoom) || zoom < 1 ? 1 : zoom > MAX_ZOOM ? MAX_ZOOM : (float)zoom;
			if (__atomic_fetch_add(&s->zoom_lines, 1, __ATOMIC_RELAXED) < 16)
				say("stream: %s zoom request=%.3f crop=%.3f option=%u", s->camera->chip, zoom, wide_crop(s, request), s->zoom_mode);
			if (s->zoom_mode == 1) {
				__atomic_store(&s->zoom_asked, &request, __ATOMIC_RELAXED);
				return 0;
			}
		}
#endif
		s->zoom_asked = (float)zoom;
		zoom = zoom / base;
		zoom = !(zoom >= 1) ? 1 : zoom > MAX_ZOOM ? MAX_ZOOM : zoom;
		if (fabs(zoom - s->zoom) >= 0.25 || (zoom == 1) != (s->zoom == 1)) {
			say("stream: zoom %.2fx asked, %.2fx of the sensor", s->zoom_asked, zoom);
		}
		s->zoom = (float)zoom;
		return 0;
	}
	if (key_is(key, "MinimumFrameRate") || key_is(key, "MaximumFrameRate")) {
		double fps = 0;

		if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
			CFNumberGetValue(value, kCFNumberDoubleType, &fps);
		}
		if (key_is(key, "MinimumFrameRate")) s->min_fps = fps;
		else __atomic_store(&s->max_fps, &fps, __ATOMIC_RELAXED);
		say_once("stream: set", key, value);
		return 0;
	}
	if (key_is(key, "VideoOutputConfigurations") || key_is(key, "VideoOutputsEnabled") || key_is(key, "VideoOutputHandlers")) {
		bool configs = key_is(key, "VideoOutputConfigurations"), enabled = key_is(key, "VideoOutputsEnabled");

		say_once("stream: set", key, value);
		if (value == NULL || CFGetTypeID(value) != CFDictionaryGetTypeID()) {
			return 0;
		}
		pthread_mutex_lock(&s->lock);
		CFIndex n = CFDictionaryGetCount(value);
		const void **keys = calloc((size_t)n + 1, sizeof(void *)), **values = calloc((size_t)n + 1, sizeof(void *));

		if (!keys || !values) {
			free(keys);
			free(values);
			pthread_mutex_unlock(&s->lock);
			return ERR_PARAM;
		}
		CFDictionaryGetKeysAndValues(value, keys, values);
#ifdef HAKIOS_IOS27
		if (configs && s->kona_live) {
			OSStatus status = picture_configs(s, n, keys, values);
			free(keys);
			free(values);
			pthread_mutex_unlock(&s->lock);
			return status;
		}
#endif
		for (CFIndex i = 0; i < n; i++) {
			int k = CFGetTypeID(keys[i]) == CFStringGetTypeID() ? output_index(keys[i]) : -1;
			struct output *out;

			if (k < 0) {
				say_once("stream: an output not here:", keys[i], NULL);
				continue;
			}
			out = &s->out[k];
			if (configs) {
				if (out->config != NULL) {
					CFRelease(out->config);
				}
				let_go(out);
				out->config = CFGetTypeID(values[i]) == CFDictionaryGetTypeID() ? CFRetain(values[i]) : NULL;
			} else if (enabled) {
				int64_t on = 1;

				if (CFGetTypeID(values[i]) == CFBooleanGetTypeID()) {
					on = CFBooleanGetValue(values[i]);
				} else if (CFGetTypeID(values[i]) == CFNumberGetTypeID()) {
					CFNumberGetValue(values[i], kCFNumberSInt64Type, &on);
				}
				out->enabled = on != 0;
			} else {
				CFTypeRef h = CFGetTypeID(values[i]) == CFDictionaryGetTypeID() ?
				    CFDictionaryGetValue(values[i], CFSTR("PixelBufferHandler")) : NULL;

				if (out->handler != NULL) {
					CFRelease(out->handler);
				}
				out->handler = h != NULL ? (void *)CFRetain(h) : NULL;
			}
		}
		free(keys);
		free(values);
		pthread_mutex_unlock(&s->lock);
		return 0;
	}
	if (key_is(key, "StillImageCaptureNow")) {
		/*
		 * The shutter: the capture graph's still image coordinator asks for a photograph by writing
		 * this, with what it wants of it (how many pictures, the flash, the settings' number by which
		 * it will know the frames again). One frame of the sensor goes to the StillImage output for
		 * each ask.
		 */
		pthread_mutex_lock(&s->lock);
		if (s->kona_live && __atomic_load_n(&s->worker_done, __ATOMIC_ACQUIRE)) {
			pthread_mutex_unlock(&s->lock);
			return ERR_NOT_AVAILABLE;
		}
#ifdef HAKIOS_IOS27
		/* Only time isolated shutter requests. No guessing which request a burst served. */
		if (s->photo_trace) s->photo_requested = s->stills_wanted ? 0 : clock_gettime_nsec_np(CLOCK_MONOTONIC);
#endif
		s->stills_wanted++;
		pthread_mutex_unlock(&s->lock);
		say_once("stream: a photograph asked for", key, value);
		return 0;
	}
	if (key_is(key, "VideoOutputsColorInfo")) {
		pthread_mutex_lock(&s->lock);
		if (s->colour_info != NULL) {
			CFRelease(s->colour_info);
		}
		s->colour_info = value != NULL && CFGetTypeID(value) == CFDictionaryGetTypeID() ? CFRetain(value) : NULL;
		pthread_mutex_unlock(&s->lock);
		return 0;
	}
	if (key_is(key, "TorchLevel")) {
		if (!s->switchable) torch_set(s, value);
		else if (!s->camera->front) {
			pthread_mutex_lock(&s->lock);
			if (__atomic_load_n(&s->running, __ATOMIC_ACQUIRE)) torch_set(s, value);
			pthread_mutex_unlock(&s->lock);
		}
		return 0;
	}
	if (key_is(key, "AutoFocusNow") || key_is(key, "ContinuousAutoFocusNow") || key_is(key, "FocusNow") ||
	    key_is(key, "PeakTrackingFocusNow") || key_is(key, "LockAFNow") || key_is(key, "ManualFocusNow") ||
	    key_is(key, "AFWindowParams") || key_is(key, "AutoFocusMode")) {
		if (s->kona_live && s->camera->sensor) return 0; /* fixed focus */
		/*
		 * Camera.app's tap: AutoFocusMode "AutoFocusModeWeightedSum", AFWindowParams an array of
		 * { hStart, vStart, width, height, weight } in thousandths of the frame (the first window is
		 * the one taken here; an empty value is the middle), then AutoFocusNow (true). LockAFNow
		 * keeps the lens where it is until focus is asked for again.
		 */
		if (!key_is(key, "AFWindowParams") || (value != NULL && CFGetTypeID(value) == CFArrayGetTypeID() &&
		    CFArrayGetCount(value) > 0)) {
			say_value("stream: focus:", key, value);        /* (an empty window, the middle: often, unsaid) */
		}
		if (key_is(key, "AFWindowParams")) {
			af_window(s, value);
		} else if (key_is(key, "LockAFNow")) {
			s->af_locked = true;
		} else if (key_is(key, "AutoFocusNow") || key_is(key, "ContinuousAutoFocusNow") || key_is(key, "FocusNow") ||
		    key_is(key, "PeakTrackingFocusNow")) {
			s->af_locked = false;
			s->af_now = true;
		}
		return 0;
	}
	say_once("stream: set (not used)", key, value);
	return 0;
}

/* the flashlight: TorchLevel (0 to 1) as thousandths to the kernel's /dev/hakios-torch (torch=3) */
static void
torch_set(struct stream *s, CFTypeRef value)
{
	float level = 0;
	uint32_t thousandths;

	if (value != NULL && CFGetTypeID(value) == CFNumberGetTypeID()) {
		CFNumberGetValue(value, kCFNumberFloatType, &level);
	}
	level = level < 0 ? 0 : level > 1 ? 1 : level;
	thousandths = (uint32_t)(level * 1000 + 0.5f);
	if (s->torch < 0) {
		s->torch = open("/dev/hakios-torch", O_WRONLY);
	}
	if (s->torch < 0 || write(s->torch, &thousandths, sizeof(thousandths)) != (ssize_t)sizeof(thousandths)) {
		say("the flashlight at %u of 1000 NOT TAKEN (no /dev/hakios-torch)", thousandths);
	} else {
		say("the flashlight at %u of 1000", thousandths);
	}
}

/* Also on a clean interruption before the graph sends stop. The
 * stream lock prevents a queued torch request undoing the switch. */
static void
stream_dark_locked(struct stream *s)
{
	__atomic_store_n(&s->running, false, __ATOMIC_RELEASE);
	if (s->switchable && s->torch >= 0) {
		torch_set(s, NULL);
		close(s->torch);
		s->torch = -1;
	}
}

/* ---- the frames ------------------------------------------------------------------------------------- */

#include "camera_live_options.h"

static unsigned
preview_gpu_mode(const char *args)
{
	return preview_live_main(args) ? preview_option_or(args, "cam_gpu", 2, 1) : 0;
}

static bool
preview4_requested(const char *args)
{
	return preview_option(args, "cam_isp4", 1) != 0;
}

/*
 * Boot-arg camera_card=1 (tests, off): in place of each moving picture a card with nothing darker than a third of white,
 * sixteen shades in squares of 64 and a white bar that moves on with every frame. What is black in the viewfinder then was
 * lost on the way to the screen, in any light, and a picture drawn from two frames shows two bars. The photograph stays.
 */
static bool test_card;

static void
live_policy(struct stream *s, struct fmt formats[FORMATS], const char *args)
{
	const bool main = s->camera->sensor == 0;       /* (the quick ways to a picture are written for the IMX582's) */
	s->switchable = preview_live_front(args) || preview_live_wide(args);
	s->preview4 = main && preview4_requested(args);
	s->ae30 = preview_option_or(args, "cam_ae30", 3, preview_live_main(args) ? 3 : 0);
	if (main) {
		test_card = preview_option(args, "camera_card", 1) != 0;
		if (test_card) say("camera_card=1: a test card in place of the moving picture");
		s->gpu_preview = preview_gpu_mode(args);
	}
#ifdef HAKIOS_IOS27
	s->photo_trace = preview_option(args, "cam_photo_trace", 1);
	s->video_trace = preview_option(args, "cam_video_trace", 1);
	s->gpu_video = s->gpu_preview == 1 && preview_option(args, "cam_gpu_video", 1);
#endif
	/* Photo on N104 can select Video-FullSensor-FES-30 (index 1).
	 * Keep the sensor, cadence and both FES scalers. Give the graph
	 * Photo's 4:3 crop for StillImage and GDC before it builds pools.
	 * An explicit wide pool still controls the ISP crop in deliver(). */
	struct fmt *fes = &formats[1];
	bool live_rear = preview_option(args, "alioth_cam", 1) && preview_option(args, "cam", 5) == 5;
	if (preview_option_or(args, "cam_43", 1, live_rear) && !s->camera->front && fes->fes_width == 2304) {
		fes->crop_width = formats[0].crop_width;
		fes->crop_height = formats[0].crop_height;
		say("%s cam_43 format=1 StillImage native=%dx%d", s->camera->chip, fes->crop_width, fes->crop_height);
	}
}

/* Split each existing 60-frame interval by the applied sensor crop and
 * the route actually taken by all the pieces of the primary preview.
 * Keep only bounded sums, including when zoom changes every frame. */
/* place_written stamps READY with the same mach_absolute_time() as
 * read. A queued frame costs zero waiting here. The tail includes wakeup,
 * the RAW cache flush, mapping and the 144-byte reply. It is NOT copy time.
 * Thread time overlaps wall time. No assumption about the sensor's rate. */
struct lease_times {
	uint64_t ready, tail, cpu_ns, period_ns;
	unsigned queued, long_frame, invalid;
};

static void
lease_time(struct lease_times *t, const struct hakios_camera_frame *f, uint64_t start, uint64_t end, uint64_t cpu)
{
	if (!f->time || f->time > end || start > end) {
		++t->invalid;
		return;
	}
	uint64_t ready = f->time > start ? f->time : start;
	t->queued += ready == start;
	t->ready += ready - start;
	t->tail += end - ready;
	t->cpu_ns += cpu;
	uint64_t ns = (uint64_t)f->frame_lines * f->line_ns;
	t->period_ns += ns;
	t->long_frame += ns > 35000000;
}

#ifdef HAKIOS_IOS27
/* Per stream worker. Only completed GPU conversions participate. A still,
 * pipeline warmup or intermediate zoom converted on CPU is not a fast GPU
 * frame. Neither is an unconfirmed command a performance fallback. */
struct preview_gpu_bin {
	unsigned pictures, sampled;
	double import_ms, wait_ms;
	double before_ms, submit_ms, queue_ms, gpu_ms, dispatch_ms, told_ms;
};

struct preview_gpu_watch {
	struct preview_gpu_bin bin[2], peak;
	uint32_t peak_fence;
	unsigned peak_zoom;
	uint64_t history, retry_ns;
	unsigned valid, late, streak;
	unsigned pictures, missed, longest;
	uint64_t peak_ns;
};

/* Only the two integer crops have a GPU path. Keep the slowest frame
 * separately so a single slow startup is visible even in a long run. */
static void
preview_gpu_measure(struct preview_gpu_watch *g, const struct cam_gpu_time *t, float zoom, uint64_t wall)
{
	struct preview_gpu_bin *b = &g->bin[zoom == 2];
	bool peak = wall > g->peak_ns;
	if (peak) {
		g->peak_ns = wall;
		g->peak_zoom = zoom == 2 ? 2 : 1;
		g->peak_fence = t->fence;
		g->peak = (struct preview_gpu_bin){0};
	}
	bool sampled = t->sampled && t->commit > 0 && t->commit <= t->submit &&
	    t->submit <= t->accepted && t->accepted <= t->start && t->start < t->end &&
	    t->end <= t->told && t->dispatch_ms > 0 && t->dispatch_ms <= (t->told - t->submit) * 1000;
	for (;;) {
		b->pictures++;
		b->import_ms += t->import_ms;
		b->wait_ms += (t->told - t->commit) * 1000;
		if (sampled) {
			b->sampled++;
			b->before_ms += (t->start - t->commit) * 1000;
			b->submit_ms += (t->accepted - t->submit) * 1000;
			b->queue_ms += (t->start - t->accepted) * 1000;
			b->gpu_ms += (t->end - t->start) * 1000;
			b->dispatch_ms += t->dispatch_ms;
			b->told_ms += (t->told - t->end) * 1000;
		}
		if (!peak || b == &g->peak) break;
		b = &g->peak;
	}
}

static void
preview_gpu_times(const struct preview_gpu_bin *b, unsigned zoom, uint32_t fence, bool peak)
{
	if (!b->pictures) return;
	const char *what = peak ? "peak" : "mean";
	unsigned n = b->sampled;
	if (!n) {
		say("cam-gpu %s %ux q=%u n=%u sampled=0 ms import=%.2f wait=%.2f no GPU stamps",
		    what, zoom, fence, b->pictures, b->import_ms / b->pictures, b->wait_ms / b->pictures);
		return;
	}
	say("cam-gpu %s %ux q=%u n=%u sampled=%u ms import=%.2f wait=%.2f before=%.2f submit=%.2f queue=%.2f gpu=%.2f dispatch=%.2f told=%.2f",
	    what, zoom, fence, b->pictures, n, b->import_ms / b->pictures, b->wait_ms / b->pictures,
	    b->before_ms / n, b->submit_ms / n, b->queue_ms / n, b->gpu_ms / n, b->dispatch_ms / n, b->told_ms / n);
}

static bool
preview_gpu_ready(struct preview_gpu_watch *g, uint64_t now)
{
	if (!g->retry_ns) return true;
	if (now < g->retry_ns) return false;
	*g = (struct preview_gpu_watch){0};
	say("cam-gpu retry after 5 s");
	return true;
}

static void
preview_gpu_report(struct preview_gpu_watch *g)
{
	if (!g->pictures) return;
	say("cam-gpu late=%u of %u longest=%u rolling=%u/%u peak_ms=%.2f%s",
	    g->missed, g->pictures, g->longest, g->late, g->valid, g->peak_ns / 1e6,
	    g->retry_ns ? " CPU for 5 s" : "");
	preview_gpu_times(&g->bin[0], 1, 0, false);
	preview_gpu_times(&g->bin[1], 2, 0, false);
	preview_gpu_times(&g->peak, g->peak_zoom, g->peak_fence, true);
	memset(g->bin, 0, sizeof(g->bin));
	g->peak = (struct preview_gpu_bin){0};
	g->pictures = g->missed = g->longest = 0;
	g->peak_ns = 0;
}

static void
preview_gpu_completed(struct preview_gpu_watch *g, uint64_t now, uint64_t ns, uint64_t period)
{
	if (period < 33333333) period = 33333333;
	bool late = ns > period;
	if (g->valid < 60) ++g->valid;
	else g->late -= (unsigned)(g->history >> 59);
	g->history = ((g->history << 1) | late) & ((1ull << 60) - 1);
	g->late += late;
	g->streak = late ? g->streak + 1 : 0;
	if (g->longest < g->streak) g->longest = g->streak;
	g->missed += late;
	if (ns > g->peak_ns) g->peak_ns = ns;
	/* Keep both the streak and the sliding count across report boundaries.
	 * A confirmed late picture is safe to show. The pause starts after
	 * returning its RAW lease, never while the writer might still run. */
	if (g->streak >= 8 || (g->valid == 60 && g->late > 20))
		g->retry_ns = now + 5000000000ull;
	if (++g->pictures == 60 || g->retry_ns) preview_gpu_report(g);
}
#endif

struct preview_sample {
#ifdef HAKIOS_IOS27
	struct cam_gpu_time timing;
#endif
	const struct hakios_camera_lease *loan;
	int fd;
	bool stop_gpu, unconfirmed, changed;
	struct hakios_cpu_mhz_v1 mhz;
	uint64_t cpu_ns, wall;
	unsigned paths;
};

struct preview_bin {
	uint64_t cpu_ns, wall, read, stats;
	uint32_t frames, samples;
	struct hakios_cpu_mhz_v1 sum;
};

enum { PREVIEW_1X, PREVIEW_2X, PREVIEW_OTHER, PREVIEW_CROPS };
static const char *const preview_crops[] = { "1x", "2x", "other" };
static const char *const preview_paths[] = { "nearest", "isp4", "bilinear", "reference", "bgra", "skipped", "gpu", "mixed" };
#define PREVIEW_PATHS (sizeof(preview_paths) / sizeof(preview_paths[0]))
struct preview_window {
	struct preview_bin bin[PREVIEW_CROPS][PREVIEW_PATHS];
};

static void
preview_add(struct preview_window *w, const struct preview_sample *p, float crop, uint64_t read, uint64_t stats)
{
	if (!p->paths || (p->paths & ISP_SKIPPED)) return;
	unsigned z = crop == 1 ? PREVIEW_1X : crop == 2 ? PREVIEW_2X : PREVIEW_OTHER;
	unsigned i = 0;
	while (i + 1 < PREVIEW_PATHS && p->paths != (1u << i)) ++i;
	struct preview_bin *b = &w->bin[z][i];
	++b->frames;
	b->cpu_ns += p->cpu_ns;
	b->wall += p->wall;
	b->read += read;
	b->stats += stats;

	unsigned n = p->mhz.groups;
	if (!n || n > HAKIOS_MHZ_GROUPS || (b->samples && b->sum.groups != n)) return;
	for (unsigned d = 0; d < n; ++d)
		if (!p->mhz.limit[d] || !p->mhz.asked[d]) return;
	b->sum.groups = n;
	++b->samples;
	for (unsigned d = 0; d < n; ++d) {
		b->sum.limit[d] += p->mhz.limit[d];
		b->sum.asked[d] += p->mhz.asked[d];
	}
}

static void
preview_report(struct preview_window *w, uint64_t end, double ms, const char *chip)
{
	for (unsigned z = 0; z < PREVIEW_CROPS; ++z) {
		for (unsigned i = 0; i < PREVIEW_PATHS; ++i) {
			struct preview_bin *b = &w->bin[z][i];
			if (!b->frames) continue;
			char freq[128] = " unavailable";
			size_t at = 0;
			for (unsigned d = 0; d < b->sum.groups && at < sizeof(freq); ++d)
				at += (size_t)snprintf(freq + at, sizeof(freq) - at, " g%u=%u/%u", d,
				    b->sum.limit[d] / b->samples, b->sum.asked[d] / b->samples);
			double k = ms / b->frames;
			say("%s timing end=%llu crop=%s path=%s n=%u cpu_ms=%.2f wall_ms=%.2f read_ms=%.2f stats_ms=%.2f "
			    "samples=%u limit/asked_MHz%s", chip, (unsigned long long)end, preview_crops[z], preview_paths[i],
			    b->frames, b->cpu_ns / 1e6 / b->frames, b->wall * k, b->read * k, b->stats * k, b->samples, freq);
		}
	}
	memset(w, 0, sizeof(*w));
}

struct render_job {
	const struct isp *isp;
	const struct hakios_camera_frame *f;
	const uint8_t *raw;
	CVPixelBufferRef pb;
	uint32_t format, width, height, pieces;
	bool still;                     /* the photograph: every pixel of the sensor (isp_render_still_nv12) */
	struct preview_sample *preview;
	volatile uint32_t paths;
	volatile uint32_t done;         /* pieces finished (see the wait after dispatch_apply_f) */
	volatile uint64_t busy;         /* the pieces' time, summed (against the job's own: how many cores it had) */
	volatile uint64_t cpu_ns;       /* ...and the processor time they had (the rest of `busy' was waiting for a core) */
};

static void
render_piece(void *context, size_t i)
{
	struct render_job *j = context;
	uint32_t rows = (j->height + j->pieces - 1) / j->pieces, first = (uint32_t)i * rows, end = first + rows;
	uint64_t t0 = mach_absolute_time(), c0 = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);

	first &= ~1u;
	end = i + 1 == j->pieces ? j->height : end & ~1u;
	if (j->format == PF_BGRA) {
		isp_render_bgra(j->isp, j->f, j->raw, CVPixelBufferGetBaseAddress(j->pb), CVPixelBufferGetBytesPerRow(j->pb), j->width,
		    j->height, first, end);
	} else if (j->still) {
		isp_render_still_nv12(j->isp, j->f, j->raw, CVPixelBufferGetBaseAddressOfPlane(j->pb, 0),
		    CVPixelBufferGetBytesPerRowOfPlane(j->pb, 0), CVPixelBufferGetBaseAddressOfPlane(j->pb, 1),
		    CVPixelBufferGetBytesPerRowOfPlane(j->pb, 1), j->width, j->height, first, end, j->format == PF_420V);
	} else {
		enum isp_path path = isp_render_nv12(j->isp, j->f, j->raw, CVPixelBufferGetBaseAddressOfPlane(j->pb, 0), CVPixelBufferGetBytesPerRowOfPlane(j->pb, 0),
		    CVPixelBufferGetBaseAddressOfPlane(j->pb, 1), CVPixelBufferGetBytesPerRowOfPlane(j->pb, 1), j->width, j->height, first, end,
		    j->format == PF_420V);
		if (j->preview) __atomic_fetch_or(&j->paths, path, __ATOMIC_RELAXED);
	}
	__atomic_fetch_add(&j->busy, mach_absolute_time() - t0, __ATOMIC_RELAXED);
	__atomic_fetch_add(&j->cpu_ns, clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - c0, __ATOMIC_RELAXED);
#ifdef HAKIOS_IOS27
	/* Once per primary job, on completion of its first strip. Keep
	 * the query out of thread CPU time and publish before done. */
	if (i == 0 && j->preview) {
		size_t size = sizeof(j->preview->mhz);
		if (sysctlbyname("hw.thermal.cpu_mhz_v1", &j->preview->mhz, &size, NULL, 0) ||
		    size != sizeof(j->preview->mhz)) j->preview->mhz.groups = 0;
	}
#endif
	__atomic_fetch_add(&j->done, 1, __ATOMIC_RELEASE);
}

static CVPixelBufferRef
output_buffer(struct output *out)
{
	CVPixelBufferPoolRef pool = NULL;
	CVPixelBufferRef pb = NULL;
	CFTypeRef value = out->config != NULL ? CFDictionaryGetValue(out->config, CFSTR("BufferPool")) : NULL;

	/*
	 * The graph makes the pool itself and hands it over in the output's configuration
	 * (kFigCaptureStreamVideoOutputConfigurationKey_BufferPool), sized and laid out as the node
	 * behind the output wants it (an IOSurface each, extra rows at the bottom where a scaler wants
	 * them, as few buffers as the node holds at once) -- there is nothing for this side to choose,
	 * and a buffer of our own making is not one the graph would take. The configuration carries no
	 * width or height: the pool's buffers have them.
	 */
	if (value != NULL && CFGetTypeID(value) == CVPixelBufferPoolGetTypeID()) {
		pool = (CVPixelBufferPoolRef)value;
	}
	if (pool == NULL) {
		if (!out->said_shape) {
			out->said_shape = true;
			say("%s: no pool of the graph's in the configuration: no pictures", out->name);
		}
		return NULL;
	}
	for (unsigned i = 0; CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &pb) != kCVReturnSuccess && i < HELD; i++) {
		/* a pool that will not grow that far: the oldest picture kept is the one to have */
		unsigned oldest = (out->held_next + i) % HELD;

		if (out->held[oldest] != NULL) {
			CVPixelBufferRelease(out->held[oldest]);
			out->held[oldest] = NULL;
		}
		if (!out->said_pool) {
			out->said_pool = true;
			say("%s: the graph's pool will not grow by %u: fewer pictures kept", out->name, HELD);
		}
	}
	if (pb == NULL) {
		/*
		 * The preview pool holds one buffer (MinimumBufferCount 1): while the graph still has it,
		 * there is none to be had, and this frame is not given out. Said at most every 300th frame.
		 */
		if (out->refused++ % 300 == 0) {
			say("%s: the graph's pool has no buffer to spare (%llu frames so)", out->name,
			    (unsigned long long)out->refused);
		}
		return NULL;
	}
	return pb;
}

typedef void (^pixel_buffer_handler)(CVPixelBufferRef, CMTime);

static void
let_go(struct output *out)
{
	for (unsigned i = 0; i < HELD; i++) {
		if (out->held[i] != NULL) {
			CVPixelBufferRelease(out->held[i]);
			out->held[i] = NULL;
		}
	}
}

static void
md_put(CFMutableDictionaryRef m, int key, CFTypeRef value)
{
	if (md_key[key] != NULL && value != NULL) {
		CFDictionarySetValue(m, md_key[key], value);
	}
	if (value != NULL) {
		CFRelease(value);
	}
}

/* the frame's metadata, as H10ISP's stream gives them (see md_names) */
static CFDictionaryRef
frame_metadata(const struct isp *isp, const struct hakios_camera_frame *f, const struct isp_stats *st, CFStringRef port,
    const struct stream *st_of, float frame_request)
{
	CFMutableDictionaryRef m;
	double exposure = f->exposure_lines * (double)f->line_ns / 1e9, analog = f->gain_unity ? (double)f->gain / f->gain_unity : 1;
	double total = analog * isp->digital, fps = f->frame_lines && f->line_ns ? 1e9 / ((double)f->frame_lines * f->line_ns) : 30;
	/* (green's level for a second at 1x, a quarter of it: a room's 70 or so, daylight's tens of thousands) */
	double lux = exposure > 0 && total > 0 ? st->mean[1] / (exposure * total) / 4 : 0;

	if (md_attachment == NULL) {
		return NULL;
	}
	m = (CFMutableDictionaryRef)new_dict();
	md_put(m, MD_PORT, CFRetain(port));
	md_put(m, MD_PTS, CMTimeCopyAsDictionary(CMClockMakeHostTimeFromSystemUnits(f->time), NULL));
	md_put(m, MD_EXPOSURE, number_f(exposure));
	md_put(m, MD_AGC, number_i((int64_t)(analog * 256 + 0.5)));
	md_put(m, MD_ISP_DGAIN, number_i((int64_t)(isp->digital * 256 + 0.5)));
	md_put(m, MD_SENSOR_DGAIN, number_i(256));
	md_put(m, MD_ISO_BASE, number_f(32));
	md_put(m, MD_FRAME_RATE, number_f(fps));
	md_put(m, MD_LUX, number_i((int64_t)(lux + 0.5)));
	md_put(m, MD_SNR, number_f(40 - 10 * log10(total < 1 ? 1 : total)));
	md_put(m, MD_AF_STATUS, number_i(0));
	md_put(m, MD_FOCUSING, number_i(0));
	md_put(m, MD_AE_STABLE, CFRetain(kCFBooleanTrue));
	md_put(m, MD_AE_LOCKED, CFRetain(kCFBooleanFalse));
	md_put(m, MD_AWB_STABLE, CFRetain(kCFBooleanTrue));
	md_put(m, MD_AWB_LOCKED, CFRetain(kCFBooleanFalse));
	md_put(m, MD_AF_LOCKED, CFRetain(kCFBooleanFalse));
	/*
	 * The zoom the picture was made with: the source node takes it for what the ISP applied
	 * (-[BWMultiStreamCameraSourceNode _ispAppliedZoomFactorFromSampleBufferMetadataDictionary:outputIndex:])
	 * and would make up the rest of what was asked for itself; without it, a zoomed preview stood still.
	 */
	/* (in the units it asked in: the sensor's zoom times the camera's base, or what it asked when that was less) */
	{
		double base = st_of != NULL ? st_of->base_zoom : 1, asked = frame_request > 0 ? frame_request : (st_of ? st_of->zoom_asked : 0);
		double applied = isp->zoom * base;

		md_put(m, MD_ZOOM, number_f(asked > 0 && asked < applied ? asked : applied));
	}
	return m;
}

#ifdef HAKIOS_IOS27
/* On 24B119 the primary scaler accounts for ZoomFactor. StillImage
 * (stream output 3) instead accounts for the format's zoom when
 * computing the remaining crop. The frame is already in the requested
 * field of view, including the wide camera's base factor. Pass that
 * factor in graph units, only in this still's own metadata. Preserve
 * separate application crops and never consult the next frame's zoom. */
static void
still_format_zoom(const struct stream *s, CFMutableDictionaryRef m)
{
	if (!s->kona_live || s->zoom_mode != 1 || !m || !md_key[MD_ZOOM]) return;
	CFStringRef key = CFSTR("NondisruptiveSwitchingFormatZoomFactor");
	CFNumberRef z = CFDictionaryGetValue(m, md_key[MD_ZOOM]);
	double factor = 0;
	if (!z || CFGetTypeID(z) != CFNumberGetTypeID() || !CFNumberGetValue(z, kCFNumberDoubleType, &factor) ||
	    !(factor > 1 && factor <= MAX_ZOOM) || CFDictionaryGetValue(m, key)) return;
	CFDictionarySetValue(m, key, z);
	say("%s StillImage applied zoom=%.3f crop=%.3f", s->camera->chip, factor, wide_crop(s, (float)factor));
}
#endif

/* a locked buffer's planes, as render_piece() writes them: each there, with the rows and the bytes of a row drawn */
static bool
planes_drawable(CVPixelBufferRef pb, uint32_t pf, uint32_t width, uint32_t height)
{
	if (pf == PF_BGRA) {
		return CVPixelBufferGetBaseAddress(pb) != NULL && CVPixelBufferGetBytesPerRow(pb) >= 4 * (size_t)width;
	}
	return CVPixelBufferGetPlaneCount(pb) >= 2 && CVPixelBufferGetBaseAddressOfPlane(pb, 0) != NULL &&
	    CVPixelBufferGetBaseAddressOfPlane(pb, 1) != NULL && CVPixelBufferGetBytesPerRowOfPlane(pb, 0) >= width &&
	    CVPixelBufferGetBytesPerRowOfPlane(pb, 1) >= ((size_t)width + 1) / 2 * 2 && CVPixelBufferGetHeightOfPlane(pb, 0) >= height &&
	    CVPixelBufferGetHeightOfPlane(pb, 1) >= ((size_t)height + 1) / 2;
}

static void
draw_card(CVPixelBufferRef pb, uint32_t width, uint32_t height, uint64_t frame)
{
	const uint32_t bar = (uint32_t)(frame * 48 % width);

	for (uint32_t y = 0; y < height; y++) {
		uint8_t *row = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0) + y * CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
		for (uint32_t x = 0; x < width; x += 64) {
			memset(row + x, (int)(90 + 8 * ((x / 64 + 5 * (y / 64)) % 16)), width - x < 64 ? width - x : 64);
		}
		memset(row + bar, 250, width - bar < 48 ? width - bar : 48);
	}
	for (uint32_t y = 0; y < (height + 1) / 2; y++) {
		memset((uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1) + y * CVPixelBufferGetBytesPerRowOfPlane(pb, 1), 128,
		    (width + 1) / 2 * 2);
	}
}

/* True: a picture went to the output (no buffer free, or one of a shape this does not draw: false) */
static bool
deliver(struct stream *s, struct output *out, const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw,
    CFDictionaryRef metadata, pthread_mutex_t *lock, dispatch_qos_class_t qos, struct preview_sample *preview)
{
	CVPixelBufferRef pb = NULL;
	uint32_t pf, width, height;

	/*
	 * (LOCK: the stream's, taken here for the graph's pool and for its handler and nothing else, the picture made
	 * without it -- a photograph made on its own queue, the frames going on meanwhile; NULL: the caller holds it)
	 */
	if (lock != NULL) {
		pthread_mutex_lock(lock);
		pb = s->graph_running && out->handler != NULL && out->config != NULL ? output_buffer(out) : NULL;
		pthread_mutex_unlock(lock);
	} else {
		pb = output_buffer(out);
	}
	if (pb == NULL) {
		return false;
	}
	pf = CVPixelBufferGetPixelFormatType(pb);
	width = (uint32_t)CVPixelBufferGetWidth(pb);
	height = (uint32_t)CVPixelBufferGetHeight(pb);
	if (width == 0 || height == 0 || (pf != PF_420F && pf != PF_420V && pf != PF_BGRA)) {
		if (out->delivered == 0 && out->said_shape == false) {
			out->said_shape = true;
			say("%s: %ux%u %c%c%c%c buffers are not for this ISP", out->name, width, height, pf >> 24, pf >> 16 & 255,
			    pf >> 8 & 255, pf & 255);
		}
		CVPixelBufferRelease(pb);
		return false;
	}
	struct render_job job = { isp, f, raw, pb, pf, width, height, 8, strcmp(out->name, "StillImage") == 0 && pf != PF_BGRA, preview };
#ifdef HAKIOS_IOS27
	if (!lock && preview && preview->loan && !job.still && cam_gpu_shape(width, height, pf, s->gpu_video)) {
		const char *why = "unknown";
		uint64_t start = mach_absolute_time(), cpu = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
		/* The worker owns the frame and joins before another stream starts.
		 * Let stop and reconfiguration detach their graph while we wait.
		 * Retain both references so pointer reuse cannot pass this check. */
		CFTypeRef config = CFRetain(out->config), handler = CFRetain(out->handler);
		/* Match draw_card even after a CPU still, dropped frames or warmup.
		 * Zero means off, otherwise one plus the bar's first column. */
		int card = test_card ? 1 + (int)(out->delivered * 48 % width) : 0;
		pthread_mutex_unlock(&s->lock);
		enum cam_result result = cam_gpu_run(preview->fd, preview->loan, isp, pb, card, &why, &preview->timing);
		pthread_mutex_lock(&s->lock);
		preview->changed = !s->graph_running || config != out->config || handler != out->handler;
		CFRelease(config);
		CFRelease(handler);
		if (result == CAM_UNCONFIRMED) {
			say("cam-gpu stop reason=%s, no fence or no release, quarantine", why);
			preview->unconfirmed = true;
			CVPixelBufferRelease(pb);
			return false;
		}
		if (preview->changed) {
			CVPixelBufferRelease(pb);
			return false;
		}
		if (result == CAM_FALLBACK) {
			say("cam-gpu fallback=%s before submit, CPU for this stream", why);
			preview->stop_gpu = true;
		}
		if (result == CAM_RENDERED) {
			preview->cpu_ns = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - cpu;
			preview->wall = mach_absolute_time() - start;
			preview->paths = ISP_GPU;
#ifdef __APPLE__
			size_t size = sizeof(preview->mhz);
			if (sysctlbyname("hw.thermal.cpu_mhz_v1", &preview->mhz, &size, NULL, 0) ||
			    size != sizeof(preview->mhz)) preview->mhz.groups = 0;
#endif
			s->render_wall += preview->wall;
			s->render_cpu_ns += preview->cpu_ns;
			goto attach;
		}
	}
#endif
	/*
	 * (the planes the pieces will write, there and as large as they are drawn: a buffer that cannot be locked,
	 * or whose planes are not, would have them write through a null or short plane -- it is let go, and the frame
	 * is not given to this output)
	 */
	bool locked = CVPixelBufferLockBaseAddress(pb, 0) == kCVReturnSuccess;

	if (!locked || !planes_drawable(pb, pf, width, height)) {
		if (!out->said_lock) {
			out->said_lock = true;
			say("%s: a %ux%u buffer %s: frames not given to it", out->name, width, height,
			    locked ? "with a plane missing or too small" : "that cannot be locked");
		}
		if (locked) {
			CVPixelBufferUnlockBaseAddress(pb, 0);
		}
		CVPixelBufferRelease(pb);
		return false;
	}


	uint64_t began = mach_absolute_time();

	dispatch_apply_f(job.pieces, dispatch_get_global_queue(qos, 0), &job, render_piece);
	/*
	 * Under iOS 27 here the preview showed the picture in bands, the rest of each frame black, at 6.5 frames a second;
	 * with one piece the whole picture, at 0.9. The pieces now count themselves, each with a release as it ends and
	 * this thread with an acquire, and wait here if any is not done: with that the whole picture shows, at 8 a second
	 * (logs/085827-run.log in hakios-sm7325) -- and the wait was never needed, dispatch_apply_f came back with every
	 * piece done. What the bands were is then the order of the pieces' writes as the frame's next readers see them,
	 * the window server and the kernel's display reading the same pages; the release and acquire put them in order.
	 */
	for (unsigned waited = 0; __atomic_load_n(&job.done, __ATOMIC_ACQUIRE) < job.pieces && waited < 1000; waited++) {
		static int told;

		if (waited == 0 && !told) {
			told = 1;
			say("%s: dispatch_apply came back with %u of %u pieces done: the rest waited for", out->name,
			    __atomic_load_n(&job.done, __ATOMIC_ACQUIRE), job.pieces);
		}
		usleep(200);
	}
	if (!job.still) {
		uint64_t wall = mach_absolute_time() - began;
		if (preview && __atomic_load_n(&job.done, __ATOMIC_ACQUIRE) == job.pieces) {
			preview->paths = pf == PF_BGRA ? ISP_BGRA : __atomic_load_n(&job.paths, __ATOMIC_RELAXED);
			preview->cpu_ns = __atomic_load_n(&job.cpu_ns, __ATOMIC_RELAXED);
			preview->wall = wall;
			if (preview->paths == ISP_FOUR) ++s->render_four;
		}
		s->render_wall += wall;
		s->render_busy += __atomic_load_n(&job.busy, __ATOMIC_RELAXED);
		s->render_cpu_ns += __atomic_load_n(&job.cpu_ns, __ATOMIC_RELAXED);
	}
	if (job.still) {
		static mach_timebase_info_data_t tb;

		if (tb.denom == 0) {
			mach_timebase_info(&tb);
		}
		say("%s: %ux%u made of every pixel in %.0f ms", out->name, width, height,
		    (double)(mach_absolute_time() - began) * tb.numer / tb.denom / 1e6);
	}
	if (test_card && !job.still && pf != PF_BGRA) {
		draw_card(pb, width, height, out->delivered);
	}
	CVPixelBufferUnlockBaseAddress(pb, 0);
#ifdef HAKIOS_IOS27
attach:
#endif
	CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_601_4, kCVAttachmentMode_ShouldPropagate);
	CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
	CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2,
	    kCVAttachmentMode_ShouldPropagate);

	if (metadata != NULL) {
		CFMutableDictionaryRef m = CFDictionaryCreateMutableCopy(NULL, 0, metadata);

		if (!m) {
			CVPixelBufferRelease(pb);
			return false;
		}
#ifdef HAKIOS_IOS27
		if (job.still) still_format_zoom(s, m);
#endif
		CVBufferSetAttachment(pb, md_attachment, m, kCVAttachmentMode_ShouldPropagate);
		CFRelease(m);
	}

	CMTime pts = CMClockMakeHostTimeFromSystemUnits(f->time);

	if (lock != NULL) {
		pthread_mutex_lock(lock);
		if (s->graph_running && out->handler != NULL) {
			((pixel_buffer_handler)out->handler)(pb, pts);
		}
		pthread_mutex_unlock(lock);
	} else {
#ifdef HAKIOS_IOS27
#ifdef __APPLE__
		if (s->video_trace && out == &s->out[0])
			hakios_video_given(width, height, pf, preview && preview->paths == ISP_GPU, pts);
#endif
		/* The leased still runs under s->lock. Its handler may synchronously enter the graph. */
		if (job.still && s->photo_requested) {
			hakios_photo_given(pts, s->photo_requested);
			s->photo_requested = 0;
		}
#endif
		((pixel_buffer_handler)out->handler)(pb, pts);
	}
	/*
	 * The moving picture's buffers are kept for HELD frames after they are given. The preview's pool
	 * would otherwise hand a buffer straight back -- the graph lets go of it as soon as it has passed
	 * it on -- while it is still on its way to the screen (the preview sink, Camera.app's image queue,
	 * the window server copying it), and the next frame drawn into it showed as bands of two frames,
	 * torn across. Kept, they make the pool take others. (One kept was not enough.)
	 */
	if (strcmp(out->name, "StillImage") != 0) {
		if (out->held[out->held_next] != NULL) {
			CVPixelBufferRelease(out->held[out->held_next]);
		}
		out->held[out->held_next] = pb;
		out->held_next = (out->held_next + 1) % HELD;
	} else {
		CVPixelBufferRelease(pb);
	}
	if (out->delivered++ == 0) {
		say("%s: the first picture given (%ux%u %c%c%c%c)", out->name, width, height, pf >> 24, pf >> 16 & 255,
		    pf >> 8 & 255, pf & 255);
	}
	return true;
}

/*
 * A photograph made on a queue of its own: the whole sensor, every pixel demosaiced, 4224x2376 in some 225 ms -- made
 * on the frames' thread it held them up for that long, seven frames of the preview lost at every photograph, and its
 * pieces took the big cores from the preview's for the seconds after (28.11). Here the frame's raw words are copied and
 * the photograph made at utility QoS, the frames going on: 5 of some 92 frames lost in the 3 s after the shutter, where
 * at user-initiated (the photograph in 0.45-0.9 s rather than 1-2.9) it was 12 and 24; the stream's stop waits for it.
 */
struct still_job {
	struct stream *s;
	struct output *out;
	struct isp isp;
	struct hakios_camera_frame f;
	uint8_t *raw;
	CFDictionaryRef metadata;
};

static void
still_work(void *context)
{
	struct still_job *j = context;

	deliver(j->s, j->out, &j->isp, &j->f, j->raw, j->metadata, &j->s->lock, QOS_CLASS_UTILITY, NULL);
	say("the photograph is given (%llu so far)", (unsigned long long)__atomic_add_fetch(&j->s->stills_given, 1, __ATOMIC_RELAXED));
	free(j->raw);
	if (j->metadata != NULL) {
		CFRelease(j->metadata);
	}
	__atomic_sub_fetch(&j->s->stills_pending, 1, __ATOMIC_RELEASE);
	free(j);
}

/* (the frame's thread, holding the stream's lock: false if it could not be queued -- then made here, as before) */
static bool
still_queue(struct stream *s, struct output *out, const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw,
    CFDictionaryRef metadata)
{
	static dispatch_queue_t q;
	static dispatch_once_t once;
	size_t bytes = (size_t)f->stride * f->height;
	struct still_job *j = calloc(1, sizeof(*j));

	dispatch_once(&once, ^{
		q = dispatch_queue_create("hakios-camera-still", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
	});
	if (j == NULL || q == NULL || (j->raw = malloc(bytes)) == NULL) {
		free(j);
		return false;
	}
	memcpy(j->raw, raw, bytes);
	j->s = s;
	j->out = out;
	j->isp = *isp;
	j->f = *f;
	j->metadata = metadata != NULL ? CFRetain(metadata) : NULL;
	__atomic_add_fetch(&s->stills_pending, 1, __ATOMIC_ACQUIRE);
	dispatch_async_f(q, j, still_work);
	return true;
}

/*
 * The scene's light as the cameras' tuning measures it (Qualcomm's lux index, higher is darker): about
 * 46 a doubling of exposure times gain, 197 at a 33 ms exposure and 1x -- the black level's ranges in
 * the tuning of the wide camera pair lux indexes with gains, 195-200 with 1-1.1x and 380-385 with
 * 15.9-16x, at the longest exposure a frame at 30 a second allows.
 */
static float
lux_index(const struct isp *isp, const struct hakios_camera_frame *f)
{
	double exposure = f->exposure_lines * (double)f->line_ns / 1e9 * f->gain / f->gain_unity * isp->digital;

	return (float)(197 + 46 * log2(exposure > 1e-6 ? exposure / 0.0333 : 1e-6 / 0.0333));
}

/*
 * The light's colour temperature: where the white balance is on the line of the tuning's reference
 * lights; without them, guessed from how much more the blue is raised than the red, by what is typical of a phone's sensor --
 * blue's gain over red's about 0.8 in daylight (6500 K), 1.3 under a fluorescent tube (4000 K), 2 under
 * a filament lamp (2850 K) -- between those on the logarithm of the ratio, and no further.
 */
static float
colour_temperature(const struct isp *isp)
{
	static const float ratio[3] = { 0.8f, 1.3f, 2.0f }, kelvin[3] = { 6500, 4000, 2850 };
	float r = isp->wb[0] > 0 ? isp->wb[2] / isp->wb[0] : 1, cct = isp_cct(isp);

	if (cct > 0) {
		return cct;     /* (by the tuning's reference lights) */
	}

	if (r <= ratio[0]) {
		return kelvin[0];
	}
	for (int i = 1; i < 3; i++) {
		if (r <= ratio[i]) {
			float t = logf(r / ratio[i - 1]) / logf(ratio[i] / ratio[i - 1]);

			return kelvin[i - 1] + t * (kelvin[i] - kelvin[i - 1]);
		}
	}
	return kelvin[2];
}

/*
 * Focus, where the camera has a lens motor (the frames' focus is a position, not HAKIOS_CAMERA_NO_FOCUS:
 * the wide camera's): by contrast, as there is nothing else to go by -- the sensor's phase-detection
 * pixels are not read. A search climbs from where the lens is: a step of AF_STEP one way, on that way
 * while the middle of the picture gets sharper, back the other way if the first step was not, until
 * two steps in a row are less sharp than the sharpest (or the travel, AF_NEAR to AF_FAR, ends); then
 * around the sharpest in steps of AF_FINE, and there it stays. Each place is measured two frames after
 * the lens was told to go there (it settles in less than one). The lens is only ever moved a step at a
 * time: thrown across its travel it knocked, audibly, against its stop at 0. In focus, it stays until
 * the middle has been a good deal less sharp or quite differently lit for a second, and then until
 * the picture has kept still for a third of one: no searching while the phone is being moved.
 * A focus asked for (a tap: AutoFocusNow, on the window AFWindowParams gave) sweeps instead: the
 * lens is walked to the nearer end of its travel, then measured towards the other in steps of
 * AF_STEP until it is past the sharpest (two steps in a row well under it), then around the sharpest
 * -- it finds what was tapped however far out of focus it was, where the climb gave up on the flat
 * of the curve.
 */
enum { AF_WATCH, AF_STEADY, AF_CLIMB, AF_SWEEP, AF_FINE_SEARCH, AF_SETTLE };
#define AF_NEAR         16              /* (off the stop at 0) */
#define AF_FAR          768             /* (its module file's actuator region goes to 700; near 1023 the PM8008i's LDO5 said over-current) */
#define AF_STEP         48
#define AF_FINE         12

struct af {
	int             state;
	uint32_t        at, target;     /* where the lens was told to go; where it is going a step at a time */
	unsigned        wait;           /* frames before the next measurement */
	int             way;            /* +1 nearer, -1 further */
	bool            turned;
	unsigned        worse;          /* steps in a row less sharp than the sharpest */
	uint32_t        start, best, fine_to;
	float           best_sharpness;
	float           sharpness, level;       /* in focus: the middle's, to watch */
	float           last_sharpness, last_level;
	unsigned        unlike, steady, steps;
	bool            now;            /* asked for: no waiting for the picture to keep still */
	bool            sweep;          /* ... and the whole travel measured */
	float           sum_sharpness, sum_level;
	unsigned        measured;
	unsigned        tick;           /* (frames while watching: a measurement every 4th) */
};

static void
af_go(int device, struct af *af, uint32_t target)
{
	struct hakios_camera_command c = { .command = HAKIOS_CAMERA_FOCUS };

	af->target = target < AF_NEAR ? AF_NEAR : target > AF_FAR ? AF_FAR : target;
	c.a = af->at < af->target ? (af->target - af->at > AF_STEP ? af->at + AF_STEP : af->target) :
	    (af->at - af->target > AF_STEP ? af->at - AF_STEP : af->target);
	af->at = c.a;
	/*
	 * The lens settles in a few milliseconds; what is spoilt is the frame being exposed while it moved
	 * (written at a frame's end, the next one's exposure has begun): one frame let go by before a
	 * measurement, none on the way.
	 */
	af->wait = af->at == af->target ? 1 : 0;
	af->steps++;
	af->sum_sharpness = af->sum_level = 0;
	af->measured = 0;
	(void)write(device, &c, sizeof(c));
}

static void
af_frame(int device, struct af *af, const struct hakios_camera_frame *f, const uint8_t *raw, const float window[4], bool locked)
{
	float level, sharpness;
	unsigned needed = f->gain >= 16 * f->gain_unity ? 2 : 1;      /* (in the dark, two frames to a measurement) */

	if (f->focus == HAKIOS_CAMERA_NO_FOCUS) {
		return;
	}
	if (af->at == 0 && af->target == 0) {
		af->at = af->target = f->focus;         /* (where the kernel put it) */
	}
	if (af->wait > 0) {
		af->wait--;
		return;
	}
	if (af->at != af->target) {
		af_go(device, af, af->target);          /* (the next step of a longer way) */
		return;
	}
	/*
	 * In focus and watching for the scene to change, every 4th frame is enough to see it (an eighth of a second):
	 * measuring every one took 3.8 ms of each frame on the phone, 28.11. A focus being looked for measures every frame.
	 */
	if (af->state == AF_WATCH && !af->now && (++af->tick & 3) != 0) {
		return;
	}
	sharpness = isp_sharpness(f, raw, window[0], window[1], window[2], window[3], &level);
	af->sum_sharpness += sharpness;
	af->sum_level += level;
	if (++af->measured < needed) {
		return;
	}
	sharpness = af->sum_sharpness / af->measured;
	level = af->sum_level / af->measured;
	af->sum_sharpness = af->sum_level = 0;
	af->measured = 0;
	switch (af->state) {
	case AF_WATCH:
		if (locked || (af->sharpness > 0 && sharpness > af->sharpness * 0.6f && level > af->level * 0.7f &&
		    level < af->level * 1.4f)) {
			af->unlike = 0;
			return;
		}
		if (af->sharpness > 0 && ++af->unlike < 30) {
			return;
		}
		af->state = AF_STEADY;
		af->steady = 0;
		af->last_sharpness = sharpness;
		af->last_level = level;
		return;
	case AF_STEADY:
		if (fabsf(sharpness - af->last_sharpness) < 0.15f * af->last_sharpness && fabsf(level - af->last_level) < 0.1f * af->last_level) {
			af->steady++;
		} else {
			af->steady = 0;
		}
		af->last_sharpness = sharpness;
		af->last_level = level;
		if (af->steady < 10 && !af->now) {
			return;
		}
		af->now = false;
		if (af->sweep) {
			af->sweep = false;
			af->state = AF_SWEEP;
			af->best_sharpness = -1;
			af->worse = 0;
			af->steps = 0;
			af->way = af->at - AF_NEAR < AF_FAR - af->at ? 1 : -1;
			af_go(device, af, af->way > 0 ? AF_NEAR : AF_FAR);     /* (walked there a step at a time) */
			return;
		}
		af->state = AF_CLIMB;
		af->best = af->start = af->at;
		af->best_sharpness = sharpness;
		af->way = af->at + AF_STEP > AF_FAR ? -1 : 1;
		af->turned = false;
		af->worse = 0;
		af->steps = 0;
		af_go(device, af, (uint32_t)((int)af->at + af->way * AF_STEP));
		return;
	case AF_CLIMB: {
		int next = (int)af->at + af->way * AF_STEP;
		bool end = next < AF_NEAR || next > AF_FAR;

		if (sharpness > af->best_sharpness * 1.02f) {
			af->best = af->at;
			af->best_sharpness = sharpness;
			af->worse = 0;
		} else {
			af->worse++;
		}
		if (af->worse < 2 && !end) {
			af_go(device, af, (uint32_t)next);
			return;
		}
		next = (int)af->best - af->way * AF_STEP;
		if (!af->turned && af->best == af->start && next >= AF_NEAR && next <= AF_FAR) {
			/* not sharper that way at all: the other way, from where it started */
			af->turned = true;
			af->way = -af->way;
			af->worse = 0;
			af_go(device, af, (uint32_t)next);
			return;
		}
		af->state = AF_FINE_SEARCH;
		af->fine_to = af->best + 2 * AF_FINE > AF_FAR ? AF_FAR : af->best + 2 * AF_FINE;
		af_go(device, af, af->best > 2 * AF_FINE + AF_NEAR ? af->best - 2 * AF_FINE : AF_NEAR);
		return;
	}
	case AF_SWEEP:
		say("focus: sweep: %u %.4f", af->at, sharpness);
		if (sharpness > af->best_sharpness) {
			af->best = af->at;
			af->best_sharpness = sharpness;
			af->worse = 0;
		} else if (sharpness < af->best_sharpness * 0.85f) {
			af->worse++;
		}
		if (af->worse < 2 && (int)af->at + af->way * AF_STEP >= AF_NEAR && (int)af->at + af->way * AF_STEP <= AF_FAR) {
			af_go(device, af, (uint32_t)((int)af->at + af->way * AF_STEP));
			return;
		}
		af->state = AF_FINE_SEARCH;
		af->fine_to = af->best + 2 * AF_FINE > AF_FAR ? AF_FAR : af->best + 2 * AF_FINE;
		af_go(device, af, af->best > 2 * AF_FINE + AF_NEAR ? af->best - 2 * AF_FINE : AF_NEAR);
		return;
	case AF_FINE_SEARCH:
		if (sharpness > af->best_sharpness) {
			af->best = af->at;
			af->best_sharpness = sharpness;
		}
		if (af->at + AF_FINE <= af->fine_to) {
			af_go(device, af, af->at + AF_FINE);
			return;
		}
		af->state = AF_SETTLE;
		af_go(device, af, af->best);
		return;
	case AF_SETTLE:
		af->state = AF_WATCH;
		af->sharpness = sharpness;
		af->level = level;
		af->unlike = 0;
		say("focus: the lens at %u after %u moves (sharpness %.3f)", af->at, af->steps, sharpness);
		return;
	}
}

/* the sensor's colour tuning, when the image has one (fw/camera-<chip>.isp, components/camera/tools/camtuning.py: the chip in lower case) */
static void
load_tuning(struct isp *isp, const struct hakios_camera_frame *f)
{
	char chip[sizeof(f->chip) + 1] = "", path[96];

	for (size_t i = 0; i < sizeof(f->chip) && f->chip[i] != '\0'; i++) {
		chip[i] = (char)tolower((unsigned char)f->chip[i]);
	}
	snprintf(path, sizeof(path), "/hakios/fw/camera-%s.isp", chip);
	if (isp_load_tuning(isp, path)) {
		say("the %s's colour tuning from %s: %u colour matrices' lights, %u lens shadings'", f->chip, path,
		    isp->tuning->ccm.lights, isp->tuning->lsc.lights);
	} else {
		say("no colour tuning for the %s (%s): no colour matrix, no lens shading", chip, path);
		isp_set_ccm(isp, (const float[9]){ 1, 0, 0, 0, 1, 0, 0, 0, 1 });
		isp->lsc.on = false;
	}
}

/* a frame's header as the one its buffer was sized by: whatever the buffer's size and the ISP's reading follow from */
static bool
same_shape(const struct hakios_camera_frame *f, const struct hakios_camera_frame *head)
{
	return f->header_bytes == head->header_bytes && f->sensor == head->sensor && f->format == head->format &&
	    f->width == head->width && f->height == head->height && f->stride == head->stride;
}

/*
 * The kernel's camera has had a fault (EIO): it stays off for the rest of the run (sys/board/camera.h), so no worker is
 * made again -- each would fail at once, at every RequestStreams -- and the graph's start is told so.
 */
static bool kernel_fault;

/* The pixel handler accepts only real pictures. Do not feed it a null
 * buffer or carry an unfulfilled shutter over into the next session. */
static void
worker_finished(struct stream *s)
{
	pthread_mutex_lock(&s->lock);
	if (s->kona_live) {
		if (s->switchable) stream_dark_locked(s);
		s->graph_running = false;
		s->stills_wanted = 0;
	}
	__atomic_store_n(&s->worker_done, true, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&s->lock);
}

/* A cleanly unwound K40 session returns EPIPE until close. Only EIO
 * forbids future opens. The kernel owns the restart budget. */
static bool
end_of_session(const struct stream *s, int error)
{
	if (s->kona_live && error == EPIPE) {
		say("%s session ended, closing for a fresh reservation", s->camera->chip);
		return true;
	}
	if (error == EIO) {
		say("the kernel's camera has had a fault: no more frames");
		__atomic_store_n(&kernel_fault, true, __ATOMIC_RELEASE);
		return true;
	}
	return false;
}

static void *
worker(void *context)
{
	CMBaseObjectRef o = context;
	struct stream *s = stream_of(o);
	struct hakios_camera_frame head;
	struct hakios_camera_lease loan;
	bool mapped = false;
	struct isp isp;
	struct isp_stats st;
	uint8_t *buffer = NULL;
	size_t bytes = 0;
	uint32_t tuned_for = ~0u;
	bool switched = false;
	float lux = -1, cct = -1;
	struct af af = { 0 };
	int device = open(HAKIOS_CAMERA_DEVICE, O_RDWR), failures = 0;
	int open_error = device < 0 ? errno : 0;

	pthread_setname_np("hakios-camera");
	/*
	 * The frames' pump, at the interface's QoS: as a plain thread (timeshare 31) it was the first to go without a core when
	 * a photograph's processing and the window server took all there were -- read() held up 190 ms, seven frames of the
	 * preview lost at a time (28.11); its pictures' pieces were the interface's already
	 */
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
	if (device < 0) {
		(void)end_of_session(s, open_error);
		say("no %s (%s): no frames", HAKIOS_CAMERA_DEVICE, strerror(open_error));
		worker_finished(s);
		return NULL;
	}
	/* Opening reserves the service but does not start the IFE. Even the
	 * header read would start it, so select here, including on return to
	 * the rear. Never present the previous module if a switch failed. */
	const uint32_t expected = s->camera->sensor;
	if (s->switchable) {
		struct hakios_camera_command c = { .command = HAKIOS_CAMERA_SENSOR, .a = expected, .b = ~0u };
		if (write(device, &c, sizeof(c)) != (ssize_t)sizeof(c)) {
			int why = errno;

			say("camera %u selection refused before first read (%s)", expected, strerror(why));
			if (why == ENXIO) __atomic_store_n(&s->refused, true, __ATOMIC_RELEASE);
			close(device);
			worker_finished(s);
			return NULL;
		}
	}
	isp_init(&isp);
	isp.neutral_if_untuned = s->kona_live && s->camera->sensor;
	const bool use_four = s->kona_live && s->preview4;
	s->render_four = 0;
	s->render_wall = s->render_busy = s->render_cpu_ns = 0;
	if (use_four) say("IMX582 isp4 armed for 1504x1128 420f at 1x");
	/* (where a frame's time goes, said every 60 frames: the read, the statistics and exposure, the focus, each output) */
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	uint64_t t_read = 0, t_stats = 0, t_af = 0, t_out[OUTPUTS] = { 0 }, n_out[OUTPUTS] = { 0 }, t_wait = 0, window_start = 0, window_frames = 0;
	uint64_t mark = mach_absolute_time();
	struct preview_window previews = { 0 };
	struct lease_times lease = { 0 };
	uint64_t cpu_start = 0;
#ifdef HAKIOS_IOS27
	struct preview_gpu_watch watch = {0};
	bool gpu_preview = s->kona_live && s->gpu_preview == 1;
	if (gpu_preview) cam_gpu_warm(s->gpu_video);
#endif
	unsigned trace_frames = 0;
	uint64_t trace_from = 0, trace_cpu = 0, trace_busy = 0, trace_wall = 0;
	while (__atomic_load_n(&s->running, __ATOMIC_ACQUIRE) && failures < 5) {
		ssize_t n;

		if (buffer == NULL && !mapped) {
			n = read(device, &head, sizeof(head));
			if (n != (ssize_t)sizeof(head)) {
				failures += n < 0 && errno == EAGAIN ? 0 : 1;
				if (n < 0 && end_of_session(s, errno)) break;
				continue;
			}
			if (head.unused == HAKIOS_CAMERA_LOAN) {
				if (!hakios_camera_loan_shape(&head) || head.sensor != expected ||
				    (s->camera->sensor && !s->switchable) || !isp_frame_readable(&head)) {
					say("no compatible wired sensor for this stream");
					break;
				}
				mapped = true;
				bytes = sizeof(loan);
				say("%s RAW10 %ux%u stride %u, read-only frame leases", head.chip, head.width, head.height, head.stride);
				continue;
			}
			if (s->kona_live) {
				say("wired camera did not offer a frame lease");
				break;
			}
			if (head.sensor != sensor_of(s->camera, &head)) {
				/* another camera's frames (the kernel's last sensor): changed, and the next ones are this one's */
				if (!switched) {
					struct hakios_camera_command c = { .command = HAKIOS_CAMERA_SENSOR, .a = sensor_of(s->camera, &head), .b = ~0u };

					switched = true;
					say("the kernel's frames are camera %u's: to %u, the %s", head.sensor, c.a, s->camera->name);
					(void)write(device, &c, sizeof(c));
				}
				continue;
			}
			/*
			 * (a header that no buffer is to be sized from, or whose frame the ISP would read past the end of: anything
			 * but RAW10, too small, or lines too short for their pixels -- any stride of at least the width was taken
			 * here, where RAW10 takes five bytes for four pixels)
			 */
			if (head.header_bytes < sizeof(head) || head.header_bytes > 4096 || !isp_frame_readable(&head) ||
			    (uint64_t)head.stride * head.height > (64u << 20)) {
				failures++;
				continue;
			}
			bytes = head.header_bytes + (size_t)head.stride * head.height;
			buffer = malloc(bytes);
			if (buffer == NULL) {
				say("no memory for a frame of %zu bytes", bytes);
				break;
			}
			say("frames of %ux%u from the kernel (the %s)", head.width, head.height, s->camera->name);
			continue;
		}
		bool profile = mapped && s->kona_live && s->gpu_preview;
		uint64_t cpu0 = profile ? clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) : 0;
		uint64_t r0 = mach_absolute_time();
		n = read(device, mapped ? (void *)&loan : (void *)buffer, bytes);
		int read_error = n < 0 ? errno : 0;
		uint64_t r1 = mach_absolute_time();
		uint64_t cpu1 = profile ? clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) : 0;

		const struct hakios_camera_frame *f = mapped ? &loan.frame : (const void *)buffer;
		if (mapped && n >= 0 && (n != (ssize_t)sizeof(loan) || !hakios_camera_lease_valid(&loan) ||
		    f->sensor != expected || !same_shape(f, &head))) {
			say("invalid RAW10 lease, closing the stream");
			break;  /* close releases a lease even if the reply was malformed */
		}

		/*
		 * (each frame the shape the buffer was sized for: a sensor or mode changed meanwhile -- another opener's
		 * HAKIOS_CAMERA_SENSOR -- would have the ISP read past the buffer's end. Back to the header, sized anew.
		 * A smaller frame comes as a short read, its header whole: that is a change of shape too, not a failure --
		 * five of them in a row ended the frames for good)
		 */
		if (n >= (ssize_t)sizeof(head) && !same_shape(f, &head)) {
			say("the kernel's frames changed shape (%ux%u, camera %u): sized again", f->width, f->height, f->sensor);
			free(buffer);
			buffer = NULL;
			continue;
		}
		if (n != (ssize_t)bytes) {
			if (n < 0 && end_of_session(s, read_error)) break;
			failures += read_error == EAGAIN ? 0 : 1;
			continue;
		}
		failures = 0;

		const uint8_t *raw = mapped ? (const uint8_t *)(uintptr_t)loan.address : buffer + f->header_bytes;
		struct hakios_camera_command c;

		if (window_start == 0) window_start = r0;
		if (profile && window_frames == 0) cpu_start = cpu0;
		t_wait += r0 - mark;
		t_read += r1 - r0;
		if (profile) lease_time(&lease, f, r0, r1, cpu1 >= cpu0 ? cpu1 - cpu0 : 0);
		if (mapped && s->kona_live && s->ae30) {
			isp.ae30 = preview_cadence(s, mapped);
			isp_ae_feedback(&isp, f);
			if (!s->frames || s->frames % 60 == 0) {
				say("%s ae30 mode=%u active=%u lines=%u frame=%u gain%u=%u digital=%.3f pending=%u",
				    f->chip, s->ae30, isp.ae30, f->exposure_lines, f->frame_lines, f->gain_unity, f->gain, isp.digital, isp.pending_digital != 0);
			}
		}
		isp_measure(&isp, f, raw, &st);
		isp_awb(&isp, &st);
		if (f->sensor != tuned_for) {
			tuned_for = f->sensor;
			load_tuning(&isp, f);
			isp_awb_begin(&isp);
		}
		/*
		 * Slowly, a second or so: the colour temperature is guessed from the white balance, the tuning it
		 * picks changes what the white balance sees, and the colour matrix makes every swing of it plain.
		 */
		lux = lux < 0 ? lux_index(&isp, f) : lux * 0.9f + lux_index(&isp, f) * 0.1f;
		cct = cct < 0 ? colour_temperature(&isp) : cct * 0.97f + colour_temperature(&isp) * 0.03f;
		isp_tune(&isp, lux, cct);
		float frame_request;
#ifdef HAKIOS_IOS27
		if (s->zoom_mode == 1) {
			frame_request = wide_request(s);
			isp.zoom = wide_crop(s, frame_request);
		} else
#endif
		{
			isp.zoom = s->zoom;
			frame_request = 0;
		}
		isp.turned = f->upside_down;
		if (isp_ae(&isp, f, &st, &c)) {
			if (write(device, &c, sizeof(c)) != (ssize_t)sizeof(c) && isp.ae30) {
				isp_ae_refused(&isp);
				if (s->frames % 60 == 0) say("%s ae30 request refused, retry from current frame", f->chip);
			}
		}
		if (!mapped && s->af_now) {
			s->af_now = false;
			/* (whatever it was doing: at once, from the next frame) */
			af.state = AF_STEADY;
			af.now = true;
			af.sweep = true;
		}
		uint64_t a0 = mach_absolute_time();
		t_stats += a0 - r1;
		if (!mapped) af_frame(device, &af, f, raw, s->af_window, s->af_locked);
		t_af += mach_absolute_time() - a0;
		s->frames++;

		CFDictionaryRef metadata = frame_metadata(&isp, f, &st, s->port, s, frame_request);

		/*
		 * Only once the graph has started the stream. Its PixelBufferHandler blocks hand the buffer
		 * to multiStreamCameraSourceNode_sendBufferToBufferServicingThread, which reaches into the
		 * source node's innards: called before the graph is started (or after it has been torn down)
		 * it walks a pointer that is not there yet and mediaserverd dies of SIGSEGV. The frames
		 * before that are read and thrown away, which is also what settles the exposure.
		 */
		if (metadata != NULL) {
			pthread_mutex_lock(&s->metadata_lock);
			if (s->metadata != NULL) {
				CFRelease(s->metadata);
			}
			s->metadata = CFRetain(metadata);
			pthread_mutex_unlock(&s->metadata_lock);
		}
		pthread_mutex_lock(&s->lock);
		struct preview_sample primary = { 0 };
#ifdef HAKIOS_IOS27
		if (mapped && gpu_preview && !s->stills_wanted &&
		    (!watch.retry_ns || preview_gpu_ready(&watch, clock_gettime_nsec_np(CLOCK_MONOTONIC)))) {
			primary.loan = &loan;
			primary.fd = device;
		}
#endif
		uint64_t d_first = mach_absolute_time();
		for (int i = 0; s->graph_running && i < OUTPUTS; i++) {
			struct output *out = &s->out[i];

			/*
			 * The scalers' outputs are the moving picture and are given every frame. The still image
			 * output takes its size from the graph's pool. A frame goes to it only
			 * when the graph has asked for one, which is not something to make thirty times a second.
			 */
			bool still = strcmp(out->name, "StillImage") == 0;

			if (out->handler == NULL || out->config == NULL || !(out->enabled || i == 0)) {
				continue;
			}
			if (still && s->stills_wanted == 0) {
				continue;
			}
			uint64_t d0 = mach_absolute_time();
			isp.preview4 = use_four && mapped && i == 0 && !s->stills_wanted;
			/* The ordinary asynchronous still queue copies an entire RAW
			 * image. Finish this still on its lease, before releasing it. */
			if (still && !mapped && still_queue(s, out, &isp, f, raw, metadata)) {
				say("a photograph queued");
			} else if (still) {
				/* (a photograph is given only when it went: one asked for and dropped -- no buffer free -- is asked for still) */
				if (deliver(s, out, &isp, f, raw, metadata, NULL, QOS_CLASS_USER_INTERACTIVE, NULL)) {
					if (mapped && s->kona_live && s->ae30 == 3)
						say("%s ae30 still active=%u exposure_ms=%.2f gain%u=%u digital=%.3f frame=%u pending=%u",
						    f->chip, isp.ae30, f->exposure_lines * (double)f->line_ns / 1e6, f->gain_unity, f->gain, isp.digital,
						    f->frame_lines, isp.pending_digital != 0);
					say("the photograph is given (%llu so far)", (unsigned long long)__atomic_add_fetch(&s->stills_given, 1,
					    __ATOMIC_RELAXED));
				} else {
					still = false;
				}
			} else {
				bool given = deliver(s, out, &isp, f, raw, metadata, NULL, QOS_CLASS_USER_INTERACTIVE,
				    i == 0 && mapped && s->kona_live ? &primary : NULL);
#if defined(HAKIOS_IOS27) && defined(__APPLE__)
				if (!given && i == 0 && s->video_trace)
					hakios_video_given(0, 0, 0, false, (CMTime){0});
#else
				(void)given;
#endif
			}
#ifdef HAKIOS_IOS27
			if (primary.unconfirmed || primary.changed) break;
			if (primary.stop_gpu) gpu_preview = false;
#endif
			t_out[i] += mach_absolute_time() - d0;
			n_out[i]++;
			if (still) {
				s->stills_wanted--;
				trace_frames = 90;
				trace_from = mach_absolute_time();
			}
		}
		pthread_mutex_unlock(&s->lock);
		if (metadata != NULL) {
			CFRelease(metadata);
		}
		if (primary.unconfirmed) break;
		if (mapped) {
			struct hakios_camera_command release = { .command = HAKIOS_CAMERA_RELEASE,
			    .a = (uint32_t)loan.token, .b = (uint32_t)(loan.token >> 32), .c = loan.slot };
			if (write(device, &release, sizeof(release)) != (ssize_t)sizeof(release)) {
				say("RAW10 lease release failed, closing the stream");
				break;
			}
		}
		mark = mach_absolute_time();
#ifdef HAKIOS_IOS27
		if (primary.paths == ISP_GPU) {
			uint64_t wall = primary.wall * tb.numer / tb.denom;
			preview_gpu_measure(&watch, &primary.timing, isp.zoom, wall);
			preview_gpu_completed(&watch, clock_gettime_nsec_np(CLOCK_MONOTONIC),
			    wall, (uint64_t)f->frame_lines * f->line_ns);
		}
#endif
		preview_add(&previews, &primary, isp.zoom, r1 - r0, a0 - r1);
		/* (after a photograph, each frame said: where the next seconds' time goes) */
		if (trace_frames > 0) {
			double k1 = (double)tb.numer / tb.denom / 1e6;

			trace_frames--;
			say("after the photograph: frame %llu at %.1f ms: read %.1f, statistics and focus %.1f, pictures %.1f (processor %.1f, "
			    "%.1f cores)", (unsigned long long)f->sequence, (double)(mark - trace_from) * k1, (double)(r1 - r0) * k1,
			    (double)(d_first - r1) * k1, (double)(mark - d_first) * k1, (double)(s->render_cpu_ns - trace_cpu) / 1e6,
			    s->render_wall - trace_wall ? (double)(s->render_busy - trace_busy) / (s->render_wall - trace_wall) : 0.0);
		}
		trace_cpu = s->render_cpu_ns, trace_busy = s->render_busy, trace_wall = s->render_wall;
		if (++window_frames == 60) {
			double span = (double)(mark - window_start) * tb.numer / tb.denom / 1e9, k = (double)tb.numer / tb.denom / 1e6 / 60;

			say("timing: 60 frames in %.2f s (%.1f a second); a frame: waiting %.1f ms, read %.1f, statistics %.1f, focus %.1f; "
			    "pictures on %.1f cores (%.1f ms of processor a picture); %s %.1f ms x %llu, %s %.1f x %llu, %s %.1f x %llu", span,
			    60 / span, t_wait * k, t_read * k, t_stats * k, t_af * k, s->render_wall ? (double)s->render_busy / s->render_wall : 0.0,
			    n_out[0] ? s->render_cpu_ns / 1e6 / n_out[0] : 0.0,
			    output_names[0], n_out[0] ? t_out[0] * k * 60 / n_out[0] : 0.0, (unsigned long long)n_out[0], output_names[1],
			    n_out[1] ? t_out[1] * k * 60 / n_out[1] : 0.0, (unsigned long long)n_out[1], output_names[2],
			    n_out[2] ? t_out[2] * k * 60 / n_out[2] : 0.0, (unsigned long long)n_out[2]);
			if (profile) {
				uint64_t cpu_end = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
				unsigned n = 60 - lease.invalid;
				double ms = n ? k * 60 / n : 0;
				say("IMX582 lease n=%u queued=%u invalid=%u pre_ready_ms=%.3f tail_ms=%.3f read_cpu_ms=%.3f sensor_ms=%.3f long=%u worker_ms=%.3f copied=0",
				    n, lease.queued, lease.invalid, lease.ready * ms, lease.tail * ms,
				    n ? lease.cpu_ns / 1e6 / n : 0, n ? lease.period_ns / 1e6 / n : 0, lease.long_frame,
				    cpu_end >= cpu_start ? (cpu_end - cpu_start) / 6e7 : 0);
				lease = (struct lease_times){0};
			}
			if (use_four) say("IMX582 isp4: %u complete conversions in 60 frames", s->render_four);
			if (mapped && s->kona_live) preview_report(&previews, s->frames, k * 60, f->chip);
			s->render_four = 0;
			window_frames = 0;
			window_start = mark;
			s->render_wall = s->render_busy = s->render_cpu_ns = 0;
			trace_cpu = trace_busy = trace_wall = 0;
			t_read = t_stats = t_af = t_wait = 0;
			for (int i = 0; i < OUTPUTS; i++) t_out[i] = n_out[i] = 0;
		}
		if (s->frames == 1 || s->frames % 300 == 0) {
			say("frame %llu: exposure %.1f ms, gain %.1fx, digital %.2fx, green %.0f above black; white balance R %.2f "
			    "B %.2f, lux index %.0f, about %.0f K", f->sequence, f->exposure_lines * (double)f->line_ns / 1e6,
			    (double)f->gain / f->gain_unity, isp.digital, st.mean[1], isp.wb[0], isp.wb[2], lux, cct);
		}
	}
#ifdef HAKIOS_IOS27
	preview_gpu_report(&watch);
#endif
	free(buffer);
	close(device);
	if (isp.tuning != NULL) {
		/* (isp_load_tuning()'s: else a start of the camera's -- a turn to the other one -- leaves a tuning behind each time) */
		free(isp.tuning->file);
		free(isp.tuning);
	}
	say("the frames stopped (%llu)", s->frames);
	/* (ended by itself -- faults, reads that kept failing -- or asked to: either way ended, so a start starts it again) */
	worker_finished(s);
	return NULL;
}

/*
 * Reading frames from the kernel and giving them to the graph are two things: the first begins when
 * the capture graph reserves the stream (`graph` false, from the device's RequestStreams: the sensor
 * takes a moment to settle and the exposure longer), the second only when the graph starts the
 * stream itself (`graph` true, the FigCaptureStream start method). On the K40 a stream reserved while
 * another's frames run begins with its start: the service reserves each port in turn when it is made,
 * and a graph may reserve one and give it back, and nothing would begin the other's frames again.
 */
static CMBaseObjectRef all_streams[CAMERAS];    /* the device's, each at its camera's place (NULL: not published) */
/*
 * The starts and stops of both streams, one at a time, each whole: they come from the capture graph's threads,
 * the device's RequestStreams and the streams' finalizing, and a start stops the other stream's frames. Two at
 * once, each reading "running" before the other had written it, could make two workers of a stream (one of them
 * never joined, reading frames into a stream freed under it) or join one twice. The workers never take it: a stop
 * waits for its worker with it held. Also all_streams[] is changed only under it.
 */
static pthread_mutex_t run_lock = PTHREAD_MUTEX_INITIALIZER;
static void stream_stop_locked(CMBaseObjectRef o);

static OSStatus
stream_begin(CMBaseObjectRef o, bool graph)
{
	struct stream *s = stream_of(o);
	OSStatus status = 0;

	pthread_mutex_lock(&run_lock);
	/* Publish delivery to a running worker under the same lock as
	 * worker_finished. If it already ended, publish it to the new one. */
	if (graph) pthread_mutex_lock(&s->lock);
	bool active = s->worker_started && !__atomic_load_n(&s->worker_done, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&kernel_fault, __ATOMIC_ACQUIRE);
	if (active && graph) s->graph_running = true;
	if (graph) pthread_mutex_unlock(&s->lock);
	if (active) {
		if (graph) say("stream: the graph starts the stream (format %d)", s->format_index);
		pthread_mutex_unlock(&run_lock);
		return 0;
	}
	if (__atomic_load_n(&kernel_fault, __ATOMIC_ACQUIRE)) {
		static bool said;

		if (s->worker_started) {
			pthread_join(s->worker, NULL);
			s->worker_started = false;
		}
		if (!said) {
			said = true;
			say("stream: the kernel's camera has had a fault: no frames for the rest of the run");
		}
		pthread_mutex_unlock(&run_lock);
		return ERR_NOT_AVAILABLE;
	}
	if (__atomic_load_n(&s->refused, __ATOMIC_ACQUIRE)) {
		/* (this module alone is gone: said so before the one that runs is stopped for it) */
		say("stream: the %s is refused by the kernel for the rest of the run", s->camera->name);
		pthread_mutex_unlock(&run_lock);
		return ERR_NOT_AVAILABLE;
	}
	/* one camera at a time: the kernel gives one sensor's frames (the other stream's worker stopped first) */
	for (int i = 0; i < CAMERAS; i++) {
		struct stream *other = all_streams[i] != NULL && all_streams[i] != o ? stream_of(all_streams[i]) : NULL;

		if (other != NULL && other->worker_started && !__atomic_load_n(&other->worker_done, __ATOMIC_ACQUIRE)) {
			if (!graph && s->switchable) {
				static unsigned reserved;

				if (reserved++ < 3) say("stream: the %s reserved, the %s's frames go on until it is started", s->camera->name, other->camera->name);
				pthread_mutex_unlock(&run_lock);
				return 0;
			}
			say("stream: the %s's frames stop for the %s's", other->camera->name, s->camera->name);
			stream_stop_locked(all_streams[i]);
		}
	}
	if (s->worker_started) {
		/* (a worker that ended by itself: taken back before the next is made) */
		pthread_join(s->worker, NULL);
		s->worker_started = false;
	}
	if (graph) {
		pthread_mutex_lock(&s->lock);
		s->graph_running = true;
		pthread_mutex_unlock(&s->lock);
		say("stream: the graph starts the stream (format %d)", s->format_index);
	}
	__atomic_store_n(&s->running, true, __ATOMIC_RELEASE);
	__atomic_store_n(&s->worker_done, false, __ATOMIC_RELEASE);
	s->frames = 0;
	say("stream: frames begin (format %d)", s->format_index);
	if (pthread_create(&s->worker, NULL, worker, o) != 0) {
		__atomic_store_n(&s->running, false, __ATOMIC_RELEASE);
		worker_finished(s);
		status = ERR_UNSUPPORTED;
	} else {
		s->worker_started = true;
	}
	pthread_mutex_unlock(&run_lock);
	return status;
}

static OSStatus
stream_start(CMBaseObjectRef o)
{
	return stream_begin(o, true);
}

/* a stop, with run_lock held (by a stop, or by a start stopping the other stream's frames) */
static void
stream_stop_locked(CMBaseObjectRef o)
{
	struct stream *s = stream_of(o);

	say("stream: stop (%llu frames, %llu pictures given)", (unsigned long long)s->frames,
	    (unsigned long long)s->out[0].delivered);
	/* (a photograph still being made gets its buffer and handler as it was asked for, at most a second's wait) */
	for (int waited = 0; __atomic_load_n(&s->stills_pending, __ATOMIC_ACQUIRE) != 0 && waited < 1000; waited++) {
		usleep(1000);
	}
	pthread_mutex_lock(&s->lock);
	s->graph_running = false;
	for (int i = 0; i < OUTPUTS; i++) {
		let_go(&s->out[i]);
	}
	stream_dark_locked(s);
	pthread_mutex_unlock(&s->lock);
	if (s->worker_started) {
		pthread_join(s->worker, NULL);
		s->worker_started = false;
	}
}

static OSStatus
stream_stop(CMBaseObjectRef o)
{
	pthread_mutex_lock(&run_lock);
	stream_stop_locked(o);
	pthread_mutex_unlock(&run_lock);
	return 0;
}

static void
add_absent(const void *key, const void *value, void *context)
{
	if (!CFDictionaryContainsKey(context, key)) {
		CFDictionarySetValue(context, key, value);
	}
}

/*
 * The frame's metadata into the sample buffer the graph made of our pixel buffer: the pixel buffer's
 * own dictionary (deliver()), the same object, else the last frame's; whatever the graph has put in a
 * dictionary of the sample buffer's already stays as it is.
 */
static OSStatus
stream_add_attachments(CMBaseObjectRef o, CMSampleBufferRef sbuf, CFDictionaryRef options)
{
	struct stream *s = stream_of(o);
	static bool said;
	CVImageBufferRef image = sbuf != NULL ? CMSampleBufferGetImageBuffer(sbuf) : NULL;
	CFTypeRef ours = image != NULL && md_attachment != NULL ? CVBufferGetAttachment(image, md_attachment, NULL) : NULL, theirs;
	CFMutableDictionaryRef m;

	if (!said) {
		said = true;
		say("stream: AddAttachmentsToSampleBuffer (options %s): the frames' metadata %s", options ? "given" : "none",
		    md_attachment != NULL ? "attached" : "NOT THERE");
	}
	if (md_attachment == NULL || sbuf == NULL) {
		return 0;
	}
	if (ours != NULL && CFGetTypeID(ours) == CFDictionaryGetTypeID()) {
		CFRetain(ours);
	} else {
		pthread_mutex_lock(&s->metadata_lock);
		ours = s->metadata != NULL ? CFDictionaryCreateMutableCopy(NULL, 0, s->metadata) : NULL;
		pthread_mutex_unlock(&s->metadata_lock);
	}
	if (ours == NULL) {
		return 0;
	}
	theirs = CMGetAttachment(sbuf, md_attachment, NULL);
	if (theirs == ours) {
		CFRelease(ours);
		return 0;
	}
	if (theirs != NULL && CFGetTypeID(theirs) == CFDictionaryGetTypeID()) {
		m = CFDictionaryCreateMutableCopy(NULL, 0, theirs);
		CFDictionaryApplyFunction(ours, add_absent, m);
	} else {
		m = (CFMutableDictionaryRef)CFRetain(ours);
	}
	CMSetAttachment(sbuf, md_attachment, m, kCMAttachmentMode_ShouldPropagate);
	CFRelease(m);
	CFRelease(ours);
	return 0;
}

static OSStatus
stream_invalidate(CMBaseObjectRef o)
{
	(void)stream_stop(o);
	return 0;
}

static void
stream_finalize(CMBaseObjectRef o)
{
	struct stream *s = stream_of(o);

	/* (stopped and out of the streams' list in one go: the other stream's next start would look at it after it is freed) */
	pthread_mutex_lock(&run_lock);
	stream_stop_locked(o);
	for (int i = 0; i < CAMERAS; i++) {
		if (all_streams[i] == o) {
			all_streams[i] = NULL;
		}
	}
	pthread_mutex_unlock(&run_lock);
	for (int i = 0; i < OUTPUTS; i++) {
		if (s->out[i].config) {
			CFRelease(s->out[i].config);
		}
		if (s->out[i].handler) {
			CFRelease(s->out[i].handler);
		}
	}
	if (s->formats) {
		CFRelease(s->formats);
	}
	if (s->supported) {
		CFRelease(s->supported);
	}
#ifdef HAKIOS_IOS27
	if (s->other_configs) CFRelease(s->other_configs);
#endif
	if (s->colour_info) {
		CFRelease(s->colour_info);
	}
	if (s->metadata) {
		CFRelease(s->metadata);
	}
	if (s->torch >= 0) {
		close(s->torch);
	}
}

static CFStringRef
stream_description(CMBaseObjectRef o)
{
	const struct camera *camera = stream_of(o)->camera;

	return CFRetain(camera->front ? CFSTR("<HakiosCaptureStream: the front camera>") :
	    camera->sensor ? CFSTR("<HakiosCaptureStream: the ultra-wide camera>") : CFSTR("<HakiosCaptureStream: the wide camera>"));
}

static const struct base_class stream_base = {
	1, sizeof(struct stream), NULL, stream_invalidate, stream_finalize, stream_description, stream_copy_property, stream_set_property,
	NULL, NULL, NULL
};
static const struct stream_class stream_derived = { 2, stream_start, stream_stop, stream_add_attachments };
static const struct vtable stream_vtable = { NULL, &stream_base, &stream_derived };

static CMBaseObjectRef
stream_create(CFAllocatorRef allocator, const struct camera *camera, CFStringRef port, const char *live_args)
{
	CMBaseObjectRef o = NULL;
	struct stream *s;

	if (derived_create(allocator, &stream_vtable, stream_class_id(), &o) != 0 || o == NULL) {
		say("the stream cannot be made");
		return NULL;
	}
	s = stream_of(o);
	memset(s, 0, sizeof(*s));
	pthread_mutex_init(&s->lock, NULL);
	pthread_mutex_init(&s->metadata_lock, NULL);
	s->torch = -1;
	s->min_fps = 2;
	s->zoom = 1;
	s->af_window[0] = s->af_window[1] = 0.3f;
	s->af_window[2] = s->af_window[3] = 0.7f;
	s->max_fps = 30;
	s->camera = camera;
	s->base_zoom = camera->base_zoom > 0 ? camera->base_zoom : 1;
	s->port = port;
	for (int i = 0; i < OUTPUTS; i++) {
		s->out[i].name = output_names[i];
	}

	CFDictionaryRef f[FORMATS];
	int n = 0;

	struct fmt formats[FORMATS];
	memcpy(formats, camera->formats, sizeof(formats));
	s->kona_live = live_args != NULL;
	if (live_args) live_policy(s, formats, live_args);
	for (; n < FORMATS && formats[n].width != 0; n++) {
		f[n] = format(&formats[n], false, camera->fov);
	}
	s->formats = CFArrayCreate(NULL, (const void **)f, n, &kCFTypeArrayCallBacks);
	s->supported = supported(stream_props, sizeof(stream_props) / sizeof(stream_props[0]));
	for (int i = 0; i < n; i++) {
		CFRelease(f[i]);
	}
	return o;
}

/* ---- the device ------------------------------------------------------------------------------------- */

struct device {
	CFArrayRef      streams;
	CFDictionaryRef supported;
};

static OSStatus
device_copy_property(CMBaseObjectRef o, CFStringRef key, CFAllocatorRef allocator, void *out)
{
	struct device *d = derived_storage(o);
	CFTypeRef value = NULL;

	(void)allocator;
	if (key_is(key, "StreamArray")) {
		value = CFRetain(d->streams);
	} else if (key_is(key, "Clock")) {
		value = CFRetain(CMClockGetHostTimeClock());
	} else if (key_is(key, "SupportedPropertiesDictionary")) {
		value = CFRetain(d->supported);
	} else if (key_is(key, "SupportedSynchronizedStreamsGroups")) {
		value = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
	} else if (key_is(key, "SupportedISPProcessionSessionTypes")) {
		/*
		 * (Apple's spelling.) iOS 26/27's -[BWFigCaptureDevice supportsISPProcessingSessionType:error:] asks,
		 * and an error but "not supported" fails the camera pipeline's configuration: there are none.
		 */
		value = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
	} else {
		say_once("device: no answer for", key, NULL);
		return ERR_NOT_AVAILABLE;
	}
	*(CFTypeRef *)out = value;
	return 0;
}

static OSStatus
device_set_property(CMBaseObjectRef o, CFStringRef key, CFTypeRef value)
{
	(void)o;
	say_once("device: set (not used)", key, value);
	return 0;
}

static unsigned requests, relinquishes;

static OSStatus
device_request_streams(CMBaseObjectRef o, CFArrayRef streams, CFDictionaryRef options)
{
	(void)o;
	if (requests++ < 3) {
		say("device: streams asked for (%ld)%s", streams ? (long)CFArrayGetCount(streams) : 0L, options ? ", with options" : "");
		if (options != NULL) {
			say_once("device: the request's options", CFSTR("RequestStreams"), options);
		}
	}
	/*
	 * Requesting a stream is this device's cue to begin producing: mediaserverd's capture graph
	 * configures the stream (it installs the PrimaryScaler PixelBufferHandler) and then reserves the
	 * streams through here, but it never calls the FigCaptureStream start method, so start the stream's
	 * frame worker from the reservation. stream_start is idempotent (it no-ops when already running),
	 * and relinquish does not stop the worker, so the reservation thrash does not tear it down.
	 * (iOS 27's graph starts its streams: a K40 port reserved while another runs waits for that.)
	 */
	if (streams != NULL) {
		CFIndex n = CFArrayGetCount(streams);

		/* The K40 has one IFE path. Reject a simultaneous reservation
		 * before starting either port. A late stop for the old port
		 * remains harmless because stream_stop is per stream. */
		if (n > 1) {
			CMBaseObjectRef selected = NULL;
			for (CFIndex i = 0; i < n; i++) {
				CMBaseObjectRef st = (CMBaseObjectRef)CFArrayGetValueAtIndex(streams, i);
				if (!st || !stream_of(st)->switchable) continue;
				if (selected && selected != st) return ERR_NOT_AVAILABLE;
				selected = st;
			}
		}
		for (CFIndex i = 0; i < n; i++) {
			CMBaseObjectRef st = (CMBaseObjectRef)CFArrayGetValueAtIndex(streams, i);

			if (st != NULL) {
				/* A permanently unavailable sensor must fail the reservation,
				 * before another preview graph and its pools are built. */
				OSStatus status = stream_begin(st, false);
				if (status && stream_of(st)->kona_live) return status;
			}
		}
	}
	return 0;
}

static OSStatus
device_relinquish_streams(CMBaseObjectRef o, CFArrayRef streams, CFDictionaryRef options)
{
	(void)o;
	(void)options;
	if (relinquishes++ < 3) {
		say("device: streams given back (%ld)", streams ? (long)CFArrayGetCount(streams) : 0L);
	} else if (relinquishes % 1000 == 0) {
		say("device: streams given back %u times", relinquishes);
	}
	return 0;
}

static OSStatus
device_invalidate(CMBaseObjectRef o)
{
	(void)o;
	return 0;
}

static void
device_finalize(CMBaseObjectRef o)
{
	struct device *d = derived_storage(o);

	if (d->streams) {
		CFRelease(d->streams);
	}
	if (d->supported) {
		CFRelease(d->supported);
	}
}

static CFStringRef
device_description(CMBaseObjectRef o)
{
	(void)o;
	return CFRetain(CFSTR("<HakiosCaptureDevice: the back camera>"));
}

static const struct base_class device_base = {
	1, sizeof(struct device), NULL, device_invalidate, device_finalize, device_description, device_copy_property, device_set_property,
	NULL, NULL, NULL
};
static const struct device_class device_derived = { 3, NULL, device_request_streams, device_relinquish_streams, NULL };
static const struct vtable device_vtable = { NULL, &device_base, &device_derived };

#ifdef HAKIOS_IOS27
/* A single K40 service feeds the graph, even with two or three ports
 * listed. Keep the graph's unsupported-output filters for any of them. */
static bool single_live_camera;
bool hakios_camera_single_live(void);

bool
hakios_camera_single_live(void)
{
	return __atomic_load_n(&single_live_camera, __ATOMIC_ACQUIRE);
}
#endif

#ifdef HAKIOS_IOS27
/*
 * Whether the K40's kernel serves this module in this run, asked the way a session asks: an open, the module by its number, and a close,
 * with no read, so that nothing is powered. The boot's words only ask for a module; the kernel has held its file against the phone's
 * wiring and its pictures against what is taken here before the node was made, and a camera it does not serve is not to be shown. Where a
 * session of an earlier device's has the node, the last answer stands.
 */
static bool
module_there(unsigned sensor)
{
	static bool last[3];
	const struct hakios_camera_command c = { .command = HAKIOS_CAMERA_SENSOR, .a = sensor, .b = ~0u };
	int device = open(HAKIOS_CAMERA_DEVICE, O_RDWR), why = 0;

	if (device < 0) {
		why = errno;
	} else {
		if (write(device, &c, sizeof(c)) != (ssize_t)sizeof(c)) why = errno;
		close(device);
	}
	if (why != EBUSY) last[sensor % 3] = !why;
	if (why) say("the kernel on camera %u: %s%s", sensor, strerror(why), last[sensor % 3] ? "" : ": not shown");
	return last[sensor % 3];
}

/* The ultra-wide is a camera of the device's only where it can give a picture: asked for, its port known to CMCapture, and its module one
 * the kernel serves. Else the application would show a 0.5x that is dark. */
static bool
wide_there(const char *args)
{
	if (!preview_live_wide(args)) return false;
	if (port_wide == NULL) {
		say("cam_wide=1: no port type for a second rear camera: not shown");
		return false;
	}
	return module_there(2);
}
#endif

/* The vendor's device create function (as H10ISPCaptureDeviceCreate is called). */
OSStatus hakios_camera_device_create(CFAllocatorRef allocator, CFDictionaryRef options, CMBaseObjectRef *out);

OSStatus
hakios_camera_device_create(CFAllocatorRef allocator, CFDictionaryRef options, CMBaseObjectRef *out)
{
	static bool found, usable;
	CMBaseObjectRef device = NULL, stream[CAMERAS] = { NULL }, there[CAMERAS];
	CFIndex count = 0;
	const char *live_args = NULL;
#ifdef HAKIOS_IOS27
	/* stat identifies the private K40 service before any hardware runs.
	 * Read one policy for both ports. A failed lookup stays rear only. */
	struct stat st;
	char args[2048] = "";
	if (stat(HAKIOS_CAMERA_DEVICE, &st) == 0 && S_ISCHR(st.st_mode) &&
	    st.st_uid == HAKIOS_CAMERA_LOAN_UID && (st.st_mode & 0777) == 0600) {
#ifdef __APPLE__
		size_t n = sizeof(args) - 1;
		if (sysctlbyname("kern.bootargs", args, &n, NULL, 0)) args[0] = 0;
#endif
		live_args = args;
	}
#endif
	struct device *d;

	(void)options;
	if (!found) {
		found = true;
		usable = find_functions();
	}
	if (!usable || out == NULL) {
		return ERR_UNSUPPORTED;
	}
	bool front = !live_args, wide = false, whole = true;
#ifdef HAKIOS_IOS27
	if (live_args) {
		front = preview_live_front(live_args) && module_there(1);
		wide = wide_there(live_args);
	}
#endif
	const bool wanted[CAMERAS] = { true, front, wide };
	const CFStringRef ports[CAMERAS] = { port_back, port_front, port_wide };
	for (int i = 0; i < CAMERAS && whole; i++) {
		if (wanted[i]) whole = (stream[i] = there[count++] = stream_create(allocator, &cameras[i], ports[i], live_args)) != NULL;
	}
	if (whole && (derived_create(allocator, &device_vtable, device_class_id(), &device) != 0 || device == NULL)) {
		say("the device cannot be made");
		whole = false;
	}
	if (!whole) {
		for (int i = 0; i < CAMERAS; i++) if (stream[i]) CFRelease(stream[i]);
		return ERR_UNSUPPORTED;
	}
#ifdef HAKIOS_IOS27
	if (live_args) stream_of(stream[0])->zoom_mode = camera_zoom_mode();
	if (wide) {
		/* Each rear camera is then a device of its own, whose ZoomFactor 1 is its whole picture: nobody asks the main
		 * one for the 2 that is its picture seen from the ultra-wide. */
		stream_of(stream[2])->zoom_mode = stream_of(stream[0])->zoom_mode;
		stream_of(stream[0])->base_zoom = 1;
	}
#endif
	d = derived_storage(device);
	memset(d, 0, sizeof(*d));
	d->streams = CFArrayCreate(NULL, (const void **)there, count, &kCFTypeArrayCallBacks);
	pthread_mutex_lock(&run_lock);
	memcpy(all_streams, stream, sizeof(all_streams));       /* (kept by the device's array) */
	pthread_mutex_unlock(&run_lock);
	d->supported = supported(device_props, sizeof(device_props) / sizeof(device_props[0]));
	for (int i = 0; i < CAMERAS; i++) if (stream[i]) CFRelease(stream[i]);
#ifdef HAKIOS_IOS27
	__atomic_store_n(&single_live_camera, live_args != NULL, __ATOMIC_RELEASE);
#endif
	*out = device;
	if (wide) say("the device made: IMX582 and IMX355 back%s, one sensor at a time", front ? ", S5K3T2 front" : "");
	else if (!front) say("the device made: IMX582 back camera only, fixed focus");
	else if (live_args) say("the device made: IMX582 back and S5K3T2 front, one sensor at a time");
	else say("the device made: two streams, the back camera and the front one");
	return 0;
}
