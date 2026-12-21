#include "kernel/microkernel.h"
#include "platform/ps5/log.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace mariachii;

namespace {

// Exercise the same single-batch entry point used by the main thread. A FIFO
// wake must interrupt the loop once, then let the following batch finish.
int TestMainBatchWake() {
    constexpr uint64_t base = 0x10000000ull;
    constexpr uint64_t addr = base + 0x8000;
    std::vector<uint32_t> code(64u * 1024u);
    code[0] = 0x51000400; // sub w0, w0, #1
    code[1] = 0x35ffffe0; // cbnz w0, -4
    code[2] = 0xd4000001; // svc #0
    auto* const fastmem = reinterpret_cast<uint8_t*>(code.data()) - base;
    auto jit = std::make_unique<cpu::A64Jit>();
    auto k = std::make_unique<kernel::Microkernel>();
    if (!jit->Init(fastmem, 4u << 20) || !k->Init(jit.get(), fastmem)) return 1;
    k->SetMainThreadPriority(32);
    cpu::CpuState running{}, waiter{}, signal{};
    jit->InitState(running, 0, base, base + 0x10000);
    running.x[0] = 4;
    const uint32_t c = k->LockCore(0, 1u, 52, running);
    waiter.svc_num = kernel::kSvcWaitForAddress;
    waiter.x[0] = addr;
    waiter.x[1] = kernel::kArbDecrementAndWaitIfLessThan;
    waiter.x[2] = 1;
    waiter.x[3] = UINT64_MAX;
    std::thread t([&] { k->HandleSvc(waiter); });
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    auto& word = code[(addr - base) / 4];
    while (__atomic_load_n(&word, __ATOMIC_ACQUIRE) != UINT32_MAX &&
           std::chrono::steady_clock::now() < end) std::this_thread::yield();
    signal.svc_num = kernel::kSvcSignalToAddress;
    signal.x[0] = addr;
    signal.x[1] = kernel::kSigSignal;
    signal.x[3] = 1;
    const bool posted = __atomic_load_n(&word, __ATOMIC_ACQUIRE) == UINT32_MAX &&
                        k->HandleSvc(signal) && signal.x[0] == 0;
    if (!posted) k->RequestStop();
    t.join();
    bool ok = posted && waiter.x[0] == 0 &&
                    k->RunGuestBatch(running) == cpu::HaltReason::SliceDone &&
                    k->RunGuestBatch(running) == cpu::HaltReason::Svc && running.x[0] == 0;
    // A timer wake can occur before another host has entered LockCore.
    // Use a bounded loop so a missed interrupt fails without hanging CTest.
    running.pc = base;
    running.x[0] = 300'000'000u;
    std::atomic<bool> done{false};
    std::thread pulse([&] {
        while (!done.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            k->PulseTimeSliceQuantum();
        }
    });
    const auto reason = k->RunGuestBatch(running);
    done.store(true, std::memory_order_release);
    pulse.join();
    ok = ok && reason == cpu::HaltReason::SliceDone && running.x[0] != 0 &&
         running.x[0] < 300'000'000u && !k->CorePreemptRequested(c);
    // Interrupt another long batch using the ticker alone. The interrupted
    // register state must resume normally without any guest preemption.
    done.store(false, std::memory_order_release);
    std::thread ticker([&] {
        while (!done.load(std::memory_order_acquire))
            k->WaitUntilSchedulerTick(platform::NowNs() + 4'000'000ull);
    });
    const auto before = running.x[0];
    const auto tick_reason = k->RunGuestBatch(running);
    done.store(true, std::memory_order_release);
    ticker.join();
    ok = ok && tick_reason == cpu::HaltReason::SliceDone && running.x[0] != 0 &&
         running.x[0] < before && !k->CorePreemptRequested(c);
    running.x[0] = 4;
    ok = ok && k->RunGuestBatch(running) == cpu::HaltReason::Svc && running.x[0] == 0;
    k->UnlockCore(c, 52);
    if (!ok) return 1;
    std::printf("PASS: TestMainBatchWake\n");
    return 0;
}

int TestAddressHandoff() {
    auto k = std::make_unique<kernel::Microkernel>();
    std::atomic<int32_t> mem[16384]{};
    if (!k->Init(nullptr, reinterpret_cast<uint8_t*>(mem))) return 1;
    constexpr uint64_t addr = 0x2000;
    auto& word = mem[addr / 4];
    cpu::CpuState main{}, waiters[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        main.svc_num = kernel::kSvcCreateThread;
        main.x[1] = 0x1000;
        main.x[2] = 0;
        main.x[3] = 0x8000;
        main.x[4] = (i == 1 || i == 2) ? 25 : 40;
        main.x[5] = i;
        if (!k->HandleSvc(main) || main.x[0]) return 1;
        waiters[i].tpidrro_el0 = 0x40210000ull + (main.x[1] & 255u) * 4096;
        waiters[i].core_id = i;
    }
    auto signal = [&](unsigned count) {
        main.svc_num = kernel::kSvcSignalToAddress;
        main.x[0] = addr;
        main.x[1] = kernel::kSigSignal;
        main.x[2] = 0;
        main.x[3] = count;
        return k->HandleSvc(main) && !main.x[0];
    };
    for (unsigned round = 0; round < 32; ++round) {
        std::atomic<unsigned> returned{0};
        std::vector<std::thread> threads;
        word = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        auto await = [&](auto&& ready) {
            while (!ready()) {
                if (std::chrono::steady_clock::now() >= deadline) return false;
                std::this_thread::yield();
            }
            return true;
        };
        bool ok = true;
        for (int i = 0; i < 4 && ok; ++i) {
            threads.emplace_back([&, i] {
                auto& s = waiters[i];
                s.svc_num = kernel::kSvcWaitForAddress;
                s.x[0] = addr;
                s.x[1] = kernel::kArbDecrementAndWaitIfLessThan;
                s.x[2] = 1;
                s.x[3] = UINT64_MAX;
                if (k->HandleSvc(s) && !s.x[0]) returned.fetch_or(1u << i);
            });
            // Decrement is under the bucket lock, before publication.
            ok = await([&] { return word == -1 - i; });
        }
        // Two equal-priority waiters in FIFO order, then detach both remaining nodes.
        ok = ok && signal(1) && await([&] { return returned == 2; }) &&
             signal(1) && await([&] { return returned == 6; }) &&
             signal(0) && await([&] { return returned == 15; });
        if (!ok) k->RequestStop();
        for (auto& thread : threads) thread.join();
        if (!ok || word != -4) return 1;
    }
    std::printf("PASS: TestAddressHandoff\n");
    return 0;
}

int TestMutexHandoff() {
    auto k = std::make_unique<kernel::Microkernel>();
    std::atomic<uint32_t> mem[16384]{};
    if (!k->Init(nullptr, reinterpret_cast<uint8_t*>(mem))) return 1;
    constexpr uint32_t owner = 0x28001, wait_bit = 1u << 30;
    constexpr uint64_t addr = 0x2000;
    auto& word = mem[addr / 4u];
    cpu::CpuState main{}, waiters[3]{};
    k->SetMainThreadPriority(55);
    auto arbitrate = [&](cpu::CpuState& s, uint32_t tag, bool fast) {
        s.svc_num = kernel::kSvcArbitrateLock;
        s.x[0] = owner;
        s.x[1] = addr;
        s.x[2] = tag;
        return (fast ? k->TryHandleFastSvc(s, 0) : k->HandleSvc(s)) && !s.x[0];
    };
    auto release = [&](cpu::CpuState& s) {
        s.svc_num = kernel::kSvcArbitrateUnlock;
        s.x[0] = addr;
        return k->HandleSvc(s) && !s.x[0];
    };
    // A late lock request must never take a free mutex or enqueue on a
    // successor which acquired it after the syscall was issued.
    for (uint32_t v : {0u, 7u, 7u | wait_bit}) {
        word.store(v);
        if (!arbitrate(main, 3u, true) || word != v ||
            !arbitrate(main, 3u, false) || word != v) return 1;
    }
    uint32_t tags[3]{};
    for (int i = 0; i < 3; ++i) {
        main.svc_num = kernel::kSvcCreateThread;
        main.x[1] = 0x1000;
        main.x[2] = 0;
        main.x[3] = 0x8000;
        main.x[4] = 40 - 10 * i;
        main.x[5] = 0;
        if (!k->HandleSvc(main) || main.x[0]) return 1;
        tags[i] = static_cast<uint32_t>(main.x[1]);
        waiters[i].tpidrro_el0 = 0x40210000ull + (tags[i] & 0xffu) * 0x1000ull;
    }
    auto inherited = [&](int32_t prio) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (k->CurrentThreadPriority(main) != prio) {
            if (std::chrono::steady_clock::now() >= end) return false;
            std::this_thread::yield();
        }
        return true;
    };
    std::atomic<bool> failed{false};
    for (int round = 0; round < 20; ++round) {
        word.store(owner | wait_bit);
        std::atomic<int> order{0};
        std::vector<std::thread> threads;
        for (int i = 0; i < 3; ++i) {
            threads.emplace_back([&, i] {
                auto& s = waiters[i];
                const uint32_t expected = tags[i] | (i ? wait_bit : 0u);
                if (!arbitrate(s, tags[i], false) || word.load() != expected ||
                    order.fetch_add(1) != 2 - i || !release(s)) {
                    failed = true;
                    k->RequestStop();
                }
            });
            if (!inherited(40 - 10 * i)) {
                k->RequestStop();
                failed = true;
                break;
            }
        }
        if (!release(main)) failed = true;
        for (auto& thread : threads) thread.join();
        if (failed || word != 0 || order != 3 || k->CurrentThreadPriority(main) != 55) return 1;
    }
    word.store(owner | wait_bit);
    std::thread blocked([&] { arbitrate(waiters[0], tags[0], false); });
    const bool queued = inherited(40);
    k->RequestStop();
    blocked.join();
    if (!queued || word.load() != (owner | wait_bit)) return 1;
    std::printf("PASS: TestMutexHandoff\n");
    return 0;
}

