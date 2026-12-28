/* cc -Wall -Wextra -Werror workbench/appcheck_test.c -o /tmp/appcheck_test */
#include <assert.h>
#include <stdbool.h>
#include <string.h>

static unsigned seen;
static const char *missing;
static bool available(const char *type, const char *name, bool factory)
{
    bool is_class = !strcmp(name, "defaultWorkspace") || !strcmp(name, "applicationProxyForIdentifier:") ||
                    !strcmp(name, "containerWithIdentifier:createIfNecessary:existed:error:");
    assert(factory == is_class);
    ++seen;
    return !missing || strcmp(type, missing) || strcmp(name, "url");
}
#define APPCHECK_TEST
#include "../userland/userland/src/appcheck.c"

int main(void)
{
    assert(report(false, false) == 1 && seen == 0);
    assert(report(true, false) == 1 && seen == 9);
    assert(report(false, true) == 1 && seen == 19);
    assert(report(true, true) == 0 && seen == 38);
    missing = "MCMPluginKitPluginDataContainer";
    assert(report(true, true) == 1 && seen == 57);
    return 0;
}
