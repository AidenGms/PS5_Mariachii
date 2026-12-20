#include "gpu/mframe.h"
#include "gpu/capture_reads.h"
#include "platform/ps5/log.h"

#include <zstd.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <unordered_set>
#include <memory>

namespace mariachii::gpu {

namespace {

// v1-v3 and early v4 stored padding at PassBatch byte 20.
constexpr uint32_t kHasRtLayerStride = 1u << 31;
constexpr uint32_t kHasF2iMode = 1u << 30;

// Legacy on-disk DrawResources binary layout (1648 bytes) preserved for full v1-v4 .mframe compatibility.
struct MframeDrawResourcesV1 {
    uint32_t cbuf_valid_mask[3];
    uint32_t guest_cbuf_mask[3];
    uint64_t cbuf_gpu_va[3][18];
    uint32_t cbuf_size[3][18];
    uint64_t guest_cbuf_va[3][18];
    uint64_t tic_pool_va;
    uint64_t tsc_pool_va;
    uint64_t vb_gpu_va[8];
    uint32_t vb_stride[8];
    uint64_t host_vb_off[8];
    uint64_t ib_gpu_va;
    uint64_t host_ib_off;
    uint32_t ib_format;
    uint32_t ib_first;
    int32_t base_vertex;
    int32_t vb_vertex_bias;
    uint32_t vtx_attrib_regs[16];
    float vp_x;
    float vp_y;
    float vp_w;
    float vp_h;
    float vp_min_z;
    float vp_max_z;
    int32_t sc_x;
    int32_t sc_y;
    uint32_t sc_w;
    uint32_t sc_h;
    float blend_const[4];
    float depth_bias_const;
    float depth_bias_clamp;
    float depth_bias_slope;
    uint32_t color_mask_packed;
    uint32_t rt_blend[8];
    uint32_t stencil_state;
    float point_size;
    uint8_t stencil_front_ref;
    uint8_t stencil_front_cmp_mask;
    uint8_t stencil_front_write_mask;
    uint8_t stencil_back_ref;
    uint8_t stencil_back_cmp_mask;
    uint8_t stencil_back_write_mask;
    uint8_t vb_valid_mask;
    uint8_t vb_instanced_mask;
    bool has_viewport;
    bool has_scissor;
    bool indexed;
    bool is_mesh_draw;
    bool mesh_has_task;
    uint8_t f2i_nan_indefinite;
    uint8_t is_maxwell_sass;
    uint8_t pad_mframe_;
    uint64_t task_gpu_va;
    uint64_t mesh_gpu_va;
    uint64_t mesh_prim_hdr_va;
    uint32_t mesh_regs[3];
    uint64_t mesh_args_gpu_va;
    uint64_t gs_gpu_va;
    uint64_t indirect_gpu_va;
    uint64_t host_indirect_off;
    uint32_t ib_limit_bytes;
    uint32_t vb_limit_bytes[8];
    bool indirect_in_ssbo;
    bool ib_in_ssbo;
    uint8_t vb_in_ssbo_mask;
    uint8_t tex_cb_slot;
    uint32_t hle_cb_bank;
    uint32_t hle_bv_off;
    uint32_t hle_bi_off;
    uint64_t vi_type_key;
    uint32_t vi_gen;
    uint32_t dyn_state_gen;
};
static_assert(sizeof(MframeDrawResourcesV1) == 1648 &&
              offsetof(MframeDrawResourcesV1, f2i_nan_indefinite) == 1501 &&
              offsetof(MframeDrawResourcesV1, task_gpu_va) == 1504);

void PackDrawResourcesV1(const DrawResources& dr, bool sanitize_host, MframeDrawResourcesV1& out) {
    std::memset(&out, 0, sizeof(out));
    if (dr.cbufs != nullptr) {
        const auto& blk = *dr.cbufs;
        for (uint32_t st = 0; st < 3u; ++st) {
            out.cbuf_valid_mask[st] = blk.valid_mask[st];
            out.guest_cbuf_mask[st] = blk.guest_mask[st];
            uint32_t pm = blk.present_mask[st] & 0x3FFFFu;
            while (pm != 0u) {
                const uint32_t cb = static_cast<uint32_t>(__builtin_ctz(pm));
                pm &= pm - 1u;
                const auto& e = blk.Entry(st, cb);
                out.cbuf_gpu_va[st][cb] = e.host_va;
                out.cbuf_size[st][cb] = e.size;
                out.guest_cbuf_va[st][cb] = e.guest_va;
            }
        }
    }
    const auto& st = dr.State();
    std::memcpy(out.vtx_attrib_regs, st.vtx_attrib_regs, sizeof(out.vtx_attrib_regs));
    std::memcpy(out.vb_stride, st.vb_stride, sizeof(out.vb_stride));
    out.vp_x = st.vp_x;
    out.vp_y = st.vp_y;
    out.vp_w = st.vp_w;
    out.vp_h = st.vp_h;
    out.vp_min_z = st.vp_min_z;
    out.vp_max_z = st.vp_max_z;
    out.sc_x = st.sc_x;
    out.sc_y = st.sc_y;
    out.sc_w = st.sc_w;
    out.sc_h = st.sc_h;
    std::memcpy(out.blend_const, st.blend_const, sizeof(out.blend_const));
    out.depth_bias_const = st.depth_bias_const;
    out.depth_bias_clamp = st.depth_bias_clamp;
    out.depth_bias_slope = st.depth_bias_slope;
    out.color_mask_packed = st.color_mask_packed;
    std::memcpy(out.rt_blend, st.rt_blend, sizeof(out.rt_blend));
    out.stencil_state = st.stencil_state;
    out.point_size = st.point_size;
    out.stencil_front_ref = st.stencil_front_ref;
    out.stencil_front_cmp_mask = st.stencil_front_cmp_mask;
    out.stencil_front_write_mask = st.stencil_front_write_mask;
    out.stencil_back_ref = st.stencil_back_ref;
    out.stencil_back_cmp_mask = st.stencil_back_cmp_mask;
    out.stencil_back_write_mask = st.stencil_back_write_mask;
    out.vb_instanced_mask = static_cast<uint8_t>(st.vb_instanced_mask & 0xFFu);
    out.has_viewport = st.has_viewport;
    out.has_scissor = st.has_scissor;
    out.vi_type_key = st.vi_type_key;
    out.vi_gen = st.vi_gen;
    out.dyn_state_gen = st.dyn_state_gen;
    if (dr.mesh != nullptr) {
        const auto& m = *dr.mesh;
        out.task_gpu_va = m.task_gpu_va;
        out.mesh_gpu_va = m.mesh_gpu_va;
        out.mesh_prim_hdr_va = m.mesh_prim_hdr_va;
        std::memcpy(out.mesh_regs, m.mesh_regs, sizeof(out.mesh_regs));
        out.mesh_args_gpu_va = m.mesh_args_gpu_va;
    }
    out.tic_pool_va = dr.tic_pool_va;
    out.tsc_pool_va = dr.tsc_pool_va;
    std::memcpy(out.vb_gpu_va, dr.vb_gpu_va, sizeof(out.vb_gpu_va));
    std::memcpy(out.host_vb_off, dr.host_vb_off, sizeof(out.host_vb_off));
    out.ib_gpu_va = dr.ib_gpu_va;
    out.host_ib_off = dr.host_ib_off;
    out.ib_format = dr.ib_format;
    out.ib_first = dr.ib_first;
    out.base_vertex = dr.base_vertex;
    out.vb_vertex_bias = dr.vb_vertex_bias;
    out.vb_valid_mask = static_cast<uint8_t>(dr.vb_valid_mask & 0xFFu);
    out.indexed = dr.indexed;
    out.is_mesh_draw = dr.is_mesh_draw;
    out.mesh_has_task = dr.mesh_has_task;
    out.f2i_nan_indefinite = dr.f2i_nan_indefinite;
    out.is_maxwell_sass = dr.is_maxwell_sass ? 1u : 0u;
    out.gs_gpu_va = dr.gs_gpu_va;
    out.indirect_gpu_va = dr.indirect_gpu_va;
    out.host_indirect_off = dr.host_indirect_off;
    out.ib_limit_bytes = dr.ib_limit_bytes;
    if (dr.has_vb_limits) {
        std::memcpy(out.vb_limit_bytes, dr.vb_limit_bytes, sizeof(out.vb_limit_bytes));
    }
    out.indirect_in_ssbo = dr.indirect_in_ssbo;
    out.ib_in_ssbo = dr.ib_in_ssbo;
    out.vb_in_ssbo_mask = static_cast<uint8_t>(dr.vb_in_ssbo_mask & 0xFFu);
    out.tex_cb_slot = dr.tex_cb_slot;
    out.hle_cb_bank = dr.hle_cb_bank;
    out.hle_bv_off = dr.hle_bv_off;
    out.hle_bi_off = dr.hle_bi_off;
    if (sanitize_host) {
        for (uint32_t s = 0; s < 8u; ++s) out.host_vb_off[s] = UINT64_MAX;
        out.host_ib_off = UINT64_MAX;
        out.host_indirect_off = UINT64_MAX;
        out.indirect_in_ssbo = false;
        out.ib_in_ssbo = false;
        out.vb_in_ssbo_mask = 0u;
        out.vb_vertex_bias = 0;
        if (out.ib_format == kIbWidenedFromU8) out.ib_format = 0u;
    }
}

void UnpackDrawResourcesV1(const MframeDrawResourcesV1& in, uint32_t di,
                           const DrawPacket* cur_draw, const DrawPacket* prev_draw,
                           const MframeDrawResourcesV1* prev_in, DrawFrameArenas& arenas,
                           DrawRenderState*& prev_state, DrawCbufBlock*& prev_cbuf,
                           DrawResources& dr) {
    std::memset(static_cast<void*>(&dr), 0, sizeof(dr));
    DrawRenderState st;
    std::memset(static_cast<void*>(&st), 0, sizeof(st));
    std::memcpy(st.vtx_attrib_regs, in.vtx_attrib_regs, sizeof(in.vtx_attrib_regs));
    std::memcpy(st.vb_stride, in.vb_stride, sizeof(in.vb_stride));
    for (uint32_t s = 0; s < kMaxVbStreams; ++s) st.vb_divisor[s] = 1u;
    st.vb_enabled_mask = in.vb_valid_mask;
    for (uint32_t s = 0; s < 8u; ++s) {
        if (in.vb_stride[s] != 0u) st.vb_enabled_mask |= static_cast<uint16_t>(1u << s);
    }
    st.vp_x = in.vp_x;
    st.vp_y = in.vp_y;
    st.vp_w = in.vp_w;
    st.vp_h = in.vp_h;
    st.vp_min_z = in.vp_min_z;
    st.vp_max_z = in.vp_max_z;
    st.sc_x = in.sc_x;
    st.sc_y = in.sc_y;
    st.sc_w = in.sc_w;
    st.sc_h = in.sc_h;
    std::memcpy(st.blend_const, in.blend_const, sizeof(st.blend_const));
    st.depth_bias_const = in.depth_bias_const;
    st.depth_bias_clamp = in.depth_bias_clamp;
    st.depth_bias_slope = in.depth_bias_slope;
    st.color_mask_packed = in.color_mask_packed;
    std::memcpy(st.rt_blend, in.rt_blend, sizeof(st.rt_blend));
    st.stencil_state = in.stencil_state;
    st.point_size = in.point_size;
    st.stencil_front_ref = in.stencil_front_ref;
    st.stencil_front_cmp_mask = in.stencil_front_cmp_mask;
    st.stencil_front_write_mask = in.stencil_front_write_mask;
    st.stencil_back_ref = in.stencil_back_ref;
    st.stencil_back_cmp_mask = in.stencil_back_cmp_mask;
    st.stencil_back_write_mask = in.stencil_back_write_mask;
    st.vb_instanced_mask = in.vb_instanced_mask;
    st.has_viewport = in.has_viewport;
    st.has_scissor = in.has_scissor;
    st.vi_type_key = in.vi_type_key;
    st.vi_gen = in.vi_gen;
    st.dyn_state_gen = in.dyn_state_gen;
    if (prev_state != nullptr && std::memcmp(&st, prev_state, sizeof(st)) == 0) {
        dr.state = prev_state;
    } else {
        DrawRenderState* ns = arenas.AllocState();
        std::memcpy(ns, &st, sizeof(st));
        prev_state = ns;
        dr.state = ns;
    }

    if (in.is_mesh_draw || in.task_gpu_va != 0ull || in.mesh_gpu_va != 0ull || in.mesh_prim_hdr_va != 0ull) {
        DrawMeshInfo* mi = arenas.AllocMesh();
        mi->task_gpu_va = in.task_gpu_va;
        mi->mesh_gpu_va = in.mesh_gpu_va;
        mi->mesh_prim_hdr_va = in.mesh_prim_hdr_va;
        mi->mesh_args_gpu_va = in.mesh_args_gpu_va;
        std::memcpy(mi->mesh_regs, in.mesh_regs, sizeof(mi->mesh_regs));
        mi->pad_ = 0u;
        dr.mesh = mi;
    }

    const uint32_t vm[3] = {in.cbuf_valid_mask[0] & 0x3FFFFu,
                            in.cbuf_valid_mask[1] & 0x3FFFFu,
                            in.cbuf_valid_mask[2] & 0x3FFFFu};
    const uint32_t gm[3] = {in.guest_cbuf_mask[0] & 0x3FFFFu,
                            in.guest_cbuf_mask[1] & 0x3FFFFu,
                            in.guest_cbuf_mask[2] & 0x3FFFFu};
    const uint32_t pm[3] = {vm[0] | gm[0], vm[1] | gm[1], vm[2] | gm[2]};
    const uint32_t total_entries = static_cast<uint32_t>(
        __builtin_popcount(pm[0]) + __builtin_popcount(pm[1]) + __builtin_popcount(pm[2]));
    if (total_entries == 0u) {
        dr.cbufs = nullptr;
        prev_cbuf = nullptr;
    } else {
        bool can_share = (prev_cbuf != nullptr && cur_draw != nullptr && prev_draw != nullptr &&
                          prev_in != nullptr &&
                          cur_draw->pass_index == prev_draw->pass_index &&
                          cur_draw->vs_gpu_va == prev_draw->vs_gpu_va &&
                          cur_draw->fs_gpu_va == prev_draw->fs_gpu_va &&
                          in.gs_gpu_va == prev_in->gs_gpu_va &&
                          in.is_mesh_draw == prev_in->is_mesh_draw &&
                          in.mesh_has_task == prev_in->mesh_has_task &&
                          in.f2i_nan_indefinite == prev_in->f2i_nan_indefinite &&
                          in.tex_cb_slot == prev_in->tex_cb_slot &&
                          prev_cbuf->valid_mask[0] == vm[0] && prev_cbuf->valid_mask[1] == vm[1] &&
                          prev_cbuf->valid_mask[2] == vm[2] &&
                          prev_cbuf->guest_mask[0] == gm[0] && prev_cbuf->guest_mask[1] == gm[1] &&
                          prev_cbuf->guest_mask[2] == gm[2] &&
                          prev_cbuf->present_mask[0] == pm[0] && prev_cbuf->present_mask[1] == pm[1] &&
                          prev_cbuf->present_mask[2] == pm[2]);
        if (can_share) {
            const auto* pe = prev_cbuf->Entries();
            uint32_t idx = 0u;
            for (uint32_t s = 0; s < 3u && can_share; ++s) {
                uint32_t m = pm[s];
                while (m != 0u) {
                    const uint32_t cb = static_cast<uint32_t>(__builtin_ctz(m));
                    m &= m - 1u;
                    const uint64_t gva = (gm[s] & (1u << cb)) ? in.guest_cbuf_va[s][cb] : 0ull;
                    const uint64_t hva = (vm[s] & (1u << cb)) ? in.cbuf_gpu_va[s][cb] : 0ull;
                    if (pe[idx].guest_va != gva || pe[idx].host_va != hva || pe[idx].size != in.cbuf_size[s][cb]) {
                        can_share = false;
                        break;
                    }
                    ++idx;
                }
            }
        }
        if (can_share) {
            dr.cbufs = prev_cbuf;
        } else {
            DrawCbufBlock* blk = arenas.AllocCbufBlock(total_entries, di);
            for (uint32_t s = 0; s < 3u; ++s) {
                blk->guest_mask[s] = gm[s];
                blk->valid_mask[s] = vm[s];
                blk->present_mask[s] = pm[s];
            }
            auto* entries = blk->Entries();
            uint32_t idx = 0u;
            for (uint32_t s = 0; s < 3u; ++s) {
                blk->stage_off[s] = static_cast<uint8_t>(idx);
                uint32_t m = pm[s];
                while (m != 0u) {
                    const uint32_t cb = static_cast<uint32_t>(__builtin_ctz(m));
                    m &= m - 1u;
                    entries[idx].guest_va = (gm[s] & (1u << cb)) ? in.guest_cbuf_va[s][cb] : 0ull;
                    entries[idx].host_va = (vm[s] & (1u << cb)) ? in.cbuf_gpu_va[s][cb] : 0ull;
                    entries[idx].size = in.cbuf_size[s][cb];
                    entries[idx].stage = static_cast<uint8_t>(s);
                    entries[idx].slot = static_cast<uint8_t>(cb);
                    entries[idx].flags = 0u;
                    entries[idx].pad = 0u;
                    ++idx;
                }
            }
            dr.cbufs = blk;
            prev_cbuf = blk;
        }
    }

    dr.tic_pool_va = in.tic_pool_va;
    dr.tsc_pool_va = in.tsc_pool_va;
    std::memcpy(dr.vb_gpu_va, in.vb_gpu_va, sizeof(in.vb_gpu_va));
    std::memcpy(dr.host_vb_off, in.host_vb_off, sizeof(in.host_vb_off));
    dr.ib_gpu_va = in.ib_gpu_va;
    dr.host_ib_off = in.host_ib_off;
    dr.ib_format = in.ib_format;
    dr.ib_first = in.ib_first;
    dr.base_vertex = in.base_vertex;
    dr.vb_vertex_bias = in.vb_vertex_bias;
    dr.vb_valid_mask = in.vb_valid_mask;
    dr.indexed = in.indexed;
    dr.is_mesh_draw = in.is_mesh_draw;
    dr.mesh_has_task = in.mesh_has_task;
    dr.f2i_nan_indefinite = in.f2i_nan_indefinite;
    dr.gs_gpu_va = in.gs_gpu_va;
    dr.indirect_gpu_va = in.indirect_gpu_va;
    dr.host_indirect_off = in.host_indirect_off;
    dr.ib_limit_bytes = in.ib_limit_bytes;
    bool any_vb_lim = false;
    for (uint32_t s = 0; s < 8u; ++s) {
        if (in.vb_limit_bytes[s] != 0u) {
            any_vb_lim = true;
            break;
        }
    }
    dr.has_vb_limits = any_vb_lim;
    if (any_vb_lim) {
        std::memcpy(dr.vb_limit_bytes, in.vb_limit_bytes, sizeof(in.vb_limit_bytes));
    }
    dr.indirect_in_ssbo = in.indirect_in_ssbo;
    dr.ib_in_ssbo = in.ib_in_ssbo;
    dr.vb_in_ssbo_mask = in.vb_in_ssbo_mask;
    dr.tex_cb_slot = in.tex_cb_slot;
    dr.hle_cb_bank = in.hle_cb_bank;
    dr.hle_bv_off = in.hle_bv_off;
    dr.hle_bi_off = in.hle_bi_off;
    dr.is_maxwell_sass = in.is_maxwell_sass != 0u;
    dr.pad_quad_ = 0u;
    dr.quad_tri_count = 0u;
}

bool ReadBytes(const uint8_t* src, size_t total, size_t& pos, void* dst, size_t n) {
    if (pos > total || n > total - pos) return false;
    if (n > 0) std::memcpy(dst, src + pos, n);
    pos += n;
    return true;
}

} // namespace

bool CaptureMframeChunks(const MframeCaptureInput& in, std::vector<std::vector<uint8_t>>* out_zstd,
                           size_t max_page_bytes) {
    if (!out_zstd || !in.fastmem_base || !in.passes || !in.draws || !in.draw_res || !in.translate_span) {
        return false;
    }
    const uint64_t t0 = platform::NowNs();
    uint32_t flags = 0;
    const size_t max_pages = max_page_bytes / 4096u;
    std::unordered_set<uint64_t> page_set;
    page_set.reserve(16384);

    auto add_gpu_range = [&](uint64_t gva, uint64_t bytes) {
        if (gva < 0x100000ull || bytes == 0 || bytes > UINT64_MAX - gva) return;
        uint64_t done = 0;
        while (done < bytes) {
            uint64_t contig = 0;
            const uint64_t cpu = in.translate_span(gva + done, &contig, in.translate_user);
            if (cpu < 0x100000ull || cpu >= 0x4000000000ull || contig == 0) {
                // A sparse mapping can have resident pages after a hole.
                done += std::min<uint64_t>(bytes - done, 4096 - ((gva + done) & 4095));
                continue;
            }
            const uint64_t take = std::min<uint64_t>({bytes - done, contig, 0x4000000000ull - cpu});
            const uint64_t p0 = cpu & ~0xFFFull;
            const uint64_t p1 = (cpu + take - 1ull) & ~0xFFFull;
            for (uint64_t p = p0; p <= p1; p += 4096ull) {
                if (page_set.size() == max_pages && !page_set.count(p)) {
                    flags |= kMframePageLimit;
                    return;
                }
                page_set.insert(p);
            }
            done += take;
        }
    };

    // 1. Collect all shader code pages (VS/GS/FS/Task/Mesh/CS) — 256 KiB per unique shader VA
    //    (compute shaders past 64 KiB exist; neighbours overlap, so the union stays small)
    std::unordered_set<uint64_t> seen_sh;
    auto add_shader = [&](uint64_t va) {
        if (va >= 0x100000ull && seen_sh.insert(va).second) {
            add_gpu_range(va, 262144ull);
        }
    };
    for (const auto& d : *in.draws) {
        add_shader(d.vs_gpu_va);
        add_shader(d.fs_gpu_va);
    }
    std::unordered_set<uint64_t> seen_tic_pool, seen_tsc_pool;
    for (size_t di = 0; di < in.draw_res->size(); ++di) {
        const auto& dr = (*in.draw_res)[di];
        add_shader(dr.gs_gpu_va);
        if (dr.is_mesh_draw) {
            const auto& mi = dr.Mesh();
            add_shader(mi.task_gpu_va);
            add_shader(mi.mesh_gpu_va);
            if (mi.mesh_prim_hdr_va) add_gpu_range(mi.mesh_prim_hdr_va, 80u);
        }
        if (dr.tic_pool_va >= 0x100000ull && seen_tic_pool.insert(dr.tic_pool_va).second) {
            add_gpu_range(dr.tic_pool_va, 512ull * 1024); // up to 16384 TICs
        }
        if (dr.tsc_pool_va >= 0x100000ull && seen_tsc_pool.insert(dr.tsc_pool_va).second) {
            add_gpu_range(dr.tsc_pool_va, 128ull * 1024); // up to 4096 TSCs
        }
        // Guest cbufs (when not already snapshotted into ubo_ring_)
        for (uint32_t st = 0; st < 3u; ++st) {
            uint32_t gm = dr.GuestCbufMask(st);
            while (gm != 0) {
                const uint32_t cb = static_cast<uint32_t>(__builtin_ctz(gm));
                gm &= gm - 1u;
                const uint64_t gva = (cb < 18u) ? dr.GuestCbufVa(st, cb) : 0ull;
                if (gva != 0ull) {
                    const uint32_t raw_sz = dr.CbufSize(st, cb);
                    const uint32_t sz = raw_sz ? raw_sz : 4096u;
                    add_gpu_range(gva, sz > 65536u ? 65536u : sz);
                }
            }
        }
        // Indirect args & index buffers & vertex buffers
        if (dr.indirect_gpu_va != 0) add_gpu_range(dr.indirect_gpu_va, 64u);
        if (in.extended || !in.vertex_slices.empty()) continue;
        if (dr.indexed && dr.ib_gpu_va != 0) {
            const uint32_t isz = (dr.ib_format == 2u) ? 4u : ((dr.ib_format == 0u) ? 1u : 2u);
            uint64_t ib_bytes = dr.ib_limit_bytes;
            if (di < in.draws->size()) {
                const uint64_t ce = (static_cast<uint64_t>(dr.ib_first) + (*in.draws)[di].vertex_count) * isz;
                if (ce > ib_bytes) ib_bytes = ce;
            }
            if (ib_bytes < 4096u) ib_bytes = 65536u;
            if (ib_bytes > 2097152u) { ib_bytes = 2097152u; flags |= kMframeGeometryLimit; }
            add_gpu_range(dr.ib_gpu_va, ib_bytes);
        }
        uint32_t vm = dr.vb_valid_mask;
        while (vm != 0) {
            const uint32_t s = static_cast<uint32_t>(__builtin_ctz(vm));
            vm &= vm - 1u;
            if (s < 8u && dr.vb_gpu_va[s] != 0) {
                uint64_t vb_sz = dr.has_vb_limits ? dr.vb_limit_bytes[s] : 0ull;
                if (vb_sz == 0) vb_sz = 65536u;
                if (vb_sz > 2097152u) { vb_sz = 2097152u; flags |= kMframeGeometryLimit; }
                add_gpu_range(dr.vb_gpu_va[s], vb_sz);
            }
        }
    }
    std::vector<ComputeDispatchPacket> clean_comps;
    if (in.computes) {
        clean_comps = *in.computes;
        for (auto& c : clean_comps) {
            add_shader(c.code_va);
            add_gpu_range(c.indirect_gpu_va, 12);
            if (c.tic_pool_va >= 0x100000ull && seen_tic_pool.insert(c.tic_pool_va).second) {
                add_gpu_range(c.tic_pool_va, 512ull * 1024);
            }
            if (c.tsc_pool_va >= 0x100000ull && seen_tsc_pool.insert(c.tsc_pool_va).second) {
                add_gpu_range(c.tsc_pool_va, 128ull * 1024);
            }
            for (uint32_t b = 0; b < 8u; ++b) {
                if ((c.cbuf_mask & (1u << b)) && c.guest_cbuf_va[b] != 0) {
                    const uint32_t sz = c.cbuf_size[b] ? c.cbuf_size[b] : 4096u;
                    add_gpu_range(c.guest_cbuf_va[b], sz > 65536u ? 65536u : sz);
                }
            }
            c.pipeline_id = 0;
            std::memset(c.bound_tex, 0, sizeof(c.bound_tex));
            std::memset(c.bound_sampler, 0, sizeof(c.bound_sampler));
            for (uint32_t i = 0; i < kMaxShaderBindings; ++i) { c.bound_rt_slot[i] = -1; c.bound_vol_slot[i] = -1; }
            std::memset(c.bound_ssbo_va, 0, sizeof(c.bound_ssbo_va));
            std::memset(c.bound_ssbo_sz, 0, sizeof(c.bound_ssbo_sz));
        }
    }

    if (in.gpu_copies) {
        for (const auto& copy : *in.gpu_copies) {
            if (copy.kind == GpuCopyKind::DmaBufferCopy) add_gpu_range(copy.src_va, copy.copy_bytes);
        }
    }
    auto add_texture = [&](uint64_t va, uint64_t bytes) {
        if (bytes > max_page_bytes) {
            flags |= kMframePageLimit;
            return;
        }
        add_gpu_range(va, bytes);
    };
    for (const auto& range : in.texture_ranges) add_texture(range.first, range.second);
    if (in.reads) {
        for (const auto& [va, bytes] : in.reads->MissingTextures()) add_texture(va, bytes);
    }

    // Include handle-program, indirect-pointer, high descriptor and compute
    // table lookups made while the guest was frozen for this frame.
    if (in.reads) {
        in.reads->Visit([&](uint64_t va) { page_set.insert(va); });
        if (page_set.size() > max_pages) return false;
    }

    // Sort page addresses for better zstd compression
    std::vector<uint64_t> sorted_pages(page_set.begin(), page_set.end());
    std::sort(sorted_pages.begin(), sorted_pages.end());

    // Serialize DrawResources in the legacy 1648-byte MframeDrawResourcesV1 wire format
    // (clearing host buffer offsets when not preserving vertex slices).
    const bool sanitize_host = (!in.extended && in.vertex_slices.empty());
    const size_t dres_count = in.draw_res->size();

    MframeHeader hdr{};
    hdr.frame_num = in.frame_num;
    hdr.present_rt_va = in.present_rt_va;
    hdr.shown_w = in.shown_w;
    hdr.shown_h = in.shown_h;
    hdr.flip_v = in.flip_v ? 1u : 0u;
    hdr.orig_ubo_base = in.orig_ubo_base;
    hdr.ubo_slot_start = in.ubo_slot_start;
    hdr.ubo_slice_bytes = (in.ubo_mapped && in.ubo_slice_bytes > 0) ? in.ubo_slice_bytes : 0ull;
    hdr.pass_count = static_cast<uint32_t>(in.passes->size());
    hdr.draw_count = static_cast<uint32_t>(in.draws->size());
    hdr.dres_count = static_cast<uint32_t>(dres_count);
    hdr.comp_count = in.computes ? static_cast<uint32_t>(in.computes->size()) : 0u;
    hdr.copy_count = in.gpu_copies ? static_cast<uint32_t>(in.gpu_copies->size()) : 0u;
    hdr.gmmu_count = static_cast<uint32_t>(in.gmmu_count);
    hdr.page_count = static_cast<uint32_t>(sorted_pages.size());
    const size_t patch_stride = sizeof(MframeSsboPatch) + (in.extended ? sizeof(MframeBufferInfo) : 0u);
    size_t patch_bytes = 0;
    for (const auto& b : in.buffers) {
        if (!b.data || !b.size) return false;
        if (!in.extended && (hdr.ssbo_patch_count == 65536u || patch_bytes + patch_stride + b.size > (192ull << 20))) {
            flags |= kMframeBufferLimit;
            break;
        }
        patch_bytes += patch_stride + b.size;
        ++hdr.ssbo_patch_count;
    }
    if (!in.vertex_slices.empty()) {
        if (in.vertex_slices.size() > 65536u) return false;
        hdr.version = 3;
        hdr.vertex_slices = static_cast<uint32_t>(in.vertex_slices.size());
        for (const auto& b : in.vertex_slices) {
            if (!b.data || !b.size || b.size > (512ull << 20) || b.gpu_va > (512ull << 20) - b.size) return false;
            patch_bytes += patch_stride + b.size;
        }
    }
    if (in.extended) {
        if (hdr.ssbo_patch_count > 327680 || flags) return false;
        hdr.version = 4;
    }
    hdr.flags = flags | (in.extended ? (kHasRtLayerStride | kHasF2iMode) : 0u);
    MframeTail tail{};
    if (in.inline_data) tail.inline_bytes = static_cast<uint32_t>(in.inline_data->size());
    if (in.occ.spans) tail.span_count = static_cast<uint32_t>(in.occ.spans->size());
    if (in.occ.queries) tail.query_count = static_cast<uint32_t>(in.occ.queries->size());

    // Streamed straight into the compressed output: a raw copy plus a worst-case output buffer needed
    // about 300 MiB of heap, more than a loaded title leaves free.
    const size_t pass_bytes = in.passes->size() * sizeof(PassBatch);
    const size_t draw_bytes = in.draws->size() * sizeof(DrawPacket);
    const size_t dres_bytes = dres_count * sizeof(MframeDrawResourcesV1);
    const size_t comp_bytes = clean_comps.size() * sizeof(ComputeDispatchPacket);
    const size_t copy_bytes = (in.gpu_copies ? in.gpu_copies->size() : 0u) * sizeof(GpuCopyPacket);
    const size_t gmmu_bytes = (in.gmmu_maps ? in.gmmu_count : 0u) * sizeof(GmmuTable::MapEntry);
    const size_t raw_size = sizeof(hdr) + pass_bytes + draw_bytes + dres_bytes + comp_bytes + copy_bytes + gmmu_bytes +
                            static_cast<size_t>(hdr.ubo_slice_bytes) +
                            sorted_pages.size() * (sizeof(MframePageRecord) + 4096u) + patch_bytes +
                            sizeof(tail) + tail.inline_bytes + tail.span_count * sizeof(OccSpan) +
                            tail.query_count * sizeof(OcclusionQueryOp);
    if (raw_size > (in.extended ? (2ull << 30) : (1ull << 30))) return false;
    ZSTD_CCtx* cctx = ZSTD_createCCtx();
    if (cctx == nullptr) return false;
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, 1);
    ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 1);
    ZSTD_CCtx_setPledgedSrcSize(cctx, raw_size); // the loader sizes its buffer from the frame header
    out_zstd->clear();
    size_t zsz = 0;
    bool zok = true;
    constexpr size_t chunk_size = 1u << 20;
    const size_t output_limit = in.extended ? (3ull << 30) : ((in.send_chunk ? 768u : 192u) << 20);
    size_t used = 0;
    auto flush_chunk = [&] {
        if (!used || !zok) return;
        auto& chunk = out_zstd->back();
        if (in.send_chunk) {
            zok = in.send_chunk(in.chunk_user, in.request, chunk.data(), used);
        } else {
            chunk.resize(used);
        }
        used = 0;
    };
    auto put = [&](const void* p, size_t n, ZSTD_EndDirective mode) {
        ZSTD_inBuffer zin{p, n, 0};
        for (size_t left = 1; zok && (zin.pos < zin.size || (mode == ZSTD_e_end && left != 0));) {
            if (zsz >= output_limit) { zok = false; return; }
            if (out_zstd->empty() || (!in.send_chunk && out_zstd->size() == zsz / chunk_size)) {
                out_zstd->emplace_back(chunk_size);
            }
            ZSTD_outBuffer zout{out_zstd->back().data(), chunk_size, used};
            left = ZSTD_compressStream2(cctx, &zout, &zin, mode);
            zok = !ZSTD_isError(left);
            zsz += zout.pos - used;
            used = zout.pos;
            if (used == chunk_size) flush_chunk();
        }
    };
    put(&hdr, sizeof(hdr), ZSTD_e_continue);
    put(in.passes->data(), pass_bytes, ZSTD_e_continue);
    put(in.draws->data(), draw_bytes, ZSTD_e_continue);
    {
        MframeDrawResourcesV1 v1{};
        for (size_t di = 0; zok && di < dres_count; ++di) {
            PackDrawResourcesV1((*in.draw_res)[di], sanitize_host, v1);
            put(&v1, sizeof(v1), ZSTD_e_continue);
        }
    }
    put(clean_comps.data(), comp_bytes, ZSTD_e_continue);
    if (copy_bytes != 0) put(in.gpu_copies->data(), copy_bytes, ZSTD_e_continue);
    if (gmmu_bytes != 0) put(in.gmmu_maps, gmmu_bytes, ZSTD_e_continue);
    if (hdr.ubo_slice_bytes > 0) put(in.ubo_mapped + in.ubo_slot_start, static_cast<size_t>(hdr.ubo_slice_bytes), ZSTD_e_continue);
    // Decompress cold sources at most once per 64 KiB unit. Do not fault them back into DM.
    std::vector<uint8_t> scratch(65536);
    for (size_t i = 0; zok && i < sorted_pages.size();) {
        const uint64_t start = sorted_pages[i];
        size_t end = i + 1;
        while (end < sorted_pages.size() && sorted_pages[end] == sorted_pages[end - 1] + 4096 &&
               (sorted_pages[end] >> 16) == (start >> 16)) ++end;
        const uint8_t* src = in.fastmem_base + start;
        if (in.read_guest) src = in.read_guest(src, (end - i) * 4096, scratch.data(), in.translate_user);
        if (!src) { zok = false; break; }
        for (; i < end; ++i) {
            MframePageRecord pr{sorted_pages[i]};
            put(&pr, sizeof(pr), ZSTD_e_continue);
            put(src + (pr.cpu_va - start), 4096u, ZSTD_e_continue);
        }
    }
    for (uint32_t i = 0; zok && i < hdr.ssbo_patch_count; ++i) {
        const auto& b = in.buffers[i];
        MframeSsboPatch patch{b.gpu_va, b.size, b.flags};
        put(&patch, sizeof(patch), ZSTD_e_continue);
        if (in.extended) {
            const MframeBufferInfo info{b.pool_offset, MframeChecksum(b.data, b.size)};
            put(&info, sizeof(info), ZSTD_e_continue);
        }
        put(b.data, b.size, ZSTD_e_continue);
    }
    put(&tail, sizeof(tail), ZSTD_e_continue);
    if (tail.inline_bytes) put(in.inline_data->data(), tail.inline_bytes, ZSTD_e_continue);
    if (tail.span_count) put(in.occ.spans->data(), tail.span_count * sizeof(OccSpan), ZSTD_e_continue);
    if (tail.query_count) put(in.occ.queries->data(), tail.query_count * sizeof(OcclusionQueryOp), ZSTD_e_continue);
    for (const auto& b : in.vertex_slices) {
        MframeSsboPatch patch{b.gpu_va, b.size, b.flags};
        put(&patch, sizeof(patch), ZSTD_e_continue);
        if (in.extended) {
            const MframeBufferInfo info{b.pool_offset, MframeChecksum(b.data, b.size)};
            put(&info, sizeof(info), ZSTD_e_continue);
        }
        put(b.data, b.size, ZSTD_e_continue);
    }
    put(nullptr, 0, ZSTD_e_end);
    flush_chunk();
    ZSTD_freeCCtx(cctx);
    if (!zok) {
        out_zstd->clear();
        return false;
    }
    if (in.send_chunk) out_zstd->clear();
    const double ms = static_cast<double>(platform::NowNs() - t0) / 1e6;
    platform::Log("mframe: captured f%llu (%u passes, %u draws, %u pages, %zu KiB ubo) -> raw=%.1f MiB zstd=%.1f MiB in %.1f ms",
                  static_cast<unsigned long long>(hdr.frame_num), hdr.pass_count, hdr.draw_count,
                  hdr.page_count, static_cast<size_t>(hdr.ubo_slice_bytes >> 10),
                  static_cast<double>(raw_size) / (1024.0 * 1024.0),
                  static_cast<double>(zsz) / (1024.0 * 1024.0), ms);
    return true;
}

