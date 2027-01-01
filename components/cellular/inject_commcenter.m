/*
 * libhakios-commcenter.dylib, CommCenter alone (24B119): no power budgets here.
 *
 * An iPhone 11 shares out its battery's power among the chips that want the most of it: the kernel's ApplePPM service,
 * CPMS.framework in front of it. The baseband manager asks +[CPMSAgent sharedCPMSAgent] as it starts and stops CommCenter
 * with an assertion when there is none (ABMServer.cpp, "fCPMSAgent": signal 5, four seconds after the launch, 1 January
 * 2027), as on this phone, which has no such service. What it does about an agent that refuses it is its own business:
 * it writes "Failed to register CPMS" and goes on without budgets. So where the system has no agent there is one that
 * refuses every client. It invents nothing: no budget is ever granted, and nobody is called back.
 */
#import <Foundation/Foundation.h>
#include <fcntl.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <unistd.h>

static void
told(const char *what)
{
	int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
	if (fd >= 0) {
		dprintf(fd, "cc-power: %s\n", what);
		close(fd);
	}
}

@interface HakiosNoPowerBudgets : NSObject
@end

@implementation HakiosNoPowerBudgets
- (BOOL)registerClientWithDescription:(id)client error:(NSError **)error
{
	(void)client;
	if (error) *error = [NSError errorWithDomain:@"com.apple.cpms" code:-1
	    userInfo:@{ NSLocalizedDescriptionKey: @"no power budgets on this phone" }];
	told("a client refused, no budgets here");
	return NO;
}
/* whatever else the real agent answers: nothing, zero or NO */
- (NSMethodSignature *)methodSignatureForSelector:(SEL)selector
{
	NSMethodSignature *own = [super methodSignatureForSelector:selector];
	return own ?: [NSClassFromString(@"CPMSAgent") instanceMethodSignatureForSelector:selector];
}
- (void)forwardInvocation:(NSInvocation *)call
{
	NSUInteger size = call.methodSignature.methodReturnLength;
	if (size) {
		NSMutableData *zero = [NSMutableData dataWithLength:size];
		[call setReturnValue:zero.mutableBytes];
	}
}
@end

__attribute__((constructor)) static void
commcenter_init(void)
{
	Class agent = objc_getClass("CPMSAgent");
	Method shared = agent ? class_getClassMethod(agent, sel_registerName("sharedCPMSAgent")) : NULL;
	if (!shared || strcmp(method_getTypeEncoding(shared) ?: "", "@16@0:8")) {
		told("no sharedCPMSAgent as 24B119 has it, left alone");
		return;
	}
	id (*original)(id, SEL) = (id (*)(id, SEL))method_getImplementation(shared);
	id (^instead)(id) = ^id (id self) {
		static HakiosNoPowerBudgets *none;
		static dispatch_once_t once;
		id real = original(self, sel_registerName("sharedCPMSAgent"));
		if (real) return real;
		dispatch_once(&once, ^{ none = [HakiosNoPowerBudgets new]; told("no agent of the system's, ours refuses"); });
		return none;
	};
	method_setImplementation(shared, imp_implementationWithBlock(instead));
	told("armed");
}