/* A standalone image check for the app registry. Look up methods only.
 * No messages to the classes or services, no creation of containers. */
#include <stdio.h>
#include <stdbool.h>
#include <stddef.h>
#ifndef APPCHECK_TEST
#include <dlfcn.h>
#include <objc/runtime.h>

static bool available(const char *type, const char *name, bool factory)
{
    Class cls = objc_lookUpClass(type);
    if (!cls) return false;
    SEL sel = sel_registerName(name);
    return (factory ? class_getClassMethod(cls, sel) : class_getInstanceMethod(cls, sel)) != NULL;
}
#endif

struct check {
    const char *type, *method;
    bool factory;
};

static unsigned count_methods(const struct check *list, size_t count)
{
    unsigned found = 0;
    for (size_t i = 0; i < count; ++i) {
        const struct check *c = list + i;
        if (available(c->type, c->method, c->factory)) ++found;
        else printf("appcheck: missing %c[%s %s]\n", c->factory ? '+' : '-', c->type, c->method);
    }
    return found;
}

static int report(bool core, bool mcm)
{
    static const struct check registry[] = {
        {"LSApplicationWorkspace", "defaultWorkspace", true},
        {"LSApplicationWorkspace", "registerApplicationDictionary:", false},
        {"LSApplicationWorkspace", "unregisterApplication:", false},
        {"LSApplicationWorkspace", "enumerateApplicationsOfType:block:", false},
        {"LSApplicationProxy", "applicationProxyForIdentifier:", true},
        {"LSApplicationProxy", "applicationType", false},
        {"LSApplicationProxy", "dataContainerURL", false},
        {"LSApplicationProxy", "bundleURL", false},
        {"LSApplicationProxy", "bundleIdentifier", false},
    };
#define CONTAINER(name) {name, "containerWithIdentifier:createIfNecessary:existed:error:", true}, \
                        {name, "url", false}
    static const struct check containers[] = {
        CONTAINER("MCMAppContainer"), CONTAINER("MCMAppDataContainer"),
        CONTAINER("MCMSharedDataContainer"), CONTAINER("MCMSystemDataContainer"),
        CONTAINER("MCMPluginKitPluginDataContainer"),
    };
#undef CONTAINER
    const size_t nr = sizeof(registry) / sizeof(*registry);
    const size_t nc = sizeof(containers) / sizeof(*containers);
    unsigned r = core ? count_methods(registry, nr) : 0;
    unsigned c = mcm ? count_methods(containers, nc) : 0;
    printf("appcheck: CoreServices=%d MobileContainerManager=%d registry=%u/%zu containers=%u/%zu metadata only\n",
           core, mcm, r, nr, c, nc);
    return r == nr && c == nc ? 0 : 1;
}

#ifndef APPCHECK_TEST
int main(void)
{
    void *core = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY | RTLD_LOCAL);
    void *mcm = dlopen("/System/Library/PrivateFrameworks/MobileContainerManager.framework/MobileContainerManager",
                       RTLD_LAZY | RTLD_LOCAL);
    return report(core != NULL, mcm != NULL);
}
#endif
