// TlsAlloc, TlsFree, TlsGetValue and TlsSetValue: a new index reads null in every
// thread, a freed index is invalid, a reused one never shows an old value, and all
// of it holds while other threads allocate, use and free indexes.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "pe_loader.h"

extern DWORD WINAPI TlsAlloc();
extern BOOL WINAPI TlsFree(DWORD);
extern LPVOID WINAPI TlsGetValue(DWORD);
extern BOOL WINAPI TlsSetValue(DWORD, LPVOID);

static constexpr DWORD MAX_INDEXES = 1024; // nt_thread_context::local_storage
static constexpr DWORD INVALID_INDEX = 0xffffffffu;

#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);  \
            std::_Exit(1);                                                        \
        }                                                                         \
    } while (0)

static LPVOID pointer(uintptr_t value) { return reinterpret_cast<LPVOID>(value); }

// A second thread that stays alive, so its old values survive a TlsFree.
class Worker {
public:
    Worker() : thread([this] { run(); }) {}
    ~Worker()
    {
        call(nullptr);
        thread.join();
    }
    template <typename Function> void operator()(Function function)
    {
        void (*invoke)(void *) = [](void *f) { (*static_cast<Function *>(f))(); };
        argument = &function;
        call(invoke);
    }

private:
    void call(void (*function)(void *))
    {
        std::unique_lock<std::mutex> lock(mutex);
        task = function;
        pending = true;
        changed.notify_all();
        changed.wait(lock, [this] { return !pending; });
    }
    void run()
    {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            changed.wait(lock, [this] { return pending; });
            auto function = task;
            if (function)
                function(argument);
            pending = false;
            changed.notify_all();
            if (!function)
                return;
        }
    }
    std::mutex mutex;
    std::condition_variable changed;
    void (*task)(void *) = nullptr;
    void *argument = nullptr;
    bool pending = false;
    std::thread thread;
};

static void test_invalid_indexes()
{
    for (DWORD index : {DWORD(0), MAX_INDEXES, MAX_INDEXES + 1, INVALID_INDEX}) {
        CHECK(!TlsGetValue(index));
        CHECK(!TlsSetValue(index, pointer(1)));
        CHECK(!TlsFree(index));
    }
}

static void test_stale_index(Worker &worker)
{
    DWORD index = TlsAlloc();
    CHECK(index != INVALID_INDEX);
    CHECK(TlsSetValue(index, pointer(1)));
    worker([&] {
        CHECK(!TlsGetValue(index));
        CHECK(TlsSetValue(index, pointer(2)));
    });
    CHECK(TlsGetValue(index) == pointer(1));
    CHECK(TlsFree(index));

    // The next index is likely to get the same pthread key number.
    DWORD next = TlsAlloc();
    CHECK(next != INVALID_INDEX && next != index);
    auto check_stale = [&] {
        CHECK(!TlsGetValue(next));
        CHECK(TlsSetValue(next, pointer(3)));
        CHECK(!TlsGetValue(index));
        CHECK(!TlsSetValue(index, pointer(4)));
        CHECK(TlsGetValue(next) == pointer(3));
    };
    check_stale();
    worker(check_stale);
    CHECK(!TlsFree(index));
    CHECK(TlsFree(next));
}

// Goes through all indexes several times. Both threads leave a value behind in
// each one, and the next owner of the index must not see it.
static void test_reused_index(Worker &worker)
{
    DWORD live = TlsAlloc();
    CHECK(live != INVALID_INDEX);
    CHECK(TlsSetValue(live, pointer(5)));
    std::vector<int> used(MAX_INDEXES);
    for (uintptr_t i = 1; i <= 4 * MAX_INDEXES; ++i) {
        DWORD index = TlsAlloc();
        CHECK(index > 0 && index < MAX_INDEXES && index != live);
        ++used[index];
        auto use = [&] {
            CHECK(!TlsGetValue(index));
            CHECK(TlsSetValue(index, pointer(i << 4)));
            CHECK(TlsGetValue(index) == pointer(i << 4));
        };
        use();
        worker(use);
        CHECK(TlsFree(index));
        CHECK(!TlsGetValue(index));
    }
    for (DWORD index = 1; index < MAX_INDEXES; ++index)
        CHECK(index == live || used[index] >= 2);
    CHECK(TlsGetValue(live) == pointer(5));
    CHECK(TlsFree(live));
}

static void test_exhaustion()
{
    std::set<DWORD> indexes;
    DWORD index;
    while ((index = TlsAlloc()) != INVALID_INDEX) {
        CHECK(index > 0 && index < MAX_INDEXES);
        CHECK(indexes.insert(index).second);
    }
    CHECK(indexes.size() >= 512);
    DWORD freed = *indexes.begin();
    CHECK(TlsFree(freed));
    CHECK(TlsAlloc() != INVALID_INDEX);
    for (DWORD allocated : indexes)
        CHECK(TlsFree(allocated));
}

