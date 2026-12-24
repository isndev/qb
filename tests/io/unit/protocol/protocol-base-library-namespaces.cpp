/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/protocol/protocol-base-library-namespaces.cpp
 * @brief A library's `detail`, `internal` and `impl` stay unambiguous beside `using namespace qb::protocol::base`.
 *
 * protocol-base-program-namespaces.cpp with the namespaces in a library the program brings in by a second using directive:
 * the program declares none of its own, and `detail::` names the library's. The verdict is the compiler's; there is nothing
 * to run. No other header of qb is included here.
 */

namespace library {
namespace detail {
struct library_probe {};
} // namespace detail
namespace internal {
struct library_probe {};
} // namespace internal
namespace impl {
struct library_probe {};
} // namespace impl
} // namespace library

#include <type_traits>

#include <qb/io/protocol/base.h>

using namespace library;
using namespace qb::protocol;
using namespace qb::protocol::base;

using probe_in_detail   = detail::library_probe;
using probe_in_internal = internal::library_probe;
using probe_in_impl     = impl::library_probe;

static_assert(std::is_same_v<probe_in_detail, library::detail::library_probe>);
static_assert(std::is_same_v<probe_in_internal, library::internal::library_probe>);
static_assert(std::is_same_v<probe_in_impl, library::impl::library_probe>);
