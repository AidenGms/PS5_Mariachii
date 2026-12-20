#include "gpu/ubo_ring.h"
#include "platform/memory_account.h"
#include "platform/ps5/log.h"

#include <cstring>

namespace mariachii::gpu {

bool DeviceBumpBuffer::Init(VkContext* ctx, size_t size_bytes, VkBufferUsageFlags usage,
                            bool demand_sparse, bool gpu_only) {
    Shutdown();
    ctx_ = ctx;
    size_ = size_bytes;
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        slots_[i].offset.store(0, std::memory_order_relaxed);
        slots_[i].limit = size_bytes;
    }
    gpu_only_ = gpu_only;

    const size_t needed_chunks = (size_bytes + kSparseChunkBytes - 1u) >> kSparseChunkShift;
#ifdef MARIACHII_HOST_BUILD
    // On desktop/lavapipe host builds, non-unified CPU+GPU buffers use standard vkMapMemory,
    // whereas GPU-only buffers (mesh_arena_) use standard Vulkan sparse buffer residency.
    const bool can_try_sparse =
        demand_sparse && gpu_only && ctx_ && ctx_->has_sparse_buffer &&
        ctx_->QueueBindSparse != nullptr && size_bytes >= kSparseChunkBytes &&
        needed_chunks > 0u && needed_chunks <= kMaxSparseChunks;
#else
    // On PS5 RADV, sparse buffers reserve a single contiguous unified virtual range (in window32
    // for descriptor buffers or RADV_PS5_REGION_BASE for BDA buffers) where CPU VA == GPU VA.
    const bool can_try_sparse =
        demand_sparse && ctx_ && ctx_->has_sparse_buffer &&
        ctx_->QueueBindSparse != nullptr && size_bytes >= kSparseChunkBytes &&
        needed_chunks > 0u && needed_chunks <= kMaxSparseChunks;
#endif

