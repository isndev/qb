/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/protocol/protocol-base-program-namespaces.cpp
 * @brief A program's own `detail`, `internal` and `impl` stay unambiguous beside `using namespace qb::protocol::base`.
 *
 * A using directive makes the namespaces nested in the one it names visible beside the program's: a `detail` inside
 * `qb::protocol` or `qb::protocol::base` makes each `detail::` of such a program ambiguous. In 3.3.0 `qb/io/protocol/base.h`
 * declares none in either. The verdict is the compiler's; there is nothing to run. No other header of qb is included here.
 */

namespace detail {
struct program_probe {};
} // namespace detail
namespace internal {
struct program_probe {};
} // namespace internal
namespace impl {
struct program_probe {};
} // namespace impl

#include <type_traits>

#include <qb/io/protocol/base.h>

using namespace qb::protocol;
using namespace qb::protocol::base;

using probe_in_detail   = detail::program_probe;
using probe_in_internal = internal::program_probe;
using probe_in_impl     = impl::program_probe;

static_assert(std::is_same_v<probe_in_detail, ::detail::program_probe>);
static_assert(std::is_same_v<probe_in_internal, ::internal::program_probe>);
static_assert(std::is_same_v<probe_in_impl, ::impl::program_probe>);
