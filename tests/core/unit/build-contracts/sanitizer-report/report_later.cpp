// The unit behind report.cpp on the link line: its objects are initialised after those of report.cpp.
#include "report.h"

int later_value = computed(2);

// earlier_value is initialised already: an error only where the order of the units is not to be relied on
// (strict_init_order=1).
int late = asked("strict-init-order") ? earlier_value : 0;
