/* SPDX-License-Identifier: MIT
 * ramfs_guard_test.py supplies the filesystem bodies in pages.inc.
 * One IOKit slab, one shared allocation. The latter must stay available
 * for an existing file's UPL. These are VA slots, not physical memory. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#define PAGE_SIZE 16384u
#define PAGE_MASK (PAGE_SIZE - 1)
#define MIN(a,b) ((a)<(b)?(a):(b))
#define KERN_SUCCESS 0
#define VM_MAP_NULL 0
#define KMA_PAGEABLE 1
#define KMA_DATA_SHARED 2
#define KMA_NOPAGEWAIT 4
#define KMA_NONE 0
#define Z_WAITOK 1
#define Z_ZERO 2
#define Z_NOFAIL 4
#define Z_NOWAIT 8
#define os_atomic_load(p,o) atomic_load(p)
#define os_atomic_store(p,v,o) atomic_store(p,v)
#define os_atomic_xchg(p,v,o) atomic_exchange(p,v)
static inline uint64_t add_one(_Atomic uint64_t *p) { return atomic_fetch_add(p,1)+1; }
#define os_atomic_inc(p,o) add_one(p)
#define os_atomic_dec(p,o) atomic_fetch_sub(p,1)
#define os_atomic_add(p,n,o) atomic_fetch_add(p,n)
#define os_atomic_sub(p,n,o) atomic_fetch_sub(p,n)
static void ignore(const char *fmt, ...) {}
#define hakios_say ignore
#define printf(...) ((void)0)
#define panic(...) abort()
#define ramfs_slab_failed(...) ((void)0)
#define ramfs_map_refused(k,w) ((void)atomic_fetch_add(&ramfs_map_refusals, 1))
#define kmem_range_id_size(k) (3431ull << 20)
typedef uintptr_t vm_offset_t;
typedef size_t vm_size_t;
typedef int vm_map_t, kern_return_t, kma_flags_t;

static int ramfs_slab_lock;
static void lck_mtx_lock(int *lock) { assert(!*lock); *lock=1; }
static void lck_mtx_unlock(int *lock) { assert(*lock); *lock=0; }
static bool lck_mtx_try_lock(int *lock) { lck_mtx_lock(lock); return true; }
static unsigned ramfs_guard, ramfs_guard_claims, ramfs_map_mb=2;
static _Atomic uint64_t ramfs_guard_stops, ramfs_pages_in_use, ramfs_install_copied;
static _Atomic uint64_t ramfs_guard_writes, ramfs_guard_clones, ramfs_guard_retries;
static int no_map, refuse_map, refuse_record, refuse_table, shared, pageable;
static void (*on_alloc)(void), (*on_free)(void);
enum { kernel_map=1, iokit=2 };
static bool ramfs_map_enabled(void) { return true; }
static int IOIteratePageableMaps(size_t len, int (*fn)(int, void *), void *ctx)
{
    return no_map ? 3 : fn(iokit,ctx);
}

#define kalloc_type(...) CHOOSE(__VA_ARGS__,ARRAY,RECORD)(__VA_ARGS__)
#define CHOOSE(a,b,c,d,...) d
#define ARRAY(t,n,f) (refuse_table ? NULL : calloc(n,sizeof(t)))
#define RECORD(t,f) (refuse_record ? NULL : calloc(1,sizeof(t)))
#define kfree_type(...) CHOOSE(__VA_ARGS__,FREE_ARRAY,FREE_RECORD)(__VA_ARGS__)
#define FREE_ARRAY(t,n,x) free(x)
#define FREE_RECORD(t,x) free(x)
#define kmem_alloc(m,b,n,f,k) alloc_memory(m,b,n,f)
static int alloc_memory(int map, uintptr_t *base, size_t n, int flags)
{
    assert(!ramfs_slab_lock && (flags & KMA_PAGEABLE));
    if (on_alloc) on_alloc();
    if (map==iokit) {
        if (refuse_map) return 3;
        ++pageable;
    } else {
        if (shared) return 3;
        ++shared;
    }
    *base=(uintptr_t)calloc(1,n);
    assert(*base);
    return 0;
}
static void kmem_free(int map, uintptr_t base, size_t n)
{
    assert(!ramfs_slab_lock);
    if (on_free) on_free();
    if (map==iokit) --pageable;
    else --shared;
    free((void *)base);
}

/* Fixed page-slot arrays, independent of the space for the file contents. */
struct ramfs_mount {
    int rm_lock, rm_install;
    uint64_t rm_pages, rm_max_pages, rm_alloc_failures;
};
struct ramfs_node {
    struct ramfs_mount *rn_mount;
    uint64_t rn_size, rn_nslots, rn_nalloc;
    int rn_mode, rn_type, rn_io_lock;
    void *rn_pages[260];
};
typedef struct ramfs_node *vnode_t;
#define VREG 1
#define VDIR 2
#define RAMFS_NODE(v) (v)
#define RAMFS_MAX_FILE (1ull<<40)
#define ramfs_usage 0
#define rf_charge(...) ((void)0)
#define ramfs_install_client(r) 0
#define ramfs_grow_slots(n,i,w) ((i)<(n)->rn_nslots ? 0 : ENOSPC)
#define ramfs_reserve_slots(...) ((void)0)
#define ramfs_sync_mapping(...) ((void)0)
#define ramfs_touch(...) ((void)0)
#define lck_rw_lock_exclusive lck_mtx_lock
#define lck_rw_unlock_exclusive lck_mtx_unlock
#define IO_APPEND 1
#define S_ISUID 04000
#define S_ISGID 02000
#define kauth_cred_issuser(x) true
#define ubc_setsize(...) 0
#define ubc_pages_resident(v) 0
#define ramfs_refresh_cache(...) ((void)0)
typedef ssize_t user_ssize_t;
struct uio { off_t offset; ssize_t resid; };
struct vnop_write_args { vnode_t a_vp; struct uio *a_uio; int a_ioflag; };
#define uio_offset(u) ((u)->offset)
#define uio_resid(u) ((u)->resid)
#define uio_setoffset(u,v) ((u)->offset=(v))
#define uio_setresid(u,v) ((u)->resid=(v))
#define kalloc_data(n,f) malloc(n)
#define kfree_data(p,n) free(p)
static int uiomove(void *p, int n, struct uio *u)
{
    memset(p, 0x35, n);
    u->offset+=n;
    u->resid-=n;
    return 0;
}