    if (can_try_sparse) {
        VkBufferCreateInfo sbci{};
        sbci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        sbci.flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
        sbci.size = size_bytes;
        sbci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        sbci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (ctx_->CreateBuffer(ctx_->device, &sbci, nullptr, &buffer_) == VK_SUCCESS &&
            buffer_ != VK_NULL_HANDLE) {
            VkMemoryRequirements req{};
            ctx_->GetBufferMemoryRequirements(ctx_->device, buffer_, &req);
            uint32_t mem_type = UINT32_MAX;
            if (gpu_only) {
                mem_type = ctx_->FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                coherent_ = true;
                cached_ = false;
            } else {
                mem_type = ctx_->FindMemoryType(
                    req.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                        VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
                cached_ = (mem_type != UINT32_MAX);
                if (mem_type == UINT32_MAX) {
                    mem_type = ctx_->FindMemoryType(
                        req.memoryTypeBits,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                }
                coherent_ = (mem_type != UINT32_MAX);
            }

            VkFenceCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            if (mem_type != UINT32_MAX &&
                ctx_->CreateFence(ctx_->device, &fci, nullptr, &sparse_bind_fence_) == VK_SUCCESS &&
                ctx_->CreateFence(ctx_->device, &fci, nullptr, &sparse_unbind_fence_) == VK_SUCCESS) {
                VkBufferDeviceAddressInfo bdai{};
                bdai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
                bdai.buffer = buffer_;
                gpu_va_ = ctx_->GetBufferDeviceAddress(ctx_->device, &bdai);
                if (gpu_va_ != 0ull) {
                    is_sparse_ = true;
                    sparse_mem_type_ = mem_type;
                    sparse_total_bytes_ = static_cast<size_t>(
                        (req.size + 65535ull) & ~65535ull);
                    if (sparse_total_bytes_ < size_bytes) {
                        sparse_total_bytes_ = (size_bytes + 65535u) & ~size_t{65535u};
                    }
                    num_chunks_ = static_cast<uint32_t>(
                        (sparse_total_bytes_ + kSparseChunkBytes - 1u) >> kSparseChunkShift);
                    platform::MemoryAccount::AddPoolBytes(
                        platform::MemPool::SparseReserved, static_cast<int64_t>(sparse_total_bytes_));
#ifndef MARIACHII_HOST_BUILD
                    if (!gpu_only) {
                        mapped_ = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(gpu_va_));
                    }
#endif
                    return true;
                }
            }
            // Clean up partial sparse attempt before falling back to committed buffer.
            if (sparse_bind_fence_ != VK_NULL_HANDLE) {
                ctx_->DestroyFence(ctx_->device, sparse_bind_fence_, nullptr);
                sparse_bind_fence_ = VK_NULL_HANDLE;
            }
            if (sparse_unbind_fence_ != VK_NULL_HANDLE) {
                ctx_->DestroyFence(ctx_->device, sparse_unbind_fence_, nullptr);
                sparse_unbind_fence_ = VK_NULL_HANDLE;
            }
            ctx_->DestroyBuffer(ctx_->device, buffer_, nullptr);
            buffer_ = VK_NULL_HANDLE;
            gpu_va_ = 0;
        }
    }

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size_bytes;
    bci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (ctx_->CreateBuffer(ctx_->device, &bci, nullptr, &buffer_) != VK_SUCCESS) {
        platform::Log("bump_buf: vkCreateBuffer(%zu) failed", size_bytes);
        return false;
    }

    VkMemoryRequirements req{};
    ctx_->GetBufferMemoryRequirements(ctx_->device, buffer_, &req);

    uint32_t mem_type = UINT32_MAX;
    if (gpu_only) {
        mem_type = ctx_->FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        coherent_ = true;
        cached_ = false;
    }
    if (mem_type == UINT32_MAX) {
        // Prefer HOST_VISIBLE | HOST_COHERENT | HOST_CACHED (fast CPU reads on unified PS5 GDDR6);
        // fallback to HOST_VISIBLE | HOST_COHERENT, then HOST_VISIBLE.
        mem_type = ctx_->FindMemoryType(
            req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        cached_ = (mem_type != UINT32_MAX);
        if (mem_type == UINT32_MAX) {
            mem_type = ctx_->FindMemoryType(
                req.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        }
        coherent_ = (mem_type != UINT32_MAX);
        if (!coherent_) {
            mem_type = ctx_->FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        }
    }
    if (mem_type == UINT32_MAX) {
        platform::Log("bump_buf: no suitable memory type");
        Shutdown();
        return false;
    }

    VkMemoryAllocateFlagsInfo flags_info{};
    flags_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.pNext = &flags_info;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = mem_type;
    if (ctx_->AllocateMemory(ctx_->device, &ai, nullptr, &memory_) != VK_SUCCESS) {
        platform::Log("bump_buf: vkAllocateMemory(%zu) failed", static_cast<size_t>(req.size));
        Shutdown();
        return false;
    }
    alloc_bytes_ = static_cast<size_t>(req.size);
    platform::MemoryAccount::AddPoolBytes(
        platform::MemPool::GpuFixedRings, static_cast<int64_t>(alloc_bytes_));

    if (ctx_->BindBufferMemory(ctx_->device, buffer_, memory_, 0) != VK_SUCCESS) {
        Shutdown();
        return false;
    }

    if (!gpu_only) {
        void* ptr = nullptr;
        if (ctx_->MapMemory(ctx_->device, memory_, 0, size_bytes, 0, &ptr) != VK_SUCCESS) {
            Shutdown();
            return false;
        }
        mapped_ = static_cast<uint8_t*>(ptr);
    }

    VkBufferDeviceAddressInfo bdai{};
    bdai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    bdai.buffer = buffer_;
    gpu_va_ = ctx_->GetBufferDeviceAddress(ctx_->device, &bdai);
    return gpu_va_ != 0;
}

void DeviceBumpBuffer::Shutdown() {
    if (ctx_ && ctx_->device) {
        if (is_sparse_) {
            pthread_mutex_lock(&sparse_mtx_);
            platform::MemoryAccount::AddPoolBytes(
                platform::MemPool::SparseReserved, -static_cast<int64_t>(sparse_total_bytes_));
            if (buffer_) {
                ctx_->DestroyBuffer(ctx_->device, buffer_, nullptr);
                buffer_ = VK_NULL_HANDLE;
            }
            for (uint32_t c = 0; c < num_chunks_; ++c) {
                chunk_resident_[c].store(0u, std::memory_order_relaxed);
                chunk_last_frame_[c].store(0ull, std::memory_order_relaxed);
                chunk_last_touch_ms_[c].store(0ull, std::memory_order_relaxed);
                if (chunk_mem_[c] != VK_NULL_HANDLE) {
                    const size_t csz = ChunkBytes(c);
                    ctx_->FreeMemory(ctx_->device, chunk_mem_[c], nullptr);
                    chunk_mem_[c] = VK_NULL_HANDLE;
                    platform::MemoryAccount::AddPoolBytes(
                        platform::MemPool::GpuSparseChunks, -static_cast<int64_t>(csz));
                }
            }
            if (deferred_free_pending_ && sparse_unbind_fence_ != VK_NULL_HANDLE) {
                ctx_->WaitFence(sparse_unbind_fence_);
                for (uint32_t i = 0; i < deferred_free_cnt_; ++i) {
                    if (deferred_free_mem_[i] != VK_NULL_HANDLE) {
                        ctx_->FreeMemory(ctx_->device, deferred_free_mem_[i], nullptr);
                        deferred_free_mem_[i] = VK_NULL_HANDLE;
                    }
                }
                if (deferred_free_bytes_ > 0u) {
                    platform::MemoryAccount::AddPoolBytes(
                        platform::MemPool::GpuSparseChunks, -static_cast<int64_t>(deferred_free_bytes_));
                }
                deferred_free_cnt_ = 0;
                deferred_free_bytes_ = 0;
                deferred_free_pending_ = false;
            }
            bound_bytes_.store(0u, std::memory_order_relaxed);
            if (sparse_bind_fence_ != VK_NULL_HANDLE) {
                ctx_->DestroyFence(ctx_->device, sparse_bind_fence_, nullptr);
                sparse_bind_fence_ = VK_NULL_HANDLE;
            }
            if (sparse_unbind_fence_ != VK_NULL_HANDLE) {
                ctx_->DestroyFence(ctx_->device, sparse_unbind_fence_, nullptr);
                sparse_unbind_fence_ = VK_NULL_HANDLE;
            }
            mapped_ = nullptr;
            pthread_mutex_unlock(&sparse_mtx_);
        } else {
            if (mapped_ && memory_) {
                ctx_->UnmapMemory(ctx_->device, memory_);
                mapped_ = nullptr;
            }
            if (buffer_) {
                ctx_->DestroyBuffer(ctx_->device, buffer_, nullptr);
                buffer_ = VK_NULL_HANDLE;
            }
            if (memory_) {
                ctx_->FreeMemory(ctx_->device, memory_, nullptr);
                memory_ = VK_NULL_HANDLE;
                if (alloc_bytes_ > 0u) {
                    platform::MemoryAccount::AddPoolBytes(
                        platform::MemPool::GpuFixedRings, -static_cast<int64_t>(alloc_bytes_));
                }
            }
        }
    }
    is_sparse_ = false;
    gpu_only_ = false;
    sparse_mem_type_ = UINT32_MAX;
    num_chunks_ = 0;
    sparse_total_bytes_ = 0;
    alloc_bytes_ = 0;
    gpu_va_ = 0;
    size_ = 0;
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        slots_[i].offset.store(0, std::memory_order_relaxed);
        slots_[i].limit = 0;
    }
}

bool DeviceBumpBuffer::EnsureSparseRangeCommitted(size_t offset, size_t size) {
    if (!is_sparse_ || size == 0u) return true;
    if (offset >= size_ || size > size_ - offset) return false;

    const uint32_t c_first = static_cast<uint32_t>(offset >> kSparseChunkShift);
    const uint32_t c_last = static_cast<uint32_t>((offset + size - 1u) >> kSparseChunkShift);
    if (c_last >= num_chunks_) return false;

    const uint64_t cf = cur_frame_.load(std::memory_order_relaxed);
    const uint64_t now_ms = platform::StallWatchdog::CoarseNowMs();
    bool all_resident = true;
    for (uint32_t c = c_first; c <= c_last; ++c) {
        if (chunk_resident_[c].load(std::memory_order_acquire) == 0u) {
            all_resident = false;
        } else if (chunk_last_frame_[c].load(std::memory_order_relaxed) != cf) {
            chunk_last_frame_[c].store(cf, std::memory_order_relaxed);
            chunk_last_touch_ms_[c].store(now_ms, std::memory_order_relaxed);
        }
    }
    if (__builtin_expect(all_resident, 1)) {
        return true;
    }

    pthread_mutex_lock(&sparse_mtx_);
    VkSparseMemoryBind binds[kMaxSparseChunks]{};
    uint32_t bind_indices[kMaxSparseChunks]{};
    uint32_t bind_cnt = 0u;
    size_t newly_bound_bytes = 0u;
    bool ok = true;

    VkMemoryAllocateFlagsInfo flags_info{};
    flags_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    for (uint32_t c = c_first; c <= c_last; ++c) {
        if (chunk_resident_[c].load(std::memory_order_relaxed) != 0u) {
            chunk_last_frame_[c].store(cf, std::memory_order_relaxed);
            chunk_last_touch_ms_[c].store(now_ms, std::memory_order_relaxed);
            continue;
        }
        const size_t csz = ChunkBytes(c);
        if (csz == 0u) {
            ok = false;
            break;
        }
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.pNext = &flags_info;
        ai.allocationSize = csz;
        ai.memoryTypeIndex = sparse_mem_type_;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        if (ctx_->AllocateMemory(ctx_->device, &ai, nullptr, &mem) != VK_SUCCESS ||
            mem == VK_NULL_HANDLE) {
            static std::atomic<uint32_t> s_bind_fail_logs{0};
            if (s_bind_fail_logs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
                platform::Log("bump_buf: sparse chunk[%u/%u] vkAllocateMemory(%zu) failed",
                              c, num_chunks_, csz);
            }
            ok = false;
            break;
        }
        chunk_mem_[c] = mem;
        VkSparseMemoryBind& b = binds[bind_cnt];
        b.resourceOffset = static_cast<VkDeviceSize>(c) << kSparseChunkShift;
        b.size = csz;
        b.memory = mem;
        b.memoryOffset = 0;
        b.flags = 0;
        bind_indices[bind_cnt] = c;
        ++bind_cnt;
        newly_bound_bytes += csz;
    }

    if (bind_cnt > 0u) {
        VkSparseBufferMemoryBindInfo buf_bind{};
        buf_bind.buffer = buffer_;
        buf_bind.bindCount = bind_cnt;
        buf_bind.pBinds = binds;

        VkBindSparseInfo bsi{};
        bsi.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
        bsi.bufferBindCount = 1u;
        bsi.pBufferBinds = &buf_bind;

        ctx_->LockQueue();
        ctx_->ResetFence(sparse_bind_fence_);
        const VkResult bres =
            ctx_->QueueBindSparse(ctx_->graphics_queue, 1u, &bsi, sparse_bind_fence_);
        if (bres == VK_SUCCESS) {
            platform::ScopedStallNote note(platform::StallWaitKind::VkFenceWait, 0x53504152ull);
            ctx_->WaitFence(sparse_bind_fence_);
        }
        ctx_->UnlockQueue();

        if (bres == VK_SUCCESS) {
            bound_bytes_.fetch_add(newly_bound_bytes, std::memory_order_relaxed);
            platform::MemoryAccount::AddPoolBytes(
                platform::MemPool::GpuSparseChunks, static_cast<int64_t>(newly_bound_bytes));
            for (uint32_t i = 0; i < bind_cnt; ++i) {
                const uint32_t c = bind_indices[i];
                chunk_last_frame_[c].store(cf, std::memory_order_relaxed);
                chunk_last_touch_ms_[c].store(now_ms, std::memory_order_relaxed);
                chunk_resident_[c].store(1u, std::memory_order_release);
            }
        } else {
            ok = false;
            for (uint32_t i = 0; i < bind_cnt; ++i) {
                const uint32_t c = bind_indices[i];
                if (chunk_mem_[c] != VK_NULL_HANDLE) {
                    ctx_->FreeMemory(ctx_->device, chunk_mem_[c], nullptr);
                    chunk_mem_[c] = VK_NULL_HANDLE;
                }
            }
        }
    }

    pthread_mutex_unlock(&sparse_mtx_);
    return ok;
}

size_t DeviceBumpBuffer::TrimIdleChunks(uint64_t completed_frame, uint64_t idle_timeout_ms,
                                        uint32_t min_reclaim_chunk,
                                        CanReclaimChunkFn can_reclaim, void* user) {
    if (!is_sparse_ || !ctx_ || !ctx_->device || num_chunks_ <= min_reclaim_chunk) return 0u;
    const uint64_t now_ms = platform::StallWatchdog::CoarseNowMs();

    pthread_mutex_lock(&sparse_mtx_);
    // Non-blocking reap of previously submitted async sparse unbinds (zero vkWaitForFences stall!).
    size_t freed_now = 0u;
    if (deferred_free_pending_) {
        const VkResult st = ctx_->GetFenceStatus(ctx_->device, sparse_unbind_fence_);
        if (st == VK_NOT_READY) {
            pthread_mutex_unlock(&sparse_mtx_);
            return 0u;
        }
        if (st != VK_SUCCESS) VkContext::StopOnGpuError("GetFenceStatus(sparse_unbind)", st);
        for (uint32_t i = 0; i < deferred_free_cnt_; ++i) {
            if (deferred_free_mem_[i] != VK_NULL_HANDLE) {
                ctx_->FreeMemory(ctx_->device, deferred_free_mem_[i], nullptr);
                deferred_free_mem_[i] = VK_NULL_HANDLE;
            }
        }
        freed_now = deferred_free_bytes_;
        bound_bytes_.fetch_sub(freed_now, std::memory_order_relaxed);
        platform::MemoryAccount::AddPoolBytes(
            platform::MemPool::GpuSparseChunks, -static_cast<int64_t>(freed_now));
        deferred_free_cnt_ = 0u;
        deferred_free_bytes_ = 0u;
        deferred_free_pending_ = false;
    }

    VkSparseMemoryBind unbinds[kMaxSparseChunks]{};
    VkDeviceMemory to_free[kMaxSparseChunks]{};
    uint32_t unbind_cnt = 0u;
    size_t reclaimed_bytes = 0u;

    for (uint32_t c = min_reclaim_chunk; c < num_chunks_; ++c) {
        if (chunk_resident_[c].load(std::memory_order_relaxed) == 0u) continue;
        const uint64_t lf = chunk_last_frame_[c].load(std::memory_order_relaxed);
        const uint64_t lt = chunk_last_touch_ms_[c].load(std::memory_order_relaxed);
        if (completed_frame < lf + 3ull) continue;
        if (lt != 0ull && now_ms < lt + idle_timeout_ms) continue;
        const size_t coff = static_cast<size_t>(c) << kSparseChunkShift;
        const size_t csz = ChunkBytes(c);
        if (can_reclaim != nullptr && !can_reclaim(coff, csz, user)) continue;

        chunk_resident_[c].store(0u, std::memory_order_release);
        VkSparseMemoryBind& b = unbinds[unbind_cnt];
        b.resourceOffset = coff;
        b.size = csz;
        b.memory = VK_NULL_HANDLE;
        b.memoryOffset = 0;
        b.flags = 0;
        to_free[unbind_cnt] = chunk_mem_[c];
        chunk_mem_[c] = VK_NULL_HANDLE;
        ++unbind_cnt;
        reclaimed_bytes += csz;
    }

    if (unbind_cnt > 0u) {
        VkSparseBufferMemoryBindInfo buf_bind{};
        buf_bind.buffer = buffer_;
        buf_bind.bindCount = unbind_cnt;
        buf_bind.pBinds = unbinds;

        VkBindSparseInfo bsi{};
        bsi.sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO;
        bsi.bufferBindCount = 1u;
        bsi.pBufferBinds = &buf_bind;

        ctx_->LockQueue();
        ctx_->ResetFence(sparse_unbind_fence_);
        const VkResult bres =
            ctx_->QueueBindSparse(ctx_->graphics_queue, 1u, &bsi, sparse_unbind_fence_);
        ctx_->UnlockQueue();

        if (bres != VK_SUCCESS) {
            // No unbind was queued. Restore ownership before exposing the chunks.
            for (uint32_t i = 0; i < unbind_cnt; ++i) {
                const size_t c = unbinds[i].resourceOffset >> kSparseChunkShift;
                chunk_mem_[c] = to_free[i];
                chunk_resident_[c].store(1u, std::memory_order_release);
            }
            pthread_mutex_unlock(&sparse_mtx_);
            return freed_now;
        }
        for (uint32_t i = 0; i < unbind_cnt; ++i) {
            deferred_free_mem_[i] = to_free[i];
        }
        deferred_free_cnt_ = unbind_cnt;
        deferred_free_bytes_ = reclaimed_bytes;
        deferred_free_pending_ = true;
    }

    pthread_mutex_unlock(&sparse_mtx_);
    return freed_now;
}

void DeviceBumpBuffer::LogOverflow(size_t aligned, size_t size, size_t cap, bool is_atomic) const {
    if (quiet_full_) return;
    if (is_atomic) {
        static std::atomic<uint32_t> s_ovf_logs{0};
        if (s_ovf_logs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
            platform::Log("bump_buf: FULL(atomic) aligned=%zu size=%zu cap=%zu total=%zu",
                          aligned, size, cap, size_);
        }
    } else {
        static uint32_t s_ovf_logs = 0;
        if (s_ovf_logs < 8u) {
            ++s_ovf_logs;
            platform::Log("bump_buf: FULL aligned=%zu size=%zu cap=%zu total=%zu",
                          aligned, size, cap, size_);
        }
    }
}

void DeviceBumpBuffer::FlushWritten() {
    const bool any_written =
        slots_[0].offset.load(std::memory_order_relaxed) > 0 ||
        slots_[1].offset.load(std::memory_order_relaxed) > 0;
    if (!is_sparse_ && !coherent_ && any_written && ctx_ && memory_) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = memory_;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        ctx_->FlushMappedMemoryRanges(ctx_->device, 1, &range);
    }
}

void DeviceBumpBuffer::FlushAll() {
    if (!is_sparse_ && !coherent_ && size_ > 0 && ctx_ && memory_) {
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = memory_;
        range.offset = 0;
        range.size = VK_WHOLE_SIZE;
        ctx_->FlushMappedMemoryRanges(ctx_->device, 1, &range);
    }
}

} // namespace mariachii::gpu
