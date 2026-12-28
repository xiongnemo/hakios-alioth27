/*
 * Alioth, 24B119: discover which IOKit contracts are actually used, once the
 * X55 has reported low power and empty slots. No modem handle, boot stage,
 * update path, writable properties or working transport here. Even the first
 * external method must fail. The nodes live until this diagnostic boot ends.
 *
 * Service hierarchy and channel match follow the 16.5 K40 port by Otávio
 * Henrique, after UniXNU/QcomBaseband (HoshinoYumeka and chiba233).
 * Names checked against libIOABP, libPCITransport and ApplePDPHelper.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>

extern "C" int board_baseband_probe(void);
extern "C" int board_baseband_snapshot(unsigned mode, unsigned revision_bytes, unsigned slots, unsigned present);

static const char *const protocols[] = {
	"pbl", "sahara", "diag", "refs", "qmux1", "qmux2", "rom", "boot", "ari",
	"trace", "at", "dpl", "mediactl", "vcom", "gnss", "qdss", "virtual_timesync", "boot_logger"
};
static const char key[] = "ABPInterfaceProtocol";
static unsigned records;

static bool
trace_call()
{
	/* Saturate. Never log property values, buffers, scalar values or pointers. */
	unsigned n = __atomic_load_n(&records, __ATOMIC_RELAXED);
	while (n < 64) {
		if (__atomic_compare_exchange_n(&records, &n, n + 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
			return true;
		}
	}
	return false;
}

class X55MatchService : public IOService
{
	OSDeclareDefaultStructors(X55MatchService);
public:
	const char *label;
	IOReturn setProperties(OSObject *) override { return kIOReturnUnsupported; }
};
OSDefineMetaClassAndStructors(X55MatchService, IOService);

class X55MatchClient : public IOUserClient
{
	OSDeclareDefaultStructors(X55MatchClient);
	const char *label;
public:
	bool start(IOService *provider) override
	{
		X55MatchService *s = OSDynamicCast(X55MatchService, provider);
		if (!s || !IOUserClient::start(provider)) {
			return false;
		}
		label = s->label; /* always a string literal */
		if (trace_call()) {
			IOLog("mdm-match: open %s\n", label);
		}
		return true;
	}
	IOReturn clientClose() override
	{
		if (!isInactive()) {
			terminate();
		}
		return kIOReturnSuccess;
	}
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a,
	    IOExternalMethodDispatch *, OSObject *, void *) override
	{
		if (a && trace_call()) {
			IOLog("mdm-match: %s selector=%u scalars=%u/%u bytes=%u/%u descriptors=%u/%u async=%u unsupported\n",
			    label, selector, a->scalarInputCount, a->scalarOutputCount, a->structureInputSize,
			    a->structureOutputSize, a->structureInputDescriptor != nullptr,
			    a->structureOutputDescriptor != nullptr, a->asyncWakePort != nullptr);
		}
		return kIOReturnUnsupported;
	}
};
OSDefineMetaClassAndStructors(X55MatchClient, IOUserClient);

#define CONTRACT(name, base) \
	class name : public base { OSDeclareDefaultStructors(name); }; \
	OSDefineMetaClassAndStructors(name, base)
CONTRACT(AppleBaseband, X55MatchService);
CONTRACT(AppleBasebandPCIControl, X55MatchService);
CONTRACT(AppleIPAppender, X55MatchService);
CONTRACT(AppleBasebandPCIPDPManagerBase, X55MatchService);
CONTRACT(AppleBasebandPCIPDPManager, AppleBasebandPCIPDPManagerBase);
CONTRACT(AppleBasebandPCIMAVPDPManager, AppleBasebandPCIPDPManager);
#undef CONTRACT

class AppleBasebandPCIInterface : public X55MatchService
{
	OSDeclareDefaultStructors(AppleBasebandPCIInterface);

