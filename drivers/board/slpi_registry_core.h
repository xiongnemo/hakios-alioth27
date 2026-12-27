/*
 * Read-only SLPI registry names on alioth. FastRPC strings carry their NUL.
 * Return a key relative to /fw/sensors/ for an exact manifest lookup. There
 * is no working directory, no access to the live sysfs and no file I/O here.
 * The caller supplies separate input and output buffers. Failure leaves the
 * output untouched. The audio DSP has its own file service in fastrpc.c.
 */
#ifndef _HAKIOS_SLPI_REGISTRY_CORE_H
#define _HAKIOS_SLPI_REGISTRY_CORE_H

#include <stdbool.h>
#include <stddef.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <string.h>
#endif

static inline bool
slpi_registry_path(const char *wire, size_t bytes, char *out, size_t room)
{
	static const struct {
		const char *from;
		const char *to;
	} roots[] = {
		{ "mnt/vendor/persist/sensors", "mnt/vendor/persist/sensors" },
		{ "vendor/etc/sensors", "vendor/etc/sensors" },
		{ "sys/devices/soc0", "sys/devices/soc0" },
		{ "/persist/sensors", "mnt/vendor/persist/sensors" },
		{ "/system/vendor/etc/sensors", "vendor/etc/sensors" },
	};
	const char *key;
	size_t n;

	/* apps_std's 200-byte input buffer. Never compare a truncated name. */
	if (wire == NULL || out == NULL || bytes < 2 || bytes > 200 ||
	    wire[bytes - 1] != 0 || memchr(wire, 0, bytes - 1) != NULL) {
		return false;
	}

	/* The K40 hub asks for this one version file with a parent component.
	 * Match its full wire spelling before any alias or slash processing. */
	if (strcmp(wire, "/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version") == 0) {
		wire = "/mnt/vendor/persist/sensors/registry/sns_reg_version";
	}
	key = wire[0] == '/' ? wire + 1 : wire;
	n = strlen(key);
	for (size_t i = 0; i < n; i++) {
		char c = key[i];

		if (c == '/') {
			if (i == 0 || key[i - 1] == '/') {
				return false;
			}
		} else if (c == '.') {
			if (key[i + 1] == '.' || ((i == 0 || key[i - 1] == '/') && (key[i + 1] == '/' || key[i + 1] == 0))) {
				return false;
			}
		} else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) {
			return false;
		}
	}
	if (n && key[n - 1] == '/') {
		n--;    /* directory keys have no trailing slash */
	}

	for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
		const char *from = roots[i].from;
		const char *to = roots[i].to;
		size_t prefix = strlen(from);
		size_t dest = strlen(to);
		size_t length;

		/* Only absolute DSP names have aliases. A relative name is
		 * already a manifest key, including its full directory. */
		if (from[0] == '/') {
			if (wire[0] != '/') {
				continue;
			}
			from++;
			prefix--;
		}
		if (n < prefix || memcmp(key, from, prefix) != 0 || (n > prefix && key[prefix] != '/')) {
			continue;
		}
		length = dest + (n - prefix);
		/* image.c's apfs_file has 200 bytes for the whole path. */
		if (length >= room || sizeof("/fw/sensors/") + length > 200) {
			return false;
		}
		memcpy(out, to, dest);
		memcpy(out + dest, key + prefix, n - prefix);
		out[length] = 0;
		return true;
	}
	return false;
}

#endif
