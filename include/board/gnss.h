/*
 * The session with the modem's GNSS receiver (board/gnss.c over board/loc.c) for the driver that has the modem's link:
 * one modem, one session. The sysctls kern.hakios.gnss* are its other side, for gpsd's device (components/location/)
 * and xtra_fetch.
 */
#ifndef _SYS_HAKIOS_GNSS_H_
#define _SYS_HAKIOS_GNSS_H_

#include <stdbool.h>
#include <stdint.h>

struct hakios_qrtr_ops;

/*
 * The location service looked for over TRANSPORT; what there is to say goes to LINE, a line at a time. UNLOCK: before a
 * session the modem is told whom it talks to and to take its engine lock off, and a session that ends in a timeout is
 * started again (an SDX55's; an SM7325's modem is left as it is). 0, or an errno.
 */
int hakios_gnss_open(const struct hakios_qrtr_ops *transport, void (*line)(const char *line), bool unlock);
/* What is due: a session started or stopped, help and XTRA given. From one thread at a time, which sends. */
void hakios_gnss_advance(void);
/* Somebody waits for the above: asked once, then false until the next time. */
bool hakios_gnss_poked(void);
/* The receiver on for that long although nobody asks (a session of gpsd's makes it longer). */
void hakios_gnss_keep_on(uint32_t seconds);
/* The session stopped, if one runs, and the port given back. */
void hakios_gnss_close(void);

#endif /* _SYS_HAKIOS_GNSS_H_ */
