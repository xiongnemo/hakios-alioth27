/* Local install check for 24B119. One fixed input per build. Leave the
 * archive and all signing, installation and container policy to the OS.
 * No resident service, replace, removal, downloaded input or helper launch. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <CommonCrypto/CommonDigest.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "install27.h"
#include "install27_input.h"

@protocol InstallService
+ (void)installApplication:(NSURL *)url consumeSource:(BOOL)consume options:(id)options
                completion:(void (^)(NSString *, NSError *))completion;
@end
@protocol AppInfo
+ (id<AppInfo>)applicationProxyForIdentifier:(NSString *)identifier;
- (BOOL)isInstalled;
- (BOOL)isPlaceholder;
- (NSString *)bundleIdentifier;
- (NSString *)bundleVersion;
- (NSString *)applicationType;
- (NSURL *)bundleURL;
- (NSURL *)bundleContainerURL;
- (NSURL *)dataContainerURL;
@end

static NSString *const package = @"/hakios/share/install27.ipa";
static dispatch_queue_t worker;
static Class<AppInfo> proxy;
static bool answered;

static void stop(const char *why, int code) __attribute__((noreturn));
static void stop(const char *why, int code)
{
    printf("ipainstall: %s case=%d status=%d\n", why, IPA_CASE, code);
    _exit(code);
}

static void timeout_handler(int sig)
{
    (void)sig;
    static const char msg[] = "ipainstall: timeout, outcome unknown, do not retry\n";
    (void)write(STDOUT_FILENO, msg, sizeof(msg)-1);
    _exit(124);
}

static bool method(Class cls, SEL op, bool factory, const char *encoding)
{
    Method m = factory ? class_getClassMethod(cls, op) : class_getInstanceMethod(cls, op);
    const char *s = m ? method_getTypeEncoding(m) : NULL;
    return s && !strcmp(s, encoding);
}

static bool ram_run(void)
{
    char args[4096];
    size_t n = sizeof(args);
    struct statfs fs;
    return geteuid() == 0 && !sysctlbyname("kern.bootargs", args, &n, NULL, 0) &&
        n && n <= sizeof(args) && !args[n-1] && ipa_requested(args, IPA_CASE) &&
        !statfs("/private/var", &fs) && !strcmp(fs.f_mntfromname, "ramfs");
}

static bool same_input(void)
{
    struct stat st;
    if (lstat(package.fileSystemRepresentation, &st) || !S_ISREG(st.st_mode) ||
        st.st_size != IPA_SIZE || st.st_uid != 0 || (st.st_mode & 022)) return false;
    NSData *input = [NSData dataWithContentsOfFile:package options:NSDataReadingMappedIfSafe error:NULL];
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    return input.length == IPA_SIZE && CC_SHA256(input.bytes, (CC_LONG)input.length, digest) &&
        !memcmp(digest, ipa_digest, sizeof(digest));
}

/* Require an existing direct child of the expected container directory.
 * LS may spell /private/var as /var. Never print a user's container paths. */
static NSString *canonical(NSURL *url)
{
    if (![url isKindOfClass:NSURL.class] || !url.isFileURL) return nil;
    NSString *path = url.URLByResolvingSymlinksInPath.path.stringByStandardizingPath;
    if ([path hasPrefix:@"/private/var/"]) path = [path substringFromIndex:8];
    BOOL directory = NO;
    return path.length && [[NSFileManager defaultManager] fileExistsAtPath:path isDirectory:&directory]
        && directory ? path : nil;
}

static struct ipa_record snapshot(id<AppInfo> value)
{
    NSString *app = canonical([value bundleURL]);
    NSString *container = canonical([value bundleContainerURL]);
    NSString *data = canonical([value dataContainerURL]);
    return (struct ipa_record){
        .installed = [value isInstalled], .placeholder = [value isPlaceholder],
        .matches_id = [[value bundleIdentifier] isEqual:IPA_ID],
        .user = [[value applicationType] isEqual:@"User"],
        .version = [[value bundleVersion] isEqual:IPA_VERSION],
        .bundle = [app.pathExtension isEqual:@"app"] &&
            [app.stringByDeletingLastPathComponent isEqual:container] &&
            [container.stringByDeletingLastPathComponent isEqual:@"/var/containers/Bundle/Application"],
        .data = [data.stringByDeletingLastPathComponent isEqual:@"/var/mobile/Containers/Data/Application"]
    };
}

