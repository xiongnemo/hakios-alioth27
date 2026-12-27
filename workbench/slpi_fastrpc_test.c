/* Packed next2 traffic over a host-only link. The image is a synthetic, immutable three-byte file. */
#include <stdio.h>

#include "board/slpi_fastrpc_core.h"

#define CHECK(x) do { \
	if (!(x)) { \
		fprintf(stderr, "slpi_fastrpc_test failed at line %d\n", __LINE__); \
		failures++; \
	} \
} while (0)
#define SC(method, in, out) ((uint32_t)(method) << 24 | (uint32_t)(in) << 16 | (uint32_t)(out) << 8)
#define TEMP "/mnt/vendor/persist/sensors/registry/registry/../temp.json"
#define VERSION "/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version"
#define SAMPLE "/vendor/etc/sensors/test"

static unsigned failures, lookups;
static const uint8_t image[] = { 7, 8, 9 };

struct peer {
	uint8_t request[SLPI_RPC_INPUT];
	uint32_t bytes, context, scalars, handle, previous[4], primary[4];
	bool gone;
};
static struct peer peer;
static struct slpi_rpc_buffers buffers;
static struct slpi_rpc s;

static const uint8_t *
lookup(const void *root, const char *key, uint32_t *size)
{
	lookups++;
	*size = sizeof(image);
	return !strcmp(key, &SAMPLE[1]) ? root : NULL;
}

static bool
exchange(void *transport, const uint32_t previous[4], const uint8_t *answer, uint32_t next[4], uint8_t *request)
{
	struct peer *p = transport;

	CHECK(previous[3] == SLPI_RPC_INPUT);
	memcpy(p->previous, previous, sizeof(p->previous));
	if (previous[2] >= 12) {
		memcpy(p->primary, answer, previous[2] < 16 ? 12 : 16);
	}
	next[0] = ++p->context;
	next[1] = p->handle;
	next[2] = p->scalars;
	next[3] = p->bytes;
	if (p->bytes <= SLPI_RPC_INPUT) {
		memcpy(request, p->request, p->bytes);
	}
	p->bytes = 0;
	return !p->gone;
}

static const struct slpi_rpc_link link = { &peer, exchange, image, lookup };

static void
arg(const void *data, uint32_t size)
{
	uint32_t at = peer.bytes;
	uint32_t start = size == 0 ? at + 4 : (at + 11) / 8 * 8;

	CHECK(start + size <= SLPI_RPC_INPUT);
	memcpy(peer.request + at, &size, 4);
	if (size) {
		memcpy(peer.request + start, data, size);
	}
	peer.bytes = start + size;
}

static void
call(uint32_t scalars, uint32_t status, uint32_t length)
{
	peer.scalars = scalars;
	CHECK(slpi_rpc_step(&s));
	CHECK(s.previous[0] == peer.context && s.previous[1] == status && s.previous[2] == length);
}

static uint32_t
word(unsigned offset)
{
	uint32_t w;

	memcpy(&w, buffers.answer + offset, 4);
	return w;
}

static uint32_t
open_file(bool env, const char *name, const char *mode, uint32_t status)
{
	uint32_t sizes[] = { 4, 2, (uint32_t)strlen(name) + 1, (uint32_t)strlen(mode) + 1 };

	arg(sizes + (env ? 0 : 2), env ? 16 : 8);
	if (env) {
		arg("ENV", 4);
		arg(";", 2);
	}
	arg(name, sizes[2]);
	arg(mode, sizes[3]);
	call(env ? SC(19, 5, 1) : SC(0, 3, 1), status, status ? 0 : 12);
	if (status) {
		return UINT32_MAX;
	}
	CHECK(word(0) == 4 && word(4) == 0);
	return word(8);
}

static void
fd_op(uint32_t method, uint32_t fd, uint32_t expected)
{
	arg(&fd, 4);
	call(SC(method, 1, 0), expected, 0);
}

static void
read_file(uint32_t fd, uint32_t want, uint32_t expected)
{
	uint32_t words[] = { fd, want };

	arg(words, sizeof(words));
	call(SC(4, 1, 2), expected, expected ? 0 : want ? 24 + want : 20);
}