bool CaptureMframeToBuffer(const MframeCaptureInput& in, std::vector<uint8_t>* out, size_t max_page_bytes) {
    if (!out) return false;
    out->clear();
    std::vector<std::vector<uint8_t>> chunks;
    if (!CaptureMframeChunks(in, &chunks, max_page_bytes)) return false;
    for (const auto& chunk : chunks) out->insert(out->end(), chunk.begin(), chunk.end());
    return true;
}

static bool LoadCore(const uint8_t* data, size_t size, MframeData* out, bool extended) {
    if (!data || size == 0 || !out) return false;
    const unsigned long long raw_sz = ZSTD_getFrameContentSize(data, size);
    if (raw_sz == ZSTD_CONTENTSIZE_ERROR || raw_sz == ZSTD_CONTENTSIZE_UNKNOWN || raw_sz < sizeof(MframeHeader) || raw_sz > (extended ? (2ull << 30) : (1ull << 30))) {
        return false;
    }
    std::vector<uint8_t> raw(static_cast<size_t>(raw_sz));
    const size_t dsz = ZSTD_decompress(raw.data(), raw.size(), data, size);
    if (ZSTD_isError(dsz) || dsz != raw.size()) return false;

    size_t pos = 0;
    if (!ReadBytes(raw.data(), raw.size(), pos, &out->hdr, sizeof(out->hdr))) return false;
    const auto& h = out->hdr;
    if (std::memcmp(h.magic, "MFRAME01", 8) != 0 || (extended ? h.version != 4 : (h.version < 1 || h.version > 3)) ||
        h.draw_count != h.dres_count || h.ssbo_patch_count > (extended ? 327680u : 65536u) || h.vertex_slices > 65536 ||
        h.gmmu_count > GmmuTable::kMaxMaps ||
        (h.version < 3 && h.vertex_slices != 0)) return false;

    auto read_array = [&](auto& vec, size_t count) {
        if (count > (raw.size() - pos) / sizeof(vec[0])) return false;
        vec.resize(count);
        return ReadBytes(raw.data(), raw.size(), pos, vec.data(), count * sizeof(vec[0]));
    };
    static_assert(sizeof(MframeData::Page) == sizeof(MframePageRecord) + 4096);
    std::vector<MframeDrawResourcesV1> raw_dres;
    if (!read_array(out->passes, h.pass_count) || !read_array(out->draws, h.draw_count) ||
        !read_array(raw_dres, h.dres_count) || !read_array(out->computes, h.comp_count) ||
        !read_array(out->gpu_copies, h.copy_count) || !read_array(out->gmmu_maps, h.gmmu_count) ||
        !read_array(out->ubo_slice, h.ubo_slice_bytes) || !read_array(out->pages, h.page_count)) return false;
    if (!extended || !(h.flags & kHasRtLayerStride)) {
        for (auto& pass : out->passes) pass.rt_layer_stride = 0;
    } else {
        out->hdr.flags &= ~kHasRtLayerStride;
    }
    if (!extended || !(h.flags & kHasF2iMode)) {
        for (auto& res : raw_dres) res.f2i_nan_indefinite = 0;
    } else {
        out->hdr.flags &= ~kHasF2iMode;
        for (const auto& res : raw_dres) if (res.f2i_nan_indefinite > 1) return false;
    }
    out->arenas.Reset();
    out->arenas.Reserve();
    out->draw_res.resize(raw_dres.size());
    DrawRenderState* prev_state = nullptr;
    DrawCbufBlock* prev_cbuf = nullptr;
    for (size_t di = 0; di < raw_dres.size(); ++di) {
        const DrawPacket* cur_d = (di < out->draws.size()) ? &out->draws[di] : nullptr;
        const DrawPacket* prev_d = (di > 0u && di - 1u < out->draws.size()) ? &out->draws[di - 1u] : nullptr;
        const MframeDrawResourcesV1* prev_in = (di > 0u) ? &raw_dres[di - 1u] : nullptr;
        UnpackDrawResourcesV1(raw_dres[di], static_cast<uint32_t>(di), cur_d, prev_d, prev_in,
                              out->arenas, prev_state, prev_cbuf, out->draw_res[di]);
    }
    auto read_patches = [&](auto& list, uint32_t count) {
        list.resize(count);
        for (auto& b : list) {
            MframeSsboPatch patch{};
            if (!ReadBytes(raw.data(), raw.size(), pos, &patch, sizeof(patch)) || !patch.size ||
                patch.gpu_va + patch.size < patch.gpu_va ||
                (extended && !ReadBytes(raw.data(), raw.size(), pos, &b.info, sizeof(b.info))) ||
                !read_array(b.data, patch.size) ||
                (extended && b.info.checksum != MframeChecksum(b.data.data(), b.data.size()))) return false;
            b.gpu_va = patch.gpu_va;
            b.flags = patch.reserved;
        }
        return true;
    };
    MframeTail tail{};
    return read_patches(out->ssbo_patches, h.ssbo_patch_count) &&
           (h.version == 1 || ReadBytes(raw.data(), raw.size(), pos, &tail, sizeof(tail))) &&
           read_array(out->inline_data, tail.inline_bytes) && read_array(out->spans, tail.span_count) &&
           read_array(out->queries, tail.query_count) && read_patches(out->vertex_slices, h.vertex_slices) &&
           pos == raw.size();
}

