// How long Sleep(1) lasts in a process whose timer request stands, is withdrawn, or is ignored: raw Win32, no qb.
#include <windows.h>
#include <timeapi.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#pragma comment(lib, "winmm.lib")
typedef LONG(NTAPI *Query)(PULONG, PULONG, PULONG);
int main(int argc, char **argv) {
    char const *const mode = argc > 1 ? argv[1] : "asked";
    if (std::strcmp(mode, "never")) timeBeginPeriod(1);
    if (!std::strcmp(mode, "withdrawn")) timeEndPeriod(1);
    if (!std::strcmp(mode, "ignored") || !std::strcmp(mode, "optout")) {
        PROCESS_POWER_THROTTLING_STATE s{1, 4, !std::strcmp(mode, "ignored") ? 4ul : 0ul};
        const BOOL ok = SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof s);
        std::printf("set=%d error=%lu ", ok, ok ? 0ul : GetLastError());
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const auto q = reinterpret_cast<Query>(reinterpret_cast<void (*)()>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryTimerResolution")));
    using clock = std::chrono::steady_clock;
    std::printf("%s:", mode);
    for (int second = 0; second < 6; ++second) {
        const auto from = clock::now(); int n = 0;
        while (clock::now() - from < std::chrono::seconds(1)) { Sleep(1); ++n; }
        const double each = std::chrono::duration<double, std::milli>(clock::now() - from).count() / n;
        ULONG lo = 0, hi = 0, now = 0; q(&lo, &hi, &now);
        std::printf(" %.2f ms (system's now %.2f)", each, now / 1e4);
    }
    std::printf("\n");
}