typedef uint8_t *upl_t;
typedef size_t upl_size_t;
struct vnop_pageout_args { vnode_t a_vp; upl_t a_pl; size_t a_size; off_t a_f_offset; int a_flags, a_pl_offset; };
#define UPL_NOCOMMIT 1
static int dirty;
static int ubc_upl_map(upl_t upl, vm_offset_t *addr)
{
    if (shared) return 3;
    *addr=(uintptr_t)upl;
    ++shared;
    return KERN_SUCCESS;
}
static void ubc_upl_unmap(upl_t upl) { assert(shared==1); --shared; }
#define hakios_vm_privileged() true
#define ubc_upl_abort_range(...) ((void)0)
#define ubc_upl_commit_range(...) (dirty=0)

#include "pages.inc"

static struct ramfs_mount mount_data={.rm_max_pages=260};
static struct ramfs_node file={.rn_mount=&mount_data,.rn_nslots=260,.rn_type=VREG};
static uint8_t data[PAGE_SIZE];
static void release_all(void)
{
    for (unsigned i=0;i<260;i++) {
        if (file.rn_pages[i]) ramfs_page_free(file.rn_pages[i]);
    }
    assert(!shared && !pageable && !ramfs_nslabs && !ramfs_guard_claims);
    free(ramfs_slabs);
}

static void nested(void)
{
    on_alloc=on_free=NULL;
    assert(!ramfs_page_alloc(false));
}

