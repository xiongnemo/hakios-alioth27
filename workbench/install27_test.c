#include "../darwin/userland/install27.h"
#include <assert.h>
#include <stdio.h>

#include "../fs/ramfs/ramfs_install.h"

static void volume_tests(void)
{
    const char *no[] = { NULL, "", "ipa_test=1", "ramfs_install=1", "ramfs_install=1 ipa_test=0",
        "ramfs_install=1 ipa_test=11", "ramfs_install=1 ipa_test=1 ipa_test=2",
        "ramfs_install=0 ipa_test=1", "ramfs_install=1x ipa_test=1", "ramfs_install ipa_test=1",
        "ramfs_install=1 ramfs_install=1 ipa_test=1", "ramfs_install=1 ipa_test=1 rd=md1",
        "ramfs_install=1 ipa_test=1 var_apfs=0", "ramfs_install=1 ipa_test=1 root_apfs=x",
        "ramfs_install=1 ipa_test=1 var_store", "xramfs_install=1 ipa_test=1" };
    for (unsigned i=0; i < sizeof(no)/sizeof(*no); i++) assert(!rf_inst_args(no[i]));
    assert(rf_inst_args("rd=md0 ipa_test=1 ramfs_install=1"));
    assert(rf_inst_args("  ramfs_install=1\tipa_test=2 \n"));

    const char *names[] = {"com.apple.MobileInstallationHelp", "installd", "installcoordinationd"};
    const unsigned char image[][16] = {
        {0x1e,0x13,0xf8,0xa6,0x7f,0xff,0x3f,0xb2,0x9c,0x6e,0x1f,0xd2,0xb0,0x47,0x70,0x2b},
        {0x38,0x4c,0x90,0x4b,0xf5,0x40,0x3e,0x5e,0x9f,0x23,0xf1,0x6a,0x7c,0x00,0x59,0xc5},
        {0x2b,0x81,0xc2,0xf2,0xda,0x77,0x36,0x6b,0xb4,0xe2,0x84,0xc3,0x76,0x8c,0x61,0x82}
    };
    assert(strlen(names[0]) == 32);
    for (unsigned i=0; i<3; ++i) {
        assert(rf_inst_client(true, "/private/var", names[i], image[i]) == (1u<<i));
        assert(!rf_inst_client(false, "/private/var", names[i], image[i]));
        assert(!rf_inst_client(true, "/private/var/tmp", names[i], image[i]));
        assert(!rf_inst_client(true, "/private/var", names[i], image[(i+1)%3]));
        assert(!rf_inst_client(true, "/private/var", "ipainstall", image[i]));
        assert(!rf_inst_client(true, "/private/var", "fileproviderd", image[i]));
        unsigned char altered[16];
        memcpy(altered, image[i], sizeof(altered));
        altered[15] ^= 1;
        assert(!rf_inst_client(true, "/private/var", names[i], altered));
    }
    puts("install27: 18 boot lines, 21 client and mount checks");
}

int main(void)
{
    volume_tests();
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
