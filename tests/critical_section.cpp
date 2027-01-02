// Critical sections: recursion, also with GS on another TEB, mutual exclusion with more
// threads than processors, and spinning instead of sleeping on a lock that is released
// after a microsecond.

#include <algorithm>
#include <asm/prctl.h>
#include <atomic>
#include <cstdio>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "win_types.h"

extern WINAPI void InitializeCriticalSection(LPCRITICAL_SECTION);
extern WINAPI uint32_t InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION, uint32_t);
extern WINAPI void DeleteCriticalSection(LPCRITICAL_SECTION);
extern WINAPI void EnterCriticalSection(LPCRITICAL_SECTION);
extern WINAPI void LeaveCriticalSection(LPCRITICAL_SECTION);

static bool excludes_other_threads(CRITICAL_SECTION &section)
{
    constexpr int ROUNDS = 20000;
    unsigned threads = std::max(4u, std::thread::hardware_concurrency() * 2);
    long counter = 0; // plain on purpose
    std::atomic<int> inside{0};
    std::atomic<bool> overlap{false};
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < threads; ++t)
        workers.emplace_back([&] {
            for (int i = 0; i < ROUNDS; ++i) {
                EnterCriticalSection(&section);
                EnterCriticalSection(&section); // the owner may enter again
                if (inside.fetch_add(1) != 0)
                    overlap = true;
                ++counter;
                inside.fetch_sub(1);
                LeaveCriticalSection(&section);
                LeaveCriticalSection(&section);
            }
        });
    for (auto &worker : workers)
        worker.join();
    return !overlap && counter == static_cast<long>(threads) * ROUNDS;
}

// A callback can return with GS on another wrapper library's TEB. The owner must still be
// recognized, or it waits for itself. A thread that is not the owner cannot unlock.
static bool knows_the_owner()
{
    static unsigned char other_teb[0x1000];
    CRITICAL_SECTION section{};
    InitializeCriticalSectionAndSpinCount(&section, 4000);
    EnterCriticalSection(&section);
    unsigned long gs = 0;
    syscall(SYS_arch_prctl, ARCH_GET_GS, &gs);
    syscall(SYS_arch_prctl, ARCH_SET_GS, other_teb);
    EnterCriticalSection(&section);
    LeaveCriticalSection(&section);
    syscall(SYS_arch_prctl, ARCH_SET_GS, gs);

    std::atomic<bool> entered{false};
    std::thread other([&] {
        LeaveCriticalSection(&section);
        EnterCriticalSection(&section);
        entered = true;
        LeaveCriticalSection(&section);
    });
    usleep(20000);
    bool kept_out = !entered;
    LeaveCriticalSection(&section);
    other.join();
    DeleteCriticalSection(&section);
    return kept_out && entered;
}

// Voluntary context switches of a thread that always finds the lock taken, by an owner
// that leaves about a microsecond later
static long sleeps(uint32_t spin_count)
{
    constexpr int ROUNDS = 5000;
    CRITICAL_SECTION section{};
    InitializeCriticalSectionAndSpinCount(&section, spin_count);
    std::atomic<int> owned{0}, entering{0}, left{0};
    long switches = 0;
    std::thread waiter([&] {
        rusage before{}, after{};
        getrusage(RUSAGE_THREAD, &before);
        for (int i = 1; i <= ROUNDS; ++i) {
            while (owned != i) {}
            entering = i;
            EnterCriticalSection(&section);
            LeaveCriticalSection(&section);
            left = i;
        }
        getrusage(RUSAGE_THREAD, &after);
        switches = after.ru_nvcsw - before.ru_nvcsw;
    });
    for (int i = 1; i <= ROUNDS; ++i) {
        EnterCriticalSection(&section);
        owned = i;
        while (entering != i) {}
        for (int pause = 0; pause < 20; ++pause)
            __builtin_ia32_pause();
        LeaveCriticalSection(&section);
        while (left != i) {}
    }
    waiter.join();
    DeleteCriticalSection(&section);
    return switches;
}

int main()
{
    CRITICAL_SECTION section{};
    InitializeCriticalSection(&section);
    if (!excludes_other_threads(section))
        return 1;
    DeleteCriticalSection(&section);

    // Havok's counts, and one with the flag bits of InitializeCriticalSectionEx
    for (uint32_t count : {0u, 1000u, 16000u, 0x80000fa0u}) {
        if (!InitializeCriticalSectionAndSpinCount(&section, count) || !excludes_other_threads(section))
            return 2;
        DeleteCriticalSection(&section);
    }

    if (!knows_the_owner())
        return 4;

    cpu_set_t cpus;
    if (sched_getaffinity(0, sizeof(cpus), &cpus) == 0 && CPU_COUNT(&cpus) < 2)
        return 0; // the waiter and the owner cannot run at once
    long without = sleeps(0), with = sleeps(4000);
    std::printf("sleeps in 5000 contended entries: %ld without spinning, %ld with\n", without, with);
    return with * 2 < without ? 0 : 3;
}