static void
read_only(void)
{
	uint32_t fd = open_file(false, SAMPLE, "rb", 0);
	uint32_t seek[] = { fd, (uint32_t)-1, 2 };

	CHECK(peer.previous[0] == 0 && peer.previous[1] == UINT32_MAX && peer.previous[2] == 0);
	read_file(fd, 2, 0);
	CHECK(peer.previous[0] == 1 && peer.previous[1] == 0 && peer.previous[2] == 12 && peer.primary[2] == fd);
	CHECK(word(0) == 8 && word(4) == 0 && word(8) == 2 && word(12) == 0 && word(16) == 2 && word(20) == 0);
	CHECK(!memcmp(buffers.answer + 24, image, 2));
	read_file(fd, 2, 0);
	CHECK(word(8) == 1 && word(12) == 1 && buffers.answer[24] == 9 && buffers.answer[25] == 0);
	read_file(fd, 0, 0);
	CHECK(word(8) == 0 && word(12) == 0 && word(16) == 0);
	arg(seek, sizeof(seek));
	call(SC(9, 1, 0), 0, 0);
	seek[1] = 1;
	arg(seek, sizeof(seek));
	call(SC(9, 1, 0), SLPI_RPC_BAD_PARAM, 0);
	read_file(fd, SLPI_RPC_READ + 1, SLPI_RPC_BAD_PARAM);
	memset(buffers.answer, 0xaa, sizeof(buffers.answer));
	read_file(fd, SLPI_RPC_READ, 0);
	CHECK(word(8) == 1 && word(12) == 1 && buffers.answer[24] == 9 && buffers.answer[sizeof(buffers.answer) - 1] == 0);
	fd_op(3, fd, 0);
	read_file(fd, 1, SLPI_RPC_FAILED);
	CHECK(open_file(true, SAMPLE, "r", 0) == fd && lookups == 2);
}

static void
discard_only(void)
{
	uint32_t fd = open_file(true, TEMP, "w", 0);
	uint32_t write[] = { fd, 3 };

	arg(write, sizeof(write));
	arg("abc", 3);
	call(SC(5, 2, 1), 0, 16);
	CHECK(word(0) == 8 && word(4) == 0 && word(8) == 3 && word(12) == 0);
	arg(write, sizeof(write));
	arg("ab", 2);
	call(SC(5, 2, 1), SLPI_RPC_BAD_PARAM, 0);
	read_file(fd, 3, SLPI_RPC_BAD_PARAM);
	fd_op(2, fd, 0);
	fd_op(23, fd, 0);
	fd_op(3, fd, 0);
	fd_op(3, fd, SLPI_RPC_FAILED);
	fd_op(3, open_file(false, VERSION, "w", 0), 0);
	open_file(false, SAMPLE, "w", SLPI_RPC_UNSUPPORTED);
	open_file(true, TEMP, "r", SLPI_RPC_BAD_PARAM);
	open_file(true, TEMP ".new", "w", SLPI_RPC_UNSUPPORTED);
	open_file(true, VERSION, "r+", SLPI_RPC_UNSUPPORTED);
	open_file(false, "/outside", "r", SLPI_RPC_BAD_PARAM);
	open_file(true, "/vendor/etc/sensors/../test", "r", SLPI_RPC_BAD_PARAM);
	CHECK(lookups == 0);
	open_file(false, "/vendor/etc/sensors/missing", "r", SLPI_RPC_FAILED);
	write[0] = open_file(true, SAMPLE, "r", 0);
	arg(write, sizeof(write));
	arg("abc", 3);
	call(SC(5, 2, 1), SLPI_RPC_BAD_PARAM, 0);
	read_file(write[0], 3, 0);
	CHECK(!memcmp(buffers.answer + 24, image, 3) && lookups == 2);
}

