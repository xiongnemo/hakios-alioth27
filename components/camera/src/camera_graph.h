/*
 * The optional branches of the 24B119 graph. Included by inject_capture.c
 * and exercised with a small simulated graph by camera_device_test.c.
 * The original getter still owns the list. An absent list enumerates zero
 * requests. Do not probe nextVideoCaptureOutput...: it consumes a port.
 */
#ifndef HAKIOS_CAMERA_GRAPH_H
#define HAKIOS_CAMERA_GRAPH_H

extern bool hakios_camera_single_live(void);

/* The 24B119 parsed camera source initializer rejects spatial over-capture
 * with primary rect modification disabled. Keep the source and sink in
 * agreement on the single live rear camera. Leave Iris and other devices
 * alone. Installation is conditional on the sink override being present. */
static IMP was_spatial;
static bool
source_spatial(id source, SEL cmd)
{
	static bool told;
	bool asked = ((bool (*)(id, SEL))was_spatial)(source, cmd);
	if (!asked || !hakios_camera_single_live()) return asked;
	if (!__atomic_exchange_n(&told, true, __ATOMIC_RELAXED))
		say("hakios: cameracaptured: IMX582 spatial over-capture off with primary rect\n");
	return false;
}

static bool
install_plain_source(bool requested, bool sink_disabled)
{
	return requested && sink_disabled &&
	    replace("FigCaptureSourceConfiguration", "spatialOverCaptureEnabled", "B@:", (IMP)source_spatial, &was_spatial);
}

typedef id (*graph_getter)(id, SEL);
static void (*graph_observe)(id);
static IMP was_connect, was_commit, was_start, was_finished;

#define CAMERA_SESSION_CLASS "FigCaptureSessionParsedConfiguration"
#define OPTIONAL_TAPS(X) \
	X(thumbnails, CAMERA_SESSION_CLASS, "videoThumbnailSinkConfigurations", "filter thumbnail tap", false) \
	X(thumb_port, "FigCaptureSessionParsedPreviewSinkConfiguration", "videoThumbnailConnectionConfiguration", "preview thumbnail", false) \
	X(depth, CAMERA_SESSION_CLASS, "parsedDepthDataSinkConfigurations", "depth", false) \
	X(depth_port, "FigCaptureSessionParsedPreviewSinkConfiguration", "depthDataConnectionConfiguration", "preview depth", false) \
	X(movie_depth, "FigCaptureSessionParsedMovieFileSinkConfiguration", "depthDataConnectionConfiguration", "movie depth", false) \
	X(vision, CAMERA_SESSION_CLASS, "parsedVisionDataSinkConfigurations", "dedicated vision tap", false) \
	X(secure, CAMERA_SESSION_CLASS, "parsedSecureVideoDataSinkConfigurations", "secure video tap", false) \
	X(lidar, CAMERA_SESSION_CLASS, "parsedLiDARDepthPipelineConfigurations", "LiDAR", false) \
	X(cloud, CAMERA_SESSION_CLASS, "pointCloudDataSinkConnectionConfigurations", "point cloud", false) \
	X(cloud_port, "FigCaptureSessionParsedStillImageSinkConfiguration", "pointCloudDataConnectionConfiguration", "still point cloud", false) \
	X(calibration, CAMERA_SESSION_CLASS, "cameraCalibrationDataSinkConnectionConfigurations", "camera calibration tap", false) \
	X(cinema, CAMERA_SESSION_CLASS, "parsedCinematographyConfigurations", "cinematic depth", false) \
	X(iris, "FigCaptureConnectionConfiguration", "irisSinkConfiguration", "Iris movie", false) \
	X(companion, CAMERA_SESSION_CLASS, "parsedMovieFileSinkConfigurations", "companion movie", true)

/* 24B119 FigCaptureConnectionConfiguration tests sinkType 10 for
 * irisSinkConfiguration and 4 for movieFileSinkConfiguration. Video
 * also has a still output. Only drop a nonempty list proven all Iris.
 * Mixed and unknown lists keep their original identity and ordering. */
static bool
movie_only_iris(id list)
{
	unsigned long n = movie_list_count(list);
	if (!n || n > 16) return false;
	for (unsigned long i = 0; i < n; ++i)
		if (movie_sink_type(list, i) != 10) return false;
	return true;
}

#define TAP(name, cls, selector, reason, photo_only) \
	static IMP was_##name; \
	static id tap_##name(id self, SEL cmd) \
	{ \
		static bool told; \
		id requested = ((graph_getter)was_##name)(self, cmd); \
		if (!requested || !hakios_camera_single_live() || \
		    (photo_only && !movie_only_iris(requested))) return requested; \
		if (!__atomic_exchange_n(&told, true, __ATOMIC_RELAXED)) \
			say("hakios: cameracaptured: IMX582 no " reason ", preview retained\n"); \
		return NULL; \
	}
OPTIONAL_TAPS(TAP)
#undef TAP

/* Both connectOutput: entry points reach this BOOL method. The separate
 * safelyConnect... API returns status codes and already checks for nil. */
static bool
graph_connect(id graph, SEL cmd, id output, id input, id stage, bool deferred)
{
	if (!output && hakios_camera_single_live()) {
		graph_missing(input, stage);
		return true;
	}
	return ((bool (*)(id, SEL, id, id, id, bool))was_connect)(graph, cmd, output, input, stage, deferred);
}

static bool
graph_commit(id graph, SEL cmd, int64_t number, id *error)
{
	bool ok = ((bool (*)(id, SEL, int64_t, id *))was_commit)(graph, cmd, number, error);
	if (!ok && hakios_camera_single_live())
		say("hakios: cameracaptured: IMX582 graph commit failed\n");
	return ok;
}

static bool
graph_start(id graph, SEL cmd, id *error)
{
	if (graph_observe && hakios_camera_single_live()) graph_observe(graph);
	bool ok = ((bool (*)(id, SEL, id *))was_start)(graph, cmd, error);
	if (!ok && hakios_camera_single_live())
		say("hakios: cameracaptured: IMX582 graph start failed\n");
	return ok;
}

/* A successful start: can still fail asynchronously. */
static void
graph_finished(id session, SEL cmd, id graph, int32_t status)
{
	if (hakios_camera_single_live())
		say("hakios: cameracaptured: IMX582 graph start %s status=%d\n", status ? "failed" : "complete", status);
	((void (*)(id, SEL, id, int32_t))was_finished)(session, cmd, graph, status);
}

static void
graph_hooks(void)
{
#define INSTALL(name, cls, selector, reason, photo_only) replace(cls, selector, "@@:", (IMP)tap_##name, &was_##name);
	OPTIONAL_TAPS(INSTALL)
#undef INSTALL
	replace("BWGraph", "connectOutput:toInput:pipelineStage:deferredAttach:", "B@:@@@B", (IMP)graph_connect, &was_connect);
	replace("BWGraph", "commitConfigurationWithID:error:", "B@:q^@", (IMP)graph_commit, &was_commit);
	replace("BWGraph", "start:", "B@:^@", (IMP)graph_start, &was_start);
	replace("BWFigCaptureSession", "graph:didFinishStartingWithError:", "v@:@i", (IMP)graph_finished, &was_finished);
}
#undef OPTIONAL_TAPS
#undef CAMERA_SESSION_CLASS
#endif
