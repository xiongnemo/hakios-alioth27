/*
 * The phone's sensors -- accelerometer, gyroscope, magnetometer, ambient light, proximity, and the hub's step counter
 * and pick-up gesture -- as the kernel has them
 * from Qualcomm's sensor hub (SSC) on the audio DSP (board/ssc.c, boot-arg sensors=1 with adsp=1).
 *
 * The values are the hub's, in Android's frame of the device (x to the right of the screen held upright, y up along
 * it, z out of the screen) and Android's units: the acceleration in m/s^2 (gravity included: flat on its back the
 * phone reads about +9.8 on z), the rotation in rad/s (positive anticlockwise about the axis, seen from its tip), the
 * magnetic field in microtesla. `accuracy` is the hub's (0 unreliable, 1 low, 2 medium, 3 high). The light sensor's
 * v[0] is the illuminance in lux (v[1], v[2] what else the chip gives); the proximity sensor's v[0] is 1 near, 0 far,
 * and v[1] its raw reading (both whole numbers, not float bits). The step counter's v[0] is its steps since it was
 * started (float bits); the pick-up gesture's sample is one gesture (v[0]: the event's message number), its count how
 * many there have been.
 *
 * Which of them stream is up to their users: sysctl kern.hakios.sensors_wanted, a bit per sensor (HAKIOS_MOTION_*);
 * the accelerometer (the device's orientation), the light sensor (the display's brightness), the step counter and the
 * pick-up gesture (both counted all the time, as an iPhone's sensor processor counts them) at the start.
 *
 * How often is theirs too, on a board that can (the K40's SLPI): sysctl kern.hakios.sensors_hz, a byte for the accelerometer
 * and the next for the gyroscope, each 0 (50 Hz), 50, 100 or 200. ENOTSUP elsewhere, and with boot-arg motion_rate=0.
 *
 * The kernel computes nothing in floating point (it is built without it): each value is the hub's float as its
 * IEEE 754 bits, which a program reads back as a float (memcpy).
 *
 * sysctl kern.hakios.motion: the latest sample of each, as struct hakios_motion.
 */
#ifndef _SYS_HAKIOS_MOTION_H_
#define _SYS_HAKIOS_MOTION_H_

#include <stdbool.h>
#include <stdint.h>

#define HAKIOS_MOTION_VERSION   3

#define HAKIOS_MOTION_ACCEL     0
#define HAKIOS_MOTION_GYRO      1
#define HAKIOS_MOTION_MAG       2
#define HAKIOS_MOTION_LIGHT     3
#define HAKIOS_MOTION_PROXIMITY 4
#define HAKIOS_MOTION_STEPS     5
#define HAKIOS_MOTION_PICKUP    6
#define HAKIOS_MOTION_SENSORS   7

struct hakios_motion_sample {
	uint64_t time;                  /* mach_absolute_time() when the kernel had it */
	uint64_t hub_time;              /* the hub's own stamp (its timer: 19.2 MHz) */
	uint32_t v[3];                  /* x, y, z: float bits */
	int32_t accuracy;
	uint32_t count;                 /* samples of this sensor so far */
};

struct hakios_motion {
	uint32_t version;               /* HAKIOS_MOTION_VERSION */
	uint32_t streaming;             /* bit n: sensor n (HAKIOS_MOTION_*) is streaming */
	uint32_t found;                 /* bit n: the hub has sensor n */
	uint32_t rate[HAKIOS_MOTION_SENSORS];     /* the rate each runs at, as the hub said (Hz): float bits */
	struct hakios_motion_sample sample[HAKIOS_MOTION_SENSORS];
};

/*
 * sysctl kern.hakios.motion_ring: the last HAKIOS_MOTION_RING samples of each sensor, every one (the latest alone loses
 * those that come between two reads: a fusion of the gyroscope's and the accelerometer's wants them all, each at its
 * own time). Sample number c of sensor s is in sample[s][c % HAKIOS_MOTION_RING] while count[s] - c < HAKIOS_MOTION_RING.
 */
#define HAKIOS_MOTION_RING      32
struct hakios_motion_ring {
	uint32_t version;               /* HAKIOS_MOTION_VERSION */
	uint32_t count[HAKIOS_MOTION_SENSORS];
	struct {
		uint64_t time;          /* mach_absolute_time() when the kernel had it */
		uint32_t v[3];
		int32_t accuracy;
	} sample[HAKIOS_MOTION_SENSORS][HAKIOS_MOTION_RING];
};

#ifdef KERNEL
struct hakios_qrtr_ops;
/* The audio DSP is up and linked: with boot-arg sensors=1, the sensors are asked for over its router. */
void hakios_ssc_dsp_up(const struct hakios_qrtr_ops *transport);
/* Before the DSP goes: the streams stopped and the port given back. */
void hakios_ssc_dsp_down(void);
/* K40 SLPI only. Supply a live router until close. An existing SSC owner makes open return EBUSY.
 * light_hz is 0 for change notifications or 1..100 Hz. Accel and gyro run at 50 Hz when wanted, faster by kern.hakios.sensors_hz.
 * What it is for: LOOK asks the hub which of the sensors above it has and starts none. TRY streams the light,
 * accelerometer and gyroscope for the caller alone (hakios_ssc_slpi_read(), _say()): the sysctls stay empty and the
 * brightness hears nothing. GIVE has them for the system: what sensors_wanted says streams, and the sysctls have it.
 * With slpi_mag=1 GIVE also serves the magnetometer at 50 Hz while requested.
 * Tick on a worker (e.g. every 100 ms), outside QRTR callbacks. It may send one request or return a
 * transient error such as ETIMEDOUT. Keep ticking for retries. Close before retiring the router.
 * None of these starts the DSP or a thread. The existing motion, motion_ring and sensors_wanted apply. */
enum hakios_ssc_slpi_use { HAKIOS_SSC_LOOK, HAKIOS_SSC_TRY, HAKIOS_SSC_GIVE };
int hakios_ssc_slpi_open(const struct hakios_qrtr_ops *transport, uint32_t light_hz, enum hakios_ssc_slpi_use use);
int hakios_ssc_slpi_tick(void);
void hakios_ssc_slpi_close(void);
void hakios_ssc_slpi_read(struct hakios_motion *motion);        /* what there is so far, whatever it is for */
void hakios_ssc_slpi_say(const char *when);                     /* the same in the log, in a line */
/* The sensors' domain on the audio DSP served its files over FastRPC (board/fastrpc.c, boot-arg sensors=1). */
void hakios_fastrpc_dsp_up(void);
void hakios_fastrpc_dsp_down(void);
void hakios_fastrpc_input(const uint8_t *data, uint32_t length);        /* a message on its channel (the link's thread) */
/* Its channel, "fastrpcglink-apps-dsp" (board/adsp.c). */
bool hakios_adsp_fastrpc_open(void);
int hakios_adsp_fastrpc_send(const void *message, uint32_t length);
#endif

#endif /* _SYS_HAKIOS_MOTION_H_ */
