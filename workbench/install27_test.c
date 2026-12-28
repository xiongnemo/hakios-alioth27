#include "../darwin/userland/install27.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    assert(ipa_requested("rd=md0 trace=0 ipa_test=1", 1));
    assert(ipa_requested(" ipa_test=2\trd=md0\n", 2));
    /* what the phone gives: the word blanked by the kernel */
    assert(ipa_requested("lowdma_mb=128        vm_compression_limit=262144 ipa_test=1", 1));
    assert(ipa_requested("ipa_test=1", 1));
    assert(!ipa_requested("rd=md0 ipa_test=2", 1));
    assert(!ipa_requested("rd=md0 ipa_test=1", 2));
    assert(!ipa_requested("rd=md0 ipa_test=3", 3));
    const char *bad[] = { NULL, "", "rd=md0", "rd=md1 ipa_test=1", "rd=disk0s1 ipa_test=1",
        "rd=md0 ipa_test=1 ipa_test=1", "rd=md0 rd=md0 ipa_test=1",
        "rd=md0 ipa_test=01", "rd=md0 ipa_test=1,", "rd=md0 xipa_test=1",
        "rd=md0 ipa_test=1 root_apfs=dev", "rd=md0 ipa_test=1 var_apfs=format",
        "rd=md0 ipa_test=1 var_store=1", "rd=md0 var_store=new ipa_test=1" };
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) assert(!ipa_requested(bad[i], 1));

    unsigned launches = 0;
    for (unsigned mask = 0; mask < 128; ++mask) {
        struct ipa_record r = {mask & 1,mask & 2,mask & 4,mask & 8,mask & 16,mask & 32,mask & 64};
        /* All except placeholder must be set. No launch on timeout, on refusal,
         * on a stale placeholder or for the second (registration-only) trial. */
        assert(ipa_verified(r) == (mask == 125));
        assert(!ipa_start_allowed(1, false, r));
        assert(!ipa_start_allowed(2, true, r));
        if (ipa_start_allowed(1, true, r)) ++launches;
    }
    assert(launches == 1);
    puts("install27: 21 argument cases, 128 registry states, one launch path");
}
