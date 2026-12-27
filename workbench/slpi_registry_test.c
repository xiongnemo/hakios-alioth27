/* Offline synthetic names for alioth's SLPI FastRPC registry. No files read. */
#include <stdio.h>
#include <string.h>

#include "board/slpi_registry_core.h"

static unsigned checks, failed;

#define CHECK(expr) do { \
	checks++; \
	if (!(expr)) { \
		fprintf(stderr, "slpi_registry_test failed at line %d\n", __LINE__); \
		failed++; \
	} \
} while (0)

static void
accept(const char *wire, const char *key)
{
	char out[201];
	size_t size = strlen(key) + 1;

	memset(out, '!', sizeof(out));
	CHECK(slpi_registry_path(wire, strlen(wire) + 1, out, size));
	CHECK(memcmp(out, key, size) == 0 && out[size] == '!');
	memset(out, '!', sizeof(out));
	CHECK(!slpi_registry_path(wire, strlen(wire) + 1, out, size - 1));
	CHECK(out[0] == '!');
}

static void
refuse(const char *wire, size_t bytes)
{
	char out[200] = "unchanged";

	CHECK(!slpi_registry_path(wire, bytes, out, sizeof(out)));
	CHECK(strcmp(out, "unchanged") == 0);
}

int
main(int argc, char **argv)
{
	if (argc == 1) {
		puts("registry_paths");
		return 0;
	}
	if (argc != 2 || strcmp(argv[1], "registry_paths") != 0) {
		return 1;
	}

	static const char version[] = "/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version";
	static const char *const rejected[] = {
		"", "/", "//vendor/etc/sensors/file", "/vendor/etc/sensors//file",
		"/vendor/etc/sensors/./x", "/vendor/etc/sensors/.", "vendor/etc/sensors-extra/x",
		"/mnt/vendor/persist/sensors2/x", "/sys/devices/soc01/x", "/sys/devices/other",
		"/outside", "file", "/fw/sensors/vendor/etc/sensors/file", "persist/sensors/file",
		"/vendor/etc/sensors/a\\b", "/vendor/etc/sensors/a\nb", "/vendor/etc/sensors/a:b",
		"/vendor/etc/sensors/a..b", "vendor/etc/sensors/../file", "../vendor/etc/sensors",
		"/mnt/vendor/persist/sensors/registry/registry/../different",
		"mnt/vendor/persist/sensors/registry/registry/../sns_reg_version",
		"/persist/sensors/registry/registry/../sns_reg_version",
		"/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version/",
		"/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version.more",
		"/mnt/vendor/persist/sensors/registry/registry/../../sns_reg_version",
	};
	static const char embedded[] = "/sys/devices/soc0/file\0/ignored";
	char name[201] = "vendor/etc/sensors/";
	char out[200];

	accept(version, "mnt/vendor/persist/sensors/registry/sns_reg_version");
	accept("/vendor/etc/sensors/", "vendor/etc/sensors");
	accept("vendor/etc/sensors/group/test-2.json", "vendor/etc/sensors/group/test-2.json");
	accept("/system/vendor/etc/sensors/demo", "vendor/etc/sensors/demo");
	accept("/persist/sensors/registry", "mnt/vendor/persist/sensors/registry");
	accept("/sys/devices/soc0/test_1", "sys/devices/soc0/test_1");
	accept("mnt/vendor/persist/sensors", "mnt/vendor/persist/sensors");
	for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
		refuse(rejected[i], strlen(rejected[i]) + 1);
	}
	refuse(NULL, 0);
	refuse(NULL, sizeof(version));
	refuse(embedded, sizeof(embedded));
	for (size_t i = 0; i < sizeof(version); i++) {
		refuse(version, i);
	}
	CHECK(!slpi_registry_path(version, sizeof(version), NULL, sizeof(out)));
	CHECK(!slpi_registry_path(version, sizeof(version), out, 0));

	/* /fw/sensors/ plus a 187-byte key and its NUL fills image.c's buffer. */
	memset(name + strlen(name), 'x', sizeof(name) - strlen(name));
	name[187] = 0;
	accept(name, name);
	name[187] = 'x';
	name[188] = 0;
	refuse(name, 189);
	name[188] = 'x';
	name[200] = 0;
	refuse(name, sizeof(name));

	printf("slpi_registry: %u checks, %u failed\n", checks, failed);
	return failed != 0;
}
