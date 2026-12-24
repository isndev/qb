/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

// The control of qb-io-test-unit-uri-tables (check.cmake): two lines of a table that holds a pointer for each text, in the
// namespace of uri.cpp's tables. The check must find it in this unit's object.

#include <cstddef>
#include <string_view>
#include <utility>

namespace qb::io {

constexpr std::pair<std::string_view, std::string_view> pointer_table[] = {{"http", "80"}, {"https", "443"}};

std::string_view
pointer_table_port(std::size_t line) noexcept {
    return pointer_table[line].second;
}

} // namespace qb::io
