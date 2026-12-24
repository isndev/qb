// One program a way to reach qb_part: linked, behind the project's shared library, in a plugin opened at run time.
#include <cstdio>
#if defined(PLUGIN)
#include <dlfcn.h>
int
main() {
    void *plugin = dlopen(PLUGIN, RTLD_NOW);
    if (!plugin) {
        std::printf("%s\n", dlerror());
        return 1;
    }
    std::printf("%d\n", reinterpret_cast<int (*)()>(dlsym(plugin, "wrapped_value"))());
}
#elif defined(THROUGH_WRAPPER)
extern "C" int wrapped_value();
int
main() {
    std::printf("%d\n", wrapped_value());
}
#else
#include "part.h"
int
main() {
    Derived derived;
    std::printf("%d\n", part_value(&derived));
}
#endif
