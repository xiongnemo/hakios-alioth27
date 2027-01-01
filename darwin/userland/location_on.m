/*
 * location_on: Location Services' own switch put on once, in the first start of a fresh /private/var.
 *
 * On an iPhone the Setup Assistant asks for it. Nothing sets this phone up, so the switch stayed off and no application
 * ever got a position, whatever it had been allowed (1 January 2027: with the switch on, an application in front had its
 * first position at once from Wi-Fi, good to 18 m, and from the modem's satellites after four minutes, good to 12 m).
 * 16.5's port puts it on the same way. Each application still asks for itself.
 *
 * Once: what the user chooses in Settings afterwards stays, where the data is kept. Boot argument location_on=0: never.
 */
#import <CoreLocation/CoreLocation.h>
#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define DONE "/private/var/db/hakios.location_on"

@interface CLLocationManager (HakiosPrivate)
+ (void)setLocationServicesEnabled:(BOOL)enabled;
@end

static bool
refused(void)
{
	char args[4096] = " ";
	size_t size = sizeof(args) - 2;

	if (sysctlbyname("kern.bootargs", args + 1, &size, NULL, 0)) return false;
	return strstr(args, " location_on=0") != NULL;
}

int
main(void)
{
	@autoreleasepool {
		if (refused() || access(DONE, F_OK) == 0) return 0;
		if (![CLLocationManager respondsToSelector:@selector(setLocationServicesEnabled:)]) {
			printf("location_on: this system has no such switch\n");
			return 1;
		}
		bool on = [CLLocationManager locationServicesEnabled];
		const char *was = on ? "on already" : "off, put on";
		/* (locationd starts with the system: it may not answer yet) */
		for (int i = 0; i < 12 && !on; i++) {
			[CLLocationManager setLocationServicesEnabled:YES];
			sleep(1);
			on = [CLLocationManager locationServicesEnabled];
			if (!on) sleep(4);
		}
		printf("location_on: Location Services were %s%s\n", was, on ? "" : ", and STAYED OFF");
		if (!on) return 1;
		int fd = open(DONE, O_CREAT | O_WRONLY, 0644);
		if (fd >= 0) close(fd);
		return 0;
	}
}