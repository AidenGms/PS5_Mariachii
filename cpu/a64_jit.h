#pragma once

#include "cpu/cpu_state.h"
#include "cpu/jit_memory.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <pthread.h>
#include <unordered_map>
#include <vector>

namespace mariachii::cpu {

struct JitStats {
    uint64_t compiles = 0;
    uint64_t cache_hits = 0;
    uint64_t blocks_published = 0;
    uint64_t code_bytes = 0;
};

// Shared-cache A64 -> x86_64 JIT compiler for PS5 Zen 2.
// All 4 guest cores share a single RX code cache and lock-free lookup table.
class A64Jit {
public:
    A64Jit() = default;
    ~A64Jit();

    A64Jit(const A64Jit&) = delete;
    A64Jit& operator=(const A64Jit&) = delete;

    static constexpr uint64_t kSwitch1CounterHz = 19'200'000ull;
    static constexpr uint64_t kSwitch2CounterHz = 31'250'000ull;

    bool Init(uint8_t* fastmem_base, size_t cache_bytes = JitMemory::kDefaultCacheSize);
    void Shutdown();
    void SetDmReclaimHook(JitMemory::DmReclaimHook hook, void* user) { jit_mem_.SetDmReclaimHook(hook, user); }

    // Sets the guest CNTPCT/CNTFRQ frequency (31.25 MHz for Switch 2 titles, 19.2 MHz for Switch 1).
    // Must be called before InitState / compiling blocks.
    void SetGuestCounterHz(uint64_t hz);
    uint64_t GuestCounterHz() const { return guest_counter_hz_; }

    // Attaches an 8 MiB 4 KiB-page dirty byte table marked on every A64 JIT guest store.
    // Must be called before compiling blocks / InitState.
    void SetDirtyPageTable(uint8_t* dirty_pages) { dirty_pages_ = dirty_pages; }
    void SetDirtyPageTablePtr(std::atomic<uint8_t*>* dirty_pages_ptr) { dirty_pages_ptr_ = dirty_pages_ptr; }
    void SetCorePreempt(uint32_t core_id, bool preempted) {
        if (preempt_mask_rw_ == nullptr) return;
        const uint32_t bit = 1u << (core_id & 7u);
        if (preempted) preempt_mask_rw_->fetch_or(bit, std::memory_order_release);
        else preempt_mask_rw_->fetch_and(~bit, std::memory_order_release);
    }
    void RegisterCorePreemptPtr(uint32_t core_id, std::atomic<uint32_t>* ptr) {
        if (core_id < 8u) core_preempt_ptrs_[core_id] = ptr;
    }
    uint8_t* DirtyPageTable() const { return dirty_pages_; }

    // Periodic quiescent-epoch reclamation of long-idle JIT code pages back to PS5 OS Direct Memory.
    // Safe to call from a low-priority background monitor thread; returns bytes freed (0 if skipped).
    // Check if cold JIT cache reclamation is appropriate; normally reclaims invisibly on scene
    // transitions (on_scene_transition=true) and during gameplay only under severe DM pressure
    // (<1.75 GiB free) or huge committed cache (>=448 MiB) so steady gameplay never freezes.
    size_t MaybeReclaimColdCache(uint64_t dm_free_bytes, bool on_scene_transition = false);
    // Unconditionally runs a quiescent-epoch cache reset + decommit (used by MaybeReclaimColdCache & tests).
    size_t ReclaimColdCacheNow(int restore_prio = 730);
    size_t FlatTableEntries() const { return flat_table_entries_; }
    uint32_t JitEpoch() const { return jit_epoch_.load(std::memory_order_acquire); }
    size_t CommittedCodeBytes() const { return jit_mem_.CommittedBytes(); }

    // Looks up or compiles the A64 block/function at guest_pc, returning its RX pointer.
    void* GetOrCompile(uint64_t guest_pc);

    // Executes guest code starting at state.pc until SVC, BRK, Return (PC==0), or InvalidInsn.
    HaltReason RunUntilHalt(CpuState& state);

    using FastSvcFn = bool (*)(CpuState* state, uint32_t svc_num, void* user);
    void SetFastSvcCallback(FastSvcFn fn, void* user) {
        fast_svc_user_ = user;
        fast_svc_fn_.store(fn, std::memory_order_release);
    }

    // Initializes CpuState timing & fastmem fields for a guest core.
    void InitState(CpuState& state, uint32_t core_id, uint64_t entry_pc, uint64_t sp) const;

