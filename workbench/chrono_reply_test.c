#include <assert.h>
#include <stdio.h>
#include "../components/chrono/reply.h"

int main(void)
{
	assert(cr_requested("chronod", "a=2 chrono_repl=1\tb=3 "));
	assert(!cr_requested("chronod", "chrono_repl=0"));
	assert(!cr_requested("other", "chrono_repl=1"));
	assert(!cr_requested("chronod", "other_chrono_repl=1"));
	assert(!cr_requested("chronod", "key=chrono_repl=1"));
	assert(!cr_requested("chronod", "chrono_repl=10"));
	assert(!cr_requested("chronod", "chrono_repl=1 chrono_repl=1"));
	assert(!cr_requested("chronod", "chrono_repl=1 chrono_repl=0"));
	assert(!cr_requested("chronod", ""));
	assert(cr_source(0x2c8c) == CR_DATA && cr_source(0xb7a9c) == CR_CONTROL);
	assert(cr_source(0x2c88) == CR_COUNT && cr_source(0x43704) == CR_COUNT);
	assert(cr_encoding(CR_DATA, "@24@0:8^@16"));
	assert(cr_encoding(CR_CONTROL, "@24@0:8^@16"));
	assert(cr_encoding(CR_DESCRIPTOR, "@32@0:8@16^@24"));
	assert(cr_encoding(CR_CONTROL, "@\"NSData\"24@0:8^@16"));
	assert(cr_encoding(CR_DESCRIPTOR, "@\"NSData\"32@0:8@\"NSData\"16^@24"));
	assert(!cr_encoding(CR_CONTROL, "@\"NSArray\"24@0:8^@16"));
	assert(!cr_encoding(CR_DESCRIPTOR, "@24@0:8^@16"));
	assert(!cr_encoding(CR_DATA, "@24@0:8@16"));
	assert(!cr_encoding(CR_COUNT, "@24@0:8^@16"));
	assert(!cr_encoding(CR_DATA, NULL));
	struct cr_flight stuck = {0}, timely = {0};
	assert(cr_action_for(NULL, 0) == CR_BEGIN);
	assert(cr_action_for(&stuck, 100) == CR_JOIN);
	assert(cr_timeout(&stuck));
	assert(!cr_timeout(&stuck));
	for (unsigned i = 0; i < 10000; i++) {
		assert(cr_action_for(&stuck, 5000000000ull + i) == CR_TIMEOUT);
	}
	assert(!cr_complete(&timely, 2));
	assert(!cr_timeout(&timely));
	assert(cr_action_for(&timely, 3) == CR_BEGIN);
	assert(cr_complete(&stuck, 5100000000ull));
	assert(cr_action_for(&stuck, 7099999999ull) == CR_REAL);
	assert(cr_action_for(&stuck, 7100000000ull) == CR_BEGIN);
	puts("chrono_reply_test: process, arguments, clients, ABI and bounded wait OK");
}