// The directory is interleaved with each resource so cancellation needs no backpatching.
// Neither the size nor the count of historical images has to be predicted at frame start.
namespace {
constexpr char kStreamMagic[8] = {'M','F','R','A','M','E','0','4'};
enum SectionType : uint32_t { History = 1, Core, Bindings, Output, Probes, Texture, Stripe, End };
struct SectionHeader {
    uint32_t type, sequence, metadata, bytes;
    uint64_t checksum;
};
struct StreamEnd { uint64_t frame, capture_ns, directory_hash; };
constexpr size_t kTransferBytes = 1u << 20;
constexpr size_t kStreamLimit = 20ull << 30; // bounded decoder for the 16 GiB guest + device data
constexpr size_t kMaxRecord = 16u << 20;
constexpr uint32_t kBindingSourceVersion = 1;
constexpr size_t kReferencePixels = 1920u * 1080u;
bool ReferenceFormat(VkFormat fmt) {
    return fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_R8G8B8A8_UNORM;
}
uint64_t NextHash(uint64_t hash, uint64_t word) {
    return (hash ^ word) * 0x9e3779b185ebca87ull;
}
} // namespace

uint64_t MframeChecksum(const void* data, size_t size) {
    const auto* ptr = static_cast<const uint8_t*>(data);
    uint64_t hash = 0xcbf29ce484222325ull ^ size;
    while (size >= 8) {
        uint64_t word;
        std::memcpy(&word, ptr, 8);
        hash = NextHash(hash, word);
        ptr += 8;
        size -= 8;
    }
    while (size--) hash = NextHash(hash, *ptr++);
    return hash;
}