    // Unified guest CNTPCT tick (matches inline MRS CNTPCT_EL0 epoch and GuestCounterHz).
    uint64_t CurrentGuestTick() const;

    JitStats GetStats() const;

private:
    using TrampolineFn = void (*)(CpuState* state, void* rx_code);
    static constexpr uint64_t kFlatTableBase = 0x08000000ull;
    static constexpr size_t kFlatTableMaxEntries = 64u * 1024u * 1024u; // covers [0x08000000..0x18000000) (main+subsdk+sdk), demand-paged!
    static constexpr size_t kFlatTableFallbackEntries = 24u * 1024u * 1024u;
    static constexpr size_t kFlatChunkShift = 18u; // 262,144 entries = 1 MiB per dirty tracking chunk
    static constexpr size_t kFlatChunkCount = kFlatTableMaxEntries >> kFlatChunkShift;

    void EmitTrampoline();
    void EmitFastSvcStub();
    // bytes_per_insn sizes the code slice; on emitter overflow the region is recompiled with twice as much.
    void* CompileRegion(uint64_t entry_pc, size_t bytes_per_insn = 256);

    JitMemory jit_mem_{};
    uint8_t* fastmem_base_ = nullptr;
    uint8_t* dirty_pages_ = nullptr;
    std::atomic<uint8_t*>* dirty_pages_ptr_ = nullptr;
    std::atomic<uint32_t>* preempt_mask_rw_ = nullptr;
    const uint8_t* preempt_mask_rx_ = nullptr;
    std::atomic<uint32_t>* core_preempt_ptrs_[8]{};
    TrampolineFn trampoline_ = nullptr;
    const uint8_t* fast_svc_stub_ = nullptr;
    std::atomic<FastSvcFn> fast_svc_fn_{nullptr};
    void* fast_svc_user_ = nullptr;
    size_t trampoline_end_offset_ = 0;
    uint32_t* flat_table_ = nullptr; // 32-bit byte offset from jit_mem_.RxBase() (0 = uncompiled; demand-paged)
    size_t flat_table_entries_ = 0;
    bool flat_table_mmapped_ = false;
    size_t flat_table_hi_ = 0;
    uint8_t flat_table_chunk_dirty_[kFlatChunkCount]{};

    static constexpr uint32_t kPreemptBitReclaim = 0x80000000u;
    struct alignas(64) CoreActiveSlot {
        std::atomic<uint32_t> active{0};
    };
    CoreActiveSlot core_active_[8]{};
    bool AnyJitCoreActive() const {
        for (uint32_t i = 0; i < 8u; ++i) {
            if (core_active_[i].active.load(std::memory_order_seq_cst) != 0u) return true;
        }
        return false;
    }
    std::atomic<bool> reclaim_requested_{false};
    std::atomic<uint32_t> jit_epoch_{0};
    pthread_mutex_t reclaim_mtx_ = PTHREAD_MUTEX_INITIALIZER;
    uint64_t init_ns_ = 0;
    uint64_t last_reclaim_ns_ = 0;
    uint64_t quiet_sample_ns_ = 0;
    uint64_t quiet_sample_compiles_ = 0;

    uint64_t guest_counter_hz_ = kSwitch2CounterHz;
    uint64_t cntpct_mul_ = 0;
    uint64_t cntpct_base_ = 0;

    pthread_mutex_t compile_mutex_ = PTHREAD_MUTEX_INITIALIZER;
    struct PendingBranchPatch {
        uint8_t* rw_jmp = nullptr;
        const uint8_t* rx_jmp = nullptr;
    };
    struct PendingPatchList {
        PendingBranchPatch inline_p[2]{};
        uint8_t inline_cnt = 0;
        std::unique_ptr<std::vector<PendingBranchPatch>> extra;
        void Push(const PendingBranchPatch& p) {
            if (inline_cnt < 2u) {
                inline_p[inline_cnt++] = p;
            } else {
                if (!extra) extra = std::make_unique<std::vector<PendingBranchPatch>>();
                if (extra->size() < 64u) extra->push_back(p);
            }
        }
    };
    static constexpr size_t kMaxPendingPatchTargets = 131072u;
    std::unordered_map<uint32_t, PendingPatchList> pending_patches_;
    std::atomic<uint64_t> compiles_{0};
    std::atomic<uint64_t> cache_hits_{0};
    uint64_t patches_applied_ = 0;
    bool initialized_ = false;
};

} // namespace mariachii::cpu