static void fill(bool guard)
{
    struct uio u={0, (RAMFS_SLAB_PAGES+1)*PAGE_SIZE};
    struct vnop_write_args w={&file,&u,0};
    assert(!ramfs_write(&w));
    vm_offset_t address;
    int pagein=ubc_upl_map(data,&address);
    if (!guard) {
        assert(!u.resid && pagein==3 && shared==1 && !ramfs_guard_stops);
        return;
    }
    assert(pagein==KERN_SUCCESS && u.resid==PAGE_SIZE && u.offset==RAMFS_SLAB_PAGES*PAGE_SIZE);
    ramfs_fetch(&file,0,(void *)address,1);
    assert(data[0]==0x35);
    ubc_upl_unmap(data);
    assert(ramfs_write(&w)==ENOSPC && u.resid==PAGE_SIZE && file.rn_size==(uint64_t)u.offset);
    struct ramfs_node clone={.rn_mount=&mount_data,.rn_nslots=260};
    assert(ramfs_copy_pages(&file,&clone)==ENOSPC && !clone.rn_nalloc);
    void *spare=NULL;
    uint8_t value=1;
    assert(!ramfs_store(&file,0,&value,1,&spare,true));
    assert(!ramfs_store(&file,file.rn_size,"",1,&spare,true));
    assert(ramfs_guard_clones==1 && ramfs_guard_writes==2);
    memset(data,0,sizeof(data));
    assert(!ramfs_store(&file,0,data,sizeof(data),&spare,true));
    assert(!ramfs_write(&w) && !u.resid && file.rn_nalloc==RAMFS_SLAB_PAGES);
    ramfs_fetch(&file,0,data,PAGE_SIZE);
    assert(!data[0] && !data[PAGE_SIZE-1]);
}

int main(int argc, char **argv)
{
    assert(argc==2);
    const char *task=argv[1];
    ramfs_guard=strcmp(task,"old")!=0;
    if (!strcmp(task,"limit")) {
        ramfs_map_mb=2048;
        ramfs_map_make();
        assert(ramfs_map_room==512);
        ramfs_map_tried=0;
        ramfs_map=VM_MAP_NULL;
        no_map=1;
        ramfs_map_make();
        assert(!ramfs_page_alloc(true) && !shared);
        return 0;
    }
    ramfs_map_make();
    assert(ramfs_map_room==1);
    if (!strcmp(task,"room")) {
        assert(ramfs_available(128,53)==75);
        ramfs_pages_in_use=127;
        assert(ramfs_available(128,53)==1);
        ramfs_pages_in_use=129;
        assert(ramfs_available(128,53)==0);
        ramfs_guard=0;
        assert(ramfs_available(200,53)==147 && ramfs_available(200,201)==0);
    } else if (!strcmp(task,"guard") || !strcmp(task,"old")) {
        fill(ramfs_guard);
    } else if (!strcmp(task,"race")) {
        on_alloc=nested;
        void *p=ramfs_page_alloc(true);
        assert(p && !on_alloc);
        on_free=nested;
        ramfs_page_free(p);
        assert(!on_free);
        file.rn_pages[0]=ramfs_page_alloc(false);
        assert(file.rn_pages[0]);
    } else if (!strcmp(task,"allocation")) {
        refuse_record=1;
        assert(!ramfs_page_alloc(false) && !ramfs_guard_claims);
        refuse_record=0;
        refuse_table=1;
        assert(!ramfs_page_alloc(false) && !pageable && !ramfs_guard_claims);
        refuse_table=0;
        refuse_map=1;
        assert(!ramfs_page_alloc(true) && !shared && !ramfs_guard_claims);
        refuse_map=0;
        file.rn_pages[0]=ramfs_page_alloc(true);
        assert(file.rn_pages[0]);
    } else {
        assert(!strcmp(task,"pager"));
        struct uio u={0,RAMFS_SLAB_PAGES*PAGE_SIZE};
        struct vnop_write_args w={&file,&u,0};
        assert(!ramfs_write(&w) && !u.resid);
        struct vnop_pageout_args o={&file,data,PAGE_SIZE,u.offset,0,0};
        file.rn_size+=PAGE_SIZE;
        dirty=1;
        data[0]=1;
        assert(ramfs_pageout(&o)==ENOSPC && dirty && !shared);
        for (unsigned i=0;i<RAMFS_SLAB_PAGES;i++) {
            ramfs_page_free(file.rn_pages[i]);
            file.rn_pages[i]=NULL;
        }
        assert(!ramfs_pageout(&o) && !dirty && !shared);
        data[0]=0;
        ramfs_fetch(&file,u.offset,data,1);
        assert(data[0]==1 && ramfs_guard_retries==1);
    }
    release_all();
    return 0;
}
