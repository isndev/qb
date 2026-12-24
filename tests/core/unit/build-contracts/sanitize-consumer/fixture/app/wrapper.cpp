// The project's own library over qb_part: a shared library, and the same as a plugin.
#include "part.h"

extern "C" int
wrapped_value() {
    Derived derived;
    return part_value(&derived);
}
