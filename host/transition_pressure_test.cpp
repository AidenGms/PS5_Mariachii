#include "gpu/attachment_plan.h"
#include "gpu/debug_server.h"
#include "gpu/pipeline_index.h"
#include "platform/shader_reserve.h"

#include <ps5platform/kernel.h>
#include <ps5platform/memory.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <thread>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "check failed at %d: %s\n", __LINE__, #x); return false; } } while (0)

namespace {
constexpr int64_t MiB = 1LL << 20;

bool ShaderAllocation() {
    using Reserve = mariachii::platform::ShaderReserve;
    Reserve pool;
    constexpr int64_t capacity = 512 * MiB;
    mariachii_host_set_dm_pool_bytes(capacity);
    auto allocate = [](size_t bytes, int64_t& base) {
        return sceKernelAllocateDirectMemory(0, capacity, bytes, Reserve::kAlignment, 0, &base) == 0;
    };
    std::atomic<bool> good{true};
    auto release = [&](int64_t base, size_t bytes) {
        if (sceKernelReleaseDirectMemory(base, bytes) != 0) good = false;
    };
    // Leave over 180 MiB free without a single usable 2 MiB run.
    CHECK(pool.Init([&](int64_t& base) { return allocate(Reserve::kArena, base); }) == Reserve::kCount);
    int64_t block = -1;
    constexpr size_t used = Reserve::kCount * Reserve::kArena;
    CHECK(allocate(capacity - used, block) && block == used);
    for (int64_t at = block; at < capacity; at += 2 * MiB) release(at, MiB);
    ps5_memory_stats stats{};
    CHECK(ps5_memory_query(&stats) && stats.free_bytes == (capacity - used) / 2 && stats.largest_bytes == MiB);
    int64_t base = -1;
    CHECK(!allocate(Reserve::kArena, base));
    constexpr uintptr_t main = 1;
    for (int j = 0; j < 20000; ++j) {
        const auto slot = pool.Claim(main);
        CHECK(slot != Reserve::kNone);
        CHECK(!pool.Transfer(2, 0, capacity, Reserve::kArena, Reserve::kAlignment, &base));
        CHECK(!pool.Transfer(main, used, capacity, Reserve::kArena, Reserve::kAlignment, &base));
        CHECK(!pool.Transfer(main, 0, capacity, MiB, MiB, &base));
        pool.Return(slot, release);
    }
    CHECK(!pool.Transfer(main, 0, capacity, Reserve::kArena, Reserve::kAlignment, &base));
    std::array<int64_t, Reserve::kCount> loans{};
    std::array<std::thread, Reserve::kCount> workers;
    std::atomic<unsigned> arrived{0};
    for (unsigned i = 0; i < workers.size(); ++i) {
        workers[i] = std::thread([&, i] {
            const auto slot = pool.Claim(i + 1);
            arrived.fetch_add(1);
            while (arrived.load() < Reserve::kCount) std::this_thread::yield();
            const size_t size = i ? Reserve::kArena : Reserve::kAlignment;
            if (slot == Reserve::kNone ||
                !pool.Transfer(i + 1, 0, capacity, size, Reserve::kAlignment, &loans[i]) ||
                pool.Transfer(i + 1, 0, capacity, Reserve::kArena, Reserve::kAlignment, &loans[i]))
                good = false;
            pool.Return(slot, release);
        });
    }
    for (auto& worker : workers) worker.join();
    CHECK(good && pool.Claim(1) == Reserve::kNone);
    pool.Shutdown(release);
    for (unsigned i = 0; i < loans.size(); ++i) {
        CHECK(loans[i] >= 0 && loans[i] % Reserve::kArena == 0);
        for (unsigned j = 0; j < i; ++j) CHECK(loans[i] != loans[j]);
        release(loans[i], i ? Reserve::kArena : Reserve::kAlignment);
    }
    for (int64_t at = block + MiB; at < capacity; at += 2 * MiB) release(at, MiB);
    CHECK(good && ps5_memory_query(&stats) && stats.free_bytes == capacity && stats.largest_bytes == capacity);
    return true;
}

bool PipelineRecovery() {
    mariachii::gpu::PipelineIndex index;
    index.Reset();
    const mariachii::gpu::PipelineIndex::Key key{3, 11, 8};
    auto first = index.Begin(key, 0);
    CHECK(first.compile && !index.Begin(key, 0).compile);
    index.Retry(first.index, 0);
    CHECK(index.Begin(key, 0).compile);
    for (unsigned j = 0; j < 20000; ++j) {
        index.Retry(first.index, j + 1);
        CHECK(!index.Begin(key, j).compile);
        auto next = index.Begin(key, j + 1);
        CHECK(next.compile && next.index == first.index);
    }
    // Grow the table with an outstanding compilation and many distinct states.
    for (uint32_t j = 0; j < 18000; ++j) {
        auto item = index.Begin({3, 11, 50u + j}, 20000);
        CHECK(item.compile && item.index == j + 1);
        index.Publish(item.index, 500u + j);
    }
    index.Publish(first.index, 23);
    CHECK(index.Begin(key, 20001).pipeline == 23);
    for (uint32_t j = 0; j < 18000; ++j)
        CHECK(index.Begin({3, 11, 50u + j}, 20001).pipeline == 500u + j);
    index.Reset();
    CHECK(index.Begin(key, 0).compile);
    return true;
}

bool CaptureSelection() {
    using namespace mariachii::gpu;
    DebugControlState control;
    std::vector<PassBatch> passes(2);
    auto& pass = passes.back();
    pass.rt_vas[0] = 0x200000;
    pass.width = 160;
    pass.height = 48;
    control.req_mframe.store(2);
    control.capture_at = 7;
    control.capture_height = 48;
    CHECK(!control.SelectMframe(8, passes));
    pass.draw_count = 4;
    CHECK(!control.SelectMframe(6, passes));
    control.capture_width = 128;
    CHECK(!control.SelectMframe(7, passes));
    control.capture_width = 0;
    CHECK(control.SelectMframe(8, passes) == 2);
    CHECK(!control.SelectMframe(9, passes));
    control.DeliverMframe(1, false, {});
    CHECK(!control.mframe_done);
    control.DeliverMframe(2, true, {});
    CHECK(control.mframe_done && control.mframe_ok && !control.SelectMframe(10, passes));
    return true;
}

bool CubeTargets() {
    using namespace mariachii::gpu;
    constexpr uint32_t offsets[] = {0, 0x10000, 0x14000, 0x15000, 0x15400};
    CHECK(CubeMip(128, 64, 0x10000, 0x16000, 0x16000, offsets, 5) == 1);
    CHECK(CubeMip(128, 64, 0x10000, 0x16000, 0x4000, offsets, 5) < 0);
    CHECK(CubeMip(128, 64, 0x14000, 0x16000, 0x16000, offsets, 5) < 0);
    CHECK(CubeMip(128, 64, 0, 0x10000, 0x4000, offsets, 5) < 0);
    CHECK(CubeMip(64, 64, 0, 0x4000, 0x4000, offsets, 1) == 0);
    CHECK(CubeMip(128, CubeSide(16, 8, 4), 0x15400, 0x16000, 0x16000, offsets, 5) == 4);
    CHECK(CubeSide(128, 16, 4) == 0);
    return true;
}

bool Attachments() {
    using namespace mariachii::gpu;
    DepthPlan<4096> plan;
    for (uint32_t i = 1; i <= 3; ++i) plan.Request(19, i);
    plan.Request(8, 1);
    plan.Request(6, 1);
    plan.Request(8, 2);
    plan.Request(10, 1);
    plan.Request(8, 1);
    uint32_t expected[] = {8, 19, 6, 10};
    uint32_t count = 0;
    bool correct = true;
    plan.Apply([](uint32_t s) { return s == 19 ? 1600u * 1600 : 2400u * 2400; },
        [&](uint32_t s, uint32_t layers) {
            if (count >= 4 || s != expected[count] || layers != (s == 8 ? 2u : s == 19 ? 3u : 1u)) correct = false;
            ++count;
        });
    CHECK(correct && count == 4);

    constexpr uint64_t align = 65536;
    FreeListAllocator arenas[3];
    AttachmentReserve reserve;
    for (unsigned i = 0; i < 3; ++i) {
        arenas[i].Init(128 * MiB);
        CHECK(arenas[i].ReserveAt(0, 43 * MiB));
        reserve.pools[i] = &arenas[i];
    }
    uint64_t offset = 0;
    CHECK(reserve.TryAllocate(30 * MiB, align, 3, offset) < 0);
    struct Allocation { uint64_t size, offset; int pool; };
    Allocation requests[] = {{938 * align, 0, -1}, {666 * align, 0, -1},
                             {469 * align, 0, -1}, {469 * align, 0, -1}};
    for (auto& r : requests) {
        r.pool = reserve.TryAllocate(r.size, align, 1, r.offset);
        if (r.pool < 0) r.pool = reserve.TryAllocate(r.size, align, 0, r.offset);
        CHECK(r.pool >= 0 && r.offset >= 43 * MiB && r.offset % align == 0);
        CHECK(!arenas[r.pool].IsRangeCompletelyFree(r.offset, r.size));
    }
    for (auto& r : requests) arenas[r.pool].Free(r.offset, r.size);
    for (auto& arena : arenas) {
        CHECK(arena.FreeBytes() == 85 * MiB && arena.AllocTop(81 * MiB, align, &offset));
        CHECK(offset == 47 * MiB);
    }
    return true;
}
} // namespace

int main() {
    return ShaderAllocation() && PipelineRecovery() && CaptureSelection() && CubeTargets() && Attachments() ? 0 : 1;
}