MframeStream::~MframeStream() { ZSTD_freeCCtx(static_cast<ZSTD_CCtx*>(ctx_)); }

bool MframeStream::Begin(const MframeCaptureInput& input) {
    if (ctx_) return false;
    start_ = platform::NowNs();
    frame_ = input.frame_num;
    request_ = input.request;
    send_ = input.send_chunk;
    user_ = input.chunk_user;
    auto* z = ZSTD_createCCtx();
    ctx_ = z;
    return z && !ZSTD_isError(ZSTD_CCtx_setParameter(z, ZSTD_c_compressionLevel, 1)) &&
           !ZSTD_isError(ZSTD_CCtx_setParameter(z, ZSTD_c_checksumFlag, 1)) &&
           Put(kStreamMagic, sizeof(kStreamMagic));
}

bool MframeStream::Flush() {
    if (!used_) return true;
    if (send_) {
        if (!send_(user_, request_, chunks_.back().data(), used_)) return false;
    } else {
        chunks_.back().resize(used_);
    }
    total_ += used_;
    used_ = 0;
    return true;
}

bool MframeStream::Put(const void* bytes, size_t size) {
    auto* in = static_cast<const uint8_t*>(bytes);
    if (total_ + used_ > kStreamLimit || size > kStreamLimit - total_ - used_) return false;
    while (size) {
        if (chunks_.empty() || (!send_ && !used_)) chunks_.emplace_back(kTransferBytes);
        const size_t n = std::min(kTransferBytes - used_, size);
        std::memcpy(chunks_.back().data() + used_, in, n);
        in += n;
        used_ += n;
        size -= n;
        if (used_ == kTransferBytes && !Flush()) return false;
    }
    return true;
}

