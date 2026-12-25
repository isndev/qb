// A program that breaks one rule of the language, the one QB_SANITIZER_REPORT names, and breaks none when it names no
// rule (Huly QB-1284). The sanitizer whose rule it is ends the program with its report, or this tree has not that
// sanitizer: expect.cmake, beside this file, runs it and says which. Compiled and linked with the options of qb's own
// targets, and no other.
#include "report.h"
#include <cstdio>
#include <thread>

namespace {

struct Base {
    virtual ~Base() = default;
};
struct Derived final : Base {
    int number = 1;
};

// Read once the objects of the other unit are initialised, or before: the order of the two units on the link line.
int early = asked("init-order") ? later_value : 0;

int
address() {
    int *volatile freed = new int(1);
    int *const kept     = freed;
    delete freed;
    int *volatile again = kept;
    return *again;
}

int
undefined() {
    volatile int most = 2147483647;
    return most + 1;
}

int
vptr() {
    Base base;
    Base *volatile seen = &base;
    return static_cast<Derived *>(seen)->number;
}

// The runtime takes what lies on the stack or in a register for a pointer, and an unoptimised build leaves copies there:
// they are the last block's.
int
leak() {
    int got = 0;
    for (int block = 0; block < 16; ++block) {
        int *volatile lost = new int[64];
        lost[0]            = 1;
        got += lost[0];
        lost = nullptr;
    }
    return got;
}

int
thread() {
    static int  shared = 0;
    std::thread one([] { ++shared; });
    std::thread two([] { ++shared; });
    one.join();
    two.join();
    return shared;
}

} // namespace

int earlier_value = computed(3);

int
main() {
    int seen = early;
    if (asked("address"))
        seen += address();
    if (asked("undefined"))
        seen += undefined();
    if (asked("vptr"))
        seen += vptr();
    if (asked("leak"))
        seen += leak();
    if (asked("thread"))
        seen += thread();
    std::printf("no report ended the program (%d)\n", seen != 0);
    return 0;
}
