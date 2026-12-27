/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

/**
 * @file unit/build-contracts/read-path/control.cpp
 * @brief The dispatch as it was with `[[likely]]` on both of its tests: what follows a read is reached by an edge weighted
 *        as never taken too, and the compiler moves it out of the function. check.cmake must find it there, made by the
 *        dispatch or by a function that it calls.
 */

#include <cstddef>

struct stream {
    std::size_t pending;
    bool        ok() const noexcept;
    std::size_t read();
    void        messages();
    void        compact();
    void        write();
};

extern "C" void qb_contract_after_a_read(void const *, std::size_t) noexcept;

void
qb_contract_dispatch(int events, stream &object) {
    if (events & 1 && object.ok()) [[likely]] {
        if (object.read() == 0)
            return;
        object.messages();
    }
    if (events & 1) {
        object.compact();
        object.pending = 0;
        qb_contract_after_a_read(&object, 1);
    }
    if (events & 2)
        object.write();
}

/// What follows a read in a function of its own, not inlined: its own code is no cold code, and the call to it is.
[[gnu::noinline]] void
qb_contract_after(stream &object) {
    object.compact();
    qb_contract_after_a_read(&object, 2);
}

void
qb_contract_dispatch_by_a_function(int events, stream &object) {
    if (events & 1 && object.ok()) [[likely]] {
        if (object.read() == 0)
            return;
        object.messages();
    }
    if (events & 1) {
        object.compact();
        object.pending = 0;
        qb_contract_after(object);
    }
    if (events & 2)
        object.write();
}