bool MframeStream::Section(uint32_t type, const void* meta, size_t meta_size, const void* data, size_t size) {
    if (!ctx_ || meta_size > 4096 || size > kMaxRecord || (size && !data)) return false;
    const SectionHeader h{type, count_++, static_cast<uint32_t>(meta_size), static_cast<uint32_t>(size),
                          NextHash(MframeChecksum(meta, meta_size), MframeChecksum(data, size))};
    checksum_ = NextHash(checksum_, MframeChecksum(&h, sizeof(h)));
    if (!Put(&h, sizeof(h)) || !Put(meta, meta_size)) return false;
    if (!size) return true;
    auto* z = static_cast<ZSTD_CCtx*>(ctx_);
    if (ZSTD_isError(ZSTD_CCtx_setPledgedSrcSize(z, size))) return false;
    ZSTD_inBuffer input{data, size, 0};
    do {
        if (chunks_.empty() || (!send_ && !used_)) chunks_.emplace_back(kTransferBytes);
        ZSTD_outBuffer output{chunks_.back().data(), kTransferBytes, used_};
        const size_t left = ZSTD_compressStream2(z, &output, &input, ZSTD_e_end);
        if (ZSTD_isError(left) || total_ + output.pos > kStreamLimit) return false;
        used_ = output.pos;
        if (used_ == kTransferBytes && !Flush()) return false;
        if (!left) break;
    } while (true);
    return input.pos == size;
}

