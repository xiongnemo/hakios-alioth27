/* Executable and exec generation for the audio service identity checks. */
#ifndef FAKEKERNEL_PROC_PRIVATE_H
#define FAKEKERNEL_PROC_PRIVATE_H
#include "../fakekernel.h"
#include <sys/vnode.h>

static int fake_parent, fake_version;
static vnode_t fake_executable;
static inline proc_t current_proc(void) { return (proc_t)&fake_pid; }
static inline int proc_ppid(proc_t p __unused) { return fake_parent; }
static inline int proc_pidversion(proc_t p __unused) { return fake_version; }
static inline uint64_t proc_uniqueid(proc_t p __unused) { return fake_pid; }
static inline uid_t kauth_getuid(void) { return fake_uid; }
static inline vnode_t proc_getexecutablevnode(proc_t p __unused) { return fake_executable; }
#endif
