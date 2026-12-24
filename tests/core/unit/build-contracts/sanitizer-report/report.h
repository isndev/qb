// The two units of the program of report.cpp, and what each reads of the other before main().
#pragma once
#include <cstdlib>
#include <cstring>

extern int later_value;   // report_later.cpp's, initialised behind the objects of report.cpp
extern int earlier_value; // report.cpp's, initialised before those of report_later.cpp

inline bool
asked(const char *rule) {
    const char *const name = std::getenv("QB_SANITIZER_REPORT");
    return name && std::strcmp(name, rule) == 0;
}

inline int
computed(int value) { // no constant: an object it initialises is initialised at run time
    return std::getenv("QB_SANITIZER_REPORT") ? value : 0;
}
