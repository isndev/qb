/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/iterator-level/iterator-level.cpp
 * @brief A source compiled at another `_ITERATOR_DEBUG_LEVEL` than qb does not compile (Huly QB-1284).
 *
 * With Microsoft's library the level decides the size of every container. The linker refuses two levels among objects and
 * static libraries, but not through a DLL, whose import library carries none: `qb/utility/abi.h` refuses the source.
 * This unit takes the level a build without qb's CMake targets has in Debug -- 1 here, which Release accepts too -- and is
 * built on demand by the ctest entry `qb-io-test-unit-iterator-level`, which passes when the build fails with that message
 * as its only error. Built with `QB_CONTRACT_CONTROL`, it keeps the level qb's targets give: that unit is the target of the
 * entry's name. `qb-io-test-unit-iterator-level-kept` compiles the refused level with `QB_MSVC_ITERATOR_DEBUG`, which the
 * targets of a qb configured with `QB_ENABLE_MSVC_ITERATOR_DEBUG=ON` carry.
 */

#ifndef QB_CONTRACT_CONTROL
#undef _ITERATOR_DEBUG_LEVEL
#define _ITERATOR_DEBUG_LEVEL 1
#endif

#include <qb/utility/abi.h>

int
main() {
    return 0;
}
