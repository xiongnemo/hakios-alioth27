/*
 * The K40 camera's wired, cacheable RAW ring. No user address or length
 * supplied by the service is ever used to select pages. A map retains its
 * descriptor even if idleness stops the IFE before the ISP is through.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/task.h>
#include <mach/vm_param.h>
#include "MiniIOSurface.h"

extern "C" {
void * hakios_cam_storage(uint64_t size, vm_offset_t *address);
void hakios_cam_drop(void *storage);
void * hakios_cam_readonly(void *storage, uint64_t offset, uint64_t length, uint64_t *address);
bool hakios_cam_revoke(void *mapping);
bool hakios_cam_direct(uint32_t sid);
}

void *
hakios_cam_storage(uint64_t size, vm_offset_t *address)
{
	if (!size || size > (48u << 20) || (size & PAGE_MASK)) return nullptr;
	auto *memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
	    kIODirectionInOut | kIOMemoryKernelUserShared, (vm_size_t)size, PAGE_SIZE);
	if (!memory) return nullptr;
	vm_offset_t at = (vm_offset_t)memory->getBytesNoCopy();
	if (!at || (at & PAGE_MASK) || memory->getLength() != size) {
		memory->release();
		return nullptr;
	}
	/* Initialise page tails too. A slot is mapped in units of whole pages. */
	bzero((void *)at, (size_t)size);
	*address = at;
	return memory;
}

void
hakios_cam_drop(void *storage)
{
	static_cast<IOBufferMemoryDescriptor *>(storage)->release();
}

void *
hakios_cam_readonly(void *storage, uint64_t offset, uint64_t length, uint64_t *address)
{
	auto *memory = static_cast<IOBufferMemoryDescriptor *>(storage);
	if (!memory || !length || ((offset | length) & PAGE_MASK) || offset > memory->getLength() ||
	    length > memory->getLength() - offset || current_task() == kernel_task) return nullptr;
	auto *mapping = memory->createMappingInTask(current_task(), 0, kIOMapAnywhere | kIOMapReadOnly | kIOMapUnique,
	    offset, length);
	if (!mapping) return nullptr;
	uint64_t at = mapping->getAddress();
	if (!at || (at & PAGE_MASK) || mapping->getLength() != length || at + length < at) {
		mapping->release();
		return nullptr;
	}
	*address = at;
	return mapping;
}

bool
hakios_cam_revoke(void *mapping)
{
	auto *m = static_cast<IOMemoryMap *>(mapping);
	IOReturn r = m->unmap();
	m->release();
	return r == kIOReturnSuccess;
}

/* Called before the GPU user client imports the output. A client
 * IOSurface can be a snapshot (the GPU would write a copy). The
 * pool retains the surface from this check through completion. */
bool
hakios_cam_direct(uint32_t sid)
{
	MiniIOSurface *s = MiniIOSurfaceCopy(sid);
	if (!s) return false;
	const bool direct = s->memory && !s->client && !s->snapshot && !s->scanoutPhys &&
	    !s->ubwcOwner && s->info.planeCount == 2;
	MiniIOSurfaceDrop(s);
	return direct;
}