bool MframeStream::SaveHistory(void* user, const ImageHistory& h, const uint8_t* data, size_t size) {
    return ValidateImageHistory(h, size) &&
           static_cast<MframeStream*>(user)->Section(History, &h, sizeof(h), data, size);
}

bool MframeStream::SaveStripe(void* user, const ImageHistory& h, uint8_t* data, size_t size) {
    return static_cast<MframeStream*>(user)->Section(Stripe, &h, sizeof(h), data, size);
}

bool MframeStream::SaveTexture(const MframeTexture& texture, const uint8_t* resident) {
    return Section(Texture, &texture, sizeof(texture), resident, resident ? texture.image.layers : 0);
}

bool MframeStream::SaveCore(MframeCaptureInput& input) {
    if (!Section(Core, nullptr, 0, nullptr, 0)) return false;
    input.extended = true;
    input.send_chunk = [](void* stream, uint32_t, const uint8_t* data, size_t size) {
        return static_cast<MframeStream*>(stream)->Put(data, size);
    };
    input.chunk_user = this;
    std::vector<std::vector<uint8_t>> chunks;
    const bool ok = CaptureMframeChunks(input, &chunks, 1ull << 30);
    input.send_chunk = send_;
    input.chunk_user = user_;
    if (!ok) return false;
    return Section(Bindings, &kBindingSourceVersion, sizeof(kBindingSourceVersion),
                   input.bindings.data(), input.bindings.size() * sizeof(MframeBinding));
}

