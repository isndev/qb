// The unit of qb_part: a cast in a class with virtual functions, which the vptr check instruments.
#include "part.h"

int
part_value(Base *base) {
    return static_cast<Derived *>(base)->value();
}