static void test_concurrent_use(std::chrono::milliseconds duration)
{
    constexpr int threads = 8, shared_count = 4;
    DWORD shared[shared_count];
    for (DWORD &index : shared) {
        index = TlsAlloc();
        CHECK(index != INVALID_INDEX);
    }
    std::atomic<bool> stop{false};
    std::atomic<int> owners[MAX_INDEXES] = {};
    std::atomic<unsigned long> cycles{0};
    std::atomic<DWORD> last_freed{0};

    auto churn = [&](uintptr_t id) {
        for (int i = 0; i < shared_count; ++i) {
            CHECK(!TlsGetValue(shared[i]));
            CHECK(TlsSetValue(shared[i], pointer(id << 8 | i)));
        }
        unsigned long count = 0;
        DWORD probe = static_cast<DWORD>(id);
        while (!stop.load(std::memory_order_relaxed)) {
            uintptr_t value = id << 32 | (++count << 4 & 0xfffffff0u) | 1;
            DWORD index = TlsAlloc();
            CHECK(index > 0 && index < MAX_INDEXES);
            CHECK(owners[index].exchange(static_cast<int>(id)) == 0);
            CHECK(!TlsGetValue(index));
            CHECK(TlsSetValue(index, pointer(value)));
            for (int i = 0; i < shared_count; ++i)
                CHECK(TlsGetValue(shared[i]) == pointer(id << 8 | i));
            // The pthread key of this index may have belonged to the one that
            // another thread is freeing at this moment.
            for (int i = 0; i < 16; ++i) {
                DWORD freed = last_freed.load(std::memory_order_relaxed);
                if (freed != index)
                    CHECK(!TlsGetValue(freed));
            }
            // Indexes other threads are allocating and freeing right now: this
            // thread has no value in any of them.
            for (int i = 0; i < 64; ++i) {
                probe = (probe + 1) % (MAX_INDEXES + 8);
                bool is_shared = false;
                for (DWORD other : shared)
                    is_shared |= other == probe;
                if (probe != index && !is_shared)
                    CHECK(!TlsGetValue(probe));
            }
            CHECK(TlsGetValue(index) == pointer(value));
            CHECK(owners[index].exchange(0) == static_cast<int>(id));
            last_freed.store(index, std::memory_order_relaxed);
            CHECK(TlsFree(index));
            CHECK(!TlsGetValue(index));
        }
        cycles += count;
    };

    // Follows the indexes the other threads use, so its reads hit the moment of
    // TlsFree and reuse far more often than the walk above.
    auto read_only = [&](DWORD start) {
        while (!stop.load(std::memory_order_relaxed))
            for (DWORD index = start; index < MAX_INDEXES; ++index)
                if (owners[index].load(std::memory_order_relaxed))
                    for (int i = 0; i < 32; ++i)
                        CHECK(!TlsGetValue(index));
    };

    std::vector<std::thread> running;
    for (int i = 1; i <= threads; ++i)
        running.emplace_back(churn, i);
    running.emplace_back(read_only, 0);
    running.emplace_back(read_only, 1);
    std::this_thread::sleep_for(duration);
    stop = true;
    for (auto &thread : running)
        thread.join();
    std::printf("%lu concurrent alloc/free cycles\n", cycles.load());
    CHECK(cycles.load() > MAX_INDEXES);
    for (DWORD index : shared)
        CHECK(TlsFree(index));
}

// A TlsSetValue racing with the TlsFree of its index must not write to the index
// allocated next, which probably gets the same pthread key number.
static void test_set_during_free(std::chrono::milliseconds duration)
{
    std::atomic<DWORD> target{0}, next{0};
    std::atomic<bool> stop{false};
    std::thread setter([&] {
        while (!stop.load()) {
            DWORD index = target.load();
            for (int i = 0; index && !next.load() && i < 100000; ++i)
                TlsSetValue(index, pointer(6));
            DWORD fresh = next.load();
            if (fresh) {
                CHECK(!TlsGetValue(fresh));
                target = 0;
                next = 0;
            }
        }
    });
    auto end = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < end) {
        DWORD index = TlsAlloc();
        target = index;
        for (volatile int i = 0; i < 200; ++i) {}
        CHECK(TlsFree(index));
        DWORD fresh = TlsAlloc();
        next = fresh;
        while (next.load())
            std::this_thread::yield();
        CHECK(TlsFree(fresh));
    }
    stop = true;
    setter.join();
}

int main(int argc, char **argv)
{
    {
        Worker worker;
        test_invalid_indexes();
        test_stale_index(worker);
        test_reused_index(worker);
    }
    test_exhaustion();
    std::chrono::milliseconds duration(argc > 1 ? std::atoi(argv[1]) : 2000);
    test_set_during_free(duration / 4);
    test_concurrent_use(duration);
    return 0;
}