static void
bad_frames(void)
{
	static const char broken[] = SAMPLE "\0more";
	uint32_t sizes[] = { sizeof(broken), 2 }, huge = UINT32_MAX;

	peer.handle = 2;
	call(SC(0, 3, 1), SLPI_RPC_UNSUPPORTED, 0);
	peer.handle = 1;
	call(SC(0, 3, 1) | 1, SLPI_RPC_BAD_PARAM, 0);
	call(SC(0, 6, 1), SLPI_RPC_BAD_PARAM, 0);
	peer.bytes = SLPI_RPC_INPUT + 1;
	call(SC(0, 3, 1), SLPI_RPC_BAD_PARAM, 0);
	memcpy(peer.request, &huge, 4);
	peer.bytes = 4;
	call(SC(0, 3, 1), SLPI_RPC_BAD_PARAM, 0);
	peer.bytes = 8;
	call(SC(0, 3, 1), SLPI_RPC_BAD_PARAM, 0);
	arg(sizes, sizeof(sizes));
	arg(broken, sizeof(broken));
	arg("r", 2);
	call(SC(0, 3, 1), SLPI_RPC_BAD_PARAM, 0);
	arg(sizes, sizeof(sizes));
	arg(SAMPLE, sizeof(SAMPLE));
	arg("r", 2);
	call(SC(0, 3, 1), SLPI_RPC_BAD_PARAM, 0);
	sizes[0] = sizeof(SAMPLE);
	sizes[1] = 1;
	arg(sizes, sizeof(sizes));
	arg(SAMPLE, sizeof(SAMPLE));
	arg("r", 1);
	call(SC(0, 3, 1), SLPI_RPC_BAD_PARAM, 0);
	sizes[1] = 2;
	arg(sizes, sizeof(sizes));
	arg(SAMPLE, sizeof(SAMPLE));
	arg("r", 2);
	peer.bytes--;
	call(SC(0, 3, 1), SLPI_RPC_BAD_PARAM, 0);
	arg(sizes, sizeof(sizes));
	call(SC(4, 1, 1), SLPI_RPC_BAD_PARAM, 0);
	fd_op(3, UINT32_MAX, SLPI_RPC_BAD_PARAM);
	fd_op(29, 0, SLPI_RPC_UNSUPPORTED);
	CHECK(lookups == 0);
}

static void
sessions(void)
{
	static struct slpi_rpc other;
	static struct slpi_rpc_buffers separate;
	static struct peer second;
	struct slpi_rpc_link alternate = { &second, exchange, image, lookup };

	CHECK(!slpi_rpc_begin(&s, &alternate, &separate));
	CHECK(slpi_rpc_begin(&other, &alternate, &separate));
	for (unsigned i = 0; i < SLPI_RPC_FILES; i++) {
		CHECK(open_file(false, SAMPLE, "r", 0) == i);
	}
	open_file(false, SAMPLE, "r", SLPI_RPC_NO_MEMORY);
	CHECK(lookups == SLPI_RPC_FILES);
	CHECK(!other.files[0].data && !other.files[0].sink);
	read_file(0, 2, 0);
	second.handle = 1;
	second.scalars = SC(3, 1, 0);
	second.request[0] = 4;   /* size 4, padding, fd 0 */
	second.bytes = 12;
	CHECK(slpi_rpc_step(&other) && other.previous[1] == SLPI_RPC_FAILED);
	CHECK(s.files[0].offset == 2);
	peer.gone = true;
	CHECK(!slpi_rpc_step(&s));
	CHECK(!s.buffers && !s.files[0].data && !buffers.answer[24]);
	CHECK(!slpi_rpc_step(&s) && other.buffers == &separate);
	alternate.root = NULL;
	CHECK(!slpi_rpc_begin(&s, &alternate, &buffers));
	peer.gone = false;
	CHECK(slpi_rpc_begin(&s, &link, &buffers));
	read_file(0, 2, SLPI_RPC_FAILED);
	CHECK(peer.previous[0] == 0 && peer.previous[1] == UINT32_MAX && peer.previous[2] == 0);
	slpi_rpc_stop(&other);
}

static const struct {
	const char *name;
	void (*run)(void);
} scenarios[] = {
	{ "registry_read", read_only },
	{ "registry_discard", discard_only },
	{ "bad_frames", bad_frames },
	{ "independent_sessions", sessions },
};

int
main(int argc, char **argv)
{
	for (unsigned i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		if (argc == 1) {
			puts(scenarios[i].name);
		} else if (argc == 2 && !strcmp(argv[1], scenarios[i].name)) {
			peer.handle = 1;
			CHECK(slpi_rpc_begin(&s, &link, &buffers));
			scenarios[i].run();
			slpi_rpc_stop(&s);
			fprintf(stderr, "%-24s %s\n", argv[1], failures ? "FAILED" : "ok");
			return failures ? 1 : 0;
		}
	}
	return argc == 1 ? 0 : 2;
}