// Reproduces the CoreSched::LockCore lost-wakeup deadlock:
//   - Core 0 is held by a high-priority thread H0.
//   - Core 1 is held by H1.
//   - A lower-priority pinned thread L (core 0, mask 0x1, prio 44) waits on Core 0.
//   - A higher-priority multi-core thread M (core 0, mask 0x3, prio 30) also waits on Core 0,
//     setting Core 0's best_waiter_prio = 30.
//   - H0 unlocks Core 0 AND H1 unlocks Core 1 concurrently.
//   - If L wakes first, sees p (44) > best_waiter_prio (30), and goes back to sleep, then M wakes,
//     sees Core 1 idle, unregisters from Core 0 WITHOUT broadcasting Core 0's condvar, and steals
//     Core 1 — L sleeps forever on an idle Core 0!
int TestAltCoreStealWakeup() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::vector<uint8_t> dummy_mem(64 * 1024, 0);
    if (!kernel->Init(nullptr, dummy_mem.data())) {
        std::fprintf(stderr, "FAIL: Microkernel::Init\n");
        return 1;
    }

    std::atomic<bool> done{false};
    std::atomic<uint32_t> completed_iters{0};
    constexpr uint32_t kIters = 1500;

    // Watchdog thread so a regression fails fast instead of hanging CI.
    std::thread watchdog([&]() {
        for (int ms = 0; ms < 4000; ms += 10) {
            if (done.load(std::memory_order_acquire)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!done.load(std::memory_order_acquire)) {
            std::fprintf(stderr, "FAIL: TestAltCoreStealWakeup DEADLOCKED at iter %u/%u!\n",
                         completed_iters.load(std::memory_order_relaxed), kIters);
            kernel->RequestStop();
            std::_Exit(2);
        }
    });

    for (uint32_t iter = 0; iter < kIters; ++iter) {
        cpu::CpuState st_h0{}, st_h1{}, st_l{}, st_m{};
        st_h0.core_id = 0;
        st_h1.core_id = 1;
        st_l.core_id = 0;
        st_m.core_id = 0;

        int32_t p_h0 = 20, p_h1 = 20;
        uint32_t c_h0 = kernel->LockCore(0, 0x1u, 20, st_h0, &p_h0);
        uint32_t c_h1 = kernel->LockCore(1, 0x2u, 20, st_h1, &p_h1);

        std::atomic<int> l_started{0}, m_started{0};
        std::atomic<int> l_done{0}, m_done{0};

        std::thread thr_l([&]() {
            l_started.store(1, std::memory_order_release);
            int32_t p = 44;
            uint32_t c = kernel->LockCore(0, 0x1u, 44, st_l, &p);
            kernel->UnlockCore(c, p);
            l_done.store(1, std::memory_order_release);
        });
        std::thread thr_m([&]() {
            m_started.store(1, std::memory_order_release);
            int32_t p = 30;
            uint32_t c = kernel->LockCore(0, 0x3u, 30, st_m, &p);
            kernel->UnlockCore(c, p);
            m_done.store(1, std::memory_order_release);
        });

        while (!l_started.load(std::memory_order_acquire) || !m_started.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        // Wait until both L and M are registered as waiters on core 0.
        for (int spin = 0; spin < 200; ++spin) {
            if (kernel->HasCoreWaiters(0)) break;
            std::this_thread::yield();
        }
        // Tiny skew so both L and M settle in pthread_cond_wait on Core 0.
        if ((iter & 3u) == 0u) {
            std::this_thread::sleep_for(std::chrono::microseconds(20));
        }

        // Release Core 0 and Core 1 in alternating order to maximize race coverage.
        if ((iter & 1u) == 0u) {
            kernel->UnlockCore(c_h0, p_h0);
            kernel->UnlockCore(c_h1, p_h1);
        } else {
            kernel->UnlockCore(c_h1, p_h1);
            kernel->UnlockCore(c_h0, p_h0);
        }

        thr_l.join();
        thr_m.join();
        if (!l_done.load() || !m_done.load()) {
            std::fprintf(stderr, "FAIL: threads did not complete on iter %u\n", iter);
            done.store(true, std::memory_order_release);
            watchdog.join();
            return 1;
        }
        completed_iters.store(iter + 1, std::memory_order_release);
    }

    done.store(true, std::memory_order_release);
    watchdog.join();
    std::printf("PASS: TestAltCoreStealWakeup (%u iterations)\n", kIters);
    return 0;
}

// Reproduces the YieldPreempted + alt-core-steal race:
//   - Pinned thread L (prio 44) holds Core 0, then gets preempted onto Core 0's stack by M (prio 30, mask 0x3).
//   - Before M runs, Core 1 becomes idle and M steals Core 1 instead of running on Core 0.
//   - L MUST immediately resume from YieldPreempted instead of sleeping forever on an idle Core 0.
int TestYieldPreemptedAltCoreSteal() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::vector<uint8_t> dummy_mem(64 * 1024, 0);
    if (!kernel->Init(nullptr, dummy_mem.data())) {
        std::fprintf(stderr, "FAIL: Microkernel::Init\n");
        return 1;
    }

    std::atomic<bool> done{false};
    std::atomic<uint32_t> completed_iters{0};
    constexpr uint32_t kIters = 800;

    std::thread watchdog([&]() {
        for (int ms = 0; ms < 4000; ms += 10) {
            if (done.load(std::memory_order_acquire)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!done.load(std::memory_order_acquire)) {
            std::fprintf(stderr, "FAIL: TestYieldPreemptedAltCoreSteal DEADLOCKED at iter %u/%u!\n",
                         completed_iters.load(std::memory_order_relaxed), kIters);
            kernel->RequestStop();
            std::_Exit(3);
        }
    });

    for (uint32_t iter = 0; iter < kIters; ++iter) {
        cpu::CpuState st_h1{}, st_l{}, st_m{};
        st_h1.core_id = 1;
        st_l.core_id = 0;
        st_m.core_id = 0;

        int32_t p_h1 = 20, p_l = 44;
        uint32_t c_h1 = kernel->LockCore(1, 0x2u, 20, st_h1, &p_h1);
        uint32_t c_l = kernel->LockCore(0, 0x1u, 44, st_l, &p_l);

        std::atomic<int> m_ready{0};
        std::thread thr_m([&]() {
            m_ready.store(1, std::memory_order_release);
            int32_t p = 30;
            uint32_t c = kernel->LockCore(0, 0x3u, 30, st_m, &p);
            kernel->UnlockCore(c, p);
        });

        while (!m_ready.load(std::memory_order_acquire)) std::this_thread::yield();
        for (int spin = 0; spin < 5000 && !kernel->CorePreemptRequested(0); ++spin) {
            std::this_thread::yield();
        }
        std::thread thr_rel1([&]() {
            kernel->UnlockCore(c_h1, p_h1);
        });
        kernel->YieldPreempted(c_l, p_l, st_l);
        kernel->UnlockCore(c_l, p_l);
        thr_rel1.join();
        thr_m.join();
        completed_iters.store(iter + 1, std::memory_order_release);
    }

    done.store(true, std::memory_order_release);
    watchdog.join();
    std::printf("PASS: TestYieldPreemptedAltCoreSteal (%u iterations)\n", kIters);
    return 0;
}

// Reproduces equal-priority pinned-waiter starvation behind a migratable multi-core worker:
//   - Multi-core thread M (mask 0x3f, prio 44) holds Core 0 while Cores 1..5 are idle.
//   - Pinned thread L (mask 0x1, prio 44) waits on Core 0.
//   - CorePreemptRequested(0) MUST assert immediately so M migrates to an idle core and L runs.
int TestEqualPrioIdleCoreMigration() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::vector<uint8_t> dummy_mem(64 * 1024, 0);
    if (!kernel->Init(nullptr, dummy_mem.data())) {
        std::fprintf(stderr, "FAIL: Microkernel::Init\n");
        return 1;
    }

    cpu::CpuState st_m{}, st_l{};
    st_m.core_id = 0;
    st_l.core_id = 0;
    int32_t p_m = 44;
    uint32_t c_m = kernel->LockCore(0, 0x3Fu, 44, st_m, &p_m);
    if (c_m != 0u) {
        std::fprintf(stderr, "FAIL: expected initial core 0, got %u\n", c_m);
        return 1;
    }

    std::atomic<bool> l_acquired{false};
    std::thread thr_l([&]() {
        int32_t p_l = 44;
        uint32_t c_l = kernel->LockCore(0, 0x1u, 44, st_l, &p_l);
        l_acquired.store(true, std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        kernel->UnlockCore(c_l, p_l);
    });

    bool preempt_seen = false;
    for (int i = 0; i < 2000; ++i) {
        if (kernel->CorePreemptRequested(0)) {
            preempt_seen = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    if (!preempt_seen) {
        std::fprintf(stderr, "FAIL: CorePreemptRequested(0) did not assert for equal-prio waiter behind migratable worker!\n");
        kernel->UnlockCore(c_m, p_m);
        thr_l.join();
        return 1;
    }
    kernel->UnlockCore(c_m, p_m);
    c_m = kernel->LockCore((c_m + 1u) % 6u, 0x3Fu, 44, st_m, &p_m);
    if (c_m == 0u) {
        std::fprintf(stderr, "FAIL: migrated worker re-claimed core 0 despite idle alt cores!\n");
        kernel->UnlockCore(c_m, p_m);
        thr_l.join();
        return 1;
    }
    thr_l.join();
    kernel->UnlockCore(c_m, p_m);
    if (!l_acquired.load(std::memory_order_acquire)) {
        std::fprintf(stderr, "FAIL: pinned waiter L never ran!\n");
        return 1;
    }
    std::printf("PASS: TestEqualPrioIdleCoreMigration\n");
    return 0;
}

// Reproduces equal-priority pinned svcSleepThread(0) yield handoff without self-reacquire starvation.
int TestEqualPrioYieldHandoff() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::vector<uint8_t> dummy_mem(64 * 1024, 0);
    if (!kernel->Init(nullptr, dummy_mem.data())) {
        std::fprintf(stderr, "FAIL: Microkernel::Init\n");
        return 1;
    }

    std::atomic<bool> done{false};
    std::thread watchdog([&]() {
        for (int ms = 0; ms < 4000; ms += 10) {
            if (done.load(std::memory_order_acquire)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!done.load(std::memory_order_acquire)) {
            std::fprintf(stderr, "FAIL: TestEqualPrioYieldHandoff STARVED!\n");
            kernel->RequestStop();
            std::_Exit(4);
        }
    });

    for (int iter = 0; iter < 300; ++iter) {
        cpu::CpuState st_a{}, st_b{};
        st_a.core_id = 0;
        st_b.core_id = 0;
        int32_t p_a = 44;
        uint32_t c_a = kernel->LockCore(0, 0x1u, 44, st_a, &p_a);
        std::atomic<bool> b_ran{false};
        std::thread thr_b([&]() {
            int32_t p_b = 44;
            uint32_t c_b = kernel->LockCore(0, 0x1u, 44, st_b, &p_b);
            b_ran.store(true, std::memory_order_release);
            kernel->UnlockCore(c_b, p_b);
        });
        while (!b_ran.load(std::memory_order_acquire)) {
            st_a.svc_num = kernel::kSvcSleepThread;
            st_a.x[0] = 0;
            kernel->TryHandleYieldSvc(st_a, c_a, p_a);
        }
        kernel->UnlockCore(c_a, p_a);
        thr_b.join();
    }
    done.store(true, std::memory_order_release);
    watchdog.join();
    std::printf("PASS: TestEqualPrioYieldHandoff (300 iterations)\n");
    return 0;
}

// Verifies kSvcSleepThread honors short sub-millisecond and millisecond deadlines accurately.
int TestSleepThreadDeadline() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::vector<uint8_t> dummy_mem(64 * 1024, 0);
    if (!kernel->Init(nullptr, dummy_mem.data())) {
        std::fprintf(stderr, "FAIL: Microkernel::Init\n");
        return 1;
    }
    cpu::CpuState st{};
    st.core_id = 0;
    for (int64_t req_ns : {100'000ll, 200'000ll, 1'000'000ll}) {
        const auto t0 = std::chrono::steady_clock::now();
        st.svc_num = kernel::kSvcSleepThread;
        st.x[0] = static_cast<uint64_t>(req_ns);
        if (!kernel->HandleSvc(st) || st.x[0] != 0u) {
            std::fprintf(stderr, "FAIL: HandleSvc(SleepThread %lld) failed\n", static_cast<long long>(req_ns));
            return 1;
        }
        const auto dt_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - t0)
                               .count();
        if (dt_ns < req_ns) {
            std::fprintf(stderr, "FAIL: SleepThread(%lld ns) returned early after %lld ns\n",
                         static_cast<long long>(req_ns), static_cast<long long>(dt_ns));
            return 1;
        }
    }
    // Overlapping timers can expire, be superseded or be removed in either
    // order. No hint is allowed to admit a sleeping guest or release the owner.
    kernel->SetMainThreadPriority(32);
    cpu::CpuState busy{};
    const auto core = kernel->LockCore(0, 1, 54, busy);
    std::atomic<unsigned> early{0};
    auto sleep = [&](uint64_t ns) {
        cpu::CpuState s{};
        for (int i = 0; i < 64; ++i) {
            s.core_id = 0;
            s.svc_num = kernel::kSvcSleepThread;
            s.x[0] = ns;
            const auto start = platform::NowNs();
            if (!kernel->HandleSvc(s) || s.x[0] || platform::NowNs() - start < ns ||
                kernel->CanSpinOnCore(0))
                ++early;
        }
    };
    std::thread ticker([&] { kernel->WaitUntilSchedulerTick(platform::NowNs() + 20'000'000ull); });
    std::thread short_wait(sleep, 12'000ull);
    std::thread long_wait(sleep, 180'000ull);
    short_wait.join();
    long_wait.join();
    ticker.join();
    kernel->UnlockCore(core, 54);
    if (early.load()) return 1;
    std::printf("PASS: TestSleepThreadDeadline\n");
    return 0;
}

// Verifies YieldSlice(..., force_starve=true) actually arms starve_rescue_budget and lets a
// lower-priority waiter run instead of self-reacquiring the core immediately.
int TestForceStarveYieldRescuesLowerPrio(bool hold_rescue) {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::vector<uint8_t> dummy_mem(64 * 1024, 0);
    if (!kernel->Init(nullptr, dummy_mem.data())) {
        std::fprintf(stderr, "FAIL: Microkernel::Init\n");
        return 1;
    }
    std::atomic<bool> done{false};
    std::thread watchdog([&]() {
        for (int ms = 0; ms < 4000; ms += 10) {
            if (done.load(std::memory_order_acquire)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!done.load(std::memory_order_acquire)) {
            std::fprintf(stderr, "FAIL: TestForceStarveYieldRescuesLowerPrio STARVED!\n");
            kernel->RequestStop();
            std::_Exit(5);
        }
    });

    // Register two real guest thread slots pinned to core 5 (prio 44 and prio 47) so
    // CurrentThreadIdealAndMask / CurrentThreadPriority reflect both threads accurately
    // and st_hi cannot migrate away to an idle core instead of rescuing st_lo.
    constexpr uint64_t kTestThreadTlsBaseVa = 0x40210000ull;
    cpu::CpuState st_hi{}, st_lo{};
    st_hi.core_id = 5;
    st_hi.svc_num = kernel::kSvcCreateThread;
    st_hi.x[1] = 0x1000;
    st_hi.x[2] = 0;
    st_hi.x[3] = 0x8000;
    st_hi.x[4] = 44;
    st_hi.x[5] = 5;
    if (!kernel->HandleSvc(st_hi) || st_hi.x[0] != 0u) {
        std::fprintf(stderr, "FAIL: CreateThread for higher-priority worker failed\n");
        done.store(true, std::memory_order_release);
        watchdog.join();
        return 1;
    }
    const uint32_t hi_slot = static_cast<uint32_t>(st_hi.x[1] & 0xFFu);
    st_hi.tpidrro_el0 = kTestThreadTlsBaseVa + static_cast<uint64_t>(hi_slot) * 0x1000ull;

    st_hi.svc_num = kernel::kSvcCreateThread;
    st_hi.x[1] = 0x1000;
    st_hi.x[2] = 0;
    st_hi.x[3] = 0x8000;
    st_hi.x[4] = 47;
    st_hi.x[5] = 5;
    if (!kernel->HandleSvc(st_hi) || st_hi.x[0] != 0u) {
        std::fprintf(stderr, "FAIL: CreateThread for lower-priority worker failed\n");
        done.store(true, std::memory_order_release);
        watchdog.join();
        return 1;
    }
    const uint32_t lo_slot = static_cast<uint32_t>(st_hi.x[1] & 0xFFu);
    st_lo.core_id = 5;
    st_lo.tpidrro_el0 = kTestThreadTlsBaseVa + static_cast<uint64_t>(lo_slot) * 0x1000ull;

    int32_t p_hi = 44;
    uint32_t c_hi = kernel->LockCore(5, 1ull << 5, 44, st_hi, &p_hi);

    std::atomic<bool> lo_ran{false};
    std::atomic<bool> deadline_preempt{false};
    std::thread ticker([&]() {
        // Supply no VBlank pulses. Only an expiring rescue can cause preemption.
        while (!done.load(std::memory_order_acquire))
            kernel->WaitUntilSchedulerTick(platform::NowNs() + 5'000'000ull);
    });
    std::thread thr_lo([&]() {
        int32_t p_lo = 47;
        uint32_t c_lo = kernel->LockCore(5, 1ull << 5, 47, st_lo, &p_lo);
        lo_ran.store(true, std::memory_order_release);
        if (hold_rescue) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            while (!kernel->CorePreemptRequested(c_lo) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            deadline_preempt.store(kernel->CorePreemptRequested(c_lo), std::memory_order_release);
        }
        kernel->UnlockCore(c_lo, p_lo);
    });

    // Wait until lower-priority waiter is registered on core 5, then issue force_starve yield.
    while (!kernel->HasCoreWaiters(5)) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    st_hi.svc_num = kernel::kSvcSleepThread;
    st_hi.x[0] = static_cast<uint64_t>(-2ll); // YieldWithCoreMigration / force_starve
    bool yielded = false;
    kernel->TryHandleYieldSvc(st_hi, c_hi, p_hi, false, &yielded);
    const bool rescued_before_unlock = lo_ran.load(std::memory_order_acquire);
    if (!hold_rescue) std::this_thread::sleep_for(std::chrono::milliseconds(3));
    const bool stale_preempt = kernel->CorePreemptRequested(c_hi);
    done.store(true, std::memory_order_release);
    kernel->UnlockCore(c_hi, p_hi);
    thr_lo.join();
    ticker.join();
    watchdog.join();
    if (stale_preempt || deadline_preempt.load(std::memory_order_acquire) != hold_rescue) {
        std::fprintf(stderr, "FAIL: rescue timer hold=%d stale=%d\n", hold_rescue, stale_preempt);
        return 1;
    }
    if (!yielded || !rescued_before_unlock) {
        std::fprintf(stderr, "FAIL: TestForceStarveYieldRescuesLowerPrio yielded=%d rescued_before_unlock=%d\n",
                     yielded ? 1 : 0, rescued_before_unlock ? 1 : 0);
        return 1;
    }
    std::printf("PASS: TestForceStarveYieldRescuesLowerPrio\n");
    return 0;
}

// Verifies kSvcSetThreadCoreMask wakes a thread parked in LockCore and migrates it to an idle core.
int TestSetThreadCoreMaskMigratesWaiter() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::vector<uint8_t> dummy_mem(64 * 1024, 0);
    if (!kernel->Init(nullptr, dummy_mem.data())) {
        std::fprintf(stderr, "FAIL: Microkernel::Init\n");
        return 1;
    }
    std::atomic<bool> done{false};
    std::thread watchdog([&]() {
        for (int ms = 0; ms < 4000; ms += 10) {
            if (done.load(std::memory_order_acquire)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!done.load(std::memory_order_acquire)) {
            std::fprintf(stderr, "FAIL: TestSetThreadCoreMaskMigratesWaiter DEADLOCKED!\n");
            kernel->RequestStop();
            std::_Exit(6);
        }
    });

    cpu::CpuState st_h{}, st_w{};
    st_h.core_id = 0;
    st_h.svc_num = kernel::kSvcCreateThread;
    st_h.x[1] = 0x1000;
    st_h.x[2] = 0;
    st_h.x[3] = 0x8000;
    st_h.x[4] = 44;
    st_h.x[5] = 0;
    if (!kernel->HandleSvc(st_h) || st_h.x[0] != 0u) {
        done.store(true, std::memory_order_release);
        watchdog.join();
        return 1;
    }
    constexpr uint64_t kTestThreadTlsBaseVa = 0x40210000ull;
    const uint32_t wh = static_cast<uint32_t>(st_h.x[1]);
    st_w.core_id = 0;
    st_w.tpidrro_el0 = kTestThreadTlsBaseVa + static_cast<uint64_t>(wh & 0xFFu) * 0x1000ull;

    int32_t p_h = 20;
    uint32_t c_h = kernel->LockCore(0, 0x1u, 20, st_h, &p_h);

    std::atomic<uint32_t> ran_core{99u};
    std::thread thr_w([&]() {
        int32_t p_w = 44;
        uint32_t c_w = kernel->LockCore(0, 0x1u, 44, st_w, &p_w);
        ran_core.store(c_w, std::memory_order_release);
        kernel->UnlockCore(c_w, p_w);
    });

    while (!kernel->HasCoreWaiters(0)) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    // Move parked waiter from busy Core 0 to idle Core 3 while Core 0 stays locked!
    st_h.svc_num = kernel::kSvcSetThreadCoreMask;
    st_h.x[0] = wh;
    st_h.x[1] = 3;
    st_h.x[2] = 1ull << 3;
    kernel->HandleSvc(st_h);

    thr_w.join();
    kernel->UnlockCore(c_h, p_h);
    done.store(true, std::memory_order_release);
    watchdog.join();
    if (ran_core.load(std::memory_order_acquire) != 3u) {
        std::fprintf(stderr, "FAIL: TestSetThreadCoreMaskMigratesWaiter ran_core=%u (want 3)\n",
                     ran_core.load());
        return 1;
    }
    std::printf("PASS: TestSetThreadCoreMaskMigratesWaiter\n");
    return 0;
}

// Verifies periodic higher-priority LIFO preemptions (e.g. prio 43 audio interrupts every ~4 ms)
// cannot reset round-robin quantum accounting and starve equal-priority prio-44 peers on the same core.
int TestEqualPrioPreemptedNoStarvation() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::atomic<bool> done{false};
    std::thread watchdog([&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!done.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fprintf(stderr, "FAIL: TestEqualPrioPreemptedNoStarvation timed out (equal-prio starvation!)\n");
                std::_Exit(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    cpu::CpuState st_a{}, st_b{}, st_hi{};
    int32_t pa = 44;
    uint32_t ca = kernel->LockCore(5, 1ull << 5, 44, st_a, &pa);
    std::atomic<bool> b_ran{false};
    std::atomic<bool> stop_threads{false};

    std::thread thr_b([&]() {
        int32_t pb = 44;
        uint32_t cb = kernel->LockCore(5, 1ull << 5, 44, st_b, &pb);
        b_ran.store(true, std::memory_order_release);
        kernel->UnlockCore(cb, pb);
    });
    while (!kernel->HasCoreWaiters(5)) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }

    // Higher-priority thread repeatedly preempts Core 5 every 2 ms (bumping claim_gen every tick).
    std::thread thr_hi([&]() {
        while (!stop_threads.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            int32_t ph = 43;
            uint32_t ch = kernel->LockCore(5, 1ull << 5, 43, st_hi, &ph);
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            kernel->UnlockCore(ch, ph);
        }
    });

    // Pulse time-slice quantum every 8 ms while thread A honors preempt_ptr via YieldSlice (just like JIT).
    std::thread thr_pulse([&]() {
        while (!stop_threads.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            kernel->PulseTimeSliceQuantum();
        }
    });

    while (!b_ran.load(std::memory_order_acquire)) {
        if (st_a.preempt_ptr && *st_a.preempt_ptr != 0u) {
            kernel->YieldSlice(ca, pa, st_a, false);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    stop_threads.store(true, std::memory_order_release);
    kernel->UnlockCore(ca, pa);
    thr_b.join();
    thr_hi.join();
    thr_pulse.join();
    done.store(true, std::memory_order_release);
    watchdog.join();
    std::printf("PASS: TestEqualPrioPreemptedNoStarvation\n");
    return 0;
}

// Verifies that when starve_rescue rescues a lower-priority thread (e.g. p=51) while a higher-priority
// thread (e.g. p=31) is waiting on the same core, the rescued thread is NOT immediately preempted
// on claim before executing work (starve_grace_until_ns protects its rescue slice).
int TestStarveRescueGrantsGraceSlice() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::atomic<bool> done{false};
    std::thread watchdog([&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!done.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fprintf(stderr, "FAIL: TestStarveRescueGrantsGraceSlice timed out (zero-progress rescue!)\n");
                std::_Exit(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    cpu::CpuState st_hi{}, st_lo{};
    int32_t phi = 31;
    uint32_t chi = kernel->LockCore(1, 1ull << 1, 31, st_hi, &phi);
    std::atomic<uint32_t> lo_work{0};
    std::atomic<bool> stop_threads{false};

    std::thread thr_lo([&]() {
        int32_t plo = 51;
        uint32_t clo = kernel->LockCore(1, 1ull << 1, 51, st_lo, &plo);
        while (lo_work.load(std::memory_order_relaxed) < 20u) {
            // Mimic real JIT back-edge: check preempt_ptr BEFORE doing any work.
            if (st_lo.preempt_ptr && *st_lo.preempt_ptr != 0u) {
                kernel->YieldPreempted(clo, plo, st_lo);
                continue;
            }
            lo_work.fetch_add(1u, std::memory_order_release);
        }
        kernel->UnlockCore(clo, plo);
    });
    while (!kernel->HasCoreWaiters(1)) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }

    std::thread thr_pulse([&]() {
        while (!stop_threads.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            kernel->PulseTimeSliceQuantum();
        }
    });

    while (lo_work.load(std::memory_order_acquire) < 20u) {
        if (st_hi.preempt_ptr && *st_hi.preempt_ptr != 0u) {
            kernel->YieldSlice(chi, phi, st_hi, false);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    stop_threads.store(true, std::memory_order_release);
    kernel->UnlockCore(chi, phi);
    thr_lo.join();
    thr_pulse.join();
    done.store(true, std::memory_order_release);
    watchdog.join();
    std::printf("PASS: TestStarveRescueGrantsGraceSlice\n");
    return 0;
}

// Verifies per-priority starvation tracking: when prio 31 spins continuously AND prio 44 wakes
// periodically on the same core, prio 51 is STILL rescued (prio 44 cannot indefinitely reset
// prio 51's starvation clock).
int TestMultiTierStarveRescue() {
    auto kernel = std::make_unique<kernel::Microkernel>();
    std::atomic<bool> done{false};
    std::thread watchdog([&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!done.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fprintf(stderr, "FAIL: TestMultiTierStarveRescue timed out (prio 51 starved behind prio 31+44!)\n");
                std::_Exit(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    cpu::CpuState st_hi{}, st_mid{}, st_lo{};
    int32_t phi = 31;
    uint32_t chi = kernel->LockCore(1, 1ull << 1, 31, st_hi, &phi);
    std::atomic<uint32_t> lo_work{0};
    std::atomic<bool> stop_threads{false};

    std::thread thr_mid([&]() {
        while (!stop_threads.load(std::memory_order_acquire)) {
            int32_t pm = 44;
            uint32_t cm = kernel->LockCore(1, 1ull << 1, 44, st_mid, &pm);
            kernel->UnlockCore(cm, pm);
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });

    std::thread thr_lo([&]() {
        int32_t plo = 51;
        uint32_t clo = kernel->LockCore(1, 1ull << 1, 51, st_lo, &plo);
        while (lo_work.load(std::memory_order_relaxed) < 10u) {
            if (st_lo.preempt_ptr && *st_lo.preempt_ptr != 0u) {
                kernel->YieldPreempted(clo, plo, st_lo);
                continue;
            }
            lo_work.fetch_add(1u, std::memory_order_release);
        }
        kernel->UnlockCore(clo, plo);
    });

    while (!kernel->HasCoreWaiters(1)) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }

    std::thread thr_pulse([&]() {
        while (!stop_threads.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            kernel->PulseTimeSliceQuantum();
        }
    });

    while (lo_work.load(std::memory_order_acquire) < 10u) {
        if (st_hi.preempt_ptr && *st_hi.preempt_ptr != 0u) {
            kernel->YieldSlice(chi, phi, st_hi, false);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    stop_threads.store(true, std::memory_order_release);
    kernel->UnlockCore(chi, phi);
    thr_lo.join();
    thr_mid.join();
    thr_pulse.join();
    done.store(true, std::memory_order_release);
    watchdog.join();
    std::printf("PASS: TestMultiTierStarveRescue\n");
    return 0;
}

} // namespace

int RunCoreSchedSelfTest() {
    if (TestMainBatchWake() != 0) return 1;
    if (TestAddressHandoff() != 0) return 1;
    if (TestMutexHandoff() != 0) return 1;
    if (TestAltCoreStealWakeup() != 0) return 1;
    if (TestYieldPreemptedAltCoreSteal() != 0) return 1;
    if (TestEqualPrioIdleCoreMigration() != 0) return 1;
    if (TestEqualPrioYieldHandoff() != 0) return 1;
    if (TestSleepThreadDeadline() != 0) return 1;
    if (TestForceStarveYieldRescuesLowerPrio(false) != 0) return 1;
    if (TestForceStarveYieldRescuesLowerPrio(true) != 0) return 1;
    if (TestSetThreadCoreMaskMigratesWaiter() != 0) return 1;
    if (TestEqualPrioPreemptedNoStarvation() != 0) return 1;
    if (TestStarveRescueGrantsGraceSlice() != 0) return 1;
    if (TestMultiTierStarveRescue() != 0) return 1;
    return 0;
}