	/* libIOABP may specify a protocol directly, outside IOPropertyMatch. */
	bool accepts(OSDictionary *query) const
	{
		OSObject *value = query->getObject(key);
		OSString *protocol = OSDynamicCast(OSString, value);
		return !value || (protocol && protocol->isEqualTo(label));
	}
public:
	bool matchPropertyTable(OSDictionary *query) override
	{
		return accepts(query) && IOService::matchPropertyTable(query);
	}
	bool matchPropertyTable(OSDictionary *query, SInt32 *score) override
	{
		return accepts(query) && IOService::matchPropertyTable(query, score);
	}
};
OSDefineMetaClassAndStructors(AppleBasebandPCIInterface, X55MatchService);

static bool
compatible()
{
	static const char expected[] = "baseband,sdx55";
	IORegistryEntry *dt = IORegistryEntry::fromPath("/baseband", gIODTPlane);
	OSData *data = dt ? OSDynamicCast(OSData, dt->getProperty("compatible")) : nullptr;
	bool ok = data && data->getLength() == sizeof(expected) &&
	    !memcmp(data->getBytesNoCopy(), expected, sizeof(expected));
	OSSafeReleaseNULL(dt);
	return ok;
}

static int
publish_probe(unsigned mode, unsigned revision_bytes, unsigned slots, unsigned present)
{
	IOService *parent = IOService::getResourceService();
	if (!parent || !compatible()) {
		IOLog("mdm-match: no compatible baseband node or provider\n");
		return 0;
	}
	const unsigned count = sizeof(protocols) / sizeof(protocols[0]) + 4;
	X55MatchService *nodes[count] = {};
	const char *const names[] = {"baseband", "AppleBasebandPCIControl", "AppleIPAppender", "AppleBasebandPCIMAVPDPManager"};
	unsigned made = 0;
	for (; made < count; made++) {
		X55MatchService *s;
		switch (made) {
		case 0: s = OSTypeAlloc(AppleBaseband); break;
		case 1: s = OSTypeAlloc(AppleBasebandPCIControl); break;
		case 2: s = OSTypeAlloc(AppleIPAppender); break;
		case 3: s = OSTypeAlloc(AppleBasebandPCIMAVPDPManager); break;
		default: s = OSTypeAlloc(AppleBasebandPCIInterface); break;
		}
		if (!s || !s->init()) {
			OSSafeReleaseNULL(s);
			break;
		}
		s->label = made < 4 ? names[made] : protocols[made - 4];
		if (!made) {
			s->setName("baseband");
			/* Names are intentionally local. These are boot observations, not a
			 * live SIM notification, bootstage, or Apple firmware state. */
			if (slots && (!s->setProperty("x55-probe-mode", mode, 32) ||
			    !s->setProperty("x55-probe-revision-present", revision_bytes != 0, 32) ||
			    !s->setProperty("x55-probe-slot-count", slots, 32) ||
			    !s->setProperty("x55-probe-present-count", present, 32))) {
				s->release();
				break;
			}
		}
		if (!s->setProperty(kIOUserClientClassKey, "X55MatchClient") ||
		    (made >= 4 && !s->setProperty(key, s->label)) || !s->attach(parent)) {
			s->release();
			break;
		}
		if (!s->start(parent)) {
			s->detach(parent);
			s->release();
			break;
		}
		nodes[made] = s;
	}
	if (made != count) {
		while (made) {
			X55MatchService *s = nodes[--made];
			s->stop(parent);
			s->detach(parent);
			s->release();
		}
		return 0;
	}
	for (auto s : nodes) {
		s->registerService();
		s->release(); /* the registry owns the attachment */
	}
	return count;
}

int
board_baseband_probe(void)
{
	return publish_probe(0, 0, 0, 0);
}

int
board_baseband_snapshot(unsigned mode, unsigned revision_bytes, unsigned slots, unsigned present)
{
	if (mode != 1 || !revision_bytes || revision_bytes > 255 || !slots || slots > 2 || present) {
		return 0;
	}
	return publish_probe(mode, revision_bytes, slots, present);
}