static void verify(unsigned remaining)
{
    struct ipa_record r = snapshot([proxy applicationProxyForIdentifier:IPA_ID]);
    if (!ipa_verified(r) && remaining) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), worker, ^{
            @autoreleasepool { verify(remaining-1); }
        });
        return;
    }
    printf("ipainstall: ls installed=%d placeholder=%d id=%d user=%d version=%d bundle=%d data=%d\n",
        r.installed, r.placeholder, r.matches_id, r.user, r.version, r.bundle, r.data);
    if (!ipa_verified(r)) stop("registration unconfirmed", 8);
    if (!ipa_start_allowed(IPA_CASE, answered, r)) stop("verified, no launch requested", 0);
    puts("ipainstall: verified, requesting System Check once");
    alarm(0);
    execl("/hakios/bin/rwtouch", "rwtouch", "open", IPA_ID.UTF8String, (char *)NULL);
    stop("launch request failed", 9);
}

static void finish(NSString *identifier, NSError *error)
{
    if (answered) return;
    answered = true;
    if (error) {
        /* Keep only domain/code. A description or userInfo can include paths or identities. */
        for (unsigned i = 0; error && i < 4; ++i) {
            if (![error isKindOfClass:NSError.class]) break;
            const char *domain = error.domain.UTF8String;
            printf("ipainstall: error level=%u domain=%.80s code=%ld\n", i,
                domain ? domain : "unknown", (long)error.code);
            error = error.userInfo[NSUnderlyingErrorKey];
        }
        stop("refused", 6);
    }
    if (![identifier isEqual:IPA_ID]) stop("unexpected identity", 7);
    puts("ipainstall: callback matched");
    verify(12);
}

static void begin(void)
{
    NSDictionary *system = [NSDictionary dictionaryWithContentsOfFile:
        @"/System/Library/CoreServices/SystemVersion.plist"];
    if (![system[@"ProductBuildVersion"] isEqual:@"24B119"] || !same_input())
        stop("wrong build or input", 2);
    if (!dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LOCAL|RTLD_LAZY) ||
        !dlopen("/System/Library/PrivateFrameworks/InstallCoordination.framework/InstallCoordination",
                RTLD_LOCAL|RTLD_LAZY)) stop("framework missing", 3);
    Class<InstallService> ix = objc_lookUpClass("IXAppInstallCoordinator");
    proxy = objc_lookUpClass("LSApplicationProxy");
    if (!ix || !proxy ||
        !method(ix, @selector(installApplication:consumeSource:options:completion:), true, "v44@0:8@16B24@28@?36") ||
        !method(proxy, @selector(applicationProxyForIdentifier:), true, "@24@0:8@16") ||
        !method(proxy, @selector(isInstalled), false, "B16@0:8") ||
        !method(proxy, @selector(isPlaceholder), false, "B16@0:8"))
        stop("framework ABI", 3);
    SEL getters[] = { @selector(bundleIdentifier), @selector(bundleVersion), @selector(applicationType),
                      @selector(bundleURL), @selector(bundleContainerURL), @selector(dataContainerURL) };
    for (unsigned i = 0; i < sizeof(getters)/sizeof(getters[0]); ++i)
        if (!method(proxy, getters[i], false, "@16@0:8")) stop("registry ABI", 3);
    id<AppInfo> known = [proxy applicationProxyForIdentifier:@"com.apple.Preferences"];
    if (![known isInstalled] || [known isPlaceholder] ||
        ![[known bundleIdentifier] isEqual:@"com.apple.Preferences"]) stop("registry not ready", 4);
    id<AppInfo> existing = [proxy applicationProxyForIdentifier:IPA_ID];
    if ([existing isInstalled] || [existing isPlaceholder] || [existing bundleURL])
        stop("already registered, no replacement", 5);
    printf("ipainstall: case=%d registry ready, absent, requesting once\n", IPA_CASE);
    [ix installApplication:[NSURL fileURLWithPath:package] consumeSource:NO options:nil
        completion:^(NSString *identifier, NSError *error) {
            dispatch_async(worker, ^{ @autoreleasepool { finish(identifier, error); } });
        }];
}

int main(int argc, char **argv)
{
    (void)argv;
    setbuf(stdout, NULL);
    if (argc != 1 || !ram_run()) stop("disabled or not a fresh RAM configuration", 1);
    signal(SIGALRM, timeout_handler);
    alarm(90);
    worker = dispatch_queue_create("org.hakios.install27", DISPATCH_QUEUE_SERIAL);
    dispatch_async(worker, ^{ @autoreleasepool { begin(); } });
    dispatch_main();
}
