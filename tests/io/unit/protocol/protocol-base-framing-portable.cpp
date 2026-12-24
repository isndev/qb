/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/protocol/protocol-base-framing-portable.cpp
 * @brief The cases of protocol-base-framing.cpp again, with the delimiter searched without vectors.
 *
 * `qb/io/protocol/base.h` compares blocks of octets with the vectors of x86-64 or arm64, and with the arithmetic of a 64-bit word on
 * any other architecture. This unit takes the compiler's word that it has vectors back before it reads the header, so that
 * the machine that runs the suite runs the search every other architecture has, at each place and length. The binary holds
 * both units, as a program does whose files are built with different flags.
 *
 * MSVC keeps its architecture macros whatever a unit does: nothing is compiled here, and the search has its block compares
 * tested alone (`ABlockCompareAnswersForEachOfItsOctets`).
 */

#if !defined(_MSC_VER)

#include <gtest/gtest.h>

#include <qb/io/async/buffered_io.h>

#undef __SSE2__
#undef __ARM_NEON
#include <qb/io/protocol/base.h>

static_assert(std::is_same_v<qb::protocol::base::detail::octet_blocks, qb::protocol::base::detail::portable_octet_blocks>);

#define ProtocolBaseFraming ProtocolBaseFramingPortable
#include "protocol-base-framing.cpp"

#endif