bool MframeStream::SaveOutput(const uint32_t* rgba, VkFormat format, const std::vector<MframeProbe>& probes) {
    return rgba && ReferenceFormat(format) &&
           Section(Output, &format, sizeof(format), rgba, kReferencePixels * 4) &&
           Section(Probes, nullptr, 0, probes.data(), probes.size() * sizeof(MframeProbe));
}

bool MframeStream::Finish() {
    const StreamEnd end{frame_, platform::NowNs() - start_, checksum_};
    if (!Section(End, &end, sizeof(end), nullptr, 0) || !Flush()) return false;
    if (send_) chunks_.clear();
    platform::Log("mframe: v4 f%llu records=%u wire=%.2f MiB capture=%.1f ms",
                  static_cast<unsigned long long>(frame_), count_, total_ / 1048576., end.capture_ns / 1e6);
    return true;
}

namespace {
bool ValidateTexture(const MframeTextureData& tex) {
    const auto& desc = tex.descriptor;
    const auto& t = desc.image;
    if (!desc.width || !desc.height || !t.gpu_va || !desc.view_mips ||
        desc.base_mip >= t.mips || desc.view_mips > t.mips - desc.base_mip ||
        desc.view_type > VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ||
        desc.components.r > VK_COMPONENT_SWIZZLE_A || desc.components.g > VK_COMPONENT_SWIZZLE_A ||
        desc.components.b > VK_COMPONENT_SWIZZLE_A || desc.components.a > VK_COMPONENT_SWIZZLE_A ||
        (!tex.resident.empty() && (tex.resident.size() != t.layers ||
         std::any_of(tex.resident.begin(), tex.resident.end(), [](uint8_t r) { return r > 1; })))) return false;
    size_t i = 0;
    return ForEachTextureHistoryChunk(t, tex.resident.empty() ? nullptr : tex.resident.data(),
        [&](const ImageHistory& expected, size_t n) {
            if (i == tex.stripes.size()) return false;
            const auto& stripe = tex.stripes[i++];
            return std::memcmp(&expected, &stripe.header, sizeof(expected)) == 0 && n == stripe.data.size();
        }) && i == tex.stripes.size();
}

bool ReadStream(const uint8_t* data, size_t size, MframeData* frame) {
    struct DecoderDeleter { void operator()(ZSTD_DCtx* d) const { ZSTD_freeDCtx(d); } };
    std::unique_ptr<ZSTD_DCtx, DecoderDeleter> decoder(ZSTD_createDCtx());
    if (!decoder) return false;
    size_t offset = sizeof(kStreamMagic), decoded = 0;
    uint64_t checksum = 0;
    uint32_t phase = History;
    for (uint32_t seq = 0; offset < size && seq < (1u << 20); ++seq) {
        SectionHeader h{};
        if (!ReadBytes(data, size, offset, &h, sizeof(h)) || h.sequence != seq ||
            h.metadata > 4096 || h.metadata > size - offset || h.bytes > kMaxRecord ||
            h.bytes > kStreamLimit - decoded) return false;
        const uint8_t* meta = data + offset;
        offset += h.metadata;
        decoded += h.bytes;
        const uint8_t* compressed = data + offset;
        size_t compressed_size = 0;
        if (h.bytes || h.type == Core) {
            compressed_size = ZSTD_findFrameCompressedSize(compressed, size - offset);
            if (ZSTD_isError(compressed_size) || compressed_size > size - offset) return false;
            offset += compressed_size;
        }
        auto decode = [&](auto& payload) {
            if (h.bytes % sizeof(payload[0])) return false;
            payload.resize(h.bytes / sizeof(payload[0]));
            if (h.bytes && (ZSTD_getFrameContentSize(compressed, compressed_size) != h.bytes ||
                ZSTD_decompressDCtx(decoder.get(), payload.data(), h.bytes, compressed, compressed_size) != h.bytes)) return false;
            return h.checksum == NextHash(MframeChecksum(meta, h.metadata), MframeChecksum(payload.data(), h.bytes));
        };
        if (!h.bytes && h.checksum != NextHash(MframeChecksum(meta, h.metadata), MframeChecksum(nullptr, 0))) return false;
        switch (h.type) {
        case History:
        case Stripe: {
            if (h.metadata != sizeof(ImageHistory) || !h.bytes || h.bytes > kImageHistoryChunkBytes) return false;
            if (h.type == History ? phase != History : (phase != Texture || frame->textures.empty())) return false;
            auto& record = h.type == History ? frame->history.emplace_back() : frame->textures.back().stripes.emplace_back();
            std::memcpy(&record.header, meta, sizeof(record.header));
            if (!decode(record.data)) return false;
            break;
        }
        case Core:
            if (phase != History || h.metadata || h.bytes || !ValidateImageHistorySequence(frame->history) ||
                !LoadCore(compressed, compressed_size, frame, true)) return false;
            phase = Bindings;
            break;
        case Bindings:
            if (phase != Bindings) return false;
            if (h.metadata == 0) {
                std::vector<MframeBindingSlot> legacy;
                if (!decode(legacy)) return false;
                frame->bindings.clear();
                frame->bindings.reserve(legacy.size());
                for (const auto& slot : legacy) frame->bindings.push_back({slot, 0});
            } else if (h.metadata != sizeof(kBindingSourceVersion) ||
                       std::memcmp(meta, &kBindingSourceVersion, sizeof(kBindingSourceVersion)) ||
                       !decode(frame->bindings)) return false;
            for (const auto& b : frame->bindings) {
                if (b.compute > 1 || b.index >= (b.compute ? frame->computes.size() : frame->draws.size()) ||
                    b.binding >= kMaxShaderBindings) return false;
            }
            phase = Output;
            break;
        case Output:
            if (phase != Output || h.metadata != sizeof(VkFormat) || h.bytes != kReferencePixels * 4) return false;
            std::memcpy(&frame->reference_format, meta, sizeof(VkFormat));
            if (!ReferenceFormat(frame->reference_format) || !decode(frame->reference)) return false;
            phase = Probes;
            break;
        case Probes:
            if (phase != Probes || h.metadata || !decode(frame->probes)) return false;
            phase = Texture;
            break;
        case Texture: {
            if ((phase != Texture && phase != Output) || h.metadata != sizeof(MframeTexture) || h.bytes > 2048 ||
                frame->textures.size() >= 16384 ||
                (!frame->textures.empty() && !ValidateTexture(frame->textures.back()))) return false;
            phase = Texture;
            auto& t = frame->textures.emplace_back();
            std::memcpy(&t.descriptor, meta, sizeof(t.descriptor));
            if (!decode(t.resident)) return false;
            break;
        }
        case End: {
            if ((phase != Texture && phase != Output) || h.metadata != sizeof(StreamEnd) || h.bytes || offset != size ||
                (!frame->textures.empty() && !ValidateTexture(frame->textures.back()))) return false;
            StreamEnd end{};
            std::memcpy(&end, meta, sizeof(end));
            frame->capture_ns = end.capture_ns;
            return end.frame == frame->hdr.frame_num && end.directory_hash == checksum;
        }
        default: return false;
        }
        checksum = NextHash(checksum, MframeChecksum(&h, sizeof(h)));
    }
    return false;
}
} // namespace

bool LoadMframeFromBuffer(const uint8_t* data, size_t size, MframeData* out) {
    if (!data || !out || size < sizeof(kStreamMagic) || size > kStreamLimit) return false;
    const uint64_t start = platform::NowNs();
    MframeData next;
    const bool ok = std::memcmp(data, kStreamMagic, sizeof(kStreamMagic)) == 0
        ? ReadStream(data, size, &next) : LoadCore(data, size, &next, false);
    if (!ok) return false;
    next.decompress_ms = (platform::NowNs() - start) / 1e6;
    *out = std::move(next);
    return true;
}

bool LoadMframeFromFile(const char* path, MframeData* out) {
    FILE* fp = std::fopen(path, "rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    const long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > (20l << 30)) {
        std::fclose(fp);
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    const size_t n = std::fread(buf.data(), 1, buf.size(), fp);
    std::fclose(fp);
    if (n != buf.size()) return false;
    return LoadMframeFromBuffer(buf.data(), buf.size(), out);
}

} // namespace mariachii::gpu
