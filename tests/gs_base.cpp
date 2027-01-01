// Each wrapper library must find GS on its own TEB after every call to
// setup_nt_threadinfo, whatever ran on the thread before, and must not pay an
// arch_prctl call when GS is there already.
//
// usage: gs_base_test fsgsbase|no-fsgsbase libHavok.so libVRageNative.so
//
// no-fsgsbase hides FSGSBASE from the libraries, like a virtual machine with a
// generic CPU type: this executable's getauxval() is found before glibc's. Its
// syscall() counts the ARCH_SET_GS calls in the same way.

#include <asm/hwcap2.h>
#include <asm/prctl.h>
#include <atomic>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <elf.h>
#include <pthread.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

static bool g_hide_fsgsbase;
static std::atomic<long> g_set_gs_calls;

static long raw_syscall(long number, long a, long b, long c, long d, long e, long f)
{
    long result;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(result)
                     : "a"(number), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return result;
}

extern "C" long syscall(long number, ...) noexcept
{
    va_list list;
    va_start(list, number);
    long a[6];
    for (long &value : a)
        value = va_arg(list, long);
    va_end(list);
    if (number == SYS_arch_prctl && a[0] == ARCH_SET_GS)
        ++g_set_gs_calls;
    long result = raw_syscall(number, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (result < 0 && result > -4096) {
        errno = static_cast<int>(-result);
        return -1;
    }
    return result;
}

extern "C" unsigned long getauxval(unsigned long type) noexcept
{
    static const auto real = reinterpret_cast<unsigned long (*)(unsigned long)>(
        dlsym(RTLD_NEXT, "getauxval"));
    unsigned long value = real(type);
    return type == AT_HWCAP2 && g_hide_fsgsbase ? value & ~static_cast<unsigned long>(HWCAP2_FSGSBASE)
                                                : value;
}

using setup_t = bool (*)(void *);
static setup_t g_setup[2];

static uintptr_t gs_base()
{
    uintptr_t base = 0;
    raw_syscall(SYS_arch_prctl, ARCH_GET_GS, reinterpret_cast<long>(&base), 0, 0, 0, 0);
    return base;
}

static void require(bool condition, const char *what)
{
    if (condition)
        return;
    std::fprintf(stderr, "gs_base: %s\n", what);
    std::_Exit(1);
}

// Calls a library and returns the TEB GS points at
static uintptr_t enter(int library)
{
    require(g_setup[library](nullptr), "setup_nt_threadinfo failed");
    uintptr_t teb = gs_base();
    require(teb != 0, "GS is not set");
    uintptr_t self, tls;
    __asm__ volatile("movq %%gs:0x30, %0" : "=r"(self));
    __asm__ volatile("movq %%gs:0x58, %0" : "=r"(tls));
    require(self == teb, "GS does not point at a TEB");
    require(tls != 0, "GS points at a TEB without a TLS array");
    return teb;
}

static void repeated_calls()
{
    enter(0);
    long before = g_set_gs_calls;
    for (int i = 0; i < 1000; ++i)
        g_setup[0](nullptr);
    std::printf("arch_prctl calls in 1000 repeated wrapper calls: %ld\n", g_set_gs_calls - before);
    require(g_set_gs_calls == before, "a repeated call set GS again");
}

static void two_libraries()
{
    uintptr_t teb[2] = {enter(0), enter(1)};
    require(teb[0] != teb[1], "two libraries share a TEB");
    // Also a callback out of one library that calls the other one and comes back
    for (int i = 0; i < 1000; ++i) {
        int library = i * 7 % 3 % 2;
        require(enter(library) == teb[library], "GS is on the other library's TEB");
    }
}

static void signal_handler(int) { g_setup[1](nullptr); }

static void signals()
{
    struct sigaction action{};
    action.sa_handler = signal_handler;
    sigaction(SIGUSR1, &action, nullptr);
    uintptr_t own = enter(0);
    std::atomic<bool> stop{false};
    pthread_t target = pthread_self();
    std::thread sender([&] {
        while (!stop)
            pthread_kill(target, SIGUSR1);
    });
    for (int i = 0; i < 20000; ++i) {
        // A handler that called the other library leaves GS there until the next call.
        // Block it for the check itself, which needs GS to stay put.
        g_setup[0](nullptr);
        sigset_t set, old;
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        pthread_sigmask(SIG_BLOCK, &set, &old);
        require(enter(0) == own, "GS is wrong after a signal handler");
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
    }
    stop = true;
    sender.join();
}

// A thread-specific destructor that calls the wrappers again after they have
// freed the thread's TEBs, in every round of destructors.
static pthread_key_t g_late_key;
static std::atomic<int> g_late_calls;

static void late_call(void *value)
{
    auto round = reinterpret_cast<uintptr_t>(value);
    enter(0);
    enter(1);
    enter(0);
    ++g_late_calls;
    if (round < _POSIX_THREAD_DESTRUCTOR_ITERATIONS)
        pthread_setspecific(g_late_key, reinterpret_cast<void *>(round + 1));
}

static void thread_exit()
{
    pthread_key_create(&g_late_key, late_call);
    enter(0);
    for (int round = 0; round < 50; ++round) {
        std::vector<std::thread> threads;
        uintptr_t parent = enter(0);
        for (int i = 0; i < 16; ++i)
            threads.emplace_back([=] {
                // A new thread starts with its creator's GS
                int last = i % 2;
                uintptr_t own = enter(0);
                require(own != parent, "a new thread kept its creator's TEB");
                enter(last);
                pthread_setspecific(g_late_key, reinterpret_cast<void *>(1));
            });
        for (auto &thread : threads)
            thread.join();
        require(enter(0) == parent, "the creating thread lost its TEB");
    }
    require(g_late_calls >= 50 * 16, "the late destructor did not run");
}

static void forked_child()
{
    uintptr_t own = enter(0);
    pid_t child = fork();
    if (child == 0) {
        require(enter(0) == own, "a forked child lost its TEB");
        enter(1);
        std::_Exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the forked child failed");
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s fsgsbase|no-fsgsbase LIBRARY LIBRARY\n", argv[0]);
        return 2;
    }
    g_hide_fsgsbase = std::strcmp(argv[1], "no-fsgsbase") == 0;
    for (int i = 0; i < 2; ++i) {
        // RTLD_LOCAL like .NET, so each library keeps its own copy of the loader
        void *library = dlopen(argv[2 + i], RTLD_NOW | RTLD_LOCAL);
        require(library, "cannot load a wrapper library");
        g_setup[i] = reinterpret_cast<setup_t>(
            dlsym(library,
                  "_Z19setup_nt_threadinfoPU6ms_abiF21EXCEPTION_DISPOSITIONP17_EXCEPTION_RECORDP16_EXCEPTION_FRAMEPPvPS3_E"));
        require(g_setup[i], "setup_nt_threadinfo is not exported");
    }
    repeated_calls();
    two_libraries();
    signals();
    thread_exit();
    forked_child();
    std::puts("gs_base: ok");
    return 0;
}
