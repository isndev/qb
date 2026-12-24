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
 * any other architecture, and with cl for arm64. This unit takes the compiler's word that it has vectors back before it reads
 * the header, so that the machine that runs the suite runs the search every other architecture has, at each place and length.
 * The binary holds both units, as a program does whose files are built with different flags.
 */

#include <gtest/gtest.h>

#include <qb/io/async/buffered_io.h>

#undef __SSE2__
#undef __ARM_NEON
#undef _M_IX86_FP
#if defined(_MSC_VER) && !defined(__clang__)
#define _M_ARM64 1 // what cl says for arm64, and for ARM64EC, where it says _M_X64 too
#define _M_ARM64EC 1
#else
#undef _M_X64
#endif
#include <qb/io/protocol/base.h>

static_assert(std::is_same_v<qb::detail::octet_blocks, qb::detail::portable_octet_blocks>);

#define ProtocolBaseFraming ProtocolBaseFramingPortable
#include "protocol-base-framing.cpp"
