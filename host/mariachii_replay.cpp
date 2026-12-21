// Native Linux Single-Frame Vulkan Replay Tool (`mariachii-replay`)
// Loads a `.mframe` captured live from PS5 Pro and replays the full Stage 2 ParallelRecorder
// pipeline locally on Linux Vulkan. Warm runs reuse the device and caches.

#include "gpu/gmmu_table.h"
#include "gpu/mframe.h"
#include "replay_diagnostics.h"
#include "cpu_dirty_tex_test.h"
#include "framegen_vk_test.h"
#include "replay_history_test.h"
#include "replay_targets.h"
#include <sys/wait.h>
#include <unistd.h>
#include "gpu/parallel_recorder.h"
#include "gpu/stage1_front.h"
#include "gpu/test_shaders.h"
#include "gpu/vk_context.h"
#include "platform/ps5/log.h"
#include "shader/lichii_sass_bridge.h"

#include <png.h>
#include <sys/mman.h>

#include <cstdio>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

using namespace mariachii;

// Keep compiled pipelines. A repeat of one frame has no dependency on its own output.
void gpu::ParallelRecorder::ResetReplayState(const uint8_t* fastmem, uint64_t (*translate)(uint64_t, void*), void* user) {
    CompleteSlotFence(0);
    CompleteSlotFence(1);
    for (uint32_t s = 1; s + 2 < kMaxRtSlots; ++s) if (rt_pool_[s].image) RetireRtSlot(s, 0);
    for (uint32_t s = kMaxRtSlots; s < kAllocatedRtSlots; ++s) if (rt_pool_[s].image) RetireRtSlot(s, 0);
    for (uint32_t s = 0; s < kMaxDepthSlots; ++s) if (depth_pool_[s].image) DestroyDepthSlot(s);
    for (uint32_t s = 0; s < kMaxVolSlots; ++s) if (vol_pool_[s].image) DestroyVolSlot(s);
    PurgeForSceneTransition(fastmem, translate, user);
    ResetSsboPoolSafe(fastmem, translate, user);
    wsi_frames_presented_ = 0;
}

namespace {

int TestFenceResults() {
    static unsigned attempts = 0;
    const auto retry = [](VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) -> VkResult {
        return ++attempts < 3 ? VK_TIMEOUT : VK_SUCCESS;
    };
    gpu::VkContext::WaitSubmitted(retry, VK_NULL_HANDLE, VK_NULL_HANDLE);
    if (attempts != 3) return 1;

    // The PS5 and Linux backends must never recycle a slot after device loss.
    const pid_t child = fork();
    if (child < 0) return 1;
    if (child == 0) {
        const auto lost = [](VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) -> VkResult {
            return VK_ERROR_DEVICE_LOST;
        };
        gpu::VkContext::WaitSubmitted(lost, VK_NULL_HANDLE, VK_NULL_HANDLE);
        std::_Exit(0);
    }
    int status = 0;
    return !(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 1);
}

bool WritePng(const char* path, const uint32_t* px, uint32_t w, uint32_t h, VkFormat fmt) {
    FILE* fp = std::fopen(path, "wb");
    if (!fp) return false;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!png || !info) {
        if (png) png_destroy_write_struct(&png, &info);
        std::fclose(fp);
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        std::fclose(fp);
        return false;
    }
    png_init_io(png, fp);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);

    const bool is_bgra = (fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_SRGB);
    std::vector<uint8_t> row(static_cast<size_t>(w) * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t* s = px + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t v = s[x];
            const uint8_t c0 = static_cast<uint8_t>(v & 0xFFu);
            const uint8_t c1 = static_cast<uint8_t>((v >> 8) & 0xFFu);
            const uint8_t c2 = static_cast<uint8_t>((v >> 16) & 0xFFu);
            row[x * 3u + 0u] = is_bgra ? c2 : c0;
            row[x * 3u + 1u] = c1;
            row[x * 3u + 2u] = is_bgra ? c0 : c2;
        }
        png_write_row(png, row.data());
    }
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    std::fclose(fp);
    return true;
}

static bool TestSourceHints() {
    constexpr uint64_t m = 1ull << 20;
    gpu::TextureCache::SourceHints hints;
    std::vector<std::pair<uint64_t, uint32_t>> seen;
    auto collect = [&](uint64_t cpu, uint32_t bytes) { seen.emplace_back(cpu, bytes); };
    hints.Add(1, m, 512, 512, 0x40, 2, false);
    hints.Add((1ull << 38) - 64, m, 512, 512, 0x40, 2, false);
    hints.Add(m, 64, 512, 512, 0x40, 2, false);
    hints.Add(m, m, 512, 512, 0xff, 2, false);
    hints.Publish(collect);
    if (!seen.empty()) return false;
    hints.Add(m, m, 512, 512, 0x40, 2, false);
    hints.Add(m, m, 512, 512, 0x40, 2, true);
    hints.Publish(collect);
    // Duplicates across batches, clipped mappings and a bounded per-lane budget.
    hints.Add(m, m, 512, 512, 0x40, 2, false);
    hints.Add(2*m, m/4, 2048, 2048, 0x01, 2, false);
    hints.Add(3*m, 3*m, 2048, 2048, 0x01, 2, false);
    hints.Add(4*m, m, 2048, 2048, 0x01, 2, false);
    hints.Add(5*m, m, 2048, 2048, 0x01, 2, false);
    hints.Publish(collect);
    return seen == decltype(seen){{m, m/4}, {2*m, m/4}, {3*m, m}, {4*m, m/2}};
}

int RunStage1SelfTest() {
    if (!TestSourceHints()) {
        std::fprintf(stderr, "self-test: texture source hints failed\n");
        return 1;
    }
    auto header = [](uint32_t method, uint32_t count, uint32_t subch = 0u) -> uint32_t {
        return (1u << 29) | ((count & 0x1FFFu) << 16) | ((subch & 7u) << 13) | (method & 0x1FFFu);
    };
    gpu::Stage1FrontEnd fe;
    fe.Init(nullptr, 256u);
    fe.BeginFrame(0);

    // Initialize semaphore at 0x10000 to 0 on channel 0.
    const uint32_t init_pb[] = {
        header(0x0004u, 4u, 0u), 0x00000000u, 0x00010000u, 0x00000000u, 0x00000002u,
    };
    fe.SelectChannel(0);
    fe.ProcessPushbuffer(init_pb, sizeof(init_pb) / sizeof(init_pb[0]), 0x18000ull);

    // Channel 1 acquires semaphore at 0x10000 == 1 before it is released -> must park.
    const uint32_t ch1_pb[] = {
        header(0x0004u, 4u, 0u), // GPFIFO semaphore A/B/C/D
        0x00000000u,
        0x00010000u,
        0x00000001u,
        0x00000001u, // ACQUIRE_EQUAL
        header(0x0004u, 4u, 0u), // Subsequent release to 0x10010 = 7 (must wait until resumed)
        0x00000000u,
        0x00010010u,
        0x00000007u,
        0x00000002u, // RELEASE
    };
    fe.SelectChannel(1);
    fe.ProcessPushbuffer(ch1_pb, sizeof(ch1_pb) / sizeof(ch1_pb[0]), 0x20000ull);
    if (!fe.HasParkedChannels()) {
        std::fprintf(stderr, "self-test FAIL: channel 1 did not park on unmet semaphore acquire\n");
        return 1;
    }

    // Channel 2 releases semaphore at 0x10000 = 1 -> must wake channel 1.
    const uint32_t ch2_pb[] = {
        header(0x0004u, 4u, 0u),
        0x00000000u,
        0x00010000u,
        0x00000001u,
        0x00000002u, // RELEASE
    };
    fe.SelectChannel(2);
    fe.ProcessPushbuffer(ch2_pb, sizeof(ch2_pb) / sizeof(ch2_pb[0]), 0x30000ull);
    fe.ResumeParkedChannels();
    if (fe.HasParkedChannels()) {
        std::fprintf(stderr, "self-test FAIL: channel 1 remained parked after channel 2 release\n");
        return 1;
    }
    fe.EndFrame();

    // Test NVC797_SET_MME_SHADOW_RAM_CONTROL (0x049) PASSTHROUGH/REPLAY + NVC797_MME_DMA_READ_FIFOED (0x158).
    {
        static uint8_t mem_page[4096]{};
        std::memset(mem_page, 0, sizeof(mem_page));
        const uint32_t init_w[2] = {1u, 0u};
        std::memcpy(mem_page, init_w, sizeof(init_w));
        gpu::Stage1FrontEnd fe2;
        fe2.Init(nullptr, 256u);
        fe2.SetGpuVaMapper(
            [](uint64_t gva, void*) -> uint8_t* {
                if (gva >= 0x200000ull && gva < 0x201000ull) return mem_page + (gva - 0x200000ull);
                return nullptr;
            },
            nullptr);
        fe2.BeginFrame(0);
        // Set RT0 = 0x300000 (128x128, RGBA8=0xD5), render_enable = FALSE (0x556=0), override = USE_RENDER_ENABLE (0x651=0).
        // Switch 0x049=2 (PASSTHROUGH), set 0x651=1 (ALWAYS_RENDER), emit ClearSurface + draw (must execute).
        // Switch 0x049=3 (REPLAY), write 0x651=1 (must restore 0 from shadow RAM), switch 0x049=1 (TRACK).
        // Switch RT0 = 0x310000 and emit ClearSurface (must be skipped because 0x651==0 && 0x556==0!).
        const uint32_t shadow_pb[] = {
            header(0x0200u, 5u), 0x00000000u, 0x00300000u, 128u, 128u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x0556u, 1u), 0x00000000u,
            header(0x0651u, 1u), 0x00000000u,
            header(0x0049u, 1u), 0x00000002u, // PASSTHROUGH
            header(0x0651u, 1u), 0x00000001u, // ALWAYS_RENDER (not tracked in shadow RAM)
            header(0x0674u, 1u), 0x0000003Cu, // ClearSurface RT0 RGBA -> executes!
            header(0x035Eu, 1u), 0x00000003u, // VertexCount = 3
            header(0x0586u, 1u), 0x00000004u, // DrawBegin (triangles)
            header(0x0585u, 1u), 0x00000000u, // DrawEnd -> executes!
            header(0x0049u, 1u), 0x00000003u, // REPLAY
            header(0x0651u, 1u), 0x00000001u, // replays saved 0 from shadow RAM!
            header(0x0049u, 1u), 0x00000001u, // TRACK_WITH_FILTER
            header(0x0200u, 2u), 0x00000000u, 0x00310000u,
            header(0x0674u, 1u), 0x0000003Cu, // ClearSurface RT0 RGBA -> must be SKIPPED!
            header(0x035Eu, 1u), 0x00000003u,
            header(0x0586u, 1u), 0x00000004u,
            header(0x0585u, 1u), 0x00000000u, // DrawEnd -> must also be SKIPPED!
        };
        fe2.ProcessPushbuffer(shadow_pb, sizeof(shadow_pb) / sizeof(shadow_pb[0]), 0x40000ull);
        fe2.EndFrame();
        const bool p1_cleared = (fe2.Passes().size() > 1u && fe2.Passes()[1].clear_on_load);
        if (fe2.Passes().empty() || !fe2.Passes()[0].clear_on_load || fe2.Passes()[0].rt_va != 0x300000ull ||
            p1_cleared || fe2.Draws().size() != 1u) {
            std::fprintf(stderr, "self-test FAIL: shadow RAM PASSTHROUGH/REPLAY failed (passes=%zu draws=%zu p1_clr=%d)\n",
                         fe2.Passes().size(), fe2.Draws().size(), p1_cleared ? 1 : 0);
            return 1;
        }
        // Test MME_DMA_READ_FIFOED (0x158) + op=7 inside an MME64 macro: reads 2 words from 0x200000,
        // emits 0x556 = (w0 ^ w1) != 0 ? 1 : 0 via XOR.
        uint32_t code[12]{};
        // i0: alu0 = ADD(LOAD0=param0, 0), out0_m = IMM0(5)=0x0158, out0_e = ALU0(1)
        gpu::Mme64Interpreter::EncodeInsn(code + 0, false, 0, 1, 28, 24, 0x0158u, 5, 1);
        // i1: alu0 = op 7 (EXTENDED)
        gpu::Mme64Interpreter::EncodeInsn(code + 3, false, 7, 24, 24, 24, 0, 0, 0);
        // i2 (end=true): alu0 = XOR(LOAD0=28, LOAD1=29) -> r2; out0_m = IMM0(5)=0x0556, out0_e = ALU0(1)
        gpu::Mme64Interpreter::EncodeInsn(code + 6, true, 15, 2, 28, 29, 0x0556u, 5, 1);
        // i3 (delay slot): NOP
        gpu::Mme64Interpreter::EncodeInsn(code + 9, false, 0, 24, 24, 24, 0, 0, 0);
        const uint32_t pos[1] = {0u};
        uint32_t be_code[12]{};
        for (uint32_t k = 0; k < 4u; ++k) {
            be_code[k * 3 + 0] = code[k * 3 + 2];
            be_code[k * 3 + 1] = code[k * 3 + 1];
            be_code[k * 3 + 2] = code[k * 3 + 0];
        }
        fe2.RestoreGraphicsMacros(be_code, 12u, pos, 1u);
        fe2.BeginFrame(1);
        const uint32_t dma_pb1[] = {
            header(0x0200u, 5u), 0x00000000u, 0x00320000u, 128u, 128u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x0651u, 1u), 0x00000000u,
            header(0x0154u, 2u), 0x00000000u, 0x00200000u,
            header(0x0E00u, 1u), 0x00000002u, // macro 0: reads [1, 0] -> 1^0=1 -> 0x556=1!
            header(0x0674u, 1u), 0x0000003Cu, // ClearSurface -> executes!
            header(0x035Eu, 1u), 0x00000003u,
            header(0x0586u, 1u), 0x00000004u,
            header(0x0585u, 1u), 0x00000000u, // DrawEnd -> executes!
            // Release semaphore at 0x200000 = 0 so [0, 0] -> 0^0=0 -> 0x556=0!
            header(0x0004u, 4u), 0x00000000u, 0x00200000u, 0x00000000u, 0x00000002u,
            header(0x0E00u, 1u), 0x00000002u, // macro 0: reads [0, 0] -> 0^0=0 -> 0x556=0!
            header(0x0200u, 2u), 0x00000000u, 0x00330000u,
            header(0x0674u, 1u), 0x0000003Cu, // ClearSurface -> must be SKIPPED!
            header(0x035Eu, 1u), 0x00000003u,
            header(0x0586u, 1u), 0x00000004u,
            header(0x0585u, 1u), 0x00000000u, // DrawEnd -> must also be SKIPPED!
        };
        fe2.ProcessPushbuffer(dma_pb1, sizeof(dma_pb1) / sizeof(dma_pb1[0]), 0x50000ull);
        fe2.EndFrame();
        const bool dma_p1_cleared = (fe2.Passes().size() > 1u && fe2.Passes()[1].clear_on_load);
        if (fe2.Passes().empty() || !fe2.Passes()[0].clear_on_load || fe2.Passes()[0].rt_va != 0x320000ull ||
            dma_p1_cleared || fe2.Draws().size() != 1u) {
            std::fprintf(stderr, "self-test FAIL: MME_DMA_READ_FIFOED conditional clear failed (passes=%zu draws=%zu p1_clr=%d)\n",
                         fe2.Passes().size(), fe2.Draws().size(), dma_p1_cleared ? 1 : 0);
            return 1;
        }
    }

    // Repeated probes may cache a miss in the report table, but the CPU
    // mapping and mirrored region classification can change independently.
    {
        struct Memory {
            uint32_t words[2][4]{};
            unsigned bank = 0;
            bool mirror = false;
        } mem;
        auto parser = std::make_unique<gpu::Stage1FrontEnd>();
        parser->Init(nullptr, 256);
        parser->SetGpuVaMapper([](uint64_t addr, void* p) -> uint8_t* {
            auto& m = *static_cast<Memory*>(p);
            if (addr < 0x400000u || addr >= 0x400010u) return nullptr;
            return reinterpret_cast<uint8_t*>(m.words[m.bank]) + (addr - 0x400000u);
        }, &mem);
        parser->SetSemFirstPageCallback([](uint64_t addr, void* p) {
            return addr == 0x400008u && static_cast<Memory*>(p)->mirror;
        }, &mem);
        parser->BeginFrame(1);
        for (uint32_t ch = 0; ch < 3; ++ch) {
            parser->SelectChannel(1 + ch);
            const uint32_t wait[] = {header(4u, 4u), 0u, 0x400000u + 4 * ch, 7u, 0x1001u,
                                     header(4u, 4u), 0u, 0x420000u + 4 * ch, 13u, 2u};
            parser->ProcessPushbuffer(wait, std::size(wait), 0x800000u);
        }
        auto check = [&](unsigned pending) {
            for (int i = 0; i < 256; ++i) parser->ResumeParkedChannels();
            for (unsigned i = 0; i < 3; ++i) {
                parser->SelectChannel(1 + i);
                if (parser->CurrentChannelParked() != ((pending & (1u << i)) != 0u)) return false;
            }
            return parser->HasParkedChannels() == (pending != 0u);
        };
        if (!check(7u)) return 1;
        mem.words[0][1] = 7;
        if (!check(5u)) return 1;
        mem.words[1][0] = 7;
        mem.bank = 1;
        if (!check(4u)) return 1;
        parser->SelectChannel(4);
        const uint32_t report[] = {header(4u, 4u), 0u, 0x401008u, 7u, 2u};
        parser->ProcessPushbuffer(report, std::size(report), 0x800040u);
        if (!check(4u)) return 1;
        mem.mirror = true;
        if (!check(0u)) return 1;
        parser->EndFrame();
    }
    // 3. Cross-channel ACQUIRE_EQUAL must park even when the semaphore has never been GPU-released yet
    //    (guest RAM != want) AND must survive 1500+ unique query releases without sem_table_ eviction.
    {
        static uint8_t s_sync_mem[65536]{};
        std::memset(s_sync_mem, 0, sizeof(s_sync_mem));
        gpu::Stage1FrontEnd fe3;
        fe3.Init(nullptr, 256);
        fe3.SetGpuVaMapper([](uint64_t gva, void*) -> uint8_t* {
            if (gva >= 0x400000ull && gva < 0x410000ull) return s_sync_mem + (gva - 0x400000ull);
            return nullptr;
        }, nullptr);
        fe3.BeginFrame(1);
        // Channel 2 arrives first and waits on 0x400000 == 0x42 (guest RAM is 0 -> must park!)
        fe3.SelectChannel(2);
        const uint32_t ch2_pb[] = {
            header(0x0004u, 4u), 0x00000000u, 0x00400000u, 0x00000042u, 0x00001001u, // ACQUIRE_EQ
            header(0x0200u, 5u), 0x00000000u, 0x00520000u, 64u, 64u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u,
            header(0x0586u, 1u), 0x00000004u,
            header(0x0585u, 1u), 0x00000000u, // Draw on 0x520000 (must run AFTER ch1's draw on 0x510000!)
        };
        fe3.ProcessPushbuffer(ch2_pb, sizeof(ch2_pb) / sizeof(ch2_pb[0]), 0x60000ull);
        if (!fe3.HasParkedChannels() || !fe3.Draws().empty()) {
            std::fprintf(stderr, "self-test FAIL: ch2 did not park on initial ACQUIRE_EQ (parked=%d draws=%zu)\n",
                         fe3.HasParkedChannels() ? 1 : 0, fe3.Draws().size());
            return 1;
        }
        // Channel 1 runs 1500 unique query releases (exceeding old kSemSlots/2=512), draws 0x510000, then releases 0x400000=0x42.
        fe3.SelectChannel(1);
        std::vector<uint32_t> ch1_pb;
        ch1_pb.reserve(1500 * 5 + 32);
        for (uint32_t q = 0; q < 1500u; ++q) {
            ch1_pb.push_back(header(0x06C0u, 4u));
            ch1_pb.push_back(0u);
            ch1_pb.push_back(0x00401000u + q * 16u);
            ch1_pb.push_back(0u);
            ch1_pb.push_back((21u << 23) | 2u); // op=2 rpt=21 (ZPASS_PIXEL_CNT64)
        }
        const uint32_t ch1_tail[] = {
            header(0x0200u, 5u), 0x00000000u, 0x00510000u, 64u, 64u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u,
            header(0x0586u, 1u), 0x00000004u,
            header(0x0585u, 1u), 0x00000000u, // Draw 0 on 0x510000
            header(0x06C0u, 4u), 0x00000000u, 0x00400000u, 0x00000042u, 0x1000F010u, // Release 0x400000 = 0x42
        };
        ch1_pb.insert(ch1_pb.end(), ch1_tail, ch1_tail + sizeof(ch1_tail) / sizeof(ch1_tail[0]));
        fe3.ProcessPushbuffer(ch1_pb.data(), ch1_pb.size(), 0x70000ull);
        fe3.EndFrame();
        if (fe3.Passes().size() != 2u || fe3.Passes()[0].rt_va != 0x510000ull ||
            fe3.Passes()[1].rt_va != 0x520000ull || fe3.Draws().size() != 2u) {
            std::fprintf(stderr, "self-test FAIL: ch1/ch2 ordering failed after 1500 queries (passes=%zu rt0=0x%llx rt1=0x%llx)\n",
                         fe3.Passes().size(),
                         fe3.Passes().empty() ? 0ull : static_cast<unsigned long long>(fe3.Passes()[0].rt_va),
                         fe3.Passes().size() < 2u ? 0ull : static_cast<unsigned long long>(fe3.Passes()[1].rt_va));
            return 1;
        }
    }

    // 4. A GPU copy emitted while passes_.back() is an empty un-cleared placeholder must run BEFORE
    //    subsequent draws that reuse that placeholder pass in place (no off-by-one into the next pass).
    {
        gpu::Stage1FrontEnd fe4;
        fe4.Init(nullptr, 256);
        fe4.BeginFrame(1);
        const uint32_t bp_pb[] = {
            // Pass 0: clear-only pass on 0x600000
            header(0x0200u, 5u), 0x00000000u, 0x00600000u, 64u, 64u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x0674u, 1u), 0x0000003Cu,
            // Change RT0 to 0x610000 -> opens empty un-cleared placeholder Pass 1
            header(0x0200u, 5u), 0x00000000u, 0x00610000u, 64u, 64u, 0x000000D5u,
            // Emit 1D DMA buffer copy (subch 4) BEFORE Pass 1's draws
            header(0x0100u, 4u, 4u), 0x00000000u, 0x00620000u, 0x00000000u, 0x00620100u,
            header(0x0106u, 1u, 4u), 64u,
            header(0x0107u, 1u, 4u), 1u,
            header(0x00C0u, 1u, 4u), (1u << 7) | (1u << 8) | 2u, // LaunchDMA 1D non-pipelined pitch-to-pitch
            // Now draw into Pass 1 (0x610000)
            header(0x035Eu, 1u), 0x00000003u,
            header(0x0586u, 1u), 0x00000004u,
            header(0x0585u, 1u), 0x00000000u,
        };
        static uint8_t s_bp_mem[4096]{};
        fe4.SetGpuVaMapper([](uint64_t gva, void*) -> uint8_t* {
            if (gva >= 0x620000ull && gva < 0x621000ull) return s_bp_mem + (gva - 0x620000ull);
            return nullptr;
        }, nullptr);
        fe4.ProcessPushbuffer(bp_pb, sizeof(bp_pb) / sizeof(bp_pb[0]), 0x80000ull);
        fe4.EndFrame();
        if (fe4.Passes().size() != 2u || fe4.GpuCopies().empty() ||
            fe4.GpuCopies()[0].before_pass_index != 1u) {
            std::fprintf(stderr, "self-test FAIL: empty-placeholder before_pass_index wrong (passes=%zu copies=%zu bp=%u)\n",
                         fe4.Passes().size(), fe4.GpuCopies().size(),
                         fe4.GpuCopies().empty() ? 999u : fe4.GpuCopies()[0].before_pass_index);
            return 1;
        }
    }

    // 5. External CPU/display acquire (never GPU-released) on lower channel id (ch=8) must wake BEFORE
    //    higher channel id (ch=30) waiting on a GPU-released cross-channel semaphore, and must not stall
    //    ch=8 on subsequent frames once learned as external_unmet.
    {
        static uint8_t s_ext_mem[4096]{};
        std::memset(s_ext_mem, 0, sizeof(s_ext_mem));
        gpu::Stage1FrontEnd fe5;
        fe5.Init(nullptr, 256);
        fe5.SetGpuVaMapper([](uint64_t gva, void*) -> uint8_t* {
            if (gva >= 0x700000ull && gva < 0x701000ull) return s_ext_mem + (gva - 0x700000ull);
            return nullptr;
        }, nullptr);
        // Frame 1: ch=30 arrives first waiting on GPU sem 0x700010 == 1; ch=8 arrives second waiting on external 0x700000 == 1.
        fe5.BeginFrame(1);
        fe5.SelectChannel(30);
        const uint32_t ch30_f1[] = {
            header(0x0004u, 4u), 0x00000000u, 0x00700010u, 0x00000001u, 0x00001001u,
            header(0x0200u, 5u), 0x00000000u, 0x00720000u, 64u, 64u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u,
        };
        fe5.ProcessPushbuffer(ch30_f1, sizeof(ch30_f1) / sizeof(ch30_f1[0]), 0x90000ull);
        fe5.SelectChannel(8);
        const uint32_t ch8_f1[] = {
            header(0x0004u, 4u), 0x00000000u, 0x00700000u, 0x00000001u, 0x00001001u, // external fence (RAM=0)
            header(0x0200u, 5u), 0x00000000u, 0x00710000u, 64u, 64u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u,
            header(0x06C0u, 4u), 0x00000000u, 0x00700010u, 0x00000001u, 0x1000F010u, // release ch=30
        };
        fe5.ProcessPushbuffer(ch8_f1, sizeof(ch8_f1) / sizeof(ch8_f1[0]), 0x91000ull);
        using Mode = gpu::Stage1FrontEnd::ResumeMode;
        fe5.ResumeParkedChannels(Mode::External);
        if (fe5.HasParkedChannels() || fe5.Stats().external_resumes != 1) {
            std::fprintf(stderr, "self-test FAIL: external release did not wake its dependent\n");
            return 1;
        }
        fe5.EndFrame();
        if (fe5.Passes().size() != 2u || fe5.Passes()[0].rt_va != 0x710000ull ||
            fe5.Passes()[1].rt_va != 0x720000ull) {
            std::fprintf(stderr, "self-test FAIL: external fence ch8/ch30 F1 ordering failed (passes=%zu rt0=0x%llx)\n",
                         fe5.Passes().size(),
                         fe5.Passes().empty() ? 0ull : static_cast<unsigned long long>(fe5.Passes()[0].rt_va));
            return 1;
        }
        // Frame 2: ch=8 must not park on learned external fence 0x700000, while ch=30 still waits for 0x700010 == 2.
        fe5.BeginFrame(2);
        fe5.SelectChannel(30);
        const uint32_t ch30_f2[] = {
            header(0x0004u, 4u), 0x00000000u, 0x00700010u, 0x00000002u, 0x00001001u,
            header(0x0200u, 5u), 0x00000000u, 0x00720000u, 64u, 64u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u,
        };
        fe5.ProcessPushbuffer(ch30_f2, sizeof(ch30_f2) / sizeof(ch30_f2[0]), 0x92000ull);
        fe5.ResumeParkedChannels(Mode::External);
        if (!fe5.HasParkedChannels() || !fe5.Passes().empty()) {
            std::fprintf(stderr, "self-test FAIL: idle interval bypassed a pending GPU release\n");
            return 1;
        }
        fe5.SelectChannel(8);
        const uint32_t ch8_f2[] = {
            header(0x0004u, 4u), 0x00000000u, 0x00700000u, 0x00000001u, 0x00001001u,
            header(0x0200u, 5u), 0x00000000u, 0x00710000u, 64u, 64u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u,
            header(0x06C0u, 4u), 0x00000000u, 0x00700010u, 0x00000002u, 0x1000F010u,
        };
        fe5.ProcessPushbuffer(ch8_f2, sizeof(ch8_f2) / sizeof(ch8_f2[0]), 0x93000ull);
        if (fe5.HasParkedChannels() || fe5.Passes().size() != 2u ||
            fe5.Passes()[0].rt_va != 0x710000ull || fe5.Passes()[1].rt_va != 0x720000ull) {
            std::fprintf(stderr, "self-test FAIL: external fence ch8/ch30 F2 failed (parked=%d passes=%zu)\n",
                         fe5.HasParkedChannels() ? 1 : 0, fe5.Passes().size());
            return 1;
        }
        fe5.EndFrame();
        if (fe5.Stats().external_resumes || fe5.Stats().watchdog_resumes || fe5.Stats().seal_resumes) {
            std::fprintf(stderr, "self-test FAIL: matched release counted as forced\n");
            return 1;
        }
        for (uint32_t op : {4u, 8u}) {
            fe5.BeginFrame(op);
            fe5.SelectChannel(30);
            const uint32_t wait[] = {header(4u, 4u), 0u, 0x700010u, 4u, 0x1000u | op};
            const uint32_t tail[] = {header(6u, 1u), 0u};
            fe5.ProcessPushbuffer(wait, 5, 0x94000ull);
            fe5.ProcessPushbuffer(tail, 2, 0x95000ull);
            fe5.ResumeParkedChannels(Mode::External);
            if (!fe5.HasParkedChannels()) {
                std::fprintf(stderr, "self-test FAIL: split acquire bypassed op=%u\n", op);
                return 1;
            }
            if (op == 4u) fe5.ResumeParkedChannels(Mode::Watchdog);
            fe5.EndFrame();
            if (fe5.HasParkedChannels() || fe5.Stats().watchdog_resumes != (op == 4u) ||
                fe5.Stats().seal_resumes != (op == 8u) || fe5.Stats().external_resumes) {
                std::fprintf(stderr, "self-test FAIL: bounded drain accounting op=%u\n", op);
                return 1;
            }
        }
    }

    // 6. ClearSurface merging into an empty pass must pick up ZetaWidth/ZetaHeight written after RT0 Lo.
    {
        gpu::Stage1FrontEnd fe6;
        fe6.Init(nullptr, 256);
        fe6.BeginFrame(1);
        const uint32_t zdim_pb[] = {
            // Prior small depth pass: 256x144 at zeta 0x800000
            header(0x03F8u, 2u), 0x00000000u, 0x00800000u,
            header(0x048Au, 3u), 256u, 144u, 1u,
            header(0x0200u, 5u), 0x00000000u, 0x00810000u, 256u, 144u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u,
            // Switch RT0 to 1920x1080 (opens empty placeholder with stale 256x144 zeta), then update ZetaWidth/Height, then ClearSurface(RGBA|Z).
            header(0x0200u, 5u), 0x00000000u, 0x00820000u, 1920u, 1080u, 0x000000E0u,
            header(0x03F8u, 2u), 0x00000000u, 0x00800000u,
            header(0x048Au, 3u), 1920u, 1080u, 1u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x0674u, 1u), 0x0000003Du, // Clear RGBA + Z
        };
        fe6.ProcessPushbuffer(zdim_pb, sizeof(zdim_pb) / sizeof(zdim_pb[0]), 0x94000ull);
        fe6.EndFrame();
        if (fe6.Passes().size() < 2u || fe6.Passes()[1].zeta_width != 1920u ||
            fe6.Passes()[1].zeta_height != 1080u || !fe6.Passes()[1].clear_on_load ||
            !fe6.Passes()[1].clear_depth_on_load) {
            std::fprintf(stderr, "self-test FAIL: ClearSurface stale zeta dims (passes=%zu zw=%u zh=%u)\n",
                         fe6.Passes().size(),
                         fe6.Passes().size() < 2u ? 0u : fe6.Passes()[1].zeta_width,
                         fe6.Passes().size() < 2u ? 0u : fe6.Passes()[1].zeta_height);
            return 1;
        }
    }

    // 7. Stage 1 occlusion span partitioning (0x545/0x54C/0x6C3), shadow-RAM exclusion,
    //    and intra-frame MME_DMA_READ_FIFOED (0x158) occ_frame_table_ readback.
    {
        static uint8_t s_occ_mem[4096]{};
        std::memset(s_occ_mem, 0, sizeof(s_occ_mem));
        gpu::Stage1FrontEnd fe7;
        fe7.Init(nullptr, 256);
        fe7.SetGpuVaMapper([](uint64_t gva, void*) -> uint8_t* {
            if (gva >= 0x900000ull && gva < 0x901000ull) return s_occ_mem + (gva - 0x900000ull);
            return nullptr;
        }, nullptr);
        // Macro 0: read 2 words from 0x154:0x155 via 0x158, write w0 to 0x556 (render_enable).
        uint32_t code[12]{};
        gpu::Mme64Interpreter::EncodeInsn(code + 0, false, 0, 1, 28, 24, 0x0158u, 5, 1);
        gpu::Mme64Interpreter::EncodeInsn(code + 3, false, 7, 24, 24, 24, 0, 0, 0);
        gpu::Mme64Interpreter::EncodeInsn(code + 6, true, 0, 2, 28, 24, 0x0556u, 5, 1); // ADD(LOAD0, 0) -> 0x556
        gpu::Mme64Interpreter::EncodeInsn(code + 9, false, 0, 24, 24, 24, 0, 0, 0);
        uint32_t be_code[12]{};
        for (uint32_t k = 0; k < 4u; ++k) {
            be_code[k * 3 + 0] = code[k * 3 + 2];
            be_code[k * 3 + 1] = code[k * 3 + 1];
            be_code[k * 3 + 2] = code[k * 3 + 0];
        }
        const uint32_t pos[1] = {0u};
        fe7.RestoreGraphicsMacros(be_code, 12u, pos, 1u);
        fe7.BeginFrame(1);
        const uint32_t occ_pb[] = {
            header(0x0200u, 5u), 0x00000000u, 0x00910000u, 128u, 128u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            header(0x0049u, 1u), 0x00000001u, // TRACK_WITH_FILTER (0x545/0x54C/0x6C3 excluded from shadow RAM)
            header(0x054Cu, 1u), 0x00000001u, // CLEAR_REPORT_VALUE (ZPASS)
            header(0x0545u, 1u), 0x00000001u, // SET_ZPASS_PIXEL_COUNT = 1
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u, // Draw 0
            header(0x0545u, 1u), 0x00000000u, // SET_ZPASS_PIXEL_COUNT = 0 -> closes span 0 [0,1)
            header(0x06C0u, 4u), 0x00000000u, 0x00900000u, 0x00000000u, (21u << 23) | 2u, // ZPASS_PIXEL_CNT64 -> 0x900000
            // Set report address 0x900010 while TRACKing, then switch to REPLAY (0x049=3):
            // 0x545/0x54C/0x6C3 are shadow-excluded so they must still execute cleanly under REPLAY!
            header(0x06C0u, 3u), 0x00000000u, 0x00900010u, 0x00000000u,
            header(0x0049u, 1u), 0x00000003u,
            header(0x054Cu, 1u), 0x00000001u,
            header(0x0545u, 1u), 0x00000001u,
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u, // Draw 1
            header(0x0545u, 1u), 0x00000000u, // closes span 1 [1,2)
            header(0x06C3u, 1u), (21u << 23) | 2u, // ZPASS_PIXEL_CNT64 -> 0x900010
            header(0x0049u, 1u), 0x00000001u,
            // Intra-frame MME_DMA_READ_FIFOED (0x158) from 0x900000 (RAM is still 0, occ_frame_table_ must yield 1!)
            header(0x0651u, 1u), 0x00000000u, // USE_RENDER_ENABLE
            header(0x0154u, 2u), 0x00000000u, 0x00900000u,
            header(0x0E00u, 1u), 0x00000001u, // macro 0 reads 0x900000 -> gets 1 from occ_frame_table_ -> 0x556=1!
            header(0x035Eu, 1u), 0x00000003u, header(0x0586u, 1u), 0x00000004u, header(0x0585u, 1u), 0x00000000u, // Draw 2 executes!
        };
        fe7.ProcessPushbuffer(occ_pb, sizeof(occ_pb) / sizeof(occ_pb[0]), 0x95000ull);
        fe7.EndFrame();
        if (fe7.OccSpans().size() != 2u || fe7.OccQueries().size() != 2u ||
            fe7.OccSpans()[0].first_draw != 0u || fe7.OccSpans()[0].draw_count != 1u ||
            fe7.OccSpans()[1].first_draw != 1u || fe7.OccSpans()[1].draw_count != 1u ||
            fe7.OccQueries()[0].guest_va != 0x900000ull || fe7.OccQueries()[1].guest_va != 0x900010ull ||
            fe7.Draws().size() != 3u) {
            std::fprintf(stderr, "self-test FAIL: Stage1 occ spans/queries/intra-frame failed (spans=%zu qs=%zu draws=%zu)\n",
                         fe7.OccSpans().size(), fe7.OccQueries().size(), fe7.Draws().size());
            return 1;
        }
    }

    // 8. Partial-scissor ClearRectOp + GPU-timeline DmaBufferClear / DmaBufferCopy recording.
    {
        static uint8_t s_dma_mem[4096]{};
        std::memset(s_dma_mem, 0, sizeof(s_dma_mem));
        gpu::Stage1FrontEnd fe8;
        fe8.Init(nullptr, 256);
        fe8.SetGpuVaMapper([](uint64_t gva, void*) -> uint8_t* {
            if (gva >= 0x950000ull && gva < 0x951000ull) return s_dma_mem + (gva - 0x950000ull);
            return nullptr;
        }, nullptr);
        fe8.BeginFrame(1);
        const uint32_t f_half = 0x3F000000u; // 0.5f
        const uint32_t f_one = 0x3F800000u;  // 1.0f
        const uint32_t clr_dma_pb[] = {
            header(0x0200u, 5u), 0x00000000u, 0x00960000u, 256u, 256u, 0x000000D5u,
            header(0x0487u, 1u), 0x00000001u,
            // Full clear to (0, 0, 0.5, 1)
            header(0x0360u, 4u), 0u, 0u, f_half, f_one,
            header(0x043Eu, 1u), 0u, // ClearControl: scissor off
            header(0x0674u, 1u), 0x0000003Cu,
            // Partial scissor [32..96, 48..112] clear to (0, 1, 0, 1) -> must append ClearRectOp!
            header(0x0380u, 3u), 1u, (96u << 16) | 32u, (112u << 16) | 48u,
            header(0x0360u, 4u), 0u, f_one, 0u, f_one,
            header(0x043Eu, 1u), 0x100u, // ClearControl: bit 8 = use_scissor
            header(0x0674u, 1u), 0x0000003Cu,
            // Subch 4 DmaBufferClear: fill 256 bytes at 0x950000 with 0xDEADBEEF
            header(0x01C0u, 3u, 4u), 0xDEADBEEFu, 0u, (3u << 16) | 4u, // remap CONST_A, comp_sz=4B, dst_x=CONST_A(4)
            header(0x0102u, 2u, 4u), 0x00000000u, 0x00950000u,
            header(0x0106u, 1u, 4u), 64u, // 64 * 4B = 256B
            header(0x0107u, 1u, 4u), 1u,
            header(0x00C0u, 1u, 4u), (1u << 10) | (1u << 8) | 2u, // LaunchDMA remap + dst_pitch + non-pipelined
            // Subch 4 DmaBufferCopy: copy 256 bytes 0x950000 -> 0x950200
            header(0x0100u, 4u, 4u), 0x00000000u, 0x00950000u, 0x00000000u, 0x00950200u,
            header(0x0106u, 1u, 4u), 256u,
            header(0x0107u, 1u, 4u), 1u,
            header(0x00C0u, 1u, 4u), (1u << 7) | (1u << 8) | 2u,
        };
        fe8.ProcessPushbuffer(clr_dma_pb, sizeof(clr_dma_pb) / sizeof(clr_dma_pb[0]), 0x96000ull);
        fe8.EndFrame();
        if (fe8.Passes().empty() || !fe8.Passes()[0].clear_on_load ||
            fe8.Passes()[0].clear_rect_count != 1u ||
            fe8.Passes()[0].clear_rects[0].x0 != 32u || fe8.Passes()[0].clear_rects[0].x1 != 96u ||
            fe8.Passes()[0].clear_rects[0].y0 != 48u || fe8.Passes()[0].clear_rects[0].y1 != 112u ||
            fe8.GpuCopies().size() != 2u ||
            fe8.GpuCopies()[0].kind != gpu::GpuCopyKind::DmaBufferClear ||
            fe8.GpuCopies()[0].clear_value != 0xDEADBEEFu ||
            fe8.GpuCopies()[0].copy_bytes != 256u ||
            fe8.GpuCopies()[1].kind != gpu::GpuCopyKind::DmaBufferCopy ||
            fe8.GpuCopies()[1].dst_va != 0x950200ull) {
            std::fprintf(stderr, "self-test FAIL: partial-scissor ClearRectOp / DmaBufferClear+Copy failed (cr=%u copies=%zu)\n",
                         fe8.Passes().empty() ? 0u : fe8.Passes()[0].clear_rect_count,
                         fe8.GpuCopies().size());
            return 1;
        }
    }

    // 9. Partial-scissor clear ordering: partial -> full clear must split into 2 passes so
    //    LOAD_OP_CLEAR runs AFTER vkCmdClearAttachments, and RT / Zeta / DMA transitions after
    //    an empty partial-clear pass must preserve its clear_rects on the original pass.
    {
        static uint8_t s_dma_mem9[4096]{};
        std::memset(s_dma_mem9, 0, sizeof(s_dma_mem9));
        gpu::Stage1FrontEnd fe9;
        fe9.Init(nullptr, 256);
        fe9.SetGpuVaMapper([](uint64_t gva, void*) -> uint8_t* {
            if (gva >= 0x950000ull && gva < 0x951000ull) return s_dma_mem9 + (gva - 0x950000ull);
            return nullptr;
        }, nullptr);
        fe9.BeginFrame(1);
        const uint32_t f_one = 0x3F800000u;
        const uint32_t pb9[] = {
            // Bind 1280x720 RT_A = 0x970000
            header(0x0200u, 5u), 0x00000000u, 0x00970000u, 1280u, 720u, 0x000000CAu,
            header(0x0487u, 1u), 0x00000001u,
            // Partial scissor (0,0)-(640,360) clear to (0,0,0,0) -> Pass 0 (clear_rect_count=1, clear_on_load=false)
            header(0x0380u, 3u), 1u, (640u << 16) | 0u, (360u << 16) | 0u,
            header(0x0360u, 4u), 0u, 0u, 0u, 0u,
            header(0x043Eu, 1u), 0x101u, // ClearControl: respect_stencil_mask | use_scissor
            header(0x0674u, 1u), 0x0000003Cu,
            // Full scissor (0,0)-(1280,720) clear to (0,0,0,1) -> MUST start Pass 1 (not merge onto Pass 0!)
            header(0x0380u, 3u), 1u, (1280u << 16) | 0u, (720u << 16) | 0u,
            header(0x0360u, 4u), 0u, 0u, 0u, f_one,
            header(0x0674u, 1u), 0x0000003Cu,
            // Follow with another partial scissor on Pass 1, then switch RT to RT_B = 0x980000 -> MUST start Pass 2!
            header(0x0380u, 3u), 1u, (320u << 16) | 0u, (180u << 16) | 0u,
            header(0x0360u, 4u), f_one, 0u, 0u, f_one,
            header(0x0674u, 1u), 0x0000003Cu,
            header(0x0200u, 5u), 0x00000000u, 0x00980000u, 1280u, 720u, 0x000000CAu,
            // Partial scissor on RT_B (Pass 2, draw_count==0), then DMA clear -> before_pass_index MUST be 3 (after Pass 2)!
            header(0x0674u, 1u), 0x0000003Cu,
            header(0x01C0u, 3u, 4u), 0x12345678u, 0u, (3u << 16) | 4u,
            header(0x0102u, 2u, 4u), 0x00000000u, 0x00950000u,
            header(0x0106u, 1u, 4u), 16u,
            header(0x0107u, 1u, 4u), 1u,
            header(0x00C0u, 1u, 4u), (1u << 10) | (1u << 8) | 2u,
            // Zeta switch after empty partial-clear pass -> MUST start Pass 3!
            header(0x03F8u, 2u), 0x00000000u, 0x00990000u,
        };
        fe9.ProcessPushbuffer(pb9, sizeof(pb9) / sizeof(pb9[0]), 0x97000ull);
        fe9.EndFrame();
        const auto& ps9 = fe9.Passes();
        if (ps9.size() < 4u ||
            ps9[0].rt_va != 0x970000ull || ps9[0].clear_on_load || ps9[0].clear_rect_count != 1u ||
            ps9[0].clear_rects[0].x1 != 640u || ps9[0].clear_rects[0].y1 != 360u ||
            ps9[1].rt_va != 0x970000ull || !ps9[1].clear_on_load || ps9[1].clear_color[3] != 1.0f ||
            ps9[1].clear_rect_count != 1u || ps9[1].clear_rects[0].x1 != 320u ||
            ps9[2].rt_va != 0x980000ull || ps9[2].clear_on_load || ps9[2].clear_rect_count != 1u ||
            ps9[3].clear_rect_count != 0u || ps9[3].zeta_va != 0x990000ull ||
            fe9.GpuCopies().size() != 1u || fe9.GpuCopies()[0].before_pass_index != 3u) {
            std::fprintf(stderr,
                         "self-test FAIL: partial-clear pass boundary ordering failed (passes=%zu copies=%zu bp=%u)\n",
                         ps9.size(), fe9.GpuCopies().size(),
                         fe9.GpuCopies().empty() ? 999u : fe9.GpuCopies()[0].before_pass_index);
            return 1;
        }
    }

    std::printf("self-test PASS: Stage1 semaphore parking, shadow RAM 0x049, DMA-FIFO 0x158, occ spans, partial clears & GPU DMA OK\n");
    return 0;
}

static bool TestEarlyPipelineBuilds(gpu::ParallelRecorder& rec) {
    auto& cache = rec.TestPipelineCache();
    rec.SetBgAsyncAcoEnabled(true);
    // Drive both a single worker and a batch larger than the early queue.
    for (uint32_t n : {1u, 14u}) {
        std::vector<uint32_t> ids;
        for (uint32_t i = 0; i < n; ++i) {
            shader::Switch2GraphicsSpirvPair pair{};
            pair.ok = true;
            pair.frag_color_mask = 0xFu;
            pair.vs_spirv.assign(std::begin(gpu::kTestVertSpv), std::end(gpu::kTestVertSpv));
            pair.fs_spirv.assign(std::begin(gpu::kTestFragSpv), std::end(gpu::kTestFragSpv));
            for (auto& w : pair.vs_spirv) {
                if (w == 0xbf000000u) { w += n * 32u + i; break; }
            }
            shader::DescriptorBindingSpec ubo{};
            ubo.count = 1u;
            ubo.stage_mask = 1u;
            pair.bindings.push_back(ubo);
            shader::PipelineCache::PendingAcoJob job{};
            shader::CompiledPipeline meta{};
            const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
            const uint64_t vs = 0x30000ull + n * 0x1000u + i * 0x100u;
            if (!cache.ReflectSwitch2Pipeline(vs, 0x20000ull, std::move(pair), nullptr, nullptr,
                    4u, 0u, fmt, 1u, 0u, 0xffffffffu, &fmt, nullptr, 0u, VK_FORMAT_UNDEFINED,
                    0u, true, &meta, &job)) return false;
            bool fresh = false;
            auto* cp = cache.PublishCompiledPipeline(std::move(meta), vs, 0u, 0x20000ull, true, &fresh);
            if (!cp || !fresh) return false;
            job.pipeline_id = cp->pipeline_id;
            ids.push_back(job.pipeline_id);
            cache.EnqueuePendingAco(std::move(job));
        }
        rec.BeginPendingPipelineBuilds();
        if (rec.BgAcoPendingCount() != std::min(n, 8u)) return false;
        for (uint32_t id : ids) if (rec.FindPipelineById(id)->pipeline) return false;
        rec.FinalizePendingPipelines();
        if (rec.BgAcoPendingCount() || cache.HasPendingAco()) return false;
        for (uint32_t id : ids) if (!rec.FindPipelineById(id)->pipeline) return false;
    }
    return true;
}

int RunVkMultiFrameSelfTest(bool force_sw) {
    const uint64_t t0 = platform::NowNs();
    if (force_sw) {
        setenv("MARIACHII_VK_DEVICE", "llvmpipe", 1);
    }

    gpu::VkContext vk;
    if (!vk.Init(/*enable_wsi_swapchain=*/false)) {
        if (!force_sw) {
            setenv("MARIACHII_VK_DEVICE", "llvmpipe", 1);
            if (!vk.Init(/*enable_wsi_swapchain=*/false)) {
                std::fprintf(stderr, "vk-self-test FAIL: VkContext::Init failed on both HW and llvmpipe\n");
                return 1;
            }
        } else {
            std::fprintf(stderr, "vk-self-test FAIL: VkContext::Init failed\n");
            return 1;
        }
    }
    std::printf("vk-self-test: Vulkan device = %s (occ_precise=%d)\n",
                vk.props.deviceName, vk.has_occlusion_query_precise ? 1 : 0);

    // Sparse guest fastmem backing (map 64 MiB at guest VA 0x1000000..0x5000000)
    constexpr uint64_t kGuestLo = 0x1000000ull;
    constexpr size_t kGuestSize = 64u << 20;
    void* raw_mem = mmap(nullptr, kGuestSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw_mem == MAP_FAILED) {
        std::fprintf(stderr, "vk-self-test FAIL: mmap failed\n");
        vk.Shutdown();
        return 1;
    }
    auto* fastmem = static_cast<uint8_t*>(raw_mem) - kGuestLo;
    auto translate_va = [](uint64_t gva, void*) -> uint64_t {
        if (gva >= kGuestLo && gva < kGuestLo + kGuestSize) return gva;
        return 0ull;
    };
    auto translate_span = [](uint64_t gva, uint64_t* out_c, void*) -> uint64_t {
        if (gva >= kGuestLo && gva < kGuestLo + kGuestSize) {
            if (out_c) *out_c = (kGuestLo + kGuestSize) - gva;
            return gva;
        }
        if (out_c) *out_c = 0ull;
        return 0ull;
    };
    auto translate_span_ts = [](uint64_t gva, uint64_t* out_c, uint32_t, void*) -> uint64_t {
        if (gva >= kGuestLo && gva < kGuestLo + kGuestSize) {
            if (out_c) *out_c = (kGuestLo + kGuestSize) - gva;
            return gva;
        }
        if (out_c) *out_c = 0ull;
        return 0ull;
    };

    auto rec_owner = std::make_unique<gpu::ParallelRecorder>();
    auto& rec = *rec_owner;
    if (!rec.Init(&vk)) {
        std::fprintf(stderr, "vk-self-test FAIL: ParallelRecorder::Init failed\n");
        munmap(raw_mem, kGuestSize);
        vk.Shutdown();
        return 1;
    }
    constexpr uint32_t W = gpu::ParallelRecorder::kRtWidth;
    constexpr uint32_t H = gpu::ParallelRecorder::kRtHeight;
    constexpr uint64_t kRtVa = 0x2000000ull;
    constexpr uint64_t kOccVisVa = 0x2800000ull;
    constexpr uint64_t kOccCulledVa = 0x2800010ull;

    rec.SetPresentSurface(kRtVa, W, H, false);
    rec.SetForceReadback(true);

    auto fe_owner = std::make_unique<gpu::Stage1FrontEnd>();
    auto& fe = *fe_owner;
    fe.Init(&rec.UboRing(), rec.DescriptorStride());
    fe.SetGpuVaMapper([](uint64_t gva, void* u) -> uint8_t* {
        if (gva >= kGuestLo && gva < kGuestLo + kGuestSize) return static_cast<uint8_t*>(u) + gva;
        return nullptr;
    }, fastmem);

    auto hdr = [](uint32_t method, uint32_t count, uint32_t subch = 0u) -> uint32_t {
        return (1u << 29) | ((count & 0x1FFFu) << 16) | ((subch & 7u) << 13) | (method & 0x1FFFu);
    };
    auto hdr_ni = [](uint32_t method, uint32_t count, uint32_t subch = 0u) -> uint32_t {
        return (3u << 29) | ((count & 0x1FFFu) << 16) | ((subch & 7u) << 13) | (method & 0x1FFFu);
    };
    auto f32u = [](float f) -> uint32_t { uint32_t u = 0; std::memcpy(&u, &f, 4); return u; };
    auto unpack_rgb = [&](uint32_t px, uint8_t& r, uint8_t& g, uint8_t& b) {
        const bool bgra = (rec.ReadbackFormat() == VK_FORMAT_B8G8R8A8_UNORM ||
                           rec.ReadbackFormat() == VK_FORMAT_B8G8R8A8_SRGB);
        const uint8_t c0 = static_cast<uint8_t>(px & 0xFFu);
        const uint8_t c1 = static_cast<uint8_t>((px >> 8) & 0xFFu);
        const uint8_t c2 = static_cast<uint8_t>((px >> 16) & 0xFFu);
        r = bgra ? c2 : c0;
        g = c1;
        b = bgra ? c0 : c2;
    };

    int errs = 0;
    // Exercise the transition high-water mark plus deferred 64 KiB worker requests
    // in each frame slot. The following BeginFrame resets the bump pointer.
    for (uint32_t slot = 0; slot < 2; ++slot) {
        fe.BeginFrame(slot);
        auto& ring = rec.UboRing();
        const size_t half = ring.Capacity() / 2;
        const size_t prefix = slot * half + 50310144u;
        if (ring.UsedBytesSlot(slot) > prefix ||
            !ring.AllocateSlot(slot, prefix - ring.UsedBytesSlot(slot), 1, nullptr, nullptr)) {
            ++errs;
            continue;
        }
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t offset = 0;
            if (!ring.AllocateAtomicSlot(slot, 65536, 256, nullptr, nullptr, &offset) ||
                offset != prefix + i * 65536u || ring.UsedBytesSlot(slot) > (slot + 1) * half) {
                std::fprintf(stderr, "vk-self-test FAIL: deferred UBO capacity in slot %u\n", slot);
                ++errs;
                break;
            }
        }
    }
    // ---- Frame 0 (Slot 0): Full blue clear + partial-scissor green ClearRectOp ----
    {
        rec.BeginFrameSlot(0u);
        fe.BeginFrame(0u);
        const uint32_t pb0[] = {
            hdr(0x0200u, 5u), 0u, static_cast<uint32_t>(kRtVa), W, H, 0x000000D5u,
            hdr(0x0487u, 1u), 1u,
            hdr(0x0360u, 4u), f32u(0.0f), f32u(0.25f), f32u(0.75f), f32u(1.0f),
            hdr(0x043Eu, 1u), 0u,
            hdr(0x0674u, 1u), 0x3Cu, // full RT clear to blue
            hdr(0x0380u, 3u), 1u, (1280u << 16) | 640u, (720u << 16) | 360u,
            hdr(0x0360u, 4u), f32u(0.0f), f32u(1.0f), f32u(0.0f), f32u(1.0f),
            hdr(0x043Eu, 1u), 0x100u,
            hdr(0x0674u, 1u), 0x3Cu, // partial-scissor green box
        };
        fe.ProcessPushbuffer(pb0, sizeof(pb0) / sizeof(pb0[0]), 0x1010000ull);
        fe.EndFrame();
        rec.UboRing().FlushWritten();
        rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts);
        const auto ft = rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, false,
                                                &fe.DrawResourcesList(), &fe.Computes(), &fe.GpuCopies());
        const uint32_t* px = rec.ReadbackRgbaPtr();
        if (!ft.ok || !px) {
            std::fprintf(stderr, "vk-self-test FAIL: Frame 0 render/readback failed\n");
            ++errs;
        } else {
            uint8_t r0, g0, b0, rc, gc, bc;
            unpack_rgb(px[64u * W + 64u], r0, g0, b0);
            unpack_rgb(px[540u * W + 960u], rc, gc, bc);
            if (r0 > 4u || g0 < 56u || g0 > 72u || b0 < 184u || b0 > 200u ||
                rc > 4u || gc < 248u || bc > 4u) {
                std::fprintf(stderr, "vk-self-test FAIL: Frame 0 pixel mismatch outer=(%u,%u,%u) center=(%u,%u,%u)\n",
                             r0, g0, b0, rc, gc, bc);
                ++errs;
            }
        }
    }

    // ---- Frame 1 (Slot 1): Real VK_QUERY_TYPE_OCCLUSION visible (>1000 px) vs culled (0 px) -> fastmem ----
    {
        rec.BeginFrameSlot(1u);
        fe.BeginFrame(1u);
        std::memset(fastmem + kOccVisVa, 0xAA, 32);
        const uint32_t pb1[] = {
            hdr(0x0200u, 5u), 0u, static_cast<uint32_t>(kRtVa), W, H, 0x000000D5u,
            hdr(0x0487u, 1u), 1u,
            hdr(0x0360u, 4u), f32u(0.1f), f32u(0.1f), f32u(0.1f), f32u(1.0f),
            hdr(0x043Eu, 1u), 0u,
            hdr(0x0674u, 1u), 0x3Cu,
            // Query 0: large centered red triangle (visible >> 1000 px)
            hdr(0x054Cu, 1u), 1u,
            hdr(0x0545u, 1u), 1u,
            hdr_ni(0x08E4u, 8u), f32u(0.0f), f32u(0.0f), f32u(0.8f), f32u(0.8f),
                                 f32u(1.0f), f32u(0.0f), f32u(0.0f), f32u(1.0f),
            hdr(0x035Eu, 1u), 3u, hdr(0x0586u, 1u), 4u, hdr(0x0585u, 1u), 0u,
            hdr(0x0545u, 1u), 0u,
            hdr(0x06C0u, 4u), 0u, static_cast<uint32_t>(kOccVisVa), 0u, (21u << 23) | 2u,
            // Query 1: offscreen triangle (0 visible px)
            hdr(0x054Cu, 1u), 1u,
            hdr(0x0545u, 1u), 1u,
            hdr_ni(0x08E4u, 8u), f32u(5.0f), f32u(5.0f), f32u(0.05f), f32u(0.05f),
                                 f32u(0.0f), f32u(0.0f), f32u(1.0f), f32u(1.0f),
            hdr(0x035Eu, 1u), 3u, hdr(0x0586u, 1u), 4u, hdr(0x0585u, 1u), 0u,
            hdr(0x0545u, 1u), 0u,
            hdr(0x06C0u, 4u), 0u, static_cast<uint32_t>(kOccCulledVa), 0u, (21u << 23) | 2u,
        };
        fe.ProcessPushbuffer(pb1, sizeof(pb1) / sizeof(pb1[0]), 0x1020000ull);
        fe.EndFrame();
        rec.UboRing().FlushWritten();
        rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts);
        const gpu::OccQueryFrame occ_frame{&fe.OccSpans(), &fe.OccQueries()};
        // Exercise the real worker-to-primary retry on visible and occluded draws.
        static PFN_vkBeginCommandBuffer original_begin;
        static PFN_vkEndCommandBuffer original_end;
        static std::atomic<VkCommandBuffer> selected{};
        const char* fault = std::getenv("MARIACHII_TEST_SECONDARY_OOM");
        if (fault) {
            original_begin = vk.BeginCommandBuffer;
            original_end = vk.EndCommandBuffer;
            vk.BeginCommandBuffer = [](VkCommandBuffer cb, const VkCommandBufferBeginInfo* bi) -> VkResult {
                VkCommandBuffer empty = VK_NULL_HANDLE;
                if ((bi->flags & VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT) &&
                    selected.compare_exchange_strong(empty, cb) &&
                    std::strcmp(std::getenv("MARIACHII_TEST_SECONDARY_OOM"), "begin") == 0)
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                return original_begin(cb, bi);
            };
            vk.EndCommandBuffer = [](VkCommandBuffer cb) -> VkResult {
                const auto result = original_end(cb);
                return cb == selected.load() && result == VK_SUCCESS ? VK_ERROR_OUT_OF_DEVICE_MEMORY : result;
            };
        }
        const auto ft = rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, false,
                                                &fe.DrawResourcesList(), &fe.Computes(), &fe.GpuCopies(),
                                                &fe.InlineCopyData(), &occ_frame);
        if (fault) {
            vk.BeginCommandBuffer = original_begin;
            vk.EndCommandBuffer = original_end;
            if (!selected.load()) ++errs;
        }
        rec.CompleteSlotFence(1u);
        rec.DrainCompletedSsboReadbacksForSlot(1u, fastmem, translate_va, nullptr, translate_span_ts,
                                               false, 0.0, 123456789ull, true);
        uint64_t q_vis[2]{}, q_cul[2]{};
        std::memcpy(q_vis, fastmem + kOccVisVa, sizeof(q_vis));
        std::memcpy(q_cul, fastmem + kOccCulledVa, sizeof(q_cul));
        const uint32_t* px = rec.ReadbackRgbaPtr();
        if (!ft.ok || !px || q_vis[0] <= 1000ull || q_vis[1] != 123456789ull ||
            q_cul[0] != 0ull || q_cul[1] != 123456789ull) {
            std::fprintf(stderr, "vk-self-test FAIL: Frame 1 occ readback wrong vis=(%llu,ts=%llu) cul=(%llu,ts=%llu)\n",
                         static_cast<unsigned long long>(q_vis[0]), static_cast<unsigned long long>(q_vis[1]),
                         static_cast<unsigned long long>(q_cul[0]), static_cast<unsigned long long>(q_cul[1]));
            ++errs;
        } else {
            uint8_t rc, gc, bc;
            unpack_rgb(px[540u * W + 960u], rc, gc, bc);
            if (rc < 240u || gc > 10u || bc > 10u) {
                std::fprintf(stderr, "vk-self-test FAIL: Frame 1 red triangle center=(%u,%u,%u)\n", rc, gc, bc);
                ++errs;
            }
            std::printf("vk-self-test: Frame 1 ParallelRecorder occ vis=%llu px, culled=%llu px\n",
                        static_cast<unsigned long long>(q_vis[0]), static_cast<unsigned long long>(q_cul[0]));
        }
    }

    // ---- Frame 2 (Slot 0 reuse): Multi-frame slot cycling + clean orange clear ----
    {
        rec.BeginFrameSlot(0u);
        fe.BeginFrame(2u);
        const uint32_t pb2[] = {
            hdr(0x0200u, 5u), 0u, static_cast<uint32_t>(kRtVa), W, H, 0x000000D5u,
            hdr(0x0487u, 1u), 1u,
            hdr(0x0360u, 4u), f32u(1.0f), f32u(0.5f), f32u(0.0f), f32u(1.0f),
            hdr(0x043Eu, 1u), 0u,
            hdr(0x0674u, 1u), 0x3Cu,
        };
        fe.ProcessPushbuffer(pb2, sizeof(pb2) / sizeof(pb2[0]), 0x1030000ull);
        fe.EndFrame();
        rec.UboRing().FlushWritten();
        rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts);
        const auto ft = rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, false,
                                                &fe.DrawResourcesList(), &fe.Computes(), &fe.GpuCopies());
        const uint32_t* px = rec.ReadbackRgbaPtr();
        if (!ft.ok || !px) {
            std::fprintf(stderr, "vk-self-test FAIL: Frame 2 render/readback failed\n");
            ++errs;
        } else {
            uint8_t r, g, b;
            unpack_rgb(px[200u * W + 300u], r, g, b);
            if (r < 248u || g < 120u || g > 136u || b > 4u) {
                std::fprintf(stderr, "vk-self-test FAIL: Frame 2 orange pixel=(%u,%u,%u)\n", r, g, b);
                ++errs;
            }
        }
    }

    // ---- Hardware Depth-Test Occlusion Check (z=0.8 occluded by depth=0.5 -> 0 px; z=0.2 passes -> >1000 px) ----
    if (vk.CmdBeginQuery != nullptr && vk.CmdEndQuery != nullptr && vk.CreateQueryPool != nullptr) {
        constexpr uint32_t DW = 256u, DH = 256u;
        VkImage d_img = VK_NULL_HANDLE;
        VkDeviceMemory d_mem = VK_NULL_HANDLE;
        VkImageView d_view = VK_NULL_HANDLE;
        VkQueryPool d_qp = VK_NULL_HANDLE;
        VkDescriptorSetLayout d_dsl = VK_NULL_HANDLE;
        VkPipelineLayout d_pl = VK_NULL_HANDLE;
        VkPipeline d_pipe = VK_NULL_HANDLE;
        VkCommandPool d_cp = VK_NULL_HANDLE;
        VkCommandBuffer d_cb = VK_NULL_HANDLE;
        VkBuffer ubo_buf = VK_NULL_HANDLE;
        VkDeviceMemory ubo_mem = VK_NULL_HANDLE;

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_D32_SFLOAT;
        ici.extent = {DW, DH, 1u};
        ici.mipLevels = 1u;
        ici.arrayLayers = 1u;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        bool ok_d = (vk.CreateImage(vk.device, &ici, nullptr, &d_img) == VK_SUCCESS);
        VkMemoryRequirements mr{};
        if (ok_d) {
            vk.GetImageMemoryRequirements(vk.device, d_img, &mr);
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size,
                                     vk.FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
            ok_d = (vk.AllocateMemory(vk.device, &mai, nullptr, &d_mem) == VK_SUCCESS &&
                    vk.BindImageMemory(vk.device, d_img, d_mem, 0) == VK_SUCCESS);
        }
        if (ok_d) {
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = d_img;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = VK_FORMAT_D32_SFLOAT;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0u, 1u, 0u, 1u};
            ok_d = (vk.CreateImageView(vk.device, &ivci, nullptr, &d_view) == VK_SUCCESS);
        }
        if (ok_d) {
            VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0u, VK_QUERY_TYPE_OCCLUSION, 2u, 0u};
            ok_d = (vk.CreateQueryPool(vk.device, &qpci, nullptr, &d_qp) == VK_SUCCESS);
        }
        if (ok_d) {
            VkDescriptorSetLayoutBinding b0{0u, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1u, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
                                                VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT, 1u, &b0};
            ok_d = (vk.CreateDescriptorSetLayout(vk.device, &dci, nullptr, &d_dsl) == VK_SUCCESS);
        }
        if (ok_d) {
            VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0u, 1u, &d_dsl, 0u, nullptr};
            ok_d = (vk.CreatePipelineLayout(vk.device, &plci, nullptr, &d_pl) == VK_SUCCESS);
        }
        if (ok_d) {
            VkShaderModuleCreateInfo vsci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0u, sizeof(gpu::kTestVertSpv), gpu::kTestVertSpv};
            VkShaderModule vsm = VK_NULL_HANDLE;
            ok_d = vk.CreateShaderModule(vk.device, &vsci, nullptr, &vsm) == VK_SUCCESS;
            if (ok_d) {
                // This query pass has only a depth attachment.
                VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                      nullptr, 0u, VK_SHADER_STAGE_VERTEX_BIT, vsm, "main", nullptr};
                VkPipelineVertexInputStateCreateInfo vi{};
                vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
                VkPipelineInputAssemblyStateCreateInfo ia{};
                ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
                ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
                VkPipelineViewportStateCreateInfo vp{};
                vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
                vp.viewportCount = 1u; vp.scissorCount = 1u;
                VkPipelineRasterizationStateCreateInfo rs{};
                rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
                rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
                VkPipelineMultisampleStateCreateInfo ms{};
                ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
                ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
                VkPipelineDepthStencilStateCreateInfo ds{};
                ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
                ds.depthTestEnable = VK_TRUE; ds.depthWriteEnable = VK_FALSE; ds.depthCompareOp = VK_COMPARE_OP_LESS;
                VkPipelineColorBlendStateCreateInfo cb{};
                cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
                VkDynamicState dyns[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
                VkPipelineDynamicStateCreateInfo dyn{};
                dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
                dyn.dynamicStateCount = 2u; dyn.pDynamicStates = dyns;
                VkPipelineRenderingCreateInfo rci{};
                rci.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
                rci.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
                VkGraphicsPipelineCreateInfo gpci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci,
                                                  VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT, 1u, &stage,
                                                  &vi, &ia, nullptr, &vp, &rs, &ms, &ds, &cb, &dyn, d_pl, VK_NULL_HANDLE, 0u, VK_NULL_HANDLE, -1};
                ok_d = (vk.CreateGraphicsPipelines(vk.device, VK_NULL_HANDLE, 1u, &gpci, nullptr, &d_pipe) == VK_SUCCESS);
            }
            if (vsm) vk.DestroyShaderModule(vk.device, vsm, nullptr);
        }
        if (ok_d) {
            VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0u, vk.graphics_queue_family};
            ok_d = (vk.CreateCommandPool(vk.device, &cpci, nullptr, &d_cp) == VK_SUCCESS);
            if (ok_d) {
                VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, d_cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u};
                ok_d = (vk.AllocateCommandBuffers(vk.device, &cbai, &d_cb) == VK_SUCCESS);
            }
        }
        if (ok_d) {
            // Seed UBO in rec.UboRing() and bind descriptor buffer via rec's descriptor layout stride
            float ubo_data[32]{0.0f, 0.0f, 0.8f, 0.8f, 1.0f, 1.0f, 1.0f, 1.0f};
            uint64_t ubo_va = 0ull;
            rec.UboRing().PushCopy(ubo_data, sizeof(ubo_data), 256u, &ubo_va);
            rec.UboRing().FlushWritten();
            size_t dsz = 0u, b0_off = 0u;
            vk.GetDescriptorSetLayoutSizeEXT(vk.device, d_dsl, &dsz);
            vk.GetDescriptorSetLayoutBindingOffsetEXT(vk.device, d_dsl, 0u, &b0_off);
            const size_t dbuf_sz = (dsz > 256u ? dsz : 256u);
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0u, dbuf_sz,
                                   VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                   VK_SHARING_MODE_EXCLUSIVE, 0u, nullptr};
            ok_d = (vk.CreateBuffer(vk.device, &bci, nullptr, &ubo_buf) == VK_SUCCESS);
            if (ok_d) {
                VkMemoryRequirements bmr{};
                vk.GetBufferMemoryRequirements(vk.device, ubo_buf, &bmr);
                VkMemoryAllocateFlagsInfo afi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, nullptr, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0u};
                VkMemoryAllocateInfo bmai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &afi, bmr.size,
                                          vk.FindMemoryType(bmr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
                void* mapped = nullptr;
                ok_d = (vk.AllocateMemory(vk.device, &bmai, nullptr, &ubo_mem) == VK_SUCCESS &&
                        vk.BindBufferMemory(vk.device, ubo_buf, ubo_mem, 0) == VK_SUCCESS &&
                        vk.MapMemory(vk.device, ubo_mem, 0, dbuf_sz, 0, &mapped) == VK_SUCCESS);
                if (ok_d) {
                    VkDescriptorAddressInfoEXT dai{VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT, nullptr, ubo_va, sizeof(ubo_data), VK_FORMAT_UNDEFINED};
                    VkDescriptorGetInfoEXT dgi{VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, nullptr, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, {}};
                    dgi.data.pUniformBuffer = &dai;
                    vk.GetDescriptorEXT(vk.device, &dgi, vk.desc_buf_props.uniformBufferDescriptorSize,
                                        static_cast<uint8_t*>(mapped) + b0_off);
                    VkBufferDeviceAddressInfo bdai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, ubo_buf};
                    const VkDeviceAddress db_va = vk.GetBufferDeviceAddress(vk.device, &bdai);

                    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
                    vk.BeginCommandBuffer(d_cb, &bi);
                    vk.CmdResetQueryPool(d_cb, d_qp, 0u, 2u);
                    VkImageMemoryBarrier to_da{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0u, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                               VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, d_img,
                                               {VK_IMAGE_ASPECT_DEPTH_BIT, 0u, 1u, 0u, 1u}};
                    vk.CmdPipelineBarrier(d_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                                          0u, 0u, nullptr, 0u, nullptr, 1u, &to_da);
                    VkRenderingAttachmentInfo datt{};
                    datt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                    datt.imageView = d_view;
                    datt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                    datt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    datt.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                    datt.clearValue.depthStencil = {0.5f, 0u};
                    VkRenderingInfo ri{};
                    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
                    ri.renderArea = {{0, 0}, {DW, DH}};
                    ri.layerCount = 1u;
                    ri.pDepthAttachment = &datt;
                    vk.CmdBeginRendering(d_cb, &ri);
                    vk.CmdBindPipeline(d_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d_pipe);
                    VkDescriptorBufferBindingInfoEXT dbbi{VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT, nullptr, db_va,
                                                          VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT};
                    vk.CmdBindDescriptorBuffersEXT(d_cb, 1u, &dbbi);
                    const uint32_t bidx = 0u;
                    const VkDeviceSize boff = 0u;
                    vk.CmdSetDescriptorBufferOffsetsEXT(d_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, d_pl, 0u, 1u, &bidx, &boff);
                    VkRect2D sc{{0, 0}, {DW, DH}};
                    vk.CmdSetScissor(d_cb, 0u, 1u, &sc);
                    const VkQueryControlFlags qf = vk.has_occlusion_query_precise
                                                       ? static_cast<VkQueryControlFlags>(VK_QUERY_CONTROL_PRECISE_BIT) : 0u;
                    // Query 0: depth=0.8 >= 0.5 -> depth-occluded (0 px!)
                    VkViewport vp_occ{0.0f, 0.0f, static_cast<float>(DW), static_cast<float>(DH), 0.8f, 0.8f};
                    vk.CmdSetViewport(d_cb, 0u, 1u, &vp_occ);
                    vk.CmdBeginQuery(d_cb, d_qp, 0u, qf);
                    vk.CmdDraw(d_cb, 3u, 1u, 0u, 0u);
                    vk.CmdEndQuery(d_cb, d_qp, 0u);
                    // Query 1: depth=0.2 < 0.5 -> visible (>1000 px!)
                    VkViewport vp_vis{0.0f, 0.0f, static_cast<float>(DW), static_cast<float>(DH), 0.2f, 0.2f};
                    vk.CmdSetViewport(d_cb, 0u, 1u, &vp_vis);
                    vk.CmdBeginQuery(d_cb, d_qp, 1u, qf);
                    vk.CmdDraw(d_cb, 3u, 1u, 0u, 0u);
                    vk.CmdEndQuery(d_cb, d_qp, 1u);
                    vk.CmdEndRendering(d_cb);
                    vk.EndCommandBuffer(d_cb);

                    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0u, nullptr, nullptr, 1u, &d_cb, 0u, nullptr};
                    vk.QueueSubmit(vk.graphics_queue, 1u, &si, VK_NULL_HANDLE);
                    vk.DeviceWaitIdle(vk.device);
                    uint64_t dres[2]{999ull, 0ull};
                    vk.GetQueryPoolResults(vk.device, d_qp, 0u, 2u, sizeof(dres), dres, sizeof(uint64_t),
                                           VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                    std::printf("vk-self-test: Depth-test occ occluded=%llu px, visible=%llu px\n",
                                static_cast<unsigned long long>(dres[0]), static_cast<unsigned long long>(dres[1]));
                    if (dres[0] != 0ull || dres[1] <= 1000ull) {
                        std::fprintf(stderr, "vk-self-test FAIL: depth-test occ unexpected occluded=%llu visible=%llu\n",
                                     static_cast<unsigned long long>(dres[0]), static_cast<unsigned long long>(dres[1]));
                        ++errs;
                    }
                    vk.UnmapMemory(vk.device, ubo_mem);
                }
            }
        }
        if (!ok_d) {
            std::fprintf(stderr, "vk-self-test FAIL: depth-test occlusion setup failed\n");
            ++errs;
        }
        vk.DeviceWaitIdle(vk.device);
        if (ubo_buf) vk.DestroyBuffer(vk.device, ubo_buf, nullptr);
        if (ubo_mem) vk.FreeMemory(vk.device, ubo_mem, nullptr);
        if (d_cp) vk.DestroyCommandPool(vk.device, d_cp, nullptr);
        if (d_pipe) vk.DestroyPipeline(vk.device, d_pipe, nullptr);
        if (d_pl) vk.DestroyPipelineLayout(vk.device, d_pl, nullptr);
        if (d_dsl) vk.DestroyDescriptorSetLayout(vk.device, d_dsl, nullptr);
        if (d_qp) vk.DestroyQueryPool(vk.device, d_qp, nullptr);
        if (d_view) vk.DestroyImageView(vk.device, d_view, nullptr);
        if (d_img) vk.DestroyImage(vk.device, d_img, nullptr);
        if (d_mem) vk.FreeMemory(vk.device, d_mem, nullptr);
    }

    // ---- GPU 128-bit Block-Hash SSBO Readback Self-Test (multi-block skip + 1-bit flip + CPU patch invalidation) ----
    {
        constexpr uint64_t kSrcVa = 0x3000000ull;
        constexpr uint64_t kDstVa = 0x3010000ull;
        constexpr uint32_t kBufBytes = 16384u; // 4 blocks of 4 KiB (1024 words each)
        constexpr uint32_t kBufWords = kBufBytes / 4u;
        for (uint32_t w = 0u; w < kBufWords; ++w) {
            const uint32_t val = 0x10000000u ^ (w * 0x01010101u);
            std::memcpy(fastmem + kSrcVa + w * 4u, &val, 4u);
            std::memcpy(fastmem + kDstVa + w * 4u, &val, 4u);
        }
        rec.SetForceSsboBlockHash(true);
        const uint64_t src_hva = rec.TestEnsureGwSsbo(fastmem, kSrcVa, kBufBytes,
                                                      translate_va, nullptr, translate_span);
        const uint64_t dst_hva = rec.TestEnsureGwSsbo(fastmem, kDstVa, kBufBytes,
                                                      translate_va, nullptr, translate_span);
        if (src_hva == 0ull || dst_hva == 0ull) {
            std::fprintf(stderr, "vk-self-test FAIL: SsboBlockHash ResolvePersistentSsbo failed\n");
            ++errs;
        } else {
            auto run_ssbo_frame = [&](uint32_t slot, const std::vector<gpu::GpuCopyPacket>& copies,
                                      const std::vector<uint8_t>* inline_data) {
                rec.BeginFrameSlot(slot);
                fe.BeginFrame(slot);
                const uint32_t pb[] = {
                    hdr(0x0200u, 5u), 0u, static_cast<uint32_t>(kRtVa), W, H, 0x000000D5u,
                    hdr(0x0487u, 1u), 1u,
                    hdr(0x0360u, 4u), f32u(0.0f), f32u(0.0f), f32u(0.0f), f32u(1.0f),
                    hdr(0x043Eu, 1u), 0u,
                    hdr(0x0674u, 1u), 0x3Cu,
                };
                fe.ProcessPushbuffer(pb, sizeof(pb) / sizeof(pb[0]), 0x1040000ull);
                fe.EndFrame();
                rec.UboRing().FlushWritten();
                rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                        translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts,
                                        nullptr, &copies);
                rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, false,
                                        &fe.DrawResourcesList(), &fe.Computes(), &copies,
                                        inline_data, nullptr);
                rec.DrainCompletedSsboReadbacksForSlot(slot, fastmem, translate_va, nullptr,
                                                       translate_span_ts, false, 0.0, 0ull, true);
            };
            gpu::GpuCopyPacket cp_full{};
            cp_full.kind = gpu::GpuCopyKind::DmaBufferCopy;
            cp_full.before_pass_index = 0u;
            cp_full.src_va = kSrcVa;
            cp_full.dst_va = kDstVa;
            cp_full.copy_bytes = kBufBytes;

            // Frame A: cold prime (hashes both newly-created 4-block SSBOs: kSrcVa + kDstVa = 8 blocks, skips 0/8)
            run_ssbo_frame(0u, {cp_full}, nullptr);
            if (rec.LastRbHashCheckedBlocks() != 8u || rec.LastRbHashSkippedBlocks() != 0u) {
                std::fprintf(stderr, "vk-self-test FAIL: SsboBlockHash Frame A checked=%llu skipped=%llu (want 8/0)\n",
                             static_cast<unsigned long long>(rec.LastRbHashCheckedBlocks()),
                             static_cast<unsigned long long>(rec.LastRbHashSkippedBlocks()));
                ++errs;
            }

            // Frame B: unchanged content -> must skip 4/4 blocks
            run_ssbo_frame(1u, {cp_full}, nullptr);
            if (rec.LastRbHashCheckedBlocks() != 4u || rec.LastRbHashSkippedBlocks() != 4u) {
                std::fprintf(stderr, "vk-self-test FAIL: SsboBlockHash Frame B checked=%llu skipped=%llu (want 4/4)\n",
                             static_cast<unsigned long long>(rec.LastRbHashCheckedBlocks()),
                             static_cast<unsigned long long>(rec.LastRbHashSkippedBlocks()));
                ++errs;
            }

            // Frame C: 1-bit flip in block 2 (word 2048+77) via GPU InlineBufferWrite into kSrcVa -> DmaBufferCopy kDstVa
            // Both kSrcVa (InlineBufferWrite) and kDstVa (DmaBufferCopy) are scheduled -> 8 blocks checked, 6/8 skipped (3/4 each).
            constexpr uint32_t kFlipWord = 2048u + 77u;
            uint32_t flipped_val = 0u;
            std::memcpy(&flipped_val, fastmem + kDstVa + kFlipWord * 4u, 4u);
            flipped_val ^= (1u << 19);
            std::vector<uint8_t> flip_bytes(4u);
            std::memcpy(flip_bytes.data(), &flipped_val, 4u);
            gpu::GpuCopyPacket cp_flip{};
            cp_flip.kind = gpu::GpuCopyKind::InlineBufferWrite;
            cp_flip.before_pass_index = 0u;
            cp_flip.src_va = 0u;
            cp_flip.dst_va = kSrcVa + kFlipWord * 4u;
            cp_flip.copy_bytes = 4u;
            run_ssbo_frame(0u, {cp_flip, cp_full}, &flip_bytes);
            uint32_t got_word = 0u;
            std::memcpy(&got_word, fastmem + kDstVa + kFlipWord * 4u, 4u);
            if (rec.LastRbHashCheckedBlocks() != 8u || rec.LastRbHashSkippedBlocks() != 6u || got_word != flipped_val) {
                std::fprintf(stderr, "vk-self-test FAIL: SsboBlockHash Frame C checked=%llu skipped=%llu word=0x%08x (want 8/6/0x%08x)\n",
                             static_cast<unsigned long long>(rec.LastRbHashCheckedBlocks()),
                             static_cast<unsigned long long>(rec.LastRbHashSkippedBlocks()),
                             got_word, flipped_val);
                ++errs;
            }

            // Frame D: guest CPU modifies block 0 (word 10) -> PreSync CmdUpdateBuffer invalidates block 0 hash,
            // while a 4-byte tail DmaBufferCopy schedules kDstVa for readback -> must check block 0 and skip 3/4.
            const uint32_t cpu_val = 0x55AA1234u;
            std::memcpy(fastmem + kDstVa + 10u * 4u, &cpu_val, 4u);
            gpu::GpuCopyPacket cp_tail{};
            cp_tail.kind = gpu::GpuCopyKind::DmaBufferCopy;
            cp_tail.before_pass_index = 0u;
            cp_tail.src_va = kSrcVa + (kBufWords - 1u) * 4u;
            cp_tail.dst_va = kDstVa + (kBufWords - 1u) * 4u;
            cp_tail.copy_bytes = 4u;
            run_ssbo_frame(1u, {cp_tail}, nullptr);
            if (rec.LastRbHashCheckedBlocks() != 4u || rec.LastRbHashSkippedBlocks() != 3u) {
                std::fprintf(stderr, "vk-self-test FAIL: SsboBlockHash Frame D checked=%llu skipped=%llu (want 4/3)\n",
                             static_cast<unsigned long long>(rec.LastRbHashCheckedBlocks()),
                             static_cast<unsigned long long>(rec.LastRbHashSkippedBlocks()));
                ++errs;
            }

            // Frame E: steady again after CPU patch -> must skip 4/4 blocks
            run_ssbo_frame(0u, {cp_tail}, nullptr);
            if (rec.LastRbHashCheckedBlocks() != 4u || rec.LastRbHashSkippedBlocks() != 4u) {
                std::fprintf(stderr, "vk-self-test FAIL: SsboBlockHash Frame E checked=%llu skipped=%llu (want 4/4)\n",
                             static_cast<unsigned long long>(rec.LastRbHashCheckedBlocks()),
                             static_cast<unsigned long long>(rec.LastRbHashSkippedBlocks()));
                ++errs;
            } else {
                std::printf("vk-self-test: SsboBlockHash 4-block skip/1-bit-flip/CPU-patch-invalidation PASS\n");
            }

            // Frame F: 256 KiB DmaBufferCopy from GPU-zeroed UAV into a brand-new staging dst
            // pre-populated with stale non-zero floats (e.g. 0x3ebacd58 / 0x80000000) must read
            // back all 256 KiB of zeros into guest RAM (regression for >128 KiB GPU->CPU readback).
            constexpr uint64_t kZeroSrcVa = 0x3200000ull;
            constexpr uint64_t kStaleDstVa = 0x3280000ull;
            constexpr uint32_t kRb256Bytes = 256u * 1024u;
            std::memset(fastmem + kZeroSrcVa, 0, kRb256Bytes);
            for (uint32_t off = 0u; off < kRb256Bytes; off += 16u) {
                const uint32_t stale[4] = {0x3ebacd58u, 0xbe602c9eu, 0x80000000u, 0x42b99a42u};
                std::memcpy(fastmem + kStaleDstVa + off, stale, sizeof(stale));
            }
            if (rec.TestEnsureGwSsbo(fastmem, kZeroSrcVa, kRb256Bytes, translate_va, nullptr, translate_span) == 0ull) {
                std::fprintf(stderr, "vk-self-test FAIL: TestEnsureGwSsbo(256 KiB zero src) failed\n");
                ++errs;
            } else {
                gpu::GpuCopyPacket cp_256{};
                cp_256.kind = gpu::GpuCopyKind::DmaBufferCopy;
                cp_256.before_pass_index = 0u;
                cp_256.src_va = kZeroSrcVa;
                cp_256.dst_va = kStaleDstVa;
                cp_256.copy_bytes = kRb256Bytes;
                run_ssbo_frame(1u, {cp_256}, nullptr);
                uint32_t nonzero_cnt = 0u;
                uint32_t first_bad = 0u;
                for (uint32_t off = 0u; off < kRb256Bytes; off += 4u) {
                    uint32_t w = 0u;
                    std::memcpy(&w, fastmem + kStaleDstVa + off, 4u);
                    if (w != 0u) {
                        if (nonzero_cnt == 0u) first_bad = w;
                        ++nonzero_cnt;
                    }
                }
                if (nonzero_cnt != 0u) {
                    std::fprintf(stderr, "vk-self-test FAIL: 256 KiB zero DmaBufferCopy readback left %u nonzero words (first=0x%08x)\n",
                                 nonzero_cnt, first_bad);
                    ++errs;
                } else {
                    std::printf("vk-self-test: 256 KiB DmaBufferCopy zero-over-stale GPU->CPU readback PASS\n");
                }
            }

            // Frame G/H: >512 KiB (2 MiB) GW SSBO sparse per-4KiB-page sync + readback on a mixed CPU+GPU page.
            // GPU writes 0x11223344 at +0x1408c0; CPU writes 0xAABBCCDD at +0x140a20 (same 4 KiB page 0x140!).
            // Both must stay coherent without either side clobbering the other.
            {
                constexpr uint64_t kLargeGwVa = 0x3400000ull;
                constexpr uint32_t kLargeGwSz = 2u * 1024u * 1024u;
                constexpr uint32_t kGpuOff = 0x1408c0u;
                constexpr uint32_t kCpuOff = 0x140a20u;
                std::memset(fastmem + kLargeGwVa, 0, kLargeGwSz);
                const uint64_t large_hva = rec.TestEnsureGwSsbo(
                    fastmem, kLargeGwVa, kLargeGwSz, translate_va, nullptr, translate_span, true);
                const uint64_t sub_gpu_hva = rec.TestEnsureGwSsbo(
                    fastmem, kLargeGwVa + kGpuOff, 256u, translate_va, nullptr, translate_span, true);
                const uint64_t sub_cpu_hva = rec.TestEnsureRoSsbo(
                    fastmem, kLargeGwVa + kCpuOff, 256u, translate_va, nullptr, translate_span, true);
                if (large_hva == 0ull || sub_gpu_hva != large_hva + kGpuOff || sub_cpu_hva != large_hva + kCpuOff) {
                    std::fprintf(stderr, "vk-self-test FAIL: large GW SSBO sub-alias mismatch\n");
                    ++errs;
                } else {
                    std::vector<uint8_t> gpu_val_bytes(4u);
                    const uint32_t kGpuMagic = 0x11223344u;
                    std::memcpy(gpu_val_bytes.data(), &kGpuMagic, 4u);
                    gpu::GpuCopyPacket cp_gpu{};
                    cp_gpu.kind = gpu::GpuCopyKind::InlineBufferWrite;
                    cp_gpu.before_pass_index = 0u;
                    cp_gpu.src_va = 0u;
                    cp_gpu.dst_va = kLargeGwVa + kGpuOff;
                    cp_gpu.copy_bytes = 4u;
                    run_ssbo_frame(0u, {cp_gpu}, &gpu_val_bytes);
                    // Now CPU writes a sibling word inside the exact same 4 KiB page (0x140a20).
                    const uint32_t kCpuMagic = 0xAABBCCDDu;
                    std::memcpy(fastmem + kLargeGwVa + kCpuOff, &kCpuMagic, 4u);
                    run_ssbo_frame(1u, {}, nullptr);
                    uint32_t ram_gpu = 0u;
                    std::memcpy(&ram_gpu, fastmem + kLargeGwVa + kGpuOff, 4u);
                    const uint32_t pool_gpu = rec.TestReadSsboPoolU32(large_hva + kGpuOff);
                    const uint32_t pool_cpu = rec.TestReadSsboPoolU32(large_hva + kCpuOff);
                    if (ram_gpu != kGpuMagic || pool_gpu != kGpuMagic || pool_cpu != kCpuMagic) {
                        std::fprintf(stderr, "vk-self-test FAIL: large GW SSBO mixed 4KiB page ram_gpu=0x%08x pool_gpu=0x%08x pool_cpu=0x%08x\n",
                                     ram_gpu, pool_gpu, pool_cpu);
                        ++errs;
                    } else {
                        std::printf("vk-self-test: >512 KiB GW SSBO sparse mixed-page CPU/GPU sync+readback PASS\n");
                    }
                }
            }

            // An isolated append crosses a bloom page, then relocates up to a neighbour
            // and finally absorbs it. Both old bytes and newly visible bytes must survive.
            {
                constexpr uint64_t base = 0x3710000ull - 32;
                constexpr uint32_t magic = 0x81c32041u;
                std::memset(fastmem + base, 0, 576);
                for (uint32_t off : {0u, 32u, 508u, 512u})
                    std::memcpy(fastmem + base + off, &magic, 4u);
                auto grow = [&](uint32_t size) {
                    return rec.TestEnsureGwSsbo(fastmem, base, size, translate_va, nullptr, translate_span, true);
                };
                auto alias = [&](uint32_t off) {
                    return rec.TestEnsureRoSsbo(fastmem, base + off, 4, translate_va, nullptr, translate_span, true);
                };
                const uint64_t first = grow(32);
                const uint64_t initial_alias = alias(4);
                const auto before = rec.LastStorageTiming();
                const uint64_t extended = grow(96);
                const uint64_t tail = alias(32);
                const uint64_t neighbour = rec.TestEnsureGwSsbo(
                    fastmem, base + 512, 64, translate_va, nullptr, translate_span, true);
                const uint64_t moved = grow(512);
                const uint64_t last = alias(508);
                const uint64_t beside = alias(516);
                const auto after = rec.LastStorageTiming();
                const uint64_t joined = grow(516);
                if (!first || initial_alias != first + 4 || extended != first || tail != extended + 32 ||
                    !neighbour || !moved || moved == extended || last != moved + 508 || beside != neighbour + 4 ||
                    after.rebuilds != before.rebuilds || !joined || alias(572) != joined + 572 ||
                    rec.TestCountGwSsbosCovering(base + 512) != 1 ||
                    rec.TestReadSsboPoolU32(joined) != magic || rec.TestReadSsboPoolU32(joined + 32) != magic ||
                    rec.TestReadSsboPoolU32(joined + 508) != magic || rec.TestReadSsboPoolU32(joined + 512) != magic) {
                    std::fprintf(stderr, "vk-self-test FAIL: incremental GW growth and aliasing\n");
                    ++errs;
                } else {
                    std::printf("vk-self-test: incremental GW growth and aliasing PASS\n");
                }
            }

            // Frame I: RO -> GW promotion must absorb overlapping GW sub-entries (no split-brain duplicates)
            // while preserving live GPU data and sparse CPU/GPU shadow tracking.
            {
                constexpr uint64_t kSplitBase = 0x3800000ull;
                constexpr uint32_t kSplitBigSz = 2u * 1024u * 1024u;
                constexpr uint32_t kSubOff = 0x80000u;
                std::memset(fastmem + kSplitBase, 0, kSplitBigSz);
                const uint64_t sub_hva = rec.TestEnsureGwSsbo(
                    fastmem, kSplitBase + kSubOff, 4096u, translate_va, nullptr, translate_span, true);
                const uint64_t ro_hva = rec.TestEnsureRoSsbo(
                    fastmem, kSplitBase, kSplitBigSz, translate_va, nullptr, translate_span, true);
                std::vector<uint8_t> sub_bytes(4u);
                const uint32_t kSubMagic = 0xDEADBEEFu;
                std::memcpy(sub_bytes.data(), &kSubMagic, 4u);
                gpu::GpuCopyPacket cp_sub{};
                cp_sub.kind = gpu::GpuCopyKind::InlineBufferWrite;
                cp_sub.before_pass_index = 0u;
                cp_sub.src_va = 0u;
                cp_sub.dst_va = kSplitBase + kSubOff;
                cp_sub.copy_bytes = 4u;
                run_ssbo_frame(0u, {cp_sub}, &sub_bytes);
                // CPU writes next word (+4) BEFORE promotion -> promotion's SyncGpuWrittenEntry must sync +4
                // into the absorbed page without clobbering +0 (0xDEADBEEF).
                const uint32_t kCpuNext = 0x55667788u;
                std::memcpy(fastmem + kSplitBase + kSubOff + 4u, &kCpuNext, 4u);
                // Promote the covering 2 MiB RO entry to GW: must absorb kSplitBase + kSubOff cleanly.
                const uint64_t promo_hva = rec.TestEnsureGwSsbo(
                    fastmem, kSplitBase, kSplitBigSz, translate_va, nullptr, translate_span, true);
                const uint32_t cover_cnt = rec.TestCountGwSsbosCovering(kSplitBase + kSubOff);
                const uint32_t preserved_gpu = rec.TestReadSsboPoolU32(promo_hva + kSubOff);
                run_ssbo_frame(1u, {}, nullptr);
                // Next frame: CPU writes +8 -> PreSyncActiveGpuWrittenSsbos must sync +8 cleanly too.
                const uint32_t kCpuNext2 = 0x99AABBCCu;
                std::memcpy(fastmem + kSplitBase + kSubOff + 8u, &kCpuNext2, 4u);
                run_ssbo_frame(0u, {}, nullptr);
                const uint32_t after_gpu = rec.TestReadSsboPoolU32(promo_hva + kSubOff);
                const uint32_t after_cpu = rec.TestReadSsboPoolU32(promo_hva + kSubOff + 4u);
                const uint32_t after_cpu2 = rec.TestReadSsboPoolU32(promo_hva + kSubOff + 8u);
                if (sub_hva == 0ull || ro_hva == 0ull || promo_hva == 0ull || cover_cnt != 1u ||
                    preserved_gpu != kSubMagic || after_gpu != kSubMagic || after_cpu != kCpuNext ||
                    after_cpu2 != kCpuNext2) {
                    std::fprintf(stderr, "vk-self-test FAIL: RO->GW split-brain unify cover=%u pres=0x%08x after_gpu=0x%08x after_cpu=0x%08x after_cpu2=0x%08x\n",
                                 cover_cnt, preserved_gpu, after_gpu, after_cpu, after_cpu2);
                    ++errs;
                } else {
                    std::printf("vk-self-test: RO->GW promotion split-brain unification PASS\n");
                }
            }

            // Frame J: >512 KiB (2.75 MiB) GPU-written scene buffer created over non-zero recycled guest RAM
            // while kDirtyPageCpuBit is still set (stale dp_prev_ / frozen offscreen flush):
            // 1. PreSyncActiveGpuWrittenSsbos must NOT clobber GPU-written unshadowed pages with stale RAM.
            // 2. Sub-range RO alias (EnsureLargeShadowRangeSafe + SyncLargeShadowSubRange) must NOT clobber GPU data.
            // 3. Subsequent genuine CPU write on that same 4 KiB page MUST still propagate to GPU cleanly.
            // 4. Dormant >16 frames with an untouched dirty-page bit must NOT evict the live GPU buffer.
            {
                constexpr uint64_t kSceneVa = 0x3C00000ull;
                constexpr uint32_t kSceneSz = 2752512u; // 0x2a0000 (4096 * 672 B)
                constexpr uint32_t kPage100Off = 100u * 4096u;
                std::vector<uint8_t> dp_storage(4u * cpu::kDirtyPageEntries, 0u);
                uint8_t* dp_tables[4]{
                    dp_storage.data() + 0u * cpu::kDirtyPageEntries,
                    dp_storage.data() + 1u * cpu::kDirtyPageEntries,
                    dp_storage.data() + 2u * cpu::kDirtyPageEntries,
                    dp_storage.data() + 3u * cpu::kDirtyPageEntries,
                };
                // Fill guest RAM with non-zero stale recycled pattern (simulating freed buffer before GPUScene alloc).
                for (uint32_t off = 0u; off < kSceneSz; off += 16u) {
                    const uint32_t pat[4]{0x1f151c99u, off >> 4, 0xffffffffu, 0x00011c99u};
                    std::memcpy(fastmem + kSceneVa + off, pat, 16u);
                }
                rec.SetDirtyPageRing(dp_tables);
                rec.SetCurrentDirtyTableIndex(0u, /*scrub_retired=*/false);
                // Mark dirty bit across entire buffer (pre-existing CPU writes in table 0).
                cpu::MarkGuestDirtyPages(dp_tables[0], kSceneVa, kSceneSz);

                const uint64_t scene_hva = rec.TestEnsureGwSsbo(
                    fastmem, kSceneVa, kSceneSz, translate_va, nullptr, translate_span, true);
                if (scene_hva == 0ull) {
                    std::fprintf(stderr, "vk-self-test FAIL: LargeShadow scene alloc failed\n");
                    ++errs;
                } else {
                    // Frame J0: GPU writes valid primitive word at unshadowed page 100 (+0x64000).
                    constexpr uint32_t kGpuPrim = 0xCAFE0001u;
                    std::vector<uint8_t> prim_bytes(4u);
                    std::memcpy(prim_bytes.data(), &kGpuPrim, 4u);
                    gpu::GpuCopyPacket cp_prim{};
                    cp_prim.kind = gpu::GpuCopyKind::InlineBufferWrite;
                    cp_prim.before_pass_index = 0u;
                    cp_prim.src_va = 0u;
                    cp_prim.dst_va = kSceneVa + kPage100Off;
                    cp_prim.copy_bytes = 4u;
                    run_ssbo_frame(0u, {cp_prim}, &prim_bytes);

                    // Frame J1: Same frozen dirty table 0 (simulating offscreen flush) + Frame J2 rotated table 1
                    // (dp_prev_ = table 0 still dirty!). PreSync MUST keep kGpuPrim intact!
                    rec.SetCurrentDirtyTableIndex(0u, /*scrub_retired=*/false);
                    run_ssbo_frame(1u, {}, nullptr);
                    rec.SetCurrentDirtyTableIndex(1u, /*scrub_retired=*/true);
                    run_ssbo_frame(0u, {}, nullptr);
                    const uint32_t after_presync = rec.TestReadSsboPoolU32(scene_hva + kPage100Off);

                    // Bind RO sub-range covering page 100 -> EnsureLargeShadowRangeSafe + SyncLargeShadowSubRange
                    // MUST NOT overwrite kGpuPrim with stale 0x1f151c99 from guest RAM!
                    const uint64_t ro_sub_hva = rec.TestEnsureRoSsbo(
                        fastmem, kSceneVa + kPage100Off, 4096u, translate_va, nullptr, translate_span, true);
                    rec.SetCurrentDirtyTableIndex(2u, /*scrub_retired=*/true);
                    run_ssbo_frame(1u, {}, nullptr);
                    const uint32_t after_ro_sub = rec.TestReadSsboPoolU32(scene_hva + kPage100Off);

                    // Now CPU genuinely modifies +0x64004 on page 100 -> MUST propagate while keeping +0x64000!
                    constexpr uint32_t kNewCpu = 0xBEEF0002u;
                    std::memcpy(fastmem + kSceneVa + kPage100Off + 4u, &kNewCpu, 4u);
                    cpu::MarkGuestDirtyPages(dp_tables[3], kSceneVa + kPage100Off, 16u);
                    rec.SetCurrentDirtyTableIndex(3u, /*scrub_retired=*/true);
                    run_ssbo_frame(0u, {}, nullptr);
                    const uint32_t after_cpu_gpu = rec.TestReadSsboPoolU32(scene_hva + kPage100Off);
                    const uint32_t after_cpu_new = rec.TestReadSsboPoolU32(scene_hva + kPage100Off + 4u);

                    if (ro_sub_hva != scene_hva + kPage100Off || after_presync != kGpuPrim ||
                        after_ro_sub != kGpuPrim || after_cpu_gpu != kGpuPrim || after_cpu_new != kNewCpu) {
                        std::fprintf(stderr,
                                     "vk-self-test FAIL: LargeShadow stale-RAM guard presync=0x%08x ro_sub=0x%08x "
                                     "after_gpu=0x%08x after_cpu=0x%08x (want 0x%08x / 0x%08x)\n",
                                     after_presync, after_ro_sub, after_cpu_gpu, after_cpu_new, kGpuPrim, kNewCpu);
                        ++errs;
                    } else {
                        std::printf("vk-self-test: >512 KiB LargeShadow stale-RAM & sub-range guard PASS\n");
                    }
                }
                uint8_t* null_dp[4]{nullptr, nullptr, nullptr, nullptr};
                rec.SetDirtyPageRing(null_dp);
            }
        }
        rec.SetForceSsboBlockHash(false);
    }

    // ---- Pitch-Linear GPU->CPU Readback Self-Test (Linear RT + Fermi2D non-RT + DMA I2B + 2D-Array slices) ----
    {
        constexpr uint64_t kLinRtVa = 0x3100000ull;       // 16x4 RGBA16F pitch-linear RT (pitch=128)
        constexpr uint64_t kBlRtVa = 0x3110000ull;        // 10x4 RGBA16F block-linear RT
        constexpr uint64_t kFermiDstVa = 0x3120000ull;    // non-RT linear dst for Fermi2DBlit (pitch=128)
        constexpr uint64_t kDmaDstVa = 0x3130000ull;      // non-RT linear dst for DmaImageToBuffer (pitch=128)
        constexpr uint64_t kArrVa = 0x3140000ull;         // 10x4x3 RGBA16F 2D-array (layer_stride=0x2000)
        constexpr uint64_t kArrFermiDstVa = 0x3150000ull; // slice 1 via Fermi2DBlit(src_layer=1)
        constexpr uint64_t kArrDmaDstVa = 0x3160000ull;   // slice 2 via DmaImageToBuffer(src_layer=2)
        constexpr uint64_t kArrOffDstVa = 0x3170000ull;   // slice 2 via DmaImageToBuffer(src_va + 2*stride)
        constexpr uint32_t kArrStride = 0x2000u;
        constexpr uint32_t kPitch = 128u;
        constexpr uint32_t kH = 4u;

        std::memset(fastmem + kLinRtVa, 0x33, kPitch * kH);
        std::memset(fastmem + kFermiDstVa, 0x5A, kPitch * kH);
        std::memset(fastmem + kDmaDstVa, 0xA5, kPitch * kH);
        std::memset(fastmem + kArrFermiDstVa, 0x6B, kPitch * kH);
        std::memset(fastmem + kArrDmaDstVa, 0xB6, kPitch * kH);
        std::memset(fastmem + kArrOffDstVa, 0xC9, kPitch * kH);

        rec.BeginFrameSlot(1u);
        fe.BeginFrame(1u);
        const uint32_t pb_rb[] = {
            hdr(0x0000u, 1u, 0u), 0xC797u,
            hdr(0x0000u, 1u, 3u), 0x902Du,
            hdr(0x0000u, 1u, 4u), 0xC7B5u,
            hdr(0x043Eu, 1u, 0u), 0u, // clear_control = full clear
            hdr(0x0487u, 1u, 0u), 1u, // 1 color RT

            // Pass A: Pitch-linear Maxwell3D RGBA16F RT (pitch=128 -> 16x4), clear=(0.5, 1.0, -2.0, 0.25)
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kLinRtVa), kPitch, kH, 0xCAu, (1u << 12), 1u, 0u, 0u,
            hdr(0x0360u, 4u, 0u), f32u(0.5f), f32u(1.0f), f32u(-2.0f), f32u(0.25f),
            hdr(0x0674u, 1u, 0u), 0x3Cu,

            // Pass B: Block-linear RGBA16F RT (10x4), clear=(2.0, -0.5, 0.125, 4.0)
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kBlRtVa), 10u, kH, 0xCAu, 0u, 1u, 0u, 0u,
            hdr(0x0360u, 4u, 0u), f32u(2.0f), f32u(-0.5f), f32u(0.125f), f32u(4.0f),
            hdr(0x0674u, 1u, 0u), 0x3Cu,

            // Fermi2DBlit: block-linear kBlRtVa -> non-RT linear kFermiDstVa (pitch=128)
            hdr(0x0080u, 10u, 3u), 0xCAu, 1u, 0u, 1u, 0u, kPitch, 10u, kH, 0u, static_cast<uint32_t>(kFermiDstVa),
            hdr(0x008Cu, 10u, 3u), 0xCAu, 0u, 0u, 1u, 0u, 0u, 10u, kH, 0u, static_cast<uint32_t>(kBlRtVa),
            hdr(0x0223u, 1u, 3u), 0u,
            hdr(0x022Cu, 12u, 3u), 0u, 0u, 10u, kH, 0u, 1u, 0u, 1u, 0u, 0u, 0u, 0u,

            // MaxwellDMA CopyBlockLinearToPitch: kBlRtVa (byte-addressed sw=80, bpp=1) -> kDmaDstVa (pitch=128)
            hdr(0x0100u, 8u, 4u), 0u, static_cast<uint32_t>(kBlRtVa), 0u, static_cast<uint32_t>(kDmaDstVa), 0u, kPitch, 80u, kH,
            hdr(0x01CAu, 6u, 4u), 0u, 80u, kH, 1u, 0u, 0u,
            hdr(0x00C0u, 1u, 4u), 0x302u,

            // Pass C/D/E: Block-linear 10x4x3 RGBA16F 2D-array (vol_pool_), distinct color per slice!
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kArrVa), 10u, kH, 0xCAu, 0u, 3u, kArrStride / 4u, 0u,
            hdr(0x0360u, 4u, 0u), f32u(1.0f), f32u(0.0f), f32u(0.0f), f32u(1.0f),
            hdr(0x0674u, 1u, 0u), 0x3Cu, // slice 0 (and initial all-slice clear)
            hdr(0x0208u, 1u, 0u), 1u,    // rt_base_layer = 1
            hdr(0x0360u, 4u, 0u), f32u(0.0f), f32u(2.0f), f32u(0.0f), f32u(0.5f),
            hdr(0x0674u, 1u, 0u), 0x3Cu, // slice 1
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kArrVa + 2u * kArrStride), 10u, kH, 0xCAu, 0u, 1u, kArrStride / 4u, 0u,
            hdr(0x0360u, 4u, 0u), f32u(0.0f), f32u(0.0f), f32u(-4.0f), f32u(0.25f),
            hdr(0x0674u, 1u, 0u), 0x3Cu, // slice 2 via slice-offset VA

            // Fermi2DBlit slice 1 of 2D-array -> kArrFermiDstVa (pitch=128)
            hdr(0x0080u, 10u, 3u), 0xCAu, 1u, 0u, 1u, 0u, kPitch, 10u, kH, 0u, static_cast<uint32_t>(kArrFermiDstVa),
            hdr(0x008Cu, 10u, 3u), 0xCAu, 0u, 0u, 3u, 1u, 0u, 10u, kH, 0u, static_cast<uint32_t>(kArrVa),
            hdr(0x0223u, 1u, 3u), 0u,
            hdr(0x022Cu, 12u, 3u), 0u, 0u, 10u, kH, 0u, 1u, 0u, 1u, 0u, 0u, 0u, 0u,

            // MaxwellDMA CopyBlockLinearToPitch slice 2 by src_layer=2 -> kArrDmaDstVa (pitch=128)
            hdr(0x0100u, 8u, 4u), 0u, static_cast<uint32_t>(kArrVa), 0u, static_cast<uint32_t>(kArrDmaDstVa), 0u, kPitch, 80u, kH,
            hdr(0x01CAu, 6u, 4u), 0u, 80u, kH, 3u, 2u, 0u,
            hdr(0x00C0u, 1u, 4u), 0x302u,

            // MaxwellDMA CopyBlockLinearToPitch slice 2 by slice-offset VA -> kArrOffDstVa (pitch=128)
            hdr(0x0100u, 8u, 4u), 0u, static_cast<uint32_t>(kArrVa + 2u * kArrStride), 0u, static_cast<uint32_t>(kArrOffDstVa), 0u, kPitch, 80u, kH,
            hdr(0x01CAu, 6u, 4u), 0u, 80u, kH, 1u, 0u, 0u,
            hdr(0x00C0u, 1u, 4u), 0x302u,
        };
        fe.ProcessPushbuffer(pb_rb, sizeof(pb_rb) / sizeof(pb_rb[0]), 0x1050000ull);
        fe.EndFrame();
        rec.UboRing().FlushWritten();
        rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts);
        const auto ft_rb = rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, false,
                                                   &fe.DrawResourcesList(), &fe.Computes(), &fe.GpuCopies());
        rec.DrainCompletedSsboReadbacksForSlot(1u, fastmem, translate_va, nullptr,
                                               translate_span_ts, false, 0.0, 0ull, false);
        auto check_fp16_rect = [&](const char* label, uint64_t dst_va, uint32_t w_px,
                                   uint16_t e0, uint16_t e1, uint16_t e2, uint16_t e3, uint8_t pad_sentinel) {
            bool ok = ft_rb.ok;
            uint16_t bad[4]{};
            uint32_t bad_x = 0, bad_y = 0;
            uint8_t bad_pad = pad_sentinel;
            for (uint32_t y = 0; y < kH && ok; ++y) {
                const uint8_t* row = fastmem + dst_va + static_cast<size_t>(y) * kPitch;
                for (uint32_t x = 0; x < w_px; ++x) {
                    uint16_t got[4]{};
                    std::memcpy(got, row + x * 8u, 8u);
                    if (got[0] != e0 || got[1] != e1 || got[2] != e2 || got[3] != e3) {
                        std::memcpy(bad, got, 8u);
                        bad_x = x; bad_y = y;
                        ok = false;
                        break;
                    }
                }
                for (uint32_t b = w_px * 8u; b < kPitch && ok; ++b) {
                    if (row[b] != pad_sentinel) {
                        bad_pad = row[b];
                        bad_x = b; bad_y = y;
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok) {
                std::fprintf(stderr,
                             "vk-self-test FAIL: linear readback %s mismatch at (%u,%u) got=[%04x,%04x,%04x,%04x] pad=0x%02x "
                             "(want=[%04x,%04x,%04x,%04x] pad=0x%02x)\n",
                             label, bad_x, bad_y, bad[0], bad[1], bad[2], bad[3], bad_pad, e0, e1, e2, e3, pad_sentinel);
                ++errs;
            }
        };
        // IEEE FP16 bit patterns: 0.5=0x3800, 1.0=0x3C00, -2.0=0xC000, 0.25=0x3400
        check_fp16_rect("LinearM3dRT", kLinRtVa, 16u, 0x3800u, 0x3C00u, 0xC000u, 0x3400u, 0x33u);
        // 2.0=0x4000, -0.5=0xB800, 0.125=0x3000, 4.0=0x4400
        check_fp16_rect("Fermi2D_NonRtDst", kFermiDstVa, 10u, 0x4000u, 0xB800u, 0x3000u, 0x4400u, 0x5Au);
        check_fp16_rect("DmaImageToBuffer_RT", kDmaDstVa, 10u, 0x4000u, 0xB800u, 0x3000u, 0x4400u, 0xA5u);
        // Slice 1: (0.0, 2.0, 0.0, 0.5) -> [0x0000, 0x4000, 0x0000, 0x3800]
        check_fp16_rect("Fermi2D_2DArray_Slice1", kArrFermiDstVa, 10u, 0x0000u, 0x4000u, 0x0000u, 0x3800u, 0x6Bu);
        // Slice 2: (0.0, 0.0, -4.0, 0.25) -> [0x0000, 0x0000, 0xC400, 0x3400]
        check_fp16_rect("DmaI2B_2DArray_Slice2_Layer", kArrDmaDstVa, 10u, 0x0000u, 0x0000u, 0xC400u, 0x3400u, 0xB6u);
        check_fp16_rect("DmaI2B_2DArray_Slice2_OffsetVA", kArrOffDstVa, 10u, 0x0000u, 0x0000u, 0xC400u, 0x3400u, 0xC9u);
        if (errs == 0) {
            std::printf("vk-self-test: LinearM3dRT + Fermi2D(non-RT & 2D-array) + DmaImageToBuffer(RT & 2D-array) readback PASS\n");
        }
    }

    // Sub-test: Partial-scissor clear followed by full-screen clear on same RT (draw_count == 0)
    // followed by a standalone partial-scissor clear on another RT. Verifies strict chronological
    // clear execution on Vulkan (full LOAD_OP_CLEAR must NOT execute before an earlier ClearRectOp).
    {
        constexpr uint64_t kPrtRtVa = 0x3500000ull;   // 64x32 RGBA16F: partial (0,0,0,0) -> full (0,0,0,1)
        constexpr uint64_t kPrtOutVa = 0x3540000ull;  // 64x32 linear readback (pitch = 512)
        constexpr uint64_t kSoloRtVa = 0x3580000ull;  // 64x32 RGBA16F: full (0,0,0,1) -> standalone partial (1,0,0,0)
        constexpr uint64_t kSoloOutVa = 0x35C0000ull; // 64x32 linear readback (pitch = 512)
        constexpr uint32_t kPW = 64u, kPH = 32u, kPPitch = 512u;
        std::memset(fastmem + kPrtOutVa, 0x55, kPPitch * kPH);
        std::memset(fastmem + kSoloOutVa, 0x66, kPPitch * kPH);

        rec.BeginFrameSlot(0u);
        fe.BeginFrame(0u);
        const uint32_t pb_clr_order[] = {
            // Bind kPrtRtVa (64x32 RGBA16F = 0xCA)
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kPrtRtVa), kPW, kPH, 0xCAu, 0u, 1u, 0u, 0u,
            hdr(0x0487u, 1u, 0u), 1u,
            // 1) Partial scissor (0,0)-(32,16) clear to (0,0,0,0)
            hdr(0x0380u, 3u, 0u), 1u, (32u << 16) | 0u, (16u << 16) | 0u,
            hdr(0x0360u, 4u, 0u), f32u(0.0f), f32u(0.0f), f32u(0.0f), f32u(0.0f),
            hdr(0x043Eu, 1u, 0u), 0x101u, // ClearControl: respect_stencil_mask | use_scissor
            hdr(0x0674u, 1u, 0u), 0x3Cu,
            // 2) Full scissor (0,0)-(64,32) clear to (0,0,0,1) -> MUST overwrite entire 64x32 including TL (0,0)-(32,16)!
            hdr(0x0380u, 3u, 0u), 1u, (kPW << 16) | 0u, (kPH << 16) | 0u,
            hdr(0x0360u, 4u, 0u), f32u(0.0f), f32u(0.0f), f32u(0.0f), f32u(1.0f),
            hdr(0x0674u, 1u, 0u), 0x3Cu,
            // Read back kPrtRtVa -> kPrtOutVa via MaxwellDMA CopyBlockLinearToPitch
            hdr(0x0100u, 8u, 4u), 0u, static_cast<uint32_t>(kPrtRtVa), 0u, static_cast<uint32_t>(kPrtOutVa), 0u, kPPitch, kPW * 8u, kPH,
            hdr(0x01CAu, 6u, 4u), 0u, kPW * 8u, kPH, 1u, 0u, 0u,
            hdr(0x00C0u, 1u, 4u), 0x302u,

            // Bind kSoloRtVa (64x32 RGBA16F): full clear (0,0,0,1) -> switch away & back -> standalone partial clear (1,0,0,0)
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kSoloRtVa), kPW, kPH, 0xCAu, 0u, 1u, 0u, 0u,
            hdr(0x0380u, 3u, 0u), 1u, (kPW << 16) | 0u, (kPH << 16) | 0u,
            hdr(0x0360u, 4u, 0u), f32u(0.0f), f32u(0.0f), f32u(0.0f), f32u(1.0f),
            hdr(0x0674u, 1u, 0u), 0x3Cu,
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kPrtRtVa), kPW, kPH, 0xCAu, 0u, 1u, 0u, 0u,
            hdr(0x0200u, 9u, 0u), 0u, static_cast<uint32_t>(kSoloRtVa), kPW, kPH, 0xCAu, 0u, 1u, 0u, 0u,
            hdr(0x0380u, 3u, 0u), 1u, (32u << 16) | 0u, (16u << 16) | 0u,
            hdr(0x0360u, 4u, 0u), f32u(1.0f), f32u(0.0f), f32u(0.0f), f32u(0.0f),
            hdr(0x0674u, 1u, 0u), 0x3Cu,
            // Read back kSoloRtVa -> kSoloOutVa
            hdr(0x0100u, 8u, 4u), 0u, static_cast<uint32_t>(kSoloRtVa), 0u, static_cast<uint32_t>(kSoloOutVa), 0u, kPPitch, kPW * 8u, kPH,
            hdr(0x01CAu, 6u, 4u), 0u, kPW * 8u, kPH, 1u, 0u, 0u,
            hdr(0x00C0u, 1u, 4u), 0x302u,
        };
        fe.ProcessPushbuffer(pb_clr_order, sizeof(pb_clr_order) / sizeof(pb_clr_order[0]), 0x1060000ull);
        fe.EndFrame();
        rec.UboRing().FlushWritten();
        rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts);
        const auto ft_co = rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, false,
                                                   &fe.DrawResourcesList(), &fe.Computes(), &fe.GpuCopies());
        rec.DrainCompletedSsboReadbacksForSlot(0u, fastmem, translate_va, nullptr,
                                               translate_span_ts, false, 0.0, 0ull, false);
        auto chk_px = [&](const char* name, uint64_t va, uint32_t x, uint32_t y,
                          uint16_t e0, uint16_t e1, uint16_t e2, uint16_t e3) {
            uint16_t got[4]{};
            std::memcpy(got, fastmem + va + static_cast<size_t>(y) * kPPitch + x * 8u, 8u);
            if (!ft_co.ok || got[0] != e0 || got[1] != e1 || got[2] != e2 || got[3] != e3) {
                std::fprintf(stderr, "vk-self-test FAIL: %s (%u,%u) got=[%04x,%04x,%04x,%04x] want=[%04x,%04x,%04x,%04x]\n",
                             name, x, y, got[0], got[1], got[2], got[3], e0, e1, e2, e3);
                ++errs;
            }
        };
        // kPrtRtVa: BOTH top-left (inside earlier partial scissor) AND top-right must be (0,0,0,1)
        chk_px("PartialThenFull_TL", kPrtOutVa, 8u, 4u, 0x0000u, 0x0000u, 0x0000u, 0x3C00u);
        chk_px("PartialThenFull_TR", kPrtOutVa, 48u, 4u, 0x0000u, 0x0000u, 0x0000u, 0x3C00u);
        chk_px("PartialThenFull_BR", kPrtOutVa, 48u, 24u, 0x0000u, 0x0000u, 0x0000u, 0x3C00u);
        // kSoloRtVa: top-left must be (1,0,0,0), outside must remain (0,0,0,1)
        chk_px("StandalonePartial_TL", kSoloOutVa, 8u, 4u, 0x3C00u, 0x0000u, 0x0000u, 0x0000u);
        chk_px("StandalonePartial_TR", kSoloOutVa, 48u, 4u, 0x0000u, 0x0000u, 0x0000u, 0x3C00u);
        chk_px("StandalonePartial_BR", kSoloOutVa, 48u, 24u, 0x0000u, 0x0000u, 0x0000u, 0x3C00u);
        if (errs == 0) {
            std::printf("vk-self-test: partial->full & standalone partial-scissor clear ordering PASS\n");
        }
    }

    // Sub-test: #3360 sub-page NativeOrderRanges mark/merge/split/clear + #3272b whole-surface
    // zero RT clear SSBO mirror (exact block-aligned unconditional zero clear zeroes overlapping
    // GPU-written SSBO; padded height or conditional render_enable leaves overlapping SSBO intact).
    {
        // 1) Sub-page NativeOrderRanges invariant check (#3360)
        const std::pair<uint64_t, uint64_t> m0[1] = {{0x4100000ull, 0x400ull}};
        const std::pair<uint64_t, uint64_t> m1[1] = {{0x4100400ull, 0x400ull}};
        const std::pair<uint64_t, uint64_t> hole[1] = {{0x4100200ull, 0x200ull}};
        const std::pair<uint64_t, uint64_t> all[1] = {{0x4100000ull, 0x800ull}};
        rec.MarkNativeOrderRanges(m0, 1u);
        if (!rec.IsNativeOrderRange(0x4100000ull, 0x400ull) || rec.IsNativeOrderRange(0x4100400ull, 0x400ull)) {
            std::fprintf(stderr, "vk-self-test FAIL: NativeOrderRanges sub-page isolation failed\n");
            ++errs;
        }
        rec.MarkNativeOrderRanges(m1, 1u);
        rec.ClearNativeOrderRanges(hole, 1u);
        if (!rec.IsNativeOrderRange(0x4100000ull, 0x200ull) || rec.IsNativeOrderRange(0x4100200ull, 0x200ull) ||
            !rec.IsNativeOrderRange(0x4100400ull, 0x400ull)) {
            std::fprintf(stderr, "vk-self-test FAIL: NativeOrderRanges merge/split failed\n");
            ++errs;
        }
        rec.ClearNativeOrderRanges(all, 1u);
        if (rec.IsNativeOrderRange(0x4100000ull, 0x800ull)) {
            std::fprintf(stderr, "vk-self-test FAIL: NativeOrderRanges full clear failed\n");
            ++errs;
        }

        // 2) Whole-surface zero RT clear -> overlapping GPU SSBO mirror (#3272b)
        constexpr uint64_t kZeroRtVa = 0x3600000ull; // 64x32 RGBA16F bh=4 (16384 B exact, unconditional)
        constexpr uint64_t kPadRtVa  = 0x3620000ull; // 64x24 RGBA16F bh=4 (16384 B tiled != 12288 B px)
        constexpr uint64_t kCondRtVa = 0x3640000ull; // 64x32 RGBA16F bh=4 (conditional re_mode=2)
        constexpr uint32_t kSz = 16384u;
        for (uint32_t w = 0u; w < kSz / 4u; ++w) {
            const uint32_t v0 = 0xDEADBEEFu, v1 = 0xCAFEBABEu, v2 = 0x11223344u;
            std::memcpy(fastmem + kZeroRtVa + w * 4u, &v0, 4u);
            std::memcpy(fastmem + kPadRtVa  + w * 4u, &v1, 4u);
            std::memcpy(fastmem + kCondRtVa + w * 4u, &v2, 4u);
        }
        const uint64_t h0 = rec.TestEnsureGwSsbo(fastmem, kZeroRtVa, kSz, translate_va, nullptr, translate_span);
        const uint64_t h1 = rec.TestEnsureGwSsbo(fastmem, kPadRtVa,  kSz, translate_va, nullptr, translate_span);
        const uint64_t h2 = rec.TestEnsureGwSsbo(fastmem, kCondRtVa, kSz, translate_va, nullptr, translate_span);
        if (h0 == 0ull || h1 == 0ull || h2 == 0ull) {
            std::fprintf(stderr, "vk-self-test FAIL: #3272b TestEnsureGwSsbo failed\n");
            ++errs;
        } else {
            uint64_t bloom[512]{};
            const std::pair<uint64_t, uint64_t> gw_ranges[3] = {
                {kZeroRtVa, kZeroRtVa + kSz},
                {kPadRtVa,  kPadRtVa  + kSz},
                {kCondRtVa, kCondRtVa + kSz},
            };
            fe.SetGpuWrittenFilter(bloom, true, kZeroRtVa, kCondRtVa + kSz, gw_ranges, 3u);

            rec.BeginFrameSlot(1u);
            fe.BeginFrame(1u);
            const uint32_t pb_zc[] = {
                hdr(0x0487u, 1u), 1u,
                hdr(0x043Eu, 1u), 0u, // ClearControl: full clear
                hdr(0x0360u, 4u), 0u, 0u, 0u, 0u, // RGBA = (0,0,0,0)
                // RT0 = kZeroRtVa (64x32 RGBA16F=0xCA, rmem=0x20 -> bh_gobs=4 -> 32 rows exact)
                hdr(0x0556u, 1u), 1u, hdr(0x0651u, 1u), 0u, // render_enable=True, override=None
                hdr(0x0200u, 9u), 0u, static_cast<uint32_t>(kZeroRtVa), 64u, 32u, 0xCAu, 0x20u, 1u, 0u, 0u,
                hdr(0x0674u, 1u), 0x3Cu,
                // RT0 = kPadRtVa (64x24 RGBA16F, bh_gobs=4 -> has 8 rows of tiling padding -> MUST NOT mirror!)
                hdr(0x0200u, 9u), 0u, static_cast<uint32_t>(kPadRtVa), 64u, 24u, 0xCAu, 0x20u, 1u, 0u, 0u,
                hdr(0x0674u, 1u), 0x3Cu,
                // RT0 = kCondRtVa (64x32 RGBA16F, bh_gobs=4, render_enable=Conditional -> MUST NOT mirror!)
                hdr(0x0556u, 1u), 2u, hdr(0x0651u, 1u), 0u,
                hdr(0x0200u, 9u), 0u, static_cast<uint32_t>(kCondRtVa), 64u, 32u, 0xCAu, 0x20u, 1u, 0u, 0u,
                hdr(0x0674u, 1u), 0x3Cu,
                hdr(0x0556u, 1u), 1u,
            };
            fe.ProcessPushbuffer(pb_zc, sizeof(pb_zc) / sizeof(pb_zc[0]), 0x1070000ull);
            fe.EndFrame();
            rec.UboRing().FlushWritten();
            rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                    translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts,
                                    nullptr, &fe.GpuCopies());
            const auto ft_zc = rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, false,
                                                       &fe.DrawResourcesList(), &fe.Computes(), &fe.GpuCopies());
            rec.DrainCompletedSsboReadbacksForSlot(1u, fastmem, translate_va, nullptr,
                                                   translate_span_ts, false, 0.0, 0ull, true);
            uint32_t z0 = 1u, z_last = 1u, p0 = 0u, c0 = 0u;
            std::memcpy(&z0,     fastmem + kZeroRtVa, 4u);
            std::memcpy(&z_last, fastmem + kZeroRtVa + kSz - 4u, 4u);
            std::memcpy(&p0,     fastmem + kPadRtVa, 4u);
            std::memcpy(&c0,     fastmem + kCondRtVa, 4u);
            if (!ft_zc.ok || z0 != 0u || z_last != 0u || p0 != 0xCAFEBABEu || c0 != 0x11223344u) {
                std::fprintf(stderr,
                             "vk-self-test FAIL: #3272b zero-clear mirror z0=0x%08x z_last=0x%08x p0=0x%08x c0=0x%08x\n",
                             z0, z_last, p0, c0);
                ++errs;
            } else {
                std::printf("vk-self-test: #3360 NativeOrderRanges + #3272b zero-clear SSBO mirror PASS\n");
            }
        }
    }

    // ---- Sub-test: WSI swapchain image release on primary CB end OOM (-2) ----
    // Verifies both VK_EXT_swapchain_maintenance1 release and QueuePresentKHR fallback drain img_avail_sem_
    // and never leak swapchain images across repeated primary CB allocation failures.
    {
        VkImage mock_img = VK_NULL_HANDLE;
        VkDeviceMemory mock_mem = VK_NULL_HANDLE;
        VkImageView mock_view = VK_NULL_HANDLE;
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_B8G8R8A8_UNORM;
        ici.extent = {W, H, 1u};
        ici.mipLevels = 1u;
        ici.arrayLayers = 1u;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        bool mock_ok = (vk.CreateImage(vk.device, &ici, nullptr, &mock_img) == VK_SUCCESS);
        if (mock_ok) {
            VkMemoryRequirements mr{};
            vk.GetImageMemoryRequirements(vk.device, mock_img, &mr);
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size,
                                     vk.FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
            mock_ok = (vk.AllocateMemory(vk.device, &mai, nullptr, &mock_mem) == VK_SUCCESS &&
                       vk.BindImageMemory(vk.device, mock_img, mock_mem, 0) == VK_SUCCESS);
        }
        if (mock_ok) {
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = mock_img;
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = VK_FORMAT_B8G8R8A8_UNORM;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u};
            mock_ok = (vk.CreateImageView(vk.device, &ivci, nullptr, &mock_view) == VK_SUCCESS);
        }
        if (!mock_ok) {
            std::fprintf(stderr, "vk-self-test FAIL: WSI recovery mock image setup failed\n");
            ++errs;
        } else {
            struct MockWsiState {
                bool held[4]{};
                bool sem_signaled = false;
                bool pres_sem_signaled = false;
                VkSemaphore acq_sem = VK_NULL_HANDLE;
                VkSemaphore pres_sem = VK_NULL_HANDLE;
                uint32_t next_idx = 0;
                uint32_t acq_ok = 0;
                uint32_t rel_ok = 0;
                uint32_t pres_ok = 0;
                bool proto_err = false;
                PFN_vkEndCommandBuffer orig_end = nullptr;
                PFN_vkCmdPipelineBarrier orig_bar = nullptr;
            };
            static MockWsiState s_wsi;
            s_wsi = MockWsiState{};
            s_wsi.orig_end = vk.EndCommandBuffer;
            s_wsi.orig_bar = vk.CmdPipelineBarrier;

            const bool orig_has_sc = vk.has_swapchain;
            const VkSwapchainKHR orig_sc = vk.swapchain;
            const uint32_t orig_sc_cnt = vk.swapchain_image_count;
            const bool orig_can_dst = vk.swapchain_can_transfer_dst;
            const VkExtent2D orig_ext = vk.swapchain_extent;
            const auto orig_acq = vk.AcquireNextImageKHR;
            const auto orig_sub = vk.QueueSubmit;
            const auto orig_pres = vk.QueuePresentKHR;
            const auto orig_rel = vk.ReleaseSwapchainImagesEXT;
            const auto orig_end = vk.EndCommandBuffer;
            const auto orig_bar = vk.CmdPipelineBarrier;

            vk.has_swapchain = true;
            vk.swapchain = reinterpret_cast<VkSwapchainKHR>(0x1234ull);
            vk.swapchain_image_count = 4u;
            vk.swapchain_can_transfer_dst = true;
            vk.swapchain_extent = {W, H};
            vk.CmdPipelineBarrier = [](VkCommandBuffer cb, VkPipelineStageFlags ss, VkPipelineStageFlags ds,
                                       VkDependencyFlags df, uint32_t mc, const VkMemoryBarrier* mb,
                                       uint32_t bc, const VkBufferMemoryBarrier* bb,
                                       uint32_t ic, const VkImageMemoryBarrier* ib) {
                if (ic > 0u && ib != nullptr) {
                    std::vector<VkImageMemoryBarrier> patched(ib, ib + ic);
                    for (auto& b : patched) {
                        if (b.oldLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                        if (b.newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                    }
                    s_wsi.orig_bar(cb, ss, ds, df, mc, mb, bc, bb, ic, patched.data());
                    return;
                }
                s_wsi.orig_bar(cb, ss, ds, df, mc, mb, bc, bb, ic, ib);
            };
            for (uint32_t i = 0u; i < 4u; ++i) {
                vk.swapchain_images[i] = mock_img;
                vk.swapchain_views[i] = mock_view;
            }
            vk.AcquireNextImageKHR = [](VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore sem,
                                        VkFence, uint32_t* pIdx) -> VkResult {
                if (s_wsi.sem_signaled) { s_wsi.proto_err = true; return VK_ERROR_VALIDATION_FAILED_EXT; }
                for (uint32_t k = 0u; k < 4u; ++k) {
                    const uint32_t idx = (s_wsi.next_idx + k) % 4u;
                    if (!s_wsi.held[idx]) {
                        s_wsi.held[idx] = true;
                        s_wsi.sem_signaled = true;
                        s_wsi.acq_sem = sem;
                        s_wsi.next_idx = (idx + 1u) % 4u;
                        ++s_wsi.acq_ok;
                        *pIdx = idx;
                        return VK_SUCCESS;
                    }
                }
                return VK_TIMEOUT;
            };
            vk.EndCommandBuffer = [](VkCommandBuffer cb) -> VkResult {
                (void)s_wsi.orig_end(cb);
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            };
            vk.QueueSubmit = [](VkQueue, uint32_t count, const VkSubmitInfo* submits, VkFence) -> VkResult {
                if (count != 1u || submits[0].commandBufferCount != 0u ||
                    submits[0].waitSemaphoreCount != 1u || submits[0].pWaitSemaphores[0] != s_wsi.acq_sem ||
                    !s_wsi.sem_signaled) {
                    s_wsi.proto_err = true;
                    return VK_ERROR_VALIDATION_FAILED_EXT;
                }
                s_wsi.sem_signaled = false;
                if (submits[0].signalSemaphoreCount == 1u) {
                    s_wsi.pres_sem = submits[0].pSignalSemaphores[0];
                    s_wsi.pres_sem_signaled = true;
                }
                return VK_SUCCESS;
            };
            auto mock_release = [](VkDevice, const VkReleaseSwapchainImagesInfoEXT* info) -> VkResult {
                if (s_wsi.sem_signaled || !info || info->imageIndexCount != 1u) {
                    s_wsi.proto_err = true;
                    return VK_ERROR_VALIDATION_FAILED_EXT;
                }
                const uint32_t idx = info->pImageIndices[0];
                if (idx >= 4u || !s_wsi.held[idx]) {
                    s_wsi.proto_err = true;
                    return VK_ERROR_VALIDATION_FAILED_EXT;
                }
                s_wsi.held[idx] = false;
                ++s_wsi.rel_ok;
                return VK_SUCCESS;
            };
            vk.QueuePresentKHR = [](VkQueue, const VkPresentInfoKHR* info) -> VkResult {
                if (s_wsi.sem_signaled || !s_wsi.pres_sem_signaled || !info || info->swapchainCount != 1u ||
                    info->waitSemaphoreCount != 1u || info->pWaitSemaphores[0] != s_wsi.pres_sem) {
                    s_wsi.proto_err = true;
                    return VK_ERROR_VALIDATION_FAILED_EXT;
                }
                const uint32_t idx = info->pImageIndices[0];
                if (idx >= 4u || !s_wsi.held[idx]) {
                    s_wsi.proto_err = true;
                    return VK_ERROR_VALIDATION_FAILED_EXT;
                }
                s_wsi.pres_sem_signaled = false;
                s_wsi.held[idx] = false;
                ++s_wsi.pres_ok;
                return VK_SUCCESS;
            };

            auto run_oom_batch = [&](bool use_release_ext) {
                s_wsi = MockWsiState{};
                s_wsi.orig_end = orig_end;
                s_wsi.orig_bar = orig_bar;
                vk.ReleaseSwapchainImagesEXT = use_release_ext ? mock_release : nullptr;
                for (uint32_t iter = 0u; iter < 6u; ++iter) {
                    rec.BeginFrameSlot(iter & 1u);
                    fe.BeginFrame(iter);
                    const uint32_t pb_oom[] = {
                        hdr(0x0200u, 5u), 0u, static_cast<uint32_t>(kRtVa), 64u, 64u, 0x000000D5u,
                        hdr(0x0487u, 1u), 1u,
                        hdr(0x0360u, 4u), 0u, 0u, 0u, f32u(1.0f),
                        hdr(0x043Eu, 1u), 0u,
                        hdr(0x0674u, 1u), 0x3Cu,
                    };
                    fe.ProcessPushbuffer(pb_oom, sizeof(pb_oom) / sizeof(pb_oom[0]), 0x1090000ull);
                    fe.EndFrame();
                    rec.UboRing().FlushWritten();
                    rec.ResolveDrawTextures(fastmem, fe.MutablePasses(), fe.Draws(), fe.MutableDrawResources(),
                                            translate_va, nullptr, &fe.MutableComputes(), translate_span, translate_span_ts);
                    const auto ft = rec.RenderFrameParallel(fe.Passes(), fe.Draws(), 4u, nullptr, true,
                                                            &fe.DrawResourcesList(), &fe.Computes(), &fe.GpuCopies());
                    if (ft.ok) s_wsi.proto_err = true;
                }
                const bool any_held = s_wsi.held[0] || s_wsi.held[1] || s_wsi.held[2] || s_wsi.held[3];
                const uint32_t want_rel = use_release_ext ? 6u : 0u;
                const uint32_t want_pres = use_release_ext ? 0u : 6u;
                if (s_wsi.proto_err || any_held || s_wsi.sem_signaled || s_wsi.pres_sem_signaled ||
                    s_wsi.acq_ok != 6u || s_wsi.rel_ok != want_rel || s_wsi.pres_ok != want_pres) {
                    std::fprintf(stderr,
                                 "vk-self-test FAIL: WSI primary OOM recovery (ext=%d) proto=%d held=%d acq=%u rel=%u pres=%u\n",
                                 use_release_ext ? 1 : 0, s_wsi.proto_err ? 1 : 0, any_held ? 1 : 0,
                                 s_wsi.acq_ok, s_wsi.rel_ok, s_wsi.pres_ok);
                    ++errs;
                }
            };
            run_oom_batch(true);
            run_oom_batch(false);
            if (errs == 0) {
                std::printf("vk-self-test: WSI swapchain release on primary CB OOM (ext + present fallback) PASS\n");
            }

            vk.has_swapchain = orig_has_sc;
            vk.swapchain = orig_sc;
            vk.swapchain_image_count = orig_sc_cnt;
            vk.swapchain_can_transfer_dst = orig_can_dst;
            vk.swapchain_extent = orig_ext;
            for (uint32_t i = 0u; i < 4u; ++i) {
                vk.swapchain_images[i] = VK_NULL_HANDLE;
                vk.swapchain_views[i] = VK_NULL_HANDLE;
            }
            vk.AcquireNextImageKHR = orig_acq;
            vk.QueueSubmit = orig_sub;
            vk.QueuePresentKHR = orig_pres;
            vk.ReleaseSwapchainImagesEXT = orig_rel;
            vk.EndCommandBuffer = orig_end;
            vk.CmdPipelineBarrier = orig_bar;
        }
        vk.DeviceWaitIdle(vk.device);
        if (mock_view) vk.DestroyImageView(vk.device, mock_view, nullptr);
        if (mock_img) vk.DestroyImage(vk.device, mock_img, nullptr);
        if (mock_mem) vk.FreeMemory(vk.device, mock_mem, nullptr);
    }

    // Tier-1 TextureCache::DefragSparseSlabs validation + pixel-exact GPU-copy migration test
    {
        gpu::TextureCache dcache;
        if (!dcache.Init(&vk, 32ull * 1024 * 1024)) {
            std::fprintf(stderr, "vk-self-test FAIL: DefragSparseSlabs TextureCache::Init failed\n");
            ++errs;
        } else {
            VkCommandPool dpool = VK_NULL_HANDLE;
            VkCommandBuffer dcb = VK_NULL_HANDLE;
            VkCommandPoolCreateInfo dpci{};
            dpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            dpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            dpci.queueFamilyIndex = vk.graphics_queue_family;
            vk.CreateCommandPool(vk.device, &dpci, nullptr, &dpool);
            VkCommandBufferAllocateInfo dcai{};
            dcai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            dcai.commandPool = dpool;
            dcai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            dcai.commandBufferCount = 1;
            vk.AllocateCommandBuffers(vk.device, &dcai, &dcb);

            auto submit_dcb = [&]() {
                vk.EndCommandBuffer(dcb);
                VkSubmitInfo si{};
                si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                si.commandBufferCount = 1;
                si.pCommandBuffers = &dcb;
                vk.QueueSubmit(vk.graphics_queue, 1, &si, VK_NULL_HANDLE);
                vk.DeviceWaitIdle(vk.device);
                vk.ResetCommandPool(vk.device, dpool, 0);
            };

            // Upload 4 x 1024x1024 RGBA8 pitch textures (4 MiB each -> class 14 -> 2 blocks per 8 MiB slab)
            constexpr uint32_t kDim = 1024u;
            constexpr uint32_t kPitch = kDim * 4u;
            constexpr uint32_t kColors[4] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFF00FFFFu};
            std::vector<uint32_t> pix(kDim * kDim);
            dcache.SetFrame(10u);
            dcache.ResetStaging();
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
            vk.BeginCommandBuffer(dcb, &bi);
            // Populate the 3 reserved fallback slots (kReservedTextures = 3) before uploading test textures
            std::vector<uint32_t> tiny(16u, 0xFFFFFFFFu);
            for (uint32_t r = 0; r < 3u; ++r) {
                (void)dcache.UploadFromTic(
                    dcb, 0x40000000ull + static_cast<uint64_t>(r) * 0x10000ull,
                    reinterpret_cast<const uint8_t*>(tiny.data()), 4u, 4u,
                    /*tic_format=*/0x08u, false, /*block_linear=*/false, 1u, 16u);
            }
            const gpu::CachedTexture* texs[4]{};
            for (uint32_t t = 0; t < 4u; ++t) {
                std::fill(pix.begin(), pix.end(), kColors[t]);
                texs[t] = dcache.UploadFromTic(
                    dcb, 0x50000000ull + static_cast<uint64_t>(t) * 0x1000000ull,
                    reinterpret_cast<const uint8_t*>(pix.data()), kDim, kDim,
                    /*tic_format=*/0x08u /*A8B8G8R8*/, false, /*block_linear=*/false, 1u, kPitch);
            }
            dcache.FlushStaging();
            submit_dcb();
            if (!texs[0] || !texs[1] || !texs[2] || !texs[3] ||
                texs[0]->slab_id < 0 || texs[1]->slab_id != texs[0]->slab_id ||
                texs[2]->slab_id < 0 || texs[3]->slab_id != texs[2]->slab_id ||
                texs[0]->slab_id == texs[2]->slab_id) {
                std::fprintf(stderr, "vk-self-test FAIL: DefragSparseSlabs initial slab layout unexpected (%d,%d,%d,%d)\n",
                             texs[0] ? texs[0]->slab_id : -9, texs[1] ? texs[1]->slab_id : -9,
                             texs[2] ? texs[2]->slab_id : -9, texs[3] ? texs[3]->slab_id : -9);
                ++errs;
            } else {
                const int32_t slab0 = texs[0]->slab_id;
                const VkImage old_img3 = texs[3]->image;
                const VkImageView old_view3 = texs[3]->view;
                // Evict texture 0 (in slab 0) and texture 2 (in slab 1) -> both slabs 50% occupied!
                const std::pair<uint64_t, uint64_t> inv[2] = {
                    {0x50000000ull, 0x400000ull},
                    {0x52000000ull, 0x400000ull},
                };
                dcache.InvalidateRanges(inv, 2u);
                for (uint32_t f = 11u; f <= 16u; ++f) dcache.SetFrame(f);
                const size_t free_before = dcache.SlabFreeBytes();
                const uint32_t gen_before = dcache.Generation();

                bool defrag_open = false;
                struct DcbCtx { gpu::VkContext* vk; VkCommandBuffer cb; bool* open; } dctx{&vk, dcb, &defrag_open};
                const uint32_t migrated = dcache.DefragSparseSlabs(
                    [](void* u) -> VkCommandBuffer {
                        auto* c = static_cast<DcbCtx*>(u);
                        if (!*c->open) {
                            VkCommandBufferBeginInfo dbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                                         VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
                            c->vk->BeginCommandBuffer(c->cb, &dbi);
                            *c->open = true;
                        }
                        return c->cb;
                    },
                    &dctx, /*max_textures=*/4u, /*max_bytes=*/16ull << 20, /*min_free_bytes=*/0ull);
                if (defrag_open) submit_dcb();

                // Advance 5 frames so retired old image is reaped and emptied slab 1 is freed!
                for (uint32_t f = 17u; f <= 22u; ++f) dcache.SetFrame(f);
                dcache.ReleaseEmptySlabs(false);

                const size_t free_after = dcache.SlabFreeBytes();
                const uint32_t gen_after = dcache.Generation();
                if (migrated != 1u || gen_after == gen_before || texs[3]->slab_id != slab0 ||
                    texs[3]->image == old_img3 || texs[3]->view == old_view3 ||
                    free_before == 0u || free_after >= free_before) {
                    std::fprintf(stderr, "vk-self-test FAIL: DefragSparseSlabs mig=%u gen=%u->%u slab=%d(want %d) free=%zu->%zu\n",
                                 migrated, gen_before, gen_after, texs[3]->slab_id, slab0, free_before, free_after);
                    ++errs;
                } else {
                    // Verify pixel-exact content survived vkCmdCopyImage migration!
                    gpu::DeviceBumpBuffer rb;
                    if (!rb.Init(&vk, kDim * kDim * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
                        std::fprintf(stderr, "vk-self-test FAIL: DefragSparseSlabs readback init failed\n");
                        ++errs;
                    } else {
                        vk.BeginCommandBuffer(dcb, &bi);
                        VkImageMemoryBarrier b0{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
                                                VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                                                texs[3]->image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
                        vk.CmdPipelineBarrier(dcb, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                              0, 0, nullptr, 0, nullptr, 1, &b0);
                        VkBufferImageCopy bic{};
                        bic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                        bic.imageExtent = {kDim, kDim, 1};
                        vk.CmdCopyImageToBuffer(dcb, texs[3]->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                rb.Handle(), 1, &bic);
                        VkImageMemoryBarrier b1 = b0;
                        b1.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                        b1.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                        b1.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                        b1.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                        vk.CmdPipelineBarrier(dcb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
                                              0, 0, nullptr, 0, nullptr, 1, &b1);
                        submit_dcb();
                        const auto* out_px = reinterpret_cast<const uint32_t*>(rb.MappedBase());
                        if (out_px[0] != kColors[3] || out_px[kDim * 512u + 512u] != kColors[3]) {
                            std::fprintf(stderr, "vk-self-test FAIL: DefragSparseSlabs pixel mismatch got 0x%08x/0x%08x want 0x%08x\n",
                                         out_px[0], out_px[kDim * 512u + 512u], kColors[3]);
                            ++errs;
                        } else {
                            std::printf("vk-self-test: TextureCache::DefragSparseSlabs GPU-copy migration + slab free + pixel check PASS\n");
                        }
                        rb.Shutdown();
                    }
                }
            }
            vk.DestroyCommandPool(vk.device, dpool, nullptr);
            dcache.Shutdown();
        }
    }

    // Cold-cache EDS3 key-collapse + GPL 4-part stage reuse + IsGplFastLinkReady validation test
    if (vk.has_vk13_dyn_state && vk.has_vertex_input_dynamic_state &&
        vk.has_eds3_blend && vk.has_eds3_color_write_mask &&
        vk.has_eds3_depth_clamp_enable && vk.has_eds3_alpha_to_coverage && vk.has_gpl_fast_link) {
        VkDescriptorSetLayout dummy_dsl = VK_NULL_HANDLE;
        VkPipelineLayout dummy_pl = VK_NULL_HANDLE;
        VkDescriptorSetLayoutCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1u;
        plci.pSetLayouts = &dummy_dsl;
        if (vk.CreateDescriptorSetLayout(vk.device, &dci, nullptr, &dummy_dsl) == VK_SUCCESS &&
            vk.CreatePipelineLayout(vk.device, &plci, nullptr, &dummy_pl) == VK_SUCCESS) {
            shader::PipelineCache gpl_pc;
            if (!gpl_pc.Init(&vk, dummy_pl, VK_FORMAT_R8G8B8A8_UNORM, 0ull)) {
                std::fprintf(stderr, "vk-self-test FAIL: GPL PipelineCache::Init failed\n");
                ++errs;
            } else {
                std::vector<uint32_t> vs1(std::begin(gpu::kTestVertSpv), std::end(gpu::kTestVertSpv));
                std::vector<uint32_t> vs2 = vs1;
                for (auto& w : vs2) {
                    if (w == 0xbf000000u) { w = 0xbe800000u; break; }
                }
                std::vector<uint32_t> vs3 = vs1;
                for (auto& w : vs3) {
                    if (w == 0xbf000000u) { w = 0xbd800000u; break; }
                }
                std::vector<uint32_t> fs1(std::begin(gpu::kTestFragSpv), std::end(gpu::kTestFragSpv));
                std::vector<uint32_t> fs2 = fs1;
                for (auto& w : fs2) {
                    if (w == 0x5f74756fu) { w = 0x5f747561u; break; }
                }
                auto make_pair = [](const std::vector<uint32_t>& vs, const std::vector<uint32_t>& fs) {
                    shader::Switch2GraphicsSpirvPair p{};
                    p.ok = true;
                    p.split_descriptor_sets = true;
                    p.frag_color_mask = 0xFu;
                    p.vs_spirv = vs;
                    p.fs_spirv = fs;
                    shader::DescriptorBindingSpec ubo{};
                    ubo.binding = 0u;
                    ubo.type = 0u;
                    ubo.stage_mask = 1u;
                    ubo.cbuf_index = 0u;
                    ubo.count = 1u;
                    p.bindings.push_back(ubo);
                    return p;
                };
                const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
                const uint32_t blend_off[8]{0u};
                const uint32_t blend_on[8]{1u | (6u << 1) | (7u << 6) | (6u << 14) | (7u << 19)};
                const auto p0 = shader::GetGlobalPsoCompileStats();
                auto p11 = make_pair(vs1, fs1);
                const auto* cp_a = gpl_pc.GetOrCompileSwitch2(
                    0x10000ull, 0x20000ull, p11, nullptr, nullptr, 4u, 0u, fmt, 1u, 0u,
                    0xFFFFFFFFu, &fmt, blend_off, 0u, VK_FORMAT_D32_SFLOAT_S8_UINT);
                const auto* cp_b = gpl_pc.GetOrCompileSwitch2(
                    0x10000ull, 0x20000ull, p11, nullptr, nullptr, 4u, 0u, fmt, 1u, 0u,
                    0x00000007u, &fmt, blend_on, (1u << 25) | (1u << 26), VK_FORMAT_D32_SFLOAT_S8_UINT);
                const auto p1 = shader::GetGlobalPsoCompileStats();
                auto p12 = make_pair(vs1, fs2);
                const auto* cp_12 = gpl_pc.GetOrCompileSwitch2(
                    0x10000ull, 0x21000ull, p12, nullptr, nullptr, 4u, 0u, fmt, 1u, 0u,
                    0xFFFFFFFFu, &fmt, blend_off, 0u, VK_FORMAT_D32_SFLOAT_S8_UINT);
                const auto p2 = shader::GetGlobalPsoCompileStats();
                auto p21 = make_pair(vs2, fs1);
                const auto* cp_21 = gpl_pc.GetOrCompileSwitch2(
                    0x11000ull, 0x20000ull, p21, nullptr, nullptr, 4u, 0u, fmt, 1u, 0u,
                    0xFFFFFFFFu, &fmt, blend_off, 0u, VK_FORMAT_D32_SFLOAT_S8_UINT);
                const auto p3 = shader::GetGlobalPsoCompileStats();

                shader::PipelineCache::PendingAcoJob ready_job{};
                ready_job.kind = shader::PipelineCache::PendingAcoKind::Graphics;
                ready_job.gfx_pair = make_pair(vs2, fs2);
                const bool ready_22 = gpl_pc.IsGplFastLinkReady(ready_job);

                shader::PipelineCache::PendingAcoJob cold_job{};
                cold_job.kind = shader::PipelineCache::PendingAcoKind::Graphics;
                cold_job.gfx_pair = make_pair(vs3, fs2);
                const bool ready_32 = gpl_pc.IsGplFastLinkReady(cold_job);

                auto p22 = make_pair(vs2, fs2);
                const auto* cp_22 = gpl_pc.GetOrCompileSwitch2(
                    0x11000ull, 0x21000ull, p22, nullptr, nullptr, 4u, 0u, fmt, 1u, 0u,
                    0xFFFFFFFFu, &fmt, blend_off, 0u, VK_FORMAT_D32_SFLOAT_S8_UINT);
                const auto p4 = shader::GetGlobalPsoCompileStats();

                const bool ok_eds3 = (cp_a != nullptr && cp_b != nullptr &&
                                      cp_a->pipeline_id == cp_b->pipeline_id && cp_a->uses_split_sets);
                const bool ok_reuse = (cp_12 != nullptr && cp_21 != nullptr && cp_22 != nullptr &&
                                       (p1.gpl_vs_lib_n - p0.gpl_vs_lib_n) == 1u &&
                                       (p1.gpl_fs_lib_n - p0.gpl_fs_lib_n) == 1u &&
                                       (p2.gpl_vs_lib_n - p1.gpl_vs_lib_n) == 0u &&
                                       (p2.gpl_fs_lib_n - p1.gpl_fs_lib_n) == 1u &&
                                       (p3.gpl_vs_lib_n - p2.gpl_vs_lib_n) == 1u &&
                                       (p3.gpl_fs_lib_n - p2.gpl_fs_lib_n) == 0u &&
                                       (p4.gpl_vs_lib_n - p3.gpl_vs_lib_n) == 0u &&
                                       (p4.gpl_fs_lib_n - p3.gpl_fs_lib_n) == 0u &&
                                       (p4.gpl_link_n - p0.gpl_link_n) == 4u &&
                                       ready_22 && !ready_32);
                if (!ok_eds3 || !ok_reuse) {
                    std::fprintf(stderr,
                                 "vk-self-test FAIL: EDS3/GPL check failed (eds3=%d reuse=%d ready22=%d ready32=%d vs=%llu/%llu/%llu/%llu fs=%llu/%llu/%llu/%llu links=%llu)\n",
                                 ok_eds3 ? 1 : 0, ok_reuse ? 1 : 0, ready_22 ? 1 : 0, ready_32 ? 1 : 0,
                                 static_cast<unsigned long long>(p1.gpl_vs_lib_n - p0.gpl_vs_lib_n),
                                 static_cast<unsigned long long>(p2.gpl_vs_lib_n - p1.gpl_vs_lib_n),
                                 static_cast<unsigned long long>(p3.gpl_vs_lib_n - p2.gpl_vs_lib_n),
                                 static_cast<unsigned long long>(p4.gpl_vs_lib_n - p3.gpl_vs_lib_n),
                                 static_cast<unsigned long long>(p1.gpl_fs_lib_n - p0.gpl_fs_lib_n),
                                 static_cast<unsigned long long>(p2.gpl_fs_lib_n - p1.gpl_fs_lib_n),
                                 static_cast<unsigned long long>(p3.gpl_fs_lib_n - p2.gpl_fs_lib_n),
                                 static_cast<unsigned long long>(p4.gpl_fs_lib_n - p3.gpl_fs_lib_n),
                                 static_cast<unsigned long long>(p4.gpl_link_n - p0.gpl_link_n));
                    ++errs;
                } else {
                    std::printf("vk-self-test: EDS3 key-collapse + GPL 4-part stage reuse + IsGplFastLinkReady PASS\n");
                }
                gpl_pc.Shutdown();
            }
            vk.DestroyPipelineLayout(vk.device, dummy_pl, nullptr);
            vk.DestroyDescriptorSetLayout(vk.device, dummy_dsl, nullptr);
        }
    }

    if (!TestEarlyPipelineBuilds(rec)) {
        std::fprintf(stderr, "vk-self-test FAIL: early pipeline publication or join\n");
        ++errs;
    } else {
        std::printf("vk-self-test: required background pipelines + foreground join PASS\n");
    }
    rec.Shutdown();
    vk.Shutdown();
    munmap(raw_mem, kGuestSize);

    const double ms = static_cast<double>(platform::NowNs() - t0) / 1e6;
    if (errs == 0) {
        std::printf("vk-self-test PASS: 3-frame slot cycling, partial-scissor clear, readback & depth-tested occlusion OK in %.1f ms\n", ms);
        return 0;
    }
    std::fprintf(stderr, "vk-self-test FAIL (%d errors) in %.1f ms\n", errs, ms);
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    const char* mframe_path = nullptr;
    const char* out_png = "/tmp/mariachii_replay.png";
    bool pass_dump = false;
    bool sw_llvmpipe = false;
    bool subgroup_hmma = false;

    bool expect_nonblack = false;
    bool expect_stable = false;
    bool compare_targets = false;
    bool mesh_reserve = false;
    gpu::ParallelRecorder::DepthWindow depth_window;
    bool expect_complete = false;
    bool expect_reference = false, coverage = false, compare_passes = false, restored = false, profile = false;
    const char* ref_out = nullptr;
    const char* diff_out = nullptr;
    const char* manifest = nullptr;
    const char* dump_pass_dir = nullptr;
    int repeat = 1;
    int32_t pass_draws_idx = -1;
    int32_t inspect_pass_idx = -1;
    int32_t inspect_cs_idx = -1;
    uint64_t inspect_fs_va = 0;
    bool inspect_frame = false;
    std::vector<uint64_t> reject_vas;
    bool vk_self_test = false, history_self_test = false, cpu_dirty_tex_self_test = false;
    bool framegen_vk_self_test = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--self-test") == 0) {
            return RunStage1SelfTest();
        } else if (std::strcmp(argv[i], "--vk-self-test") == 0) {
            vk_self_test = true;
        } else if (std::strcmp(argv[i], "--framegen-vk-self-test") == 0) {
            framegen_vk_self_test = true;
        } else if (std::strcmp(argv[i], "--history-self-test") == 0) {
            history_self_test = true;
        } else if (std::strcmp(argv[i], "--cpu-dirty-tex-self-test") == 0) {
            cpu_dirty_tex_self_test = true;
        } else if (std::strcmp(argv[i], "--fence-self-test") == 0) {
            return TestFenceResults();
        } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_png = argv[++i];
        } else if (std::strcmp(argv[i], "--pass-dump") == 0) {
            pass_dump = true;
        } else if (std::strcmp(argv[i], "--pass-draws") == 0 && i + 1 < argc) {
            pass_draws_idx = static_cast<int32_t>(std::strtol(argv[++i], nullptr, 0));
        } else if (std::strcmp(argv[i], "--inspect") == 0) {
            inspect_frame = true;
        } else if (std::strcmp(argv[i], "--inspect-pass") == 0 && i + 1 < argc) {
            inspect_pass_idx = static_cast<int32_t>(std::strtol(argv[++i], nullptr, 0));
        } else if (std::strcmp(argv[i], "--inspect-cs") == 0 && i + 1 < argc) {
            inspect_cs_idx = static_cast<int32_t>(std::strtol(argv[++i], nullptr, 0));
        } else if (std::strcmp(argv[i], "--inspect-fs") == 0 && i + 1 < argc) {
            inspect_fs_va = std::strtoull(argv[++i], nullptr, 0);
        } else if (std::strcmp(argv[i], "--reject") == 0 && i + 1 < argc) {
            reject_vas.push_back(std::strtoull(argv[++i], nullptr, 16));
        } else if (std::strcmp(argv[i], "--profile") == 0) {
            profile = true;
        } else if (std::strcmp(argv[i], "--subgroup-hmma") == 0) {
            subgroup_hmma = true;
        } else if (std::strcmp(argv[i], "--sw") == 0) {
            sw_llvmpipe = true;
        } else if (std::strcmp(argv[i], "--expect-nonblack") == 0) {
            expect_nonblack = true;
        } else if (std::strcmp(argv[i], "--expect-stable") == 0) {
            expect_stable = true;
        } else if (std::strcmp(argv[i], "--compare-targets") == 0) {
            compare_targets = expect_stable = true;
        } else if (std::strcmp(argv[i], "--mesh-reserve") == 0) {
            mesh_reserve = compare_targets = expect_stable = true;
        } else if (std::strcmp(argv[i], "--depth-window") == 0 || std::strcmp(argv[i], "--color-window") == 0) {
            if (depth_window.count) return 1;
            depth_window.color = std::strcmp(argv[i], "--color-window") == 0;
            for (auto* field : {&depth_window.pass, &depth_window.first, &depth_window.step, &depth_window.count}) {
                if (++i >= argc) return 1;
                const char* end = argv[i] + std::strlen(argv[i]);
                const auto parsed = std::from_chars(argv[i], end, *field);
                if (parsed.ec != std::errc{} || parsed.ptr != end) return 1;
            }
            if (!depth_window.first || !depth_window.step || !depth_window.count || depth_window.count > 32) return 1;
            compare_targets = expect_stable = true;
        } else if (std::strcmp(argv[i], "--expect-complete") == 0) {
            expect_complete = true;
        } else if (std::strcmp(argv[i], "--coverage") == 0) {
            coverage = true;
        } else if (std::strcmp(argv[i], "--restored") == 0) {
            restored = true;
        } else if (std::strcmp(argv[i], "--expect-reference") == 0) {
            expect_reference = true;
        } else if (std::strcmp(argv[i], "--pass-compare") == 0) {
            compare_passes = true;
        } else if (std::strcmp(argv[i], "--reference-out") == 0 && i + 1 < argc) {
            ref_out = argv[++i];
        } else if (std::strcmp(argv[i], "--diff-out") == 0 && i + 1 < argc) {
            diff_out = argv[++i];
        } else if (std::strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) {
            manifest = argv[++i];
        } else if (std::strcmp(argv[i], "--dump-pass-dir") == 0 && i + 1 < argc) {
            dump_pass_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) {
            char* end = nullptr;
            const long n = std::strtol(argv[++i], &end, 10);
            if (*end || n < 1 || n > 1000) return 2;
            repeat = static_cast<int>(n);
        } else if (argv[i][0] != '-' && !mframe_path) {
            mframe_path = argv[i];
        } else {
            std::fprintf(stderr, "replay: invalid argument %s\n", argv[i]);
            return 2;
        }
    }
    if (cpu_dirty_tex_self_test) return replay::RunCpuDirtyTexSelfTest(sw_llvmpipe);
    if (history_self_test) return replay::RunHistorySelfTest(sw_llvmpipe);
    if (framegen_vk_self_test) return replay::RunFrameGenVkSelfTest(sw_llvmpipe);
    if (vk_self_test) {
        return RunVkMultiFrameSelfTest(sw_llvmpipe);
    }
    restored |= expect_stable || expect_reference;
    if (!mframe_path || (expect_stable && repeat < 2) ||
        (coverage && (expect_stable || expect_reference || expect_nonblack || compare_passes || diff_out))) {
        std::fprintf(stderr, "Usage: %s <capture.mframe> [--out out.png] [--repeat N] [--expect-stable] [--compare-targets] [--depth-window pass first step count] [--mesh-reserve] [--expect-complete] [--expect-nonblack] [--coverage] [--manifest file] [--restored] [--expect-reference] [--reference-out file] [--diff-out file] [--pass-compare] [--pass-dump] [--profile] [--subgroup-hmma] [--sw] | --self-test | --vk-self-test [--sw]\n", argv[0]);
        return 2;
    }
    if (sw_llvmpipe) {
        setenv("MARIACHII_VK_DEVICE", "llvmpipe", 1);
    }

    const uint64_t t0 = platform::NowNs();
    gpu::MframeData mf;
    if (!gpu::LoadMframeFromFile(mframe_path, &mf)) {
        std::fprintf(stderr, "replay: failed to load %s\n", mframe_path);
        return 1;
    }
    std::printf("replay: loaded %s | f%llu passes=%u draws=%u comps=%u copies=%u gmmu=%u pages=%u ubo=%zu KiB\n",
                mframe_path, static_cast<unsigned long long>(mf.hdr.frame_num),
                mf.hdr.pass_count, mf.hdr.draw_count, mf.hdr.comp_count, mf.hdr.copy_count,
                mf.hdr.gmmu_count, mf.hdr.page_count, mf.ubo_slice.size() >> 10);

    std::printf("replay: v%u flags=0x%x buffers=%zu inline=%zu spans=%zu queries=%zu\n",
                mf.hdr.version, mf.hdr.flags, mf.ssbo_patches.size(), mf.inline_data.size(), mf.spans.size(), mf.queries.size());
    if (mf.hdr.version == 1 || mf.hdr.flags) {
        std::fprintf(stderr, "replay: incomplete capture, missing or capped input ranges\n");
    }
    const bool direct = mf.hdr.version == 4;
    if (compare_targets && !direct) {
        std::fprintf(stderr, "replay: --compare-targets requires a v4 capture\n");
        return 1;
    }
    if (depth_window.count && (depth_window.pass >= mf.passes.size() ||
        depth_window.first + uint64_t(depth_window.step) * (depth_window.count - 1) >=
            mf.passes[depth_window.pass].draw_count)) {
        std::fprintf(stderr, "replay: draw checkpoints must fall inside a single pass\n");
        return 1;
    }
    const uint64_t loaded_ns = platform::NowNs();
    std::printf("replay: capture=%.2f load=%.2f decompress+parse=%.2f ms\n", mf.capture_ns / 1e6,
                (loaded_ns - t0) / 1e6, mf.decompress_ms);
    if ((ref_out || diff_out || expect_reference || compare_passes) && mf.reference.empty()) {
        std::fprintf(stderr, "replay: no same-frame reference in this capture\n");
        return 1;
    }
    if (ref_out && !WritePng(ref_out, mf.reference.data(), 1920, 1080, mf.reference_format)) return 1;
    if (manifest && !replay::Manifest(manifest, mf)) return 1;
    const size_t uncovered = direct ? replay::Coverage(mf) : 0;
    // Sparse 256 GiB virtual fastmem arena (only populated pages consume physical RAM!)
    constexpr size_t kArenaSize = 0x4000000000ull;
    void* fm_raw = mmap(nullptr, kArenaSize, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (fm_raw == MAP_FAILED) {
        std::fprintf(stderr, "replay: mmap sparse fastmem failed\n");
        return 1;
    }
    auto* fastmem = static_cast<uint8_t*>(fm_raw);
    gpu::GmmuTable gmmu;
    for (const auto& m : mf.gmmu_maps) gmmu.AddMap(m, false);
    gmmu.BumpTlbEpoch();
    auto restore_pages = [&] {
        for (const auto& pg : mf.pages) {
            if (pg.cpu_va >= 0x100000ull && pg.cpu_va <= kArenaSize - sizeof(pg.data)) {
                std::memcpy(fastmem + pg.cpu_va, pg.data, sizeof(pg.data));
            }
        }
        // A v4 buffer view is independent of its guest CPU alias. A newer GPU
        // value must not replace a captured guest page containing different data.
        if (direct) return size_t{0};
        // Persistent SSBOs can be newer than guest RAM. Split on every GMMU boundary.
        size_t missing = 0;
        for (const auto& b : mf.ssbo_patches) {
            for (size_t off = 0; off < b.data.size();) {
                uint64_t span = 0;
                const uint64_t cpu = gmmu.TranslateSpan(b.gpu_va + off, &span);
                size_t n = std::min<size_t>(span, b.data.size() - off);
                if (!n || cpu < 0x100000ull || cpu > kArenaSize - n) {
                    n = std::min<size_t>(4096 - ((b.gpu_va + off) & 4095), b.data.size() - off);
                    missing += n;
                } else {
                    std::memcpy(fastmem + cpu, b.data.data() + off, n);
                }
                off += n;
            }
        }
        return missing;
    };
    const size_t missing_bytes = restore_pages();
    if (missing_bytes) std::fprintf(stderr, "replay: %zu unmapped buffer bytes\n", missing_bytes);
    if (expect_complete && (mf.hdr.version == 1 || mf.hdr.flags || missing_bytes || uncovered)) {
        std::fprintf(stderr, "replay: input coverage check failed before rendering\n");
        munmap(fm_raw, kArenaSize);
        return 1;
    }

    if (coverage) {
        munmap(fm_raw, kArenaSize);
        return 0;
    }
    const uint64_t init_ns = platform::NowNs();
    if (inspect_pass_idx >= 0 && static_cast<size_t>(inspect_pass_idx) < mf.passes.size()) {
        const auto& pb = mf.passes[inspect_pass_idx];
        std::printf("INSPECT P[%d] rt=0x%llx(%ux%u,cnt=%u,fmt=0x%x) rts=[0x%llx,0x%llx,0x%llx,0x%llx] z=0x%llx dr=%u\n",
                    inspect_pass_idx, (unsigned long long)pb.rt_va, pb.width, pb.height,
                    pb.rt_count, pb.rt0_fmt,
                    (unsigned long long)pb.rt_vas[0], (unsigned long long)pb.rt_vas[1],
                    (unsigned long long)pb.rt_vas[2], (unsigned long long)pb.rt_vas[3],
                    (unsigned long long)pb.zeta_va, pb.draw_count);
        std::vector<uint32_t> js = {0u};
        if (pb.draw_count > 1u) {
            uint32_t prev_cm = UINT32_MAX;
            for (uint32_t k = 0; k < pb.draw_count; ++k) {
                const uint32_t cdi = pb.first_draw + k;
                const uint32_t cm = mf.draw_res[cdi].State().color_mask_packed;
                if (cm != prev_cm) {
                    std::printf("  CMASK_CHANGE d[%u] vs=0x%llx fs=0x%llx cmask=0x%08x df=0x%x st=0x%x\n",
                                k, (unsigned long long)mf.draws[cdi].vs_gpu_va,
                                (unsigned long long)mf.draws[cdi].fs_gpu_va, cm,
                                mf.draws[cdi].draw_flags, mf.draw_res[cdi].State().stencil_state);
                    prev_cm = cm;
                }
            }
            js.push_back(pb.draw_count - 1u);
        }
        if (inspect_fs_va != 0) {
            js.clear();
            for (uint32_t k = 0; k < pb.draw_count; ++k) {
                const uint32_t cdi = pb.first_draw + k;
                if (cdi < mf.draws.size() && (inspect_fs_va == 1ull || mf.draws[cdi].fs_gpu_va == inspect_fs_va)) {
                    js.push_back(k);
                }
            }
        }
        for (uint32_t j : js) {
            const uint32_t di = pb.first_draw + j;
            if (di >= mf.draws.size() || di >= mf.draw_res.size()) break;
            const auto& d = mf.draws[di];
            const auto& dr = mf.draw_res[di];
            const auto& st = dr.State();
            std::printf("  d[%u] di=%u vs=0x%llx fs=0x%llx topo=%u vc=%u ic=%u fv=%u idx=%u(fmt=0x%x,first=%u,va=0x%llx) bv=%d bias=%d df=0x%x\n",
                        j, di, (unsigned long long)d.vs_gpu_va, (unsigned long long)d.fs_gpu_va,
                        d.topology, d.vertex_count, d.instance_count, d.first_vertex,
                        dr.indexed ? 1u : 0u, dr.ib_format, dr.ib_first, (unsigned long long)dr.ib_gpu_va,
                        dr.base_vertex, dr.vb_vertex_bias, d.draw_flags);
            std::printf("    vp=(%.1f,%.1f,%.1f,%.1f z=%.2f..%.2f) sc=(%d,%d,%u,%u) cmask=0x%08x st=0x%x bl0=0x%x\n",
                        st.vp_x, st.vp_y, st.vp_w, st.vp_h, st.vp_min_z, st.vp_max_z,
                        st.sc_x, st.sc_y, st.sc_w, st.sc_h, st.color_mask_packed, st.stencil_state, st.rt_blend[0]);
            std::printf("    attribs:");
            for (uint32_t a = 0; a < gpu::kMaxVtxAttribs; ++a) if (st.vtx_attrib_regs[a]) std::printf(" a%u=0x%08x", a, st.vtx_attrib_regs[a]);
            std::printf(" | vb_mask=0x%x inst=0x%x vb_ssbo=0x%x ib_ssbo=%u", dr.vb_valid_mask,
                        st.vb_instanced_mask, dr.vb_in_ssbo_mask, dr.ib_in_ssbo ? 1u : 0u);
            for (uint32_t s = 0; s < gpu::kMaxVbStreams; ++s) {
                if (dr.vb_gpu_va[s] != 0 || st.vb_stride[s] != 0) {
                    std::printf(" vb%u=0x%llx(str=%u,lim=%u)", s, (unsigned long long)dr.vb_gpu_va[s],
                                st.vb_stride[s], dr.vb_limit_bytes[s]);
                }
            }
            std::printf("\n");
            if (dr.vb_gpu_va[1] >= 0x100000ull) {
                uint64_t s1 = 0;
                const uint64_t c1 = gmmu.TranslateSpan(dr.vb_gpu_va[1], &s1);
                uint32_t v1_ram = 0xDEADBEEFu, v1_sl = 0xDEADBEEFu;
                if (c1 >= 0x100000ull && c1 + 4ull < kArenaSize) std::memcpy(&v1_ram, fastmem + c1, 4);
                for (const auto& sl : mf.vertex_slices) {
                    if (dr.host_vb_off[1] != UINT64_MAX && dr.host_vb_off[1] >= sl.gpu_va &&
                        dr.host_vb_off[1] - sl.gpu_va + 4ull <= sl.data.size()) {
                        std::memcpy(&v1_sl, sl.data.data() + (dr.host_vb_off[1] - sl.gpu_va), 4);
                        break;
                    }
                }
                std::printf("    vb1_val: gva=0x%llx ram=0x%08x(%u) vslice=0x%08x(%u) host_off=0x%llx\n",
                            (unsigned long long)dr.vb_gpu_va[1], v1_ram, v1_ram, v1_sl, v1_sl,
                            (unsigned long long)dr.host_vb_off[1]);
            }
            if (dr.vb_gpu_va[0] >= 0x100000ull && st.vb_stride[0] > 0u) {
                uint64_t vspan = 0;
                const uint64_t vcpu = gmmu.TranslateSpan(dr.vb_gpu_va[0], &vspan);
                if (vcpu >= 0x100000ull && vcpu + 256ull < kArenaSize) {
                    const uint32_t nv = std::min(d.vertex_count, 8u);
                    for (uint32_t v = 0; v < nv; ++v) {
                        const uint8_t* vp = fastmem + vcpu + v * st.vb_stride[0];
                        std::printf("    vb0[%u]:", v);
                        for (uint32_t k = 0; k + 4 <= st.vb_stride[0] && k < 32u; k += 4u) {
                            float f = 0.f; std::memcpy(&f, vp + k, 4);
                            uint32_t u = 0; std::memcpy(&u, vp + k, 4);
                            std::printf(" %.4f(0x%08x)", f, u);
                        }
                        std::printf("\n");
                    }
                }
            }
            if (dr.indexed && dr.ib_gpu_va >= 0x100000ull) {
                const uint32_t isz = (dr.ib_format == 2u) ? 4u : ((dr.ib_format == 0u || dr.ib_format == gpu::kIbWidenedFromU8) ? 1u : 2u);
                uint64_t ispan = 0;
                const uint64_t icpu = gmmu.TranslateSpan(dr.ib_gpu_va + static_cast<uint64_t>(dr.ib_first) * isz, &ispan);
                if (icpu >= 0x100000ull && icpu + 64ull < kArenaSize) {
                    std::printf("    ib(isz=%u):", isz);
                    for (uint32_t k = 0; k < std::min(d.vertex_count, 16u); ++k) {
                        uint32_t iv = 0;
                        if (isz == 1u) iv = fastmem[icpu + k];
                        else if (isz == 2u) { uint16_t t; std::memcpy(&t, fastmem + icpu + k * 2u, 2); iv = t; }
                        else std::memcpy(&iv, fastmem + icpu + k * 4u, 4);
                        std::printf(" %u", iv);
                    }
                    std::printf("\n");
                }
            }
            // Also inspect captured vertex_slices if host_vb_off/host_ib_off exist
            uint32_t ib_imx = 0u;
            for (const auto& sl : mf.vertex_slices) {
                if (dr.indexed && dr.host_ib_off != UINT64_MAX && dr.host_ib_off >= sl.gpu_va &&
                    dr.host_ib_off - sl.gpu_va + 8ull <= sl.data.size()) {
                    const size_t rel = static_cast<size_t>(dr.host_ib_off - sl.gpu_va);
                    const size_t avail = sl.data.size() - rel;
                    const uint8_t* ip = sl.data.data() + rel;
                    uint32_t imn = UINT32_MAX, imx = 0;
                    const uint32_t isz_v = (dr.ib_format == 2u) ? 4u : 2u;
                    const uint32_t cnt = static_cast<uint32_t>(std::min<size_t>(d.vertex_count, avail / isz_v));
                    for (uint32_t k = 0; k < cnt; ++k) {
                        uint32_t iv = 0;
                        if (isz_v == 2u) { uint16_t t; std::memcpy(&t, ip + k * 2u, 2); iv = t; }
                        else std::memcpy(&iv, ip + k * 4u, 4);
                        if (iv < imn) imn = iv;
                        if (iv > imx) imx = iv;
                    }
                    ib_imx = imx;
                    std::printf("    vslice ib(off=0x%llx,fmt=0x%x,avail=%zu,cnt=%u/%u): min=%u max=%u (need_vb=%uB)\n",
                                (unsigned long long)dr.host_ib_off, dr.ib_format, avail, cnt, d.vertex_count,
                                imn, imx, (imx + 1u) * st.vb_stride[0]);
                    for (const auto& sp : mf.ssbo_patches) {
                        if (dr.ib_gpu_va >= sp.gpu_va && dr.ib_gpu_va + 8u <= sp.gpu_va + sp.data.size()) {
                            const size_t srel = static_cast<size_t>(dr.ib_gpu_va - sp.gpu_va);
                            const size_t savail = sp.data.size() - srel;
                            const uint8_t* sip = sp.data.data() + srel;
                            uint32_t smn = UINT32_MAX, smx = 0, sdiff = 0;
                            const uint32_t scnt = static_cast<uint32_t>(std::min<size_t>(cnt, savail / isz_v));
                            for (uint32_t k = 0; k < scnt; ++k) {
                                uint32_t siv = 0, viv = 0;
                                if (isz_v == 2u) {
                                    uint16_t t1, t2;
                                    std::memcpy(&t1, sip + k * 2u, 2); siv = t1;
                                    std::memcpy(&t2, ip + k * 2u, 2); viv = t2;
                                } else {
                                    std::memcpy(&siv, sip + k * 4u, 4);
                                    std::memcpy(&viv, ip + k * 4u, 4);
                                }
                                if (siv < smn) smn = siv;
                                if (siv > smx) smx = siv;
                                if (siv != viv) ++sdiff;
                            }
                            std::printf("      !!! IB OVERLAPPED BY SSBO PATCH gva=0x%llx+0x%zx sz=%zu fl=0x%x: min=%u max=%u DIFF=%u/%u !!!\n",
                                        (unsigned long long)sp.gpu_va, srel, sp.data.size(), sp.flags, smn, smx, sdiff, scnt);
                        }
                    }
                }
            }
            for (const auto& sl : mf.vertex_slices) {
                if (dr.host_vb_off[0] != UINT64_MAX && dr.host_vb_off[0] >= sl.gpu_va &&
                    dr.host_vb_off[0] - sl.gpu_va + 48ull <= sl.data.size()) {
                    const size_t rel = static_cast<size_t>(dr.host_vb_off[0] - sl.gpu_va);
                    const size_t avail = sl.data.size() - rel;
                    const uint8_t* vp = sl.data.data() + rel;
                    std::printf("    vslice vb0(off=0x%llx,avail=%zu,sl_sz=%zu):",
                                (unsigned long long)dr.host_vb_off[0], avail, sl.data.size());
                    for (uint32_t k = 0; k < 12u; ++k) {
                        float f = 0.f; std::memcpy(&f, vp + k * 4u, 4);
                        std::printf(" %.3f", f);
                    }
                    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
                    uint32_t nchk = static_cast<uint32_t>(std::min<size_t>(avail / 12u, ib_imx ? (ib_imx + 1u) : 20000u));
                    uint32_t bad_v = UINT32_MAX, bad_cnt = 0;
                    for (uint32_t v = 0; v < nchk; ++v) {
                        float p[3]; std::memcpy(p, vp + v * 12u, 12);
                        if (!(std::fabs(p[0]) < 1e6f && std::fabs(p[1]) < 1e6f && std::fabs(p[2]) < 1e6f)) {
                            if (bad_v == UINT32_MAX) bad_v = v;
                            ++bad_cnt;
                        }
                        for (int c = 0; c < 3; ++c) { if (p[c] < mn[c]) mn[c] = p[c]; if (p[c] > mx[c]) mx[c] = p[c]; }
                    }
                    std::printf(" | bbox(n=%u)=[%.1f..%.1f, %.1f..%.1f, %.1f..%.1f] bad=%u(first=%u@+0x%x)\n",
                                nchk, mn[0], mx[0], mn[1], mx[1], mn[2], mx[2], bad_cnt, bad_v, bad_v == UINT32_MAX ? 0u : bad_v * 12u);
                    // Print GMMU spans across vb0!
                    uint64_t off_g = 0;
                    uint32_t nsp = 0;
                    while (off_g < static_cast<uint64_t>(nchk) * 12ull && nsp < 8u) {
                        uint64_t sp = 0;
                        const uint64_t scpu = gmmu.TranslateSpan(dr.vb_gpu_va[0] + off_g, &sp);
                        std::printf("      gmmu_vb0[+0x%llx]: gva=0x%llx -> cpu=0x%llx span=0x%llx\n",
                                    (unsigned long long)off_g, (unsigned long long)(dr.vb_gpu_va[0] + off_g),
                                    (unsigned long long)scpu, (unsigned long long)sp);
                        if (sp == 0) break;
                        off_g += sp;
                        ++nsp;
                    }
                }
            }
            if (dr.host_vb_off[0] == UINT64_MAX && dr.vb_gpu_va[0] >= 0x100000ull) {
                std::printf("    NOTE: host_vb_off[0] == UINT64_MAX!\n");
            }
            // Dump VS cb[2] and cb[3] raw hex + SSBO descriptors!
            if (dr.cbufs) {
                const uint64_t ubo_sb = mf.hdr.orig_ubo_base + mf.hdr.ubo_slot_start;
                for (uint32_t cbs : {2u, 3u}) {
                    if ((dr.cbufs->present_mask[0] & (1u << cbs)) == 0u) continue;
                    const auto& ce3 = dr.cbufs->Entry(0, cbs);
                    const uint8_t* u3 = nullptr;
                    size_t u3_sz = 0;
                    if ((dr.cbufs->valid_mask[0] & (1u << cbs)) && ce3.host_va >= ubo_sb &&
                        ce3.host_va - ubo_sb < mf.ubo_slice.size()) {
                        u3 = mf.ubo_slice.data() + (ce3.host_va - ubo_sb);
                        u3_sz = mf.ubo_slice.size() - (ce3.host_va - ubo_sb);
                    } else if ((dr.cbufs->guest_mask[0] & (1u << cbs)) && ce3.guest_va >= 0x100000ull) {
                        uint64_t usp = 0;
                        const uint64_t ucpu = gmmu.TranslateSpan(ce3.guest_va, &usp);
                        if (ucpu >= 0x100000ull && usp >= 0x50u) { u3 = fastmem + ucpu; u3_sz = usp; }
                    }
                    if (!u3 || u3_sz < 0x50u) continue;
                    std::printf("    vs_cb%u_hex(gva=0x%llx):", cbs, (unsigned long long)ce3.guest_va);
                    for (uint32_t k = 0; k < 20u; ++k) {
                        uint32_t w; std::memcpy(&w, u3 + k * 4u, 4);
                        std::printf(" %08x", w);
                    }
                    std::printf("\n");
                    for (uint32_t off : {0x10u, 0x18u, 0x20u, 0x28u, 0x30u, 0x38u}) {
                        uint64_t sgva = 0; uint32_t ssz = 0;
                        std::memcpy(&sgva, u3 + off, 8); std::memcpy(&ssz, u3 + off + 8, 4);
                        if (sgva < 0x100000ull || sgva >= 0x10000000000ull) continue;
                        int p_idx = -1;
                        for (size_t pi = 0; pi < mf.ssbo_patches.size(); ++pi) {
                            const auto& sp = mf.ssbo_patches[pi];
                            if (sp.flags & gpu::kStorageCpuPatch) continue;
                            if (sgva >= sp.gpu_va && sgva < sp.gpu_va + sp.data.size()) { p_idx = (int)pi; break; }
                        }
                        uint32_t nz_p = 0, nz_r = 0;
                        uint32_t w0[4]{}, w_mid[4]{};
                        if (p_idx >= 0) {
                            const auto& sp = mf.ssbo_patches[p_idx];
                            const size_t rel = (size_t)(sgva - sp.gpu_va);
                            for (size_t k = rel; k + 4 <= sp.data.size() && k < rel + 65536; k += 4) {
                                uint32_t v; std::memcpy(&v, sp.data.data() + k, 4); if (v) ++nz_p;
                            }
                            if (rel + 16 <= sp.data.size()) std::memcpy(w0, sp.data.data() + rel, 16);
                            if (rel + 533 * 4 + 16 <= sp.data.size()) std::memcpy(w_mid, sp.data.data() + rel + 533 * 4, 16);
                        }
                        uint64_t rspan = 0; uint64_t rcpu = gmmu.TranslateSpan(sgva, &rspan);
                        if (rcpu >= 0x100000ull && rcpu + 65536 < kArenaSize) {
                            for (size_t k = 0; k < 65536 && k < rspan; k += 4) {
                                uint32_t v; std::memcpy(&v, fastmem + rcpu + k, 4); if (v) ++nz_r;
                            }
                        }
                        std::printf("    vs_cb%u+0x%02x: gva=0x%llx sz=%u patch=%d(fl=0x%x,psz=%zu,nz64k=%u) ram_nz64k=%u w0=[%08x %08x %08x %08x] w533=[%08x %08x %08x %08x]\n",
                                    cbs, off, (unsigned long long)sgva, ssz, p_idx,
                                    p_idx >= 0 ? mf.ssbo_patches[p_idx].flags : 0u,
                                    p_idx >= 0 ? mf.ssbo_patches[p_idx].data.size() : size_t{0},
                                    nz_p, nz_r, w0[0], w0[1], w0[2], w0[3], w_mid[0], w_mid[1], w_mid[2], w_mid[3]);
                        if (off == 0x20u && p_idx >= 0 && (dr.cbufs->present_mask[0] & (1u << 5u))) {
                            const auto& ce5 = dr.cbufs->Entry(0, 5);
                            const uint8_t* u5 = nullptr; size_t u5_sz = 0;
                            if ((dr.cbufs->valid_mask[0] & (1u << 5u)) && ce5.host_va >= ubo_sb && ce5.host_va - ubo_sb < mf.ubo_slice.size()) {
                                u5 = mf.ubo_slice.data() + (ce5.host_va - ubo_sb); u5_sz = mf.ubo_slice.size() - (ce5.host_va - ubo_sb);
                            } else if ((dr.cbufs->guest_mask[0] & (1u << 5u)) && ce5.guest_va >= 0x100000ull) {
                                uint64_t sp5 = 0; const uint64_t c5p = gmmu.TranslateSpan(ce5.guest_va, &sp5);
                                if (c5p >= 0x100000ull && sp5 >= 64u) { u5 = fastmem + c5p; u5_sz = sp5; }
                            }
                            std::printf("      [CB5] gva=0x%llx sz=%u valid=%u guest=%u host_va=0x%llx hex:",
                                        (unsigned long long)ce5.guest_va, ce5.size,
                                        (dr.cbufs->valid_mask[0] >> 5) & 1u, (dr.cbufs->guest_mask[0] >> 5) & 1u,
                                        (unsigned long long)ce5.host_va);
                            if (u5 && u5_sz >= 64u) {
                                for (uint32_t k = 0; k < 16u; ++k) {
                                    uint32_t w; std::memcpy(&w, u5 + k * 4u, 4);
                                    std::printf(" %08x", w);
                                }
                            }
                            std::printf("\n");
                            for (size_t pi = 0; pi < mf.ssbo_patches.size(); ++pi) {
                                const auto& sp5 = mf.ssbo_patches[pi];
                                if (sp5.flags & gpu::kStorageCpuPatch) continue;
                                if (ce5.guest_va >= sp5.gpu_va && ce5.guest_va < sp5.gpu_va + sp5.data.size()) {
                                    std::printf("      [CB5 SSBO HIT] pi=%zu gva=0x%llx sz=%zu fl=0x%x\n",
                                                pi, (unsigned long long)sp5.gpu_va, sp5.data.size(), sp5.flags);
                                }
                            }
                            uint32_t soa_stride = 0;
                            if (u5 && u5_sz >= 48u) std::memcpy(&soa_stride, u5 + 40u, 4);
                            const auto& sp = mf.ssbo_patches[p_idx];
                            const size_t rel = (size_t)(sgva - sp.gpu_va);
                            std::printf("      [SOA] c5[10]=%u sp_sz=%zu rel=%zu\n", soa_stride, sp.data.size(), rel);
                            if (soa_stride == 0u) soa_stride = 1024u;
                            for (uint32_t iid : {0u, 264u, 279u}) {
                                for (uint32_t pl = 0; pl < 4u; ++pl) {
                                    const size_t bo = rel + static_cast<size_t>(iid + pl * soa_stride) * 16u;
                                    if (bo + 16u <= sp.data.size()) {
                                        uint32_t rw[4]; float rf[4];
                                        std::memcpy(rw, sp.data.data() + bo, 16);
                                        std::memcpy(rf, sp.data.data() + bo, 16);
                                        std::printf("      [SOA iid=%u pl=%u @+0x%zx] hex=[%08x %08x %08x %08x] flt=[%.3f %.3f %.3f %.3f]\n",
                                                    iid, pl, bo, rw[0], rw[1], rw[2], rw[3], rf[0], rf[1], rf[2], rf[3]);
                                    }
                                }
                            }
                        }
                        if (off == 0x30u && p_idx >= 0) {
                            const auto& sp2 = mf.ssbo_patches[p_idx];
                            const size_t rel2 = (size_t)(sgva - sp2.gpu_va);
                            // Also find ssbo0 and ssbo1 patches + c4 view matrix + c0[401] + vb1
                            uint64_t g0 = 0, g1 = 0;
                            std::memcpy(&g0, u3 + 0x10u, 8); std::memcpy(&g1, u3 + 0x20u, 8);
                            const gpu::MframeData::SsboPatch* p0 = nullptr; const gpu::MframeData::SsboPatch* p1 = nullptr;
                            for (const auto& sp : mf.ssbo_patches) {
                                if (sp.flags & gpu::kStorageCpuPatch) continue;
                                if (!p0 && g0 >= sp.gpu_va && g0 < sp.gpu_va + sp.data.size()) p0 = &sp;
                                if (!p1 && g1 >= sp.gpu_va && g1 < sp.gpu_va + sp.data.size()) p1 = &sp;
                            }
                            auto get_cb = [&](uint32_t slot, const uint8_t** out_p, size_t* out_sz) {
                                *out_p = nullptr; *out_sz = 0;
                                if ((dr.cbufs->present_mask[0] & (1u << slot)) == 0u) return;
                                const auto& ce = dr.cbufs->Entry(0, slot);
                                if ((dr.cbufs->valid_mask[0] & (1u << slot)) && ce.host_va >= ubo_sb && ce.host_va - ubo_sb < mf.ubo_slice.size()) {
                                    *out_p = mf.ubo_slice.data() + (ce.host_va - ubo_sb); *out_sz = mf.ubo_slice.size() - (ce.host_va - ubo_sb);
                                } else if ((dr.cbufs->guest_mask[0] & (1u << slot)) && ce.guest_va >= 0x100000ull) {
                                    uint64_t usp = 0; const uint64_t uc = gmmu.TranslateSpan(ce.guest_va, &usp);
                                    if (uc >= 0x100000ull) { *out_p = fastmem + uc; *out_sz = usp; }
                                }
                            };
                            const uint8_t *u0 = nullptr, *u4 = nullptr, *u5 = nullptr;
                            size_t s0 = 0, s4 = 0, s5 = 0;
                            get_cb(0, &u0, &s0); get_cb(4, &u4, &s4); get_cb(5, &u5, &s5);
                            uint32_t c0_401 = 0, soa_str = 1024u, vb1_v = 0;
                            if (u0 && s0 >= 402u * 4u) std::memcpy(&c0_401, u0 + 401u * 4u, 4);
                            if (u5 && s5 >= 44u) std::memcpy(&soa_str, u5 + 40u, 4);
                            for (const auto& sl : mf.vertex_slices) {
                                if (dr.host_vb_off[1] != UINT64_MAX && dr.host_vb_off[1] >= sl.gpu_va &&
                                    dr.host_vb_off[1] - sl.gpu_va + 4ull <= sl.data.size()) {
                                    std::memcpy(&vb1_v, sl.data.data() + (dr.host_vb_off[1] - sl.gpu_va), 4); break;
                                }
                            }
                            float pvt_hi[3]{}, pvt_lo[3]{}, vp_m[16]{};
                            if (u4 && s4 >= 296u * 4u) {
                                std::memcpy(vp_m, u4, 64);
                                std::memcpy(pvt_hi, u4 + 288u * 4u, 12);
                                std::memcpy(pvt_lo, u4 + 292u * 4u, 12);
                            }
                            std::printf("      [XFORM] vb1=%u c0[401]=%u soa=%u pvt_hi=(%.1f,%.1f,%.1f) pvt_lo=(%.1f,%.1f,%.1f)\n",
                                        vb1_v, c0_401, soa_str, pvt_hi[0], pvt_hi[1], pvt_hi[2], pvt_lo[0], pvt_lo[1], pvt_lo[2]);
                            if (j == 1u) {
                                std::printf("      [PRIM_MAP sz=%zu]:\n", sp2.data.size());
                                uint32_t np = static_cast<uint32_t>(sp2.data.size() / 672u);
                                for (uint32_t pid = 0; pid < np; ++pid) {
                                    const size_t bo = rel2 + static_cast<size_t>(pid) * 672u;
                                    if (bo + 672u > sp2.data.size()) break;
                                    uint32_t nz = 0;
                                    for (size_t k = 0; k < 672u; k += 4u) {
                                        uint32_t v; std::memcpy(&v, sp2.data.data() + bo + k, 4);
                                        if (v) ++nz;
                                    }
                                    if (nz == 0u) {
                                        std::printf("        ZERO pid=0x%x (off=0x%zx..0x%zx)\n", pid, bo, bo + 672u);
                                    }
                                }
                                std::printf("      [PRIM_PAGES]:");
                                for (size_t pg = 0; pg * 4096u < sp2.data.size(); ++pg) {
                                    uint32_t nz = 0;
                                    for (size_t k = pg * 4096u; k < std::min(sp2.data.size(), (pg + 1) * 4096u); k += 4u) {
                                        uint32_t v; std::memcpy(&v, sp2.data.data() + k, 4);
                                        if (v) ++nz;
                                    }
                                    if (nz == 0u) std::printf(" P%zu(0x%zx)=0", pg, pg * 4096u);
                                }
                                std::printf("\n");
                            }
                            for (uint32_t inst = 0; inst < d.instance_count && inst < 8u && p0 && p1; ++inst) {
                                const uint32_t idx0 = vb1_v + c0_401 + inst;
                                const size_t o0 = (size_t)(g0 - p0->gpu_va) + static_cast<size_t>(idx0) * 4u;
                                if (o0 + 4u > p0->data.size()) continue;
                                uint32_t raw_iid = 0; std::memcpy(&raw_iid, p0->data.data() + o0, 4);
                                const uint32_t iid = raw_iid & 0xFFFFFFu;
                                const size_t o1 = (size_t)(g1 - p1->gpu_va) + static_cast<size_t>(iid) * 16u;
                                if (o1 + 16u > p1->data.size()) continue;
                                uint32_t hdr0 = 0; std::memcpy(&hdr0, p1->data.data() + o1, 4);
                                const uint32_t pid = hdr0 & 0xFFFFFu;
                                float r0[4]{}, r1[4]{}, r2[4]{}, ppos[4]{};
                                auto rd4 = [&](size_t pl, float out[4]) {
                                    const size_t bo = (size_t)(g1 - p1->gpu_va) + static_cast<size_t>(iid + pl * soa_str) * 16u;
                                    if (bo + 16u <= p1->data.size()) std::memcpy(out, p1->data.data() + bo, 16);
                                };
                                rd4(1, r0); rd4(2, r1); rd4(3, r2);
                                const size_t po = rel2 + static_cast<size_t>(pid) * 672u + 16u;
                                if (po + 16u <= sp2.data.size()) std::memcpy(ppos, sp2.data.data() + po, 16);
                                const float tw[3] = {ppos[0] + pvt_hi[0] + pvt_lo[0] + r0[3],
                                                     ppos[1] + pvt_hi[1] + pvt_lo[1] + r1[3],
                                                     ppos[2] + pvt_hi[2] + pvt_lo[2] + r2[3]};
                                float cp[4]{};
                                for (int k = 0; k < 4; ++k)
                                    cp[k] = tw[0] * vp_m[k] + tw[1] * vp_m[4 + k] + tw[2] * vp_m[8 + k] + vp_m[12 + k];
                                std::printf("      [INST %u] idx0=%u raw=0x%08x iid=%u hdr=0x%08x pid=0x%x ppos=(%.1f,%.1f,%.1f) tw=(%.1f,%.1f,%.1f) ndc=(%.2f,%.2f,%.3f w=%.1f)\n",
                                            inst, idx0, raw_iid, iid, hdr0, pid, ppos[0], ppos[1], ppos[2],
                                            tw[0], tw[1], tw[2], cp[3] ? cp[0]/cp[3] : 0.f, cp[3] ? cp[1]/cp[3] : 0.f, cp[3] ? cp[2]/cp[3] : 0.f, cp[3]);
                            }
                        }
                    }
                }
            }
            for (const auto& b : mf.bindings) {
                if (b.compute == 0u && b.index == di) {
                    std::printf("    MFRAME_BINDING: b=%u type=%u gva=0x%llx key=0x%llx sz=%u fb=%u src=0x%llx\n",
                                b.binding, b.type, (unsigned long long)b.gpu_va, (unsigned long long)b.key,
                                b.size, b.fallback, (unsigned long long)b.source);
                }
            }
            // Dump TICs referenced in FS tex_cb_slot (slot 2)
            const uint32_t tslot = 2u;
            uint64_t tic_span = 0;
            const uint64_t tic_cpu = gmmu.TranslateSpan(dr.tic_pool_va, &tic_span);
            const uint64_t ubo_slice_base = mf.hdr.orig_ubo_base + mf.hdr.ubo_slot_start;
            if (dr.cbufs) {
                for (uint32_t st = 0; st < 2u; ++st) {
                for (uint32_t cbi = 0; cbi < 8u; ++cbi) {
                    if ((dr.cbufs->present_mask[st] & (1u << cbi)) == 0u) continue;
                    const auto& ce = dr.cbufs->Entry(st, cbi);
                    const uint8_t* vp = nullptr;
                    size_t vsz = 0;
                    if ((dr.cbufs->valid_mask[st] & (1u << cbi)) != 0u &&
                        ce.host_va >= ubo_slice_base && ce.host_va - ubo_slice_base < mf.ubo_slice.size()) {
                        vp = mf.ubo_slice.data() + (ce.host_va - ubo_slice_base);
                        vsz = mf.ubo_slice.size() - (ce.host_va - ubo_slice_base);
                    } else if ((dr.cbufs->guest_mask[st] & (1u << cbi)) != 0u && ce.guest_va >= 0x100000ull) {
                        uint64_t vsp = 0;
                        const uint64_t vcpu = gmmu.TranslateSpan(ce.guest_va, &vsp);
                        if (vcpu >= 0x100000ull && vsp >= 16u) { vp = fastmem + vcpu; vsz = vsp; }
                    }
                    if (vp && vsz >= 16u) {
                        if (st == 1 && cbi == 4 && vsz >= 1200u * 4u) {
                            const uint32_t idxs[] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,122,123,264,265,266,267,268,269,270,271,276,277,278,556,557,574,609,640,946,1021,1031,1182,1197,1199};
                            std::printf("    fs_cb[4] all40:");
                            for (uint32_t idx : idxs) {
                                float f = 0.f; uint32_t u = 0;
                                std::memcpy(&f, vp + idx * 4u, 4); std::memcpy(&u, vp + idx * 4u, 4);
                                std::printf(" [%u]=%.4g(0x%x)", idx, f, u);
                            }
                            std::printf("\n");
                        }
                        const uint32_t nwords = (st == 1 && cbi == 5) ? 32u : 8u;
                        std::printf("    %s_cb[%u]:", st == 0 ? "vs" : "fs", cbi);
                        for (uint32_t k = 0; k < nwords && (k + 1u) * 4u <= vsz; ++k) {
                            float f = 0.f; uint32_t u = 0; std::memcpy(&f, vp + k * 4u, 4); std::memcpy(&u, vp + k * 4u, 4);
                            if (st == 1 && cbi == 5) std::printf(" %.3f(0x%x)", f, u);
                            else std::printf(" %.4f", f);
                        }
                        std::printf("\n");
                    }
                }
                }
            }
            std::printf("    tic_pool=0x%llx(cpu=0x%llx) tslot=%u pm1=0x%x vm1=0x%x gm1=0x%x\n",
                        (unsigned long long)dr.tic_pool_va, (unsigned long long)tic_cpu, tslot,
                        dr.cbufs ? dr.cbufs->present_mask[1] : 0u,
                        dr.cbufs ? dr.cbufs->valid_mask[1] : 0u,
                        dr.cbufs ? dr.cbufs->guest_mask[1] : 0u);
            const uint32_t tslot_eff = (dr.cbufs && (dr.cbufs->present_mask[1] & (1u << tslot)) == 0u &&
                                        (dr.cbufs->present_mask[1] & (1u << 3u)) != 0u) ? 3u : tslot;
            for (uint32_t st_i = 0u; st_i < 2u; ++st_i) {
            if (dr.cbufs && (dr.cbufs->present_mask[st_i] & (1u << tslot_eff)) != 0u && tic_cpu >= 0x100000ull) {
                const auto& ce = dr.cbufs->Entry(st_i, tslot_eff);
                const uint8_t* cptr = nullptr;
                size_t csz = 0;
                if ((dr.cbufs->valid_mask[st_i] & (1u << tslot_eff)) != 0u &&
                    ce.host_va >= ubo_slice_base &&
                    ce.host_va - ubo_slice_base < mf.ubo_slice.size()) {
                    cptr = mf.ubo_slice.data() + (ce.host_va - ubo_slice_base);
                    csz = mf.ubo_slice.size() - (ce.host_va - ubo_slice_base);
                } else if ((dr.cbufs->guest_mask[st_i] & (1u << tslot_eff)) != 0u && ce.guest_va >= 0x100000ull) {
                    uint64_t csp = 0;
                    const uint64_t ccpu = gmmu.TranslateSpan(ce.guest_va, &csp);
                    if (ccpu >= 0x100000ull && csp >= 64u) { cptr = fastmem + ccpu; csz = csp; }
                }
                if (cptr) {
                    const uint32_t w_start = (tslot_eff == 3u) ? 0u : 8u;
                    const uint32_t w_end = (st_i == 0u) ? 16u : 32u;
                    for (uint32_t w = w_start; w < w_end && (w + 1u) * 4u <= csz; w += 2u) {
                        uint32_t h = 0; std::memcpy(&h, cptr + w * 4u, 4);
                        const uint32_t tidx = h & 0xFFFFFu;
                        if (tidx == 0u || tidx >= 1048576u) continue;
                        uint32_t tic[8]{};
                        uint64_t te_span = 0;
                        const uint64_t te_cpu = gmmu.TranslateSpan(dr.tic_pool_va + static_cast<uint64_t>(tidx) * 32ull, &te_span);
                        if (te_cpu >= 0x100000ull && te_cpu < kArenaSize - 32u) {
                            std::memcpy(tic, fastmem + te_cpu, 32);
                        }
                        const uint64_t tgva = (static_cast<uint64_t>(tic[2] & 0xFFFFu) << 32) | tic[1];
                        const uint32_t tw = (tic[4] & 0xFFFFu) + 1u;
                        const uint32_t th = (tic[5] & 0xFFFFu) + 1u;
                        const uint32_t td = ((tic[5] >> 16) & 0x3FFFu) + 1u;
                        const uint32_t tt = (tic[4] >> 23) & 0xFu;
                        const uint32_t tf = tic[0] & 0x7Fu;
                        const uint32_t hv = (tic[2] >> 21) & 7u;
                        const uint32_t sw = (tic[0] >> 19) & 0xFFFu;
                        const uint32_t ct = (tic[0] >> 7) & 7u;
                        const uint32_t srgb = (tic[4] >> 22) & 1u;
                        const uint32_t bh = 1u << ((tic[3] >> 3) & 7u);
                        const uint32_t pitch = (tic[3] & 0xFFFFu) << 5;
                        const uint32_t max_mip = (tic[3] >> 28) & 0xFu;
                        uint32_t nz = 0;
                        uint64_t tspan = 0;
                        const uint64_t tcpu = gmmu.TranslateSpan(tgva, &tspan);
                        if (tcpu >= 0x100000ull && tspan > 0u) {
                            const size_t chk = std::min<size_t>(tspan, 65536u);
                            for (size_t k = 0; k < chk; ++k) if (fastmem[tcpu + k] != 0) ++nz;
                        }
                        int hist_match = -1;
                        size_t hist_bytes = 0, hist_nz = 0;
                        uint32_t hist_vtype = 99u;
                        for (size_t hi = 0; hi < mf.textures.size(); ++hi) {
                            if (mf.textures[hi].descriptor.image.gpu_va == tgva) {
                                hist_match = static_cast<int>(hi);
                                hist_vtype = mf.textures[hi].descriptor.view_type;
                                for (const auto& s : mf.textures[hi].stripes) {
                                    hist_bytes += s.data.size();
                                    for (uint8_t b : s.data) if (b != 0) ++hist_nz;
                                }
                                break;
                            }
                        }
                        int rt_hist = -1;
                        uint32_t rt_kind = 0, rt_fmt = 0, rt_w = 0, rt_h = 0, rt_slot = 0;
                        uint64_t rt_f = 0, rt_luf = 0, rt_lrf = 0;
                        size_t rt_bytes = 0, rt_nz = 0;
                        for (size_t hi = 0; hi < mf.history.size(); ++hi) {
                            if (mf.history[hi].header.gpu_va == tgva) {
                                if (rt_hist < 0) {
                                    rt_hist = static_cast<int>(hi);
                                    const auto& hh = mf.history[hi].header;
                                    rt_kind = hh.kind; rt_fmt = hh.format; rt_w = hh.width; rt_h = hh.height;
                                    rt_slot = hh.slot; rt_f = hh.frame; rt_luf = hh.last_used_frame; rt_lrf = hh.last_render_frame;
                                }
                                rt_bytes += mf.history[hi].data.size();
                                for (uint8_t b : mf.history[hi].data) if (b != 0) ++rt_nz;
                            }
                        }
                        const uint32_t norm = (tic[5] >> 31) & 1u;
                        std::printf("    cb[%u][%u]+0x%02x h=0x%08x tic=0x%x gva=0x%llx %ux%ux%u tt=%u norm=%u fmt=0x%02x ct=%u srgb=%u hv=%u bh=%u pitch=%u mips=%u swiz=0x%03x nz64k=%u hist=%d(vt=%u,%zuB,nz=%zu) rt=%d(k=%u,sl=%u,%ux%u,vkf=%u,f=%llu,luf=%llu,lrf=%llu,%zuB,nz=%zu)\n",
                                    st_i, tslot, w * 4u, h, tidx, (unsigned long long)tgva, tw, th, td, tt, norm, tf, ct, srgb, hv, bh, pitch, max_mip, sw, nz, hist_match, hist_vtype, hist_bytes, hist_nz, rt_hist, rt_kind, rt_slot, rt_w, rt_h, rt_fmt, (unsigned long long)rt_f, (unsigned long long)rt_luf, (unsigned long long)rt_lrf, rt_bytes, rt_nz);
                        if (hist_match >= 0 && hist_bytes <= 16 && static_cast<size_t>(hist_match) < mf.textures.size() &&
                            !mf.textures[hist_match].stripes.empty() && mf.textures[hist_match].stripes[0].data.size() >= 4) {
                            const auto& td4 = mf.textures[hist_match].stripes[0].data;
                            std::printf("      tex_bytes[0..3]=%02x %02x %02x %02x\n", td4[0], td4[1], td4[2], td4[3]);
                        }
                    }
                }
            }
            }
        }
        return 0;
    }
    if (inspect_cs_idx >= 0 && static_cast<size_t>(inspect_cs_idx) < mf.computes.size()) {
        const auto& cp = mf.computes[inspect_cs_idx];
        const uint64_t ubo_slice_base = mf.hdr.orig_ubo_base + mf.hdr.ubo_slot_start;
        std::printf("CS[%d] bp=%u code=0x%llx grid=(%u,%u,%u) blk=(%u,%u,%u) smem=%u ind=0x%llx cbuf_mask=0x%x\n",
                    inspect_cs_idx, cp.before_pass_index, (unsigned long long)cp.code_va,
                    cp.grid[0], cp.grid[1], cp.grid[2], cp.block[0], cp.block[1], cp.block[2],
                    cp.shared_mem, (unsigned long long)cp.indirect_gpu_va, cp.cbuf_mask);
        for (uint32_t s = 0; s < 8u; ++s) {
            if ((cp.cbuf_mask & (1u << s)) == 0u) continue;
            std::printf("  c[%u] gva=0x%llx hva=0x%llx sz=%u:", s, (unsigned long long)cp.guest_cbuf_va[s],
                        (unsigned long long)cp.cbuf_gpu_va[s], cp.cbuf_size[s]);
            const uint8_t* ptr = nullptr;
            size_t avail = 0;
            if (cp.cbuf_gpu_va[s] >= ubo_slice_base && cp.cbuf_gpu_va[s] - ubo_slice_base < mf.ubo_slice.size()) {
                ptr = mf.ubo_slice.data() + (cp.cbuf_gpu_va[s] - ubo_slice_base);
                avail = mf.ubo_slice.size() - (cp.cbuf_gpu_va[s] - ubo_slice_base);
            } else if (cp.guest_cbuf_va[s] >= 0x100000ull) {
                uint64_t sp = 0;
                const uint64_t cva = gmmu.TranslateSpan(cp.guest_cbuf_va[s], &sp);
                if (cva >= 0x100000ull && sp >= 4u) { ptr = fastmem + cva; avail = sp; }
            }
            if (ptr) {
                const uint32_t nw = static_cast<uint32_t>(std::min<size_t>(avail / 4u, 64u));
                for (uint32_t k = 0; k < nw; ++k) {
                    if ((k & 7u) == 0u) std::printf("\n    +%03x:", k * 4u);
                    uint32_t v = 0; std::memcpy(&v, ptr + k * 4u, 4);
                    std::printf(" %08x", v);
                }
            }
            std::printf("\n");
            if (s == 3u && ptr && avail >= 8u && cp.tic_pool_va >= 0x100000ull) {
                for (uint32_t off = 0; off + 8u <= std::min<size_t>(avail, 128u); off += 8u) {
                    uint32_t h = 0; std::memcpy(&h, ptr + off, 4);
                    const uint32_t tidx = h & 0xFFFFFu;
                    if (tidx == 0u || tidx >= 1048576u) continue;
                    uint64_t tsp = 0;
                    const uint64_t tcpu = gmmu.TranslateSpan(cp.tic_pool_va + static_cast<uint64_t>(tidx) * 32ull, &tsp);
                    if (tcpu < 0x100000ull || tcpu + 32u > kArenaSize) continue;
                    uint32_t tic[8]{}; std::memcpy(tic, fastmem + tcpu, 32);
                    const uint64_t tgva = (static_cast<uint64_t>(tic[2] & 0xFFFFu) << 32) | tic[1];
                    const uint32_t hv = (tic[2] >> 21) & 7u;
                    const uint32_t tf = tic[0] & 0x7Fu;
                    const uint32_t ct = (tic[0] >> 7) & 7u;
                    const uint32_t tt = (tic[4] >> 23) & 0xFu;
                    const uint32_t elems_1d = (hv == 0u) ? (((tic[3] & 0xFFFFu) << 16) | (tic[4] & 0xFFFFu)) + 1u
                                                         : (tic[4] & 0xFFFFu) + 1u;
                    std::printf("    TIC c[3]+0x%02x h=0x%08x tidx=0x%x gva=0x%llx hv=%u tt=%u fmt=0x%02x ct=%u elems=%u raw=[%08x %08x %08x %08x %08x %08x %08x %08x]\n",
                                off, h, tidx, (unsigned long long)tgva, hv, tt, tf, ct, elems_1d,
                                tic[0], tic[1], tic[2], tic[3], tic[4], tic[5], tic[6], tic[7]);
                    if (hv == 0u && tgva >= 0x100000ull) {
                        uint64_t bsp = 0;
                        const uint64_t bcpu = gmmu.TranslateSpan(tgva, &bsp);
                        if (bcpu >= 0x100000ull && bsp >= 32u) {
                            std::printf("      fastmem[0..7]:");
                            for (uint32_t k = 0; k < 8u; ++k) {
                                uint32_t u = 0; float f = 0.f;
                                std::memcpy(&u, fastmem + bcpu + k * 4u, 4);
                                std::memcpy(&f, fastmem + bcpu + k * 4u, 4);
                                std::printf(" %08x(%.2f)", u, f);
                            }
                            std::printf("\n");
                        }
                        for (const auto& sp : mf.ssbo_patches) {
                            if (tgva >= sp.gpu_va && tgva + 32u <= sp.gpu_va + sp.data.size()) {
                                const size_t rel = static_cast<size_t>(tgva - sp.gpu_va);
                                std::printf("      patch(0x%llx+0x%zx sz=%zu fl=0x%x)[0..7]:",
                                            (unsigned long long)sp.gpu_va, rel, sp.data.size(), sp.flags);
                                for (uint32_t k = 0; k < 8u; ++k) {
                                    uint32_t u = 0; float f = 0.f;
                                    std::memcpy(&u, sp.data.data() + rel + k * 4u, 4);
                                    std::memcpy(&f, sp.data.data() + rel + k * 4u, 4);
                                    std::printf(" %08x(%.2f)", u, f);
                                }
                                std::printf("\n");
                                if (off == 0x08u || off == 0x28u) {
                                    uint32_t v0 = 0;
                                    if (cp.cbuf_gpu_va[4] >= ubo_slice_base && cp.cbuf_gpu_va[4] - ubo_slice_base + 4u <= mf.ubo_slice.size())
                                        std::memcpy(&v0, mf.ubo_slice.data() + (cp.cbuf_gpu_va[4] - ubo_slice_base), 4);
                                    const size_t vo = rel + static_cast<size_t>(v0) * 12u;
                                    if (vo + 48u <= sp.data.size()) {
                                        std::printf("      patch[v=%u..%u]:", v0, v0 + 3u);
                                        for (uint32_t k = 0; k < 12u; ++k) {
                                            float f = 0.f; std::memcpy(&f, sp.data.data() + vo + k * 4u, 4);
                                            std::printf(" %.2f", f);
                                        }
                                        std::printf("\n");
                                    }
                                }
                                break;
                            }
                        }
                    }
                }
            }
        }
        for (const auto& sp : mf.ssbo_patches) {
            for (uint32_t off_c = 0x10; off_c <= 0xc0; off_c += 0x10) {
                uint64_t gva_c = 0; uint32_t sz_c = 0;
                const uint8_t* ptr0 = nullptr;
                if (cp.cbuf_gpu_va[0] >= ubo_slice_base && cp.cbuf_gpu_va[0] - ubo_slice_base + off_c + 12u <= mf.ubo_slice.size()) {
                    ptr0 = mf.ubo_slice.data() + (cp.cbuf_gpu_va[0] - ubo_slice_base);
                }
                if (!ptr0) continue;
                std::memcpy(&gva_c, ptr0 + off_c, 8);
                std::memcpy(&sz_c, ptr0 + off_c + 8, 4);
                if (gva_c >= sp.gpu_va && gva_c + 64u <= sp.gpu_va + sp.data.size()) {
                    const size_t rel = static_cast<size_t>(gva_c - sp.gpu_va);
                    std::printf("  c0[+0x%02x]=0x%llx (sz=0x%x) in patch 0x%llx+0x%zx (flags=0x%x):",
                                off_c, (unsigned long long)gva_c, sz_c, (unsigned long long)sp.gpu_va, rel, sp.flags);
                    for (uint32_t k = 0; k < 20u && rel + (k + 1u) * 4u <= sp.data.size(); ++k) {
                        uint32_t v = 0; std::memcpy(&v, sp.data.data() + rel + k * 4u, 4);
                        std::printf(" %08x", v);
                    }
                    std::printf("\n");
                }
            }
        }
        return 0;
    }
    if (inspect_frame) {
        for (size_t ci = 0; ci < mf.computes.size(); ++ci) {
            const auto& cp = mf.computes[ci];
            std::printf("CS[%zu] bp=%u code=0x%llx grid=(%u,%u,%u) blk=(%u,%u,%u) smem=%u tic=0x%llx\n",
                        ci, cp.before_pass_index, (unsigned long long)cp.code_va,
                        cp.grid[0], cp.grid[1], cp.grid[2], cp.block[0], cp.block[1], cp.block[2],
                        cp.shared_mem, (unsigned long long)cp.tic_pool_va);
            for (const auto& b : mf.bindings) {
                if (b.compute && b.index == ci) {
                    std::printf("  b[%u] t=%u gva=0x%llx key=0x%llx sz=%u fb=%u\n",
                                b.binding, b.type, (unsigned long long)b.gpu_va, (unsigned long long)b.key,
                                b.size, b.fallback);
                }
            }
        }
        for (size_t ci = 0; ci < mf.gpu_copies.size(); ++ci) {
            const auto& cp = mf.gpu_copies[ci];
            std::printf("COPY[%zu] bp=%u bc=%u kind=%u src=0x%llx(%ux%u l=%u fmt=0x%x) dst=0x%llx(%ux%u l=%u fmt=0x%x lin=%u) s=(%d,%d..%d,%d) d=(%d,%d..%d,%d) bytes=%u bpp=%u\n",
                        ci, cp.before_pass_index, cp.before_compute_index, static_cast<unsigned>(cp.kind),
                        (unsigned long long)cp.src_va, cp.src_w, cp.src_h, cp.src_layer, cp.src_rt_fmt,
                        (unsigned long long)cp.dst_va, cp.dst_w, cp.dst_h, cp.dst_layer, cp.dst_rt_fmt, cp.dst_linear,
                        cp.sx0, cp.sy0, cp.sx1, cp.sy1, cp.dx0, cp.dy0, cp.dx1, cp.dy1, cp.copy_bytes, cp.bpp);
        }
        for (size_t pi = 0; pi < mf.passes.size(); ++pi) {
            const auto& pb = mf.passes[pi];
            std::printf("P[%zu] rt=0x%llx(%ux%u,cnt=%u,fmt=0x%x,lin=0x%x) z=0x%llx(%u/%u) clr=%u dclr=%u dr=%u\n",
                        pi, (unsigned long long)pb.rt_va, pb.width, pb.height, pb.rt_count, pb.rt0_fmt,
                        pb.rt_linear_mask, (unsigned long long)pb.zeta_va, pb.zeta_layer, pb.zeta_layers,
                        pb.clear_on_load ? 1u : 0u, pb.clear_depth_on_load ? 1u : 0u, pb.draw_count);
            for (uint32_t j = 0; j < pb.draw_count; ++j) {
                const uint32_t di = pb.first_draw + j;
                if (di >= mf.draws.size()) break;
                const auto& d = mf.draws[di];
                const auto* dr = (di < mf.draw_res.size()) ? &mf.draw_res[di] : nullptr;
                if (j >= 4u) {
                    bool dup = false;
                    for (uint32_t p = 0; p < j; ++p) {
                        const auto& pd = mf.draws[pb.first_draw + p];
                        if (pd.vs_gpu_va == d.vs_gpu_va && pd.fs_gpu_va == d.fs_gpu_va &&
                            pd.draw_flags == d.draw_flags && pd.topology == d.topology) {
                            dup = true;
                            break;
                        }
                    }
                    if (dup) continue;
                }
                std::printf("  d[%u] topo=%u vc=%u ic=%u fv=%u idx=%u(fmt=%u) df=0x%x vs=0x%llx gs=0x%llx fs=0x%llx",
                            j, d.topology, d.vertex_count, d.instance_count, d.first_vertex,
                            dr ? (dr->indexed ? 1u : 0u) : 0u, dr ? dr->ib_format : 0u,
                            d.draw_flags,
                            (unsigned long long)d.vs_gpu_va,
                            (unsigned long long)(dr ? dr->gs_gpu_va : 0ull),
                            (unsigned long long)d.fs_gpu_va);
                if (dr) {
                    const auto& st = dr->State();
                    std::printf(" vp=(%.0f,%.0f,%.0f,%.0f) st=0x%x bl0=0x%x",
                                st.vp_x, st.vp_y, st.vp_w, st.vp_h, st.stencil_state, st.rt_blend[0]);
                }
                std::printf("\n");
            }
        }
        return 0;
    }

    gpu::VkContext vk;
    if (!vk.Init(/*enable_wsi_swapchain=*/false)) {
        std::fprintf(stderr, "replay: VkContext::Init failed\n");
        munmap(fm_raw, kArenaSize);
        return 1;
    }
    const bool is_radv = (std::strstr(vk.props.deviceName, "AMD") != nullptr ||
                          std::strstr(vk.props.deviceName, "Radeon") != nullptr);
    // Exercise the console's subgroup lowering on hosts with matrix hardware.
    if (subgroup_hmma) {
        vk.has_cooperative_hmma_16x8x16 = false;
        vk.has_cooperative_hmma_16x16x16 = false;
        std::puts("replay: using subgroup HMMA");
    }
    const uint32_t sg = is_radv ? 64u : (std::strstr(vk.props.deviceName, "llvmpipe") ? 8u : 32u);
    shader::SetHostShaderProfile(sg, is_radv);
    std::printf("replay: Vulkan device = %s (subgroup=%u radv=%d)\n", vk.props.deviceName, sg, is_radv ? 1 : 0);

    auto rec_owner = std::make_unique<gpu::ParallelRecorder>();
    auto& rec = *rec_owner;
    // A single cold frame must upload resources that a live session streamed over many frames.
    rec.replay_staging_bytes = std::min<size_t>(768ull << 20, mf.pages.size() * 12288ull);
    rec.replay_compare_targets = compare_targets;
    rec.replay_mesh_reserve = mesh_reserve;
    rec.replay_depth = depth_window;
    if (!rec.Init(&vk)) {
        std::fprintf(stderr, "replay: ParallelRecorder::Init failed\n");
        vk.Shutdown();
        munmap(fm_raw, kArenaSize);
        return 1;
    }
    rec.SetPresentSurface(mf.hdr.present_rt_va, mf.hdr.shown_w, mf.hdr.shown_h, mf.hdr.flip_v != 0);
    rec.SetForceReadback(true);
    rec.SetForcePassDump(pass_dump);
    rec.BeginFrameSlot(0u);

    std::printf("replay: device startup=%.2f ms\n", (platform::NowNs() - init_ns) / 1e6);

    // Restore Stage 1 UBO ring slice and rebase host cbuf_gpu_va offsets to this device's ubo_ring_.GpuBase()
    auto& ubo_ring = rec.UboRing();
    const uint64_t new_ubo_base = ubo_ring.GpuBase();
    const uint64_t orig_ubo_base = mf.hdr.orig_ubo_base;
    const size_t half = ubo_ring.Capacity() / 2;
    if (mf.hdr.ubo_slot_start > ubo_ring.Capacity() || mf.ubo_slice.size() > half ||
        mf.ubo_slice.size() > ubo_ring.Capacity() - mf.hdr.ubo_slot_start) {
        std::fprintf(stderr, "replay: invalid UBO range\n");
        rec.Shutdown();
        vk.Shutdown();
        munmap(fm_raw, kArenaSize);
        return 1;
    }
    if (!mf.ubo_slice.empty()) {
        std::memcpy(ubo_ring.MappedBase(), mf.ubo_slice.data(), mf.ubo_slice.size());
        ubo_ring.ResetRange(mf.ubo_slice.size(), half);
        ubo_ring.FlushWritten();
    }
    auto rebase_ubo = [&](uint64_t& va) {
        const uint64_t slot = orig_ubo_base + mf.hdr.ubo_slot_start;
        if (va >= slot && va - slot < half) {
            va = new_ubo_base + (va - slot);
        }
    };
    for (auto& d : mf.draws) rebase_ubo(d.ubo_gpu_va);
    for (auto* blk : mf.arenas.cbuf_blocks) {
        auto* entries = blk->Entries();
        for (uint32_t i = 0; i < blk->count; ++i) {
            if ((blk->valid_mask[entries[i].stage] & (1u << entries[i].slot)) != 0u) {
                rebase_ubo(entries[i].host_va);
            }
        }
    }
    for (auto& c : mf.computes) {
        for (uint32_t cb = 0; cb < 8u; ++cb) rebase_ubo(c.cbuf_gpu_va[cb]);
    }

    auto translate_va = [](uint64_t gva, void* u) -> uint64_t {
        return static_cast<gpu::GmmuTable*>(u)->TranslateMapped(gva);
    };
    if (getenv("DUMP_P15_GS") && mf.passes.size() > 15u) {
        const auto& p = mf.passes[15];
        for (uint32_t i = 0; i < p.draw_count && p.first_draw + i < mf.draws.size(); ++i) {
            const auto& dd = mf.draws[p.first_draw + i];
            const auto& ddr = mf.draw_res[p.first_draw + i];
            if (ddr.gs_gpu_va == 0) continue;
            std::printf("P15_GS[%u]: vs=0x%llx gs=0x%llx fs=0x%llx vcnt=%u ib=0x%llx(fmt=%u,f=%u) vb0=0x%llx(st=%u) flg=0x%x\n",
                        i, static_cast<unsigned long long>(dd.vs_gpu_va),
                        static_cast<unsigned long long>(ddr.gs_gpu_va),
                        static_cast<unsigned long long>(dd.fs_gpu_va),
                        dd.vertex_count, static_cast<unsigned long long>(ddr.ib_gpu_va),
                        ddr.ib_format, ddr.ib_first,
                        static_cast<unsigned long long>(ddr.vb_gpu_va[0]), ddr.State().vb_stride[0], dd.draw_flags);
            shader::ShaderEnvContext ectx{};
            ectx.fastmem_base = fastmem;
            ectx.translate_va = translate_va;
            ectx.translate_user = &gmmu;
            ectx.depth_zero_to_one = ((dd.draw_flags >> 10) & 1u) != 0;
            ectx.f2i_nan_indefinite = ddr.f2i_nan_indefinite;
            ectx.y_negate = ((dd.draw_flags >> 31) & 1u) != 0;
            auto res = shader::CompileSwitch2GraphicsPairToSpirv(
                fastmem, gmmu.TranslateMapped(dd.vs_gpu_va), dd.vs_gpu_va,
                gmmu.TranslateMapped(dd.fs_gpu_va), dd.fs_gpu_va, &ectx,
                gmmu.TranslateMapped(ddr.gs_gpu_va), ddr.gs_gpu_va);
            std::printf("P15_GS_COMPILE: ok=%d vs_w=%zu gs_w=%zu fs_w=%zu bindings=%zu\n",
                        res.ok ? 1 : 0, res.vs_spirv.size(), res.gs_spirv.size(), res.fs_spirv.size(), res.bindings.size());
            if (!res.gs_spirv.empty()) {
                FILE* fp = std::fopen("/tmp/debug_gs.spv", "wb");
                if (fp) { std::fwrite(res.gs_spirv.data(), 4, res.gs_spirv.size(), fp); std::fclose(fp); }
            }
            return 0;
        }
    }
    auto translate_span = [](uint64_t gva, uint64_t* out_c, void* u) -> uint64_t {
        return static_cast<gpu::GmmuTable*>(u)->TranslateSpan(gva, out_c);
    };
    auto translate_span_ts = [](uint64_t gva, uint64_t* out_c, uint32_t wid, void* u) -> uint64_t {
        return static_cast<gpu::GmmuTable*>(u)->TranslateSpanTS(gva, out_c, wid);
    };

    // Pipeline keys depend on the restored render targets, including sublayers
    // of D16 arrays. Record and compile against the same attachment formats.
    if (direct && !rec.RestoreImageHistory(mf.history)) {
        std::fprintf(stderr, "replay: restore failed for image history\n");
        rec.Shutdown();
        vk.Shutdown();
        munmap(fm_raw, kArenaSize);
        return 1;
    }

    // Resolve pipelines & upload dynamic vertex/index buffers into vtx_ring_
    auto& vtx_ring = rec.VtxRing();
    vtx_ring.Reset();
    uint8_t zbuf[256]{};
    uint64_t zva = 0;
    vtx_ring.PushCopy(zbuf, sizeof(zbuf), 16, &zva);
    const uint64_t vtx_base = vtx_ring.GpuBase();
    if (!mf.vertex_slices.empty()) {
        size_t high = vtx_ring.UsedBytes(), total = 0;
        for (const auto& slice : mf.vertex_slices) {
            const uint64_t end = slice.gpu_va + slice.data.size();
            if (end > vtx_ring.Capacity()) {
                std::fprintf(stderr, "replay: invalid vertex slice\n");
                rec.Shutdown();
                vk.Shutdown();
                munmap(fm_raw, kArenaSize);
                return 1;
            }
            std::memcpy(vtx_ring.MappedBase() + slice.gpu_va, slice.data.data(), slice.data.size());
            high = std::max<size_t>(high, end);
            total += slice.data.size();
        }
        vtx_ring.ResetTo(high);
        std::printf("replay: restored %zu vertex slices (%zu KiB)\n", mf.vertex_slices.size(), total >> 10);
    }
    rec.ClearPendingVtxCopies();

    uint64_t swap_rt_va = mf.hdr.present_rt_va;
    if (swap_rt_va == 0) {
        for (size_t pi = mf.passes.size(); pi > 0; --pi) {
            if (mf.passes[pi - 1].rt_va != 0 && mf.passes[pi - 1].draw_count > 0) {
                swap_rt_va = mf.passes[pi - 1].rt_va;
                break;
            }
        }
    }

    // Dedup guest buffer slices into vtx_ring_ so 6000+ draws fit cleanly without overflowing 512 MiB
    struct Slice {
        uint64_t va, size;
        bool operator==(const Slice& other) const { return va == other.va && size == other.size; }
    };
    struct SliceHash {
        size_t operator()(Slice k) const { return k.va ^ (k.size * 0x9e3779b97f4a7c15ull); }
    };
    std::unordered_map<Slice, uint64_t, SliceHash> buf_dedup;
    buf_dedup.reserve(8192);
    auto upload_guest_slice = [&](uint64_t gva, uint64_t bytes) -> uint64_t {
        if (gva == 0 || bytes == 0) return UINT64_MAX;
        const Slice key{gva, bytes};
        if (auto it = buf_dedup.find(key); it != buf_dedup.end()) return it->second;
        void* dcpu = nullptr;
        uint64_t hva = 0;
        if (!vtx_ring.Allocate(static_cast<size_t>(bytes), 16, &dcpu, &hva)) return UINT64_MAX;
        auto* dst = static_cast<uint8_t*>(dcpu);
        uint64_t done = 0;
        while (done < bytes) {
            uint64_t span = 0;
            const uint64_t scpu = gmmu.TranslateSpan(gva + done, &span);
            if (scpu < 0x100000ull || scpu >= kArenaSize || span == 0) {
                std::memset(dst + done, 0, static_cast<size_t>(bytes - done));
                break;
            }
            const uint64_t take = (bytes - done < span) ? (bytes - done) : span;
            std::memcpy(dst + done, fastmem + scpu, static_cast<size_t>(take));
            done += take;
        }
        const uint64_t off = hva - vtx_base;
        buf_dedup.emplace(key, off);
        return off;
    };

    for (size_t di = 0; di < mf.draws.size(); ++di) {
        auto& d = mf.draws[di];
        auto* dr = (di < mf.draw_res.size()) ? &mf.draw_res[di] : nullptr;
        const bool have_p = (d.pass_index < mf.passes.size());
        const bool is_depth_only =
            have_p && (!mf.passes[d.pass_index].HasAnyColorRt() &&
                       mf.passes[d.pass_index].zeta_va != 0);
        d.pipeline_id = 0;
        if ((d.vs_gpu_va != 0 || (dr && dr->is_mesh_draw && dr->Mesh().mesh_gpu_va)) &&
            (d.fs_gpu_va != 0 || is_depth_only)) {
            VkFormat att[8]{};
            uint32_t rt_cnt = 1u;
            VkFormat dfmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
            bool is_swap = false;
            if (have_p) {
                const auto& fp = mf.passes[d.pass_index];
                is_swap = (fp.rt_va == swap_rt_va);
                rt_cnt = is_depth_only ? 0u : (fp.rt_count >= 1u && fp.rt_count <= 8u ? fp.rt_count : 1u);
                for (uint32_t r = 0; r < rt_cnt && r < 8u; ++r) {
                    const uint64_t rva = (r == 0 && fp.rt_vas[0] == 0) ? fp.rt_va : fp.rt_vas[r];
                    att[r] = (rva == 0ull) ? VK_FORMAT_UNDEFINED : rec.ResolvePassRtFormat(fp, r, rva == swap_rt_va);
                }
                dfmt = rec.ResolvePassDepthFormat(fp);
            }
            d.pipeline_id = rec.ResolveSwitch2Pipeline(
                fastmem, d.vs_gpu_va, d.fs_gpu_va, translate_va, &gmmu,
                dr ? dr->State().vtx_attrib_regs : nullptr, dr ? dr->State().vb_stride : nullptr,
                d.topology, d.draw_flags, is_swap, dr, rt_cnt,
                rt_cnt > 0 ? att[0] : VK_FORMAT_UNDEFINED, rt_cnt > 0 ? att : nullptr, dfmt);
        }
        if (dr) {
            const bool upload_all = (mf.hdr.version < 4 && mf.vertex_slices.empty());
            uint32_t vm = dr->vb_valid_mask;
            while (vm != 0) {
                const uint32_t s = static_cast<uint32_t>(__builtin_ctz(vm));
                vm &= vm - 1u;
                if (!upload_all && dr->host_vb_off[s] != UINT64_MAX) continue;
                uint64_t vbytes = dr->has_vb_limits ? dr->vb_limit_bytes[s] : 0ull;
                if (vbytes == 0) vbytes = 65536ull;
                if (vbytes > 262144ull) vbytes = 262144ull;
                dr->host_vb_off[s] = upload_guest_slice(dr->vb_gpu_va[s], vbytes);
            }
            if (dr->indexed && dr->ib_gpu_va != 0 && (dr->indirect_gpu_va == 0 || d.vertex_count > 0u) &&
                (upload_all || dr->host_ib_off == UINT64_MAX)) {
                if ((dr->ib_format == 0u || dr->ib_format == gpu::kIbWidenedFromU8) && d.vertex_count <= 524288) {
                    const uint64_t bytes_off = upload_guest_slice(dr->ib_gpu_va + dr->ib_first, d.vertex_count);
                    if (bytes_off != UINT64_MAX) {
                        std::vector<uint16_t> indices(d.vertex_count);
                        const auto* src = vtx_ring.MappedBase() + bytes_off;
                        for (size_t j = 0; j < indices.size(); ++j) indices[j] = src[j];
                        uint64_t addr = 0;
                        if (vtx_ring.PushCopy(indices.data(), indices.size() * 2, 16, &addr)) {
                            dr->host_ib_off = addr - vtx_base;
                            dr->ib_format = gpu::kIbWidenedFromU8;
                        }
                    }
                } else {
                const uint32_t isz = (dr->ib_format == 2u) ? 4u : 2u;
                uint64_t ibytes = static_cast<uint64_t>(d.vertex_count) * isz;
                if (ibytes > 262144ull) ibytes = 262144ull;
                dr->host_ib_off = upload_guest_slice(dr->ib_gpu_va + static_cast<uint64_t>(dr->ib_first) * isz, ibytes);
                }
            }
            if (dr->indirect_gpu_va != 0 && (upload_all || dr->host_indirect_off == UINT64_MAX)) {
                dr->host_indirect_off = upload_guest_slice(dr->indirect_gpu_va, 20ull);
            }
        }
    }
    vtx_ring.FlushWritten();
    std::printf("replay: uploaded vtx_ring=%.2f MiB (dedup=%zu slices)\n",
                static_cast<double>(vtx_ring.UsedBytes()) / (1024.0 * 1024.0), buf_dedup.size());

    // Keep immutable uploads and pipelines warm. Resolve rewrites resource bindings.
    gpu::MframeData saved;
    if (repeat > 1) {
        saved.passes = mf.passes;
        saved.draws = mf.draws;
        mf.arenas.CloneCbufsInto(saved.arenas, mf.draw_res, saved.draw_res);
        saved.computes = mf.computes;
        saved.gpu_copies = mf.gpu_copies;
    }
    const size_t ubo_end = ubo_ring.UsedBytes();
    const size_t vtx_end = vtx_ring.UsedBytes();
    gpu::FrameTimings ft{};
    std::vector<uint32_t> reference, diff;
    std::vector<gpu::MframeProbe> initial_probes, probes;
    std::vector<gpu::MframeBinding> bindings, initial_bindings;
    const bool compare = direct && (expect_reference || compare_passes || expect_stable || diff_out);
    replay::RestoredTargets targets;
    gpu::DebugControlState controls;
    bool stable = true;
    const gpu::OccQueryFrame occ{&mf.spans, &mf.queries};
    for (int i = 0; i < repeat; ++i) {
        const uint64_t begin = platform::NowNs();
        if (i) {
            rec.CompleteSlotFence(0u);
            rec.DrainCompletedSsboReadbacksForSlot(0u, fastmem, translate_va, &gmmu, translate_span_ts);
            if (restored) {
                rec.ResetReplayState(fastmem, translate_va, &gmmu);
                // Discard writes outside captured pages in the private anonymous guest arena.
                if (madvise(fm_raw, kArenaSize, MADV_DONTNEED) != 0) {
                    std::perror("replay: discard guest writes");
                    stable = false;
                    break;
                }
            }
            rec.BeginFrameSlot(0u);
            restore_pages();
            mf.passes = saved.passes;
            mf.draws = saved.draws;
            saved.arenas.CloneCbufsInto(mf.arenas, saved.draw_res, mf.draw_res);
            mf.computes = saved.computes;
            mf.gpu_copies = saved.gpu_copies;
            vtx_ring.ResetTo(vtx_end);
            ubo_ring.ResetTo(ubo_end);
            if (!mf.ubo_slice.empty()) {
                std::memcpy(ubo_ring.MappedBase(), mf.ubo_slice.data(), mf.ubo_slice.size());
                ubo_ring.FlushWritten();
            }
        }
        if (direct && (!i || restored)) {
            const bool images = !i || rec.RestoreImageHistory(mf.history);
            const bool storage = images && rec.RestoreStorage(mf);
            const bool textures = storage && rec.RestoreTextures(mf);
            if (!textures) {
                std::fprintf(stderr, "replay: restore failed for %s\n",
                             !images ? "image history" : !storage ? "storage" : "texture");
                stable = false;
                break;
            }
        }
        const uint64_t start = platform::NowNs();
        const bool use_controls = profile || compare_targets || dump_pass_dir != nullptr || pass_draws_idx >= 0 || !reject_vas.empty();
        if (profile) controls.flag_profile_once.store(2u, std::memory_order_release);
        if (pass_draws_idx >= 0) controls.req_pass_draws_idx.store(pass_draws_idx, std::memory_order_release);
        if (!reject_vas.empty()) {
            const uint32_t n = static_cast<uint32_t>(
                std::min<size_t>(reject_vas.size(), gpu::DebugControlState::kMaxRejectedShaders));
            for (uint32_t r = 0; r < n; ++r) controls.reject_vas[r] = reject_vas[r];
            controls.reject_count.store(n, std::memory_order_release);
        }
        if (use_controls) rec.SetDebugState(&controls);
        if (const char* replay_test = std::getenv("MARIACHII_REPLAY_TEST")) {
            if (std::strcmp(replay_test, "skip_cs0") == 0) {
                for (auto& cp : mf.computes) {
                    if (cp.before_pass_index == 0u) { cp.grid[0] = cp.grid[1] = cp.grid[2] = 0u; }
                }
            } else if (std::strncmp(replay_test, "skip_cs_lt=", 11) == 0) {
                const size_t lim = std::strtoul(replay_test + 11, nullptr, 0);
                for (size_t ci = 0; ci < mf.computes.size() && ci < lim; ++ci) {
                    mf.computes[ci].grid[0] = mf.computes[ci].grid[1] = mf.computes[ci].grid[2] = 0u;
                }
            } else if (std::strncmp(replay_test, "skip_cs_ge=", 11) == 0) {
                const size_t lo = std::strtoul(replay_test + 11, nullptr, 0);
                for (size_t ci = lo; ci < mf.computes.size(); ++ci) {
                    if (mf.computes[ci].before_pass_index == 0u) {
                        mf.computes[ci].grid[0] = mf.computes[ci].grid[1] = mf.computes[ci].grid[2] = 0u;
                    }
                }
            }
            for (uint64_t gva : {0xae40a1a00ull, 0xae40c0000ull, 0xb34ad6300ull, 0xb84beb800ull}) {
                uint64_t sp = 0;
                const uint64_t cva = gmmu.TranslateSpan(gva, &sp);
                uint32_t w[8]{};
                if (cva >= 0x100000ull && cva + 32u <= kArenaSize) std::memcpy(w, fastmem + cva, 32);
                uint32_t nz = 0;
                if (cva >= 0x100000ull && cva + 4096u <= kArenaSize) {
                    for (uint32_t k = 0; k < 1024u; ++k) {
                        uint32_t v; std::memcpy(&v, fastmem + cva + k * 4u, 4);
                        if (v) ++nz;
                    }
                }
                std::printf("REPLAY_RAM gva=0x%llx cva=0x%llx sp=0x%llx nz4k=%u w=[%08x %08x %08x %08x %08x %08x %08x %08x]\n",
                            (unsigned long long)gva, (unsigned long long)cva, (unsigned long long)sp, nz,
                            w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            }
        }
        if (const char* sdi = std::getenv("MARIACHII_SKIP_DI")) {
            const uint32_t k = static_cast<uint32_t>(std::strtoul(sdi, nullptr, 0));
            if (k < mf.draws.size()) mf.draws[k].vertex_count = 0;
        }
        if (const char* d313 = std::getenv("CHECK_DI313")) {
            if (std::strcmp(d313, "fixall") == 0) {
                for (size_t di = 0; di < mf.draws.size() && di < mf.draw_res.size(); ++di) {
                    const auto& d = mf.draws[di];
                    auto& dr = mf.draw_res[di];
                    const auto& st = dr.State();
                    if (!dr.has_vb_limits && dr.indexed && dr.indirect_gpu_va == 0 && d.vertex_count > 0 &&
                        dr.host_ib_off != UINT64_MAX && !dr.ib_in_ssbo) {
                        const uint32_t isz = (dr.ib_format == 2u) ? 4u : 2u;
                        for (const auto& sl : mf.vertex_slices) {
                            if (dr.host_ib_off >= sl.gpu_va &&
                                dr.host_ib_off - sl.gpu_va + static_cast<uint64_t>(d.vertex_count) * isz <= sl.data.size()) {
                                const uint8_t* ibp = sl.data.data() + (dr.host_ib_off - sl.gpu_va);
                                uint32_t mx = 0;
                                for (uint32_t k = 0; k < d.vertex_count; ++k) {
                                    uint32_t idx = 0;
                                    if (isz == 4u) std::memcpy(&idx, ibp + k * 4u, 4);
                                    else { uint16_t u16 = 0; std::memcpy(&u16, ibp + k * 2u, 2); idx = u16; }
                                    if (idx > mx) mx = idx;
                                }
                                const uint64_t bv = dr.base_vertex > 0 ? static_cast<uint64_t>(dr.base_vertex) : 0ull;
                                const uint64_t mv = bv + static_cast<uint64_t>(mx) + 1ull;
                                uint32_t vm = dr.vb_valid_mask & static_cast<uint16_t>(~st.vb_instanced_mask);
                                while (vm != 0) {
                                    const uint32_t s = static_cast<uint32_t>(__builtin_ctz(vm));
                                    vm &= vm - 1u;
                                    if (dr.vb_limit_bytes[s] == 0u && st.vb_stride[s] > 0u) {
                                        dr.vb_limit_bytes[s] = static_cast<uint32_t>(mv * st.vb_stride[s]);
                                    }
                                }
                                break;
                            }
                        }
                    }
                }
            } else if (313u < mf.draws.size() && 313u < mf.draw_res.size()) {
                auto& d = mf.draws[313];
                auto& dr = mf.draw_res[313];
                if (std::strcmp(d313, "inst0") == 0) {
                    d.instance_count = 1u;
                } else if (std::strcmp(d313, "inst1") == 0) {
                    d.instance_count = 1u;
                    d.first_instance = 1u;
                } else if (std::strcmp(d313, "setlim") == 0) {
                    dr.vb_limit_bytes[0] = 65484u;
                } else if (std::strcmp(d313, "dump") == 0) {
                    for (const auto& p : mf.ssbo_patches) {
                        if (p.gpu_va <= 0xb56820000ull && p.gpu_va + p.data.size() >= 0xb567f0000ull) {
                            std::printf("DI313_NEAR_PATCH gva=0x%llx end=0x%llx sz=%zu flags=0x%x\n",
                                        (unsigned long long)p.gpu_va,
                                        (unsigned long long)(p.gpu_va + p.data.size()),
                                        p.data.size(), p.flags);
                        }
                    }
                    for (const auto& sl : mf.vertex_slices) {
                        if (dr.host_vb_off[0] >= sl.gpu_va && dr.host_vb_off[0] < sl.gpu_va + sl.data.size()) {
                            const size_t off = dr.host_vb_off[0] - sl.gpu_va;
                            if (FILE* f = std::fopen("/tmp/mariachii_replay_diag/fix3/di313_vb0.bin", "wb")) {
                                std::fwrite(sl.data.data() + off, 1, sl.data.size() - off, f);
                                std::fclose(f);
                            }
                            std::printf("DI313_DUMP vb0 slice_off=%zu rem=%zu sl_sz=%zu\n", off, sl.data.size() - off, sl.data.size());
                        }
                        if (dr.host_ib_off >= sl.gpu_va && dr.host_ib_off < sl.gpu_va + sl.data.size()) {
                            const size_t off = dr.host_ib_off - sl.gpu_va;
                            if (FILE* f = std::fopen("/tmp/mariachii_replay_diag/fix3/di313_ib.bin", "wb")) {
                                std::fwrite(sl.data.data() + off, 1, sl.data.size() - off, f);
                                std::fclose(f);
                            }
                            std::printf("DI313_DUMP ib slice_off=%zu rem=%zu sl_sz=%zu\n", off, sl.data.size() - off, sl.data.size());
                        }
                    }
                    // Also dump the two SSBOs at vs_cb3+0x18 (0xb5d999100), +0x28 (0xad1b01e00), +0x38 (0xb61490000)
                    for (const auto& p : mf.ssbo_patches) {
                        if (p.gpu_va == 0xb5d999100ull || p.gpu_va == 0xad1b01e00ull || p.gpu_va == 0xb61490000ull) {
                            char fn[256];
                            std::snprintf(fn, sizeof(fn), "/tmp/mariachii_replay_diag/fix3/ssbo_%llx.bin", (unsigned long long)p.gpu_va);
                            if (FILE* f = std::fopen(fn, "wb")) {
                                std::fwrite(p.data.data(), 1, p.data.size(), f);
                                std::fclose(f);
                            }
                            std::printf("DI313_DUMP ssbo 0x%llx sz=%zu\n", (unsigned long long)p.gpu_va, p.data.size());
                        }
                    }
                }
            }
        }
        rec.ResolveDrawTextures(fastmem, mf.passes, mf.draws, mf.draw_res, translate_va, &gmmu,
                                &mf.computes, translate_span, translate_span_ts, nullptr, &mf.gpu_copies);
        if (std::getenv("CHECK_DI313")) {
            for (size_t di = 0; di < mf.draws.size() && di < mf.draw_res.size(); ++di) {
                const auto& d = mf.draws[di];
                const auto& dr = mf.draw_res[di];
                if ((dr.vb_in_ssbo_mask & 1u) != 0u) {
                    std::printf("VB0_SSBO p=%u di=%zu vs=0x%llx fs=0x%llx vc=%u ic=%u idx=%d vb0=0x%llx str=%u lim=%u host=0x%llx\n",
                                d.pass_index, di, (unsigned long long)d.vs_gpu_va, (unsigned long long)d.fs_gpu_va,
                                d.vertex_count, d.instance_count, dr.indexed ? 1 : 0,
                                (unsigned long long)dr.vb_gpu_va[0], dr.State().vb_stride[0],
                                dr.vb_limit_bytes[0], (unsigned long long)dr.host_vb_off[0]);
                }
            }
        }
        if (std::getenv("CHECK_POST")) {
            for (uint32_t di_chk : {706u, 707u, 759u}) {
                if (di_chk < mf.draw_res.size()) {
                    const auto& dr_c = mf.draw_res[di_chk];
                    std::printf("POST_RESOLVE di=%u vb0=0x%llx lim0=%u vb_ssbo=0x%x host_vb0=0x%llx\n",
                                di_chk, (unsigned long long)dr_c.vb_gpu_va[0], dr_c.vb_limit_bytes[0],
                                dr_c.vb_in_ssbo_mask, (unsigned long long)dr_c.host_vb_off[0]);
                }
            }
        }
            if (const char* sc = std::getenv("STOP_AFTER_CS")) {
                const size_t keep = static_cast<size_t>(std::strtoull(sc, nullptr, 0)) + 1u;
                if (keep < mf.computes.size()) mf.computes.resize(keep);
            }
            if (std::getenv("DUMP_CS_DLSS")) {
            auto probe_contig = [&](uint64_t gva, uint64_t max_b) -> uint64_t {
                uint64_t got = 0;
                while (got < max_b) {
                    uint64_t c = 0;
                    uint64_t cpu = translate_span(gva + got, &c, &gmmu);
                    if (cpu < 0x100000ull || c == 0) break;
                    got += c;
                }
                return got;
            };
            for (size_t ci = 42; ci <= 56 && ci < mf.computes.size(); ++ci) {
                const auto& c = mf.computes[ci];
                std::printf("DLSS_CS[%zu] bp=%u code=0x%llx grid=%ux%ux%u blk=%ux%ux%u pid=%u\n",
                            ci, c.before_pass_index, (unsigned long long)c.code_va,
                            c.grid[0], c.grid[1], c.grid[2], c.block[0], c.block[1], c.block[2], c.pipeline_id);
                if (ci >= 44 && ci <= 55) {
                    uint64_t cpu_va = c.guest_cbuf_va[0] ? translate_va(c.guest_cbuf_va[0], &gmmu) : 0ull;
                    const uint32_t n0 = c.cbuf_size[0] / 4u;
                    if (cpu_va && fastmem) {
                        const uint32_t* w0 = reinterpret_cast<const uint32_t*>(fastmem + cpu_va);
                        for (uint32_t wi = 84; wi + 1 < n0 && wi < 256u; wi += 2u) {
                            uint64_t q = uint64_t(w0[wi]) | (uint64_t(w0[wi + 1]) << 32);
                            if (q >= 0x800000000ull && q <= 0x9000000000ull) {
                                uint64_t nxt = (wi + 3 < n0) ? (uint64_t(w0[wi + 2]) | (uint64_t(w0[wi + 3]) << 32)) : 0ull;
                                uint64_t cg = probe_contig(q, 32ull << 20);
                                std::printf("  PTR +0x%03x gva=0x%llx next_q=0x%llx contig=%llu\n",
                                            wi * 4u, (unsigned long long)q, (unsigned long long)nxt, (unsigned long long)cg);
                            }
                        }
                    }
                }
                if (ci == 42 || ci == 43 || ci == 56) {
                    auto dump_tic = [&](const char* tag, uint32_t h) {
                        uint32_t tic_idx = h & 0xFFFFFu;
                        uint32_t tsc_idx = (h >> 20) & 0xFFFu;
                        uint32_t tw[8]{}, sw[8]{};
                        if (c.tic_pool_va) {
                            uint64_t tc = translate_va(c.tic_pool_va + uint64_t(tic_idx) * 32u, &gmmu);
                            if (tc) std::memcpy(tw, fastmem + tc, 32);
                        }
                        if (c.tsc_pool_va) {
                            uint64_t sc = translate_va(c.tsc_pool_va + uint64_t(tsc_idx) * 32u, &gmmu);
                            if (sc) std::memcpy(sw, fastmem + sc, 32);
                        }
                        std::printf("  IMG %-6s h=0x%08x(tic=0x%x,tsc=0x%x) tic=[%08x %08x %08x %08x %08x %08x %08x %08x] tsc=[%08x %08x %08x]\n",
                                    tag, h, tic_idx, tsc_idx,
                                    tw[0], tw[1], tw[2], tw[3], tw[4], tw[5], tw[6], tw[7], sw[0], sw[1], sw[2]);
                    };
                    if (ci == 43) {
                        uint64_t cpu_va = translate_va(c.guest_cbuf_va[0], &gmmu);
                        const uint32_t* w0 = reinterpret_cast<const uint32_t*>(fastmem + cpu_va);
                        for (uint32_t wi = 130; wi <= 137; ++wi) {
                            char tb[16]; std::snprintf(tb, sizeof(tb), "w%u", wi);
                            dump_tic(tb, w0[wi]);
                        }
                    } else if (ci == 56) {
                        uint64_t cpu_va = translate_va(c.guest_cbuf_va[0], &gmmu);
                        const uint32_t* w0 = reinterpret_cast<const uint32_t*>(fastmem + cpu_va);
                        for (uint32_t wi : {136u, 142u, 143u, 144u, 145u, 146u, 147u, 152u, 153u, 154u, 155u}) {
                            char tb[16]; std::snprintf(tb, sizeof(tb), "w%u", wi);
                            dump_tic(tb, w0[wi]);
                        }
                    }
                }
                for (size_t bi = 0; bi < 48u; ++bi) {
                    if (c.bound_ssbo_va[bi] != 0) {
                        std::printf("  SSBO b[%zu] hva=0x%llx sz=%u\n", bi,
                                    (unsigned long long)c.bound_ssbo_va[bi], c.bound_ssbo_sz[bi]);
                    }
                }
            }
        }
        // If ResolveDrawTextures newly promoted a layered 3D volume target, re-resolve pipelines for
        // passes whose depth attachment format became VK_FORMAT_UNDEFINED on this first frame.
        for (size_t pi = 0; pi < mf.passes.size(); ++pi) {
            const auto& fp = mf.passes[pi];
            if (fp.rt_depth < 2u || fp.draw_count == 0u) continue;
            const VkFormat new_dfmt = rec.ResolvePassDepthFormat(fp);
            if (new_dfmt != VK_FORMAT_UNDEFINED) continue;
            const bool is_depth_only = (!fp.HasAnyColorRt() && fp.zeta_va != 0);
            const bool is_swap = (fp.rt_va == swap_rt_va);
            const uint32_t rt_cnt = is_depth_only ? 0u : (fp.rt_count >= 1u && fp.rt_count <= 8u ? fp.rt_count : 1u);
            VkFormat att[8]{};
            for (uint32_t r = 0; r < rt_cnt && r < 8u; ++r) {
                const uint64_t rva = (r == 0 && fp.rt_vas[0] == 0) ? fp.rt_va : fp.rt_vas[r];
                att[r] = (rva == 0ull) ? VK_FORMAT_UNDEFINED : rec.ResolvePassRtFormat(fp, r, rva == swap_rt_va);
            }
            const size_t d_end = std::min<size_t>(fp.first_draw + fp.draw_count, mf.draws.size());
            for (size_t di = fp.first_draw; di < d_end; ++di) {
                auto& d = mf.draws[di];
                auto* dr = (di < mf.draw_res.size()) ? &mf.draw_res[di] : nullptr;
                if ((d.vs_gpu_va != 0 || (dr && dr->is_mesh_draw && dr->Mesh().mesh_gpu_va)) &&
                    (d.fs_gpu_va != 0 || is_depth_only)) {
                    d.pipeline_id = rec.ResolveSwitch2Pipeline(
                        fastmem, d.vs_gpu_va, d.fs_gpu_va, translate_va, &gmmu,
                        dr ? dr->State().vtx_attrib_regs : nullptr, dr ? dr->State().vb_stride : nullptr,
                        d.topology, d.draw_flags, is_swap, dr, rt_cnt,
                        rt_cnt > 0 ? att[0] : VK_FORMAT_UNDEFINED, rt_cnt > 0 ? att : nullptr, new_dfmt);
                }
            }
        }
        if (profile && !compare_targets && pass_draws_idx < 0 && reject_vas.empty()) rec.SetDebugState(nullptr);
        const uint64_t resolved = platform::NowNs();
        if (direct && (compare || expect_complete)) {
            rec.CollectBindings(mf.draws, mf.computes, bindings);
            const bool matched = replay::CompareBindings(mf.bindings, bindings);
            if (expect_complete || expect_reference) stable &= matched;
            if (expect_stable) {
                if (i == 0) initial_bindings = bindings;
                else stable &= replay::CompareBindings(initial_bindings, bindings, "restored");
            }
        }
        if (compare) rec.SetFrameProbes(&probes);
        if (compare_targets || dump_pass_dir != nullptr) {
            controls.req_pass_image_va.store(UINT64_MAX);
            rec.SetDebugState(&controls);
        }
        const uint64_t recording = platform::NowNs();
        ft = rec.RenderFrameParallel(mf.passes, mf.draws, 4u, nullptr, false,
                                     &mf.draw_res, &mf.computes, &mf.gpu_copies, &mf.inline_data, &occ);
        rec.SetFrameProbes(nullptr);
        if (pass_draws_idx >= 0 && !controls.pass_draws_text.empty()) {
            std::printf("%s", controls.pass_draws_text.c_str());
        }
        if (use_controls) rec.SetDebugState(nullptr);
        if (!ft.ok) { stable = false; break; }
        const uint64_t finish = platform::NowNs();
        if (compare_targets) stable &= targets.Check(rec.AllPassImages(), rec.ReadbackBytes(), i == 0);
        if (const char* replay_test = std::getenv("MARIACHII_REPLAY_TEST"); replay_test && std::strstr(replay_test, "dump_ssbo")) {
            vk.DeviceWaitIdle(vk.device);
            gpu::MframeCaptureInput ci{};
            rec.CollectCaptureInputs(ci);
            auto dump_buf = [](const char* tag, uint64_t gva, const uint8_t* p, size_t sz, uint32_t off) {
                if (!p || off + 32u > sz) return;
                uint32_t w[8]{};
                std::memcpy(w, p + off, 32);
                uint32_t nz = 0;
                const size_t nw = sz / 4u;
                for (size_t k = 0; k < nw; ++k) {
                    uint32_t v; std::memcpy(&v, p + k * 4u, 4);
                    if (v) ++nz;
                }
                std::printf("REPLAY_%s gva=0x%llx+0x%x sz=%zu nz=%u/%zu w=[%08x %08x %08x %08x %08x %08x %08x %08x]\n",
                            tag, (unsigned long long)gva, off, sz, nz, nw,
                            w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            };
            const uint64_t watch[] = {0xb34ad6300ull, 0xb6894fe00ull, 0xb34ed2900ull, 0xb04300000ull,
                                      0xb0434ab00ull, 0xb0435ff00ull, 0xb043cf000ull, 0xb043ed600ull,
                                      0xb043fd600ull, 0xb0440d600ull, 0xb84beb800ull, 0xb85ad0000ull};
            for (const auto& sp : mf.ssbo_patches) {
                for (uint64_t wg : watch) {
                    if (wg >= sp.gpu_va && wg < sp.gpu_va + sp.data.size()) {
                        dump_buf("BEFORE", sp.gpu_va, sp.data.data(), sp.data.size(), static_cast<uint32_t>(wg - sp.gpu_va));
                        if (sp.gpu_va == 0xb34ad6300ull) {
                            dump_buf("BEFORE57", sp.gpu_va, sp.data.data(), sp.data.size(), 57u * 4u);
                            dump_buf("BEFORE187", sp.gpu_va, sp.data.data(), sp.data.size(), 187u * 4u);
                        }
                    }
                }
            }
            for (const auto& b : ci.buffers) {
                if (b.flags & gpu::kStorageCpuPatch) continue;
                for (uint64_t wg : watch) {
                    if (wg >= b.gpu_va && wg < b.gpu_va + b.size) {
                        dump_buf("AFTER", b.gpu_va, b.data, b.size, static_cast<uint32_t>(wg - b.gpu_va));
                        if (b.gpu_va == 0xb34ad6300ull) {
                            dump_buf("AFTER57", b.gpu_va, b.data, b.size, 57u * 4u);
                            dump_buf("AFTER187", b.gpu_va, b.data, b.size, 187u * 4u);
                        }
                    }
                }
            }
        }
        if (std::getenv("DUMP_CS_DLSS")) {
            auto f16_to_f_d = [](uint16_t h) -> float {
                const uint32_t s = (h & 0x8000u) << 16;
                const uint32_t e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
                if (e == 0u) { float v = float(m) * (1.0f / (1 << 24)); return s ? -v : v; }
                uint32_t bits = (e == 31u) ? (s | 0x7F800000u | (m << 13)) : (s | ((e + 112u) << 23) | (m << 13));
                float f = 0.0f; std::memcpy(&f, &bits, 4); return f;
            };
            auto stats_f16 = [&](const char* name, uint64_t hva, uint32_t sz) {
                if (!hva || sz < 4) return;
                uint32_t nw = std::min<uint32_t>(sz / 4u, 1048576u);
                uint32_t nz = 0, nan_c = 0, inf_c = 0;
                float mn = 1e30f, mx = -1e30f;
                double sum = 0.0;
                float first8[8]{};
                for (uint32_t w = 0; w < nw; ++w) {
                    uint32_t u = rec.TestReadSsboPoolU32(hva + uint64_t(w) * 4u);
                    for (int k = 0; k < 2; ++k) {
                        uint16_t h = uint16_t((u >> (k * 16)) & 0xFFFFu);
                        float v = f16_to_f_d(h);
                        if (w * 2 + k < 8) first8[w * 2 + k] = v;
                        if (h != 0 && h != 0x8000u) ++nz;
                        if (std::isnan(v)) ++nan_c;
                        else if (std::isinf(v)) ++inf_c;
                        else {
                            if (v < mn) mn = v;
                            if (v > mx) mx = v;
                            sum += v;
                        }
                    }
                }
                std::printf("SSBO_F16 %-18s hva=0x%llx sz=%u nz=%u/%u nan=%u inf=%u min=%.4g max=%.4g mean=%.4g f0..7=[%.3g,%.3g,%.3g,%.3g,%.3g,%.3g,%.3g,%.3g]\n",
                            name, (unsigned long long)hva, sz, nz, nw * 2u, nan_c, inf_c, mn, mx,
                            (nw * 2u > nan_c + inf_c) ? sum / double(nw * 2u - nan_c - inf_c) : 0.0,
                            first8[0], first8[1], first8[2], first8[3], first8[4], first8[5], first8[6], first8[7]);
            };
            if (mf.computes.size() > 43) {
                stats_f16("CS43_out(in)", mf.computes[43].bound_ssbo_va[1], mf.computes[43].bound_ssbo_sz[1]);
                if (mf.computes.size() == 44) {
                    if (FILE* fb = std::fopen("/tmp/mariachii_replay_diag/cs43_out.bin", "wb")) {
                        const uint64_t hva = mf.computes[43].bound_ssbo_va[1];
                        std::vector<uint32_t> tmp(1310720u / 4u);
                        for (size_t wi = 0; wi < tmp.size(); ++wi) tmp[wi] = rec.TestReadSsboPoolU32(hva + wi * 4ull);
                        std::fwrite(tmp.data(), 4, tmp.size(), fb);
                        std::fclose(fb);
                    }
                }
            }
            if (mf.computes.size() == 46) {
                auto dump_buf = [&](const char* fn, uint64_t hva, size_t nbytes) {
                    if (!hva) return;
                    if (FILE* fb = std::fopen(fn, "wb")) {
                        std::vector<uint32_t> tmp(nbytes / 4u);
                        for (size_t wi = 0; wi < tmp.size(); ++wi) tmp[wi] = rec.TestReadSsboPoolU32(hva + wi * 4ull);
                        std::fwrite(tmp.data(), 4, tmp.size(), fb);
                        std::fclose(fb);
                    }
                };
                dump_buf("/tmp/mariachii_replay_diag/cs45_in.bin",  mf.computes[45].bound_ssbo_va[1], 163840);
                dump_buf("/tmp/mariachii_replay_diag/cs45_w.bin",   mf.computes[45].bound_ssbo_va[2], 147456);
                dump_buf("/tmp/mariachii_replay_diag/cs45_out3.bin",mf.computes[45].bound_ssbo_va[3], 327680);
                dump_buf("/tmp/mariachii_replay_diag/cs45_out4.bin",mf.computes[45].bound_ssbo_va[4], 327680);
                dump_buf("/tmp/mariachii_replay_diag/cs45_b.bin",   mf.computes[45].bound_ssbo_va[5], 4096);
                std::printf("DUMPED CS45!\n");
                {
                    uint64_t ccpu = translate_va(mf.computes[45].code_va, &gmmu);
                    if (ccpu && fastmem) {
                        const uint32_t* cw = reinterpret_cast<const uint32_t*>(fastmem + ccpu);
                        int n381 = 0;
                        for (uint32_t ii = 0; ii < 4096; ++ii) {
                            uint32_t w0 = cw[ii*4+0], w1 = cw[ii*4+1], w2 = cw[ii*4+2], w3 = cw[ii*4+3];
                            uint32_t op = w0 & 0xfffu;
                            if (op == 0x94d && w1 == 0 && w2 == 0) break; // EXIT? check
                            if (op == 0x381 || op == 0x981 || op == 0xfae || op == 0x388 || op == 0x988) {
                                uint32_t sz = (w2 >> 9) & 7u;
                                uint32_t rd = (w0 >> 16) & 0xffu;
                                uint32_t ra = (w0 >> 24) & 0xffu;
                                uint32_t rb = (w1 >> 0) & 0xffu;
                                uint32_t pred = (w0 >> 12) & 0xfu;
                                std::printf("SASS[%4u] op=0x%03x pred=%u rd=R%u ra=R%u rb=R%u sz=%u w=[%08x %08x %08x %08x]\n",
                                            ii, op, pred, rd, ra, rb, sz, w0, w1, w2, w3);
                                if (++n381 > 120) break;
                            }
                        }
                    }
                }
            }
            if (mf.computes.size() == 45) {
                auto dump_buf = [&](const char* fn, uint64_t hva, size_t nbytes) {
                    if (!hva) return;
                    if (FILE* fb = std::fopen(fn, "wb")) {
                        std::vector<uint32_t> tmp(nbytes / 4u);
                        for (size_t wi = 0; wi < tmp.size(); ++wi) tmp[wi] = rec.TestReadSsboPoolU32(hva + wi * 4ull);
                        std::fwrite(tmp.data(), 4, tmp.size(), fb);
                        std::fclose(fb);
                    }
                };
                dump_buf("/tmp/mariachii_replay_diag/cs44_w1.bin", mf.computes[44].bound_ssbo_va[2], 12288);
                dump_buf("/tmp/mariachii_replay_diag/cs44_w2.bin", mf.computes[44].bound_ssbo_va[3], 4096);
                dump_buf("/tmp/mariachii_replay_diag/cs44_b1.bin", mf.computes[44].bound_ssbo_va[5], 4096);
                dump_buf("/tmp/mariachii_replay_diag/cs44_b2.bin", mf.computes[44].bound_ssbo_va[8], 4096);
                dump_buf("/tmp/mariachii_replay_diag/cs44_out4.bin", mf.computes[44].bound_ssbo_va[4], 1310720);
                dump_buf("/tmp/mariachii_replay_diag/cs44_out6.bin", mf.computes[44].bound_ssbo_va[6], 655360);
                dump_buf("/tmp/mariachii_replay_diag/cs44_out7.bin", mf.computes[44].bound_ssbo_va[7], 655360);
                std::printf("DUMPED CS44 weights & outputs!\n");
            }
            if (mf.computes.size() > 56) {
                stats_f16("CS44_w2", mf.computes[44].bound_ssbo_va[2], mf.computes[44].bound_ssbo_sz[2]);
                stats_f16("CS44_out4", mf.computes[44].bound_ssbo_va[4], mf.computes[44].bound_ssbo_sz[4]);
                stats_f16("CS45_w2", mf.computes[45].bound_ssbo_va[2], mf.computes[45].bound_ssbo_sz[2]);
                stats_f16("CS47_w2", mf.computes[47].bound_ssbo_va[2], mf.computes[47].bound_ssbo_sz[2]);
                stats_f16("CS55_out(CS56_in)", mf.computes[56].bound_ssbo_va[1], mf.computes[56].bound_ssbo_sz[1]);
                if (FILE* fb = std::fopen("/tmp/mariachii_replay_diag/cs55_out.bin", "wb")) {
                    const uint64_t hva = mf.computes[56].bound_ssbo_va[1];
                    std::vector<uint32_t> tmp(3276800u / 4u);
                    for (size_t wi = 0; wi < tmp.size(); ++wi) tmp[wi] = rec.TestReadSsboPoolU32(hva + wi * 4ull);
                    std::fwrite(tmp.data(), 4, tmp.size(), fb);
                    std::fclose(fb);
                }
            }
            const uint8_t* rb0 = rec.ReadbackBytes();
            for (const auto& e : rec.AllPassImages()) {
                if (e.compute && e.pass == 57 && rb0) {
                    const uint16_t* p16 = reinterpret_cast<const uint16_t*>(rb0 + e.offset);
                    std::printf("CS57_EXP rt=%u va=0x%llx %ux%u fmt=%d val0=%.6g (0x%04x)\n",
                                e.rt, (unsigned long long)e.va, e.width, e.height, (int)e.format,
                                f16_to_f_d(p16[0]), p16[0]);
                }
            }
        }
        if (dump_pass_dir != nullptr && i == 0) {
            auto u11_to_f = [](uint32_t v) -> float {
                const uint32_t e = (v >> 6) & 0x1Fu, m = v & 0x3Fu;
                if (e == 0u) return static_cast<float>(m) * (1.0f / (1 << 20));
                if (e == 31u) return 1.0f;
                const uint32_t bits = ((e + 112u) << 23) | (m << 17);
                float f = 0.0f; std::memcpy(&f, &bits, 4); return f;
            };
            auto u10_to_f = [](uint32_t v) -> float {
                const uint32_t e = (v >> 5) & 0x1Fu, m = v & 0x1Fu;
                if (e == 0u) return static_cast<float>(m) * (1.0f / (1 << 19));
                if (e == 31u) return 1.0f;
                const uint32_t bits = ((e + 112u) << 23) | (m << 18);
                float f = 0.0f; std::memcpy(&f, &bits, 4); return f;
            };
            auto clamp8 = [](float f) -> uint8_t {
                if (!(f > 0.0f)) return 0u;
                if (f >= 1.0f) return 255u;
                return static_cast<uint8_t>(f * 255.0f + 0.5f);
            };
            auto f16_to_f = [](uint16_t h) -> float {
                const uint32_t s = (h & 0x8000u) << 16;
                const uint32_t e = (h >> 10) & 0x1Fu;
                const uint32_t m = h & 0x3FFu;
                uint32_t bits = 0u;
                if (e == 0u) {
                    const float v = static_cast<float>(m) * (1.0f / (1 << 24));
                    return s ? -v : v;
                } else if (e == 31u) {
                    bits = s | 0x7F800000u | (m << 13);
                } else {
                    bits = s | ((e + 112u) << 23) | (m << 13);
                }
                float f = 0.0f; std::memcpy(&f, &bits, 4); return f;
            };
            const uint8_t* rb = rec.ReadbackBytes();
            for (const auto& e : rec.AllPassImages()) {
                if (e.width == 0 || e.height == 0) continue;
                const bool is_depth = (e.aspect == VK_IMAGE_ASPECT_DEPTH_BIT);
                if (!is_depth && e.aspect != VK_IMAGE_ASPECT_COLOR_BIT) continue;
                const bool is_d16 = is_depth && e.format == VK_FORMAT_D16_UNORM;
                const bool is_r8 = e.format == VK_FORMAT_R8_UNORM;
                const bool is_rg8 = e.format == VK_FORMAT_R8G8_UNORM;
                const bool is_f16x4 = (e.format == VK_FORMAT_R16G16B16A16_SFLOAT);
                const bool is_u16x4 = (e.format == VK_FORMAT_R16G16B16A16_UNORM);
                const bool is_f16x2 = (e.format == VK_FORMAT_R16G16_SFLOAT);
                const bool is_f16x1 = (e.format == VK_FORMAT_R16_SFLOAT);
                if (!is_depth && !is_r8 && !is_rg8 && !is_f16x4 && !is_u16x4 && !is_f16x2 && !is_f16x1 &&
                    e.format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 &&
                    e.format != VK_FORMAT_R8G8B8A8_UNORM && e.format != VK_FORMAT_R8G8B8A8_SRGB &&
                    e.format != VK_FORMAT_B8G8R8A8_UNORM && e.format != VK_FORMAT_B8G8R8A8_SRGB) continue;
                const size_t n = static_cast<size_t>(e.width) * e.height;
                const size_t bpp = (is_f16x4 || is_u16x4) ? 8u : (is_f16x1 || is_d16 || is_rg8) ? 2u :
                                   is_r8 ? 1u : 4u;
                if (e.bytes < n * bpp) continue;
                std::vector<uint32_t> rgba(n);
                if (is_depth) {
                    const auto* srcf = reinterpret_cast<const float*>(rb + e.offset);
                    const auto* src16 = reinterpret_cast<const uint16_t*>(rb + e.offset);
                    for (size_t k = 0; k < n; ++k) {
                        const float z = is_d16 ? float(src16[k]) / 65535.0f : srcf[k];
                        float d = std::pow(std::clamp(z, 0.0f, 1.0f), 0.25f);
                        uint8_t v = clamp8(d);
                        rgba[k] = uint32_t(v) | (uint32_t(v) << 8) | (uint32_t(v) << 16) | 0xFF000000u;
                    }
                } else if (is_r8 || is_rg8) {
                    const uint8_t* src = rb + e.offset;
                    for (size_t k = 0; k < n; ++k) {
                        const uint32_t r = src[k * bpp];
                        const uint32_t g = is_rg8 ? src[k * bpp + 1] : r;
                        rgba[k] = r | (g << 8) | ((is_rg8 ? 0u : r) << 16) | 0xFF000000u;
                    }
                } else if (is_f16x4) {
                    const auto* src16 = reinterpret_cast<const uint16_t*>(rb + e.offset);
                    for (size_t k = 0; k < n; ++k) {
                        const uint8_t r = clamp8(f16_to_f(src16[k * 4u + 0u]));
                        const uint8_t g = clamp8(f16_to_f(src16[k * 4u + 1u]));
                        const uint8_t b = clamp8(f16_to_f(src16[k * 4u + 2u]));
                        rgba[k] = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) |
                                  (static_cast<uint32_t>(b) << 16) | 0xFF000000u;
                    }
                } else if (is_u16x4) {
                    const auto* src16 = reinterpret_cast<const uint16_t*>(rb + e.offset);
                    size_t nz = 0;
                    for (size_t k = 0; k < n; ++k) {
                        if (src16[k * 4u + 0u] || src16[k * 4u + 1u]) ++nz;
                        const uint8_t r = static_cast<uint8_t>(src16[k * 4u + 0u] >> 8);
                        const uint8_t g = static_cast<uint8_t>(src16[k * 4u + 1u] >> 8);
                        const uint8_t b = (src16[k * 4u + 0u] || src16[k * 4u + 1u]) ? 200u : 0u;
                        rgba[k] = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) |
                                  (static_cast<uint32_t>(b) << 16) | 0xFF000000u;
                    }
                    if (std::getenv("DUMP_CS_DLSS")) {
                        std::printf("U16X4 %s_%03u_rt%u va=0x%llx nz=%zu/%zu\n",
                                    e.compute ? "cs" : "p", e.pass, e.rt, (unsigned long long)e.va, nz, n);
                    }
                } else if (is_f16x1) {
                    const auto* src16 = reinterpret_cast<const uint16_t*>(rb + e.offset);
                    for (size_t k = 0; k < n; ++k) {
                        const uint8_t v = clamp8(f16_to_f(src16[k]));
                        rgba[k] = uint32_t(v) | (uint32_t(v) << 8) | (uint32_t(v) << 16) | 0xFF000000u;
                    }
                } else if (is_f16x2) {
                    const auto* src16 = reinterpret_cast<const uint16_t*>(rb + e.offset);
                    if (e.compute && e.pass == 42 && e.rt == 4 && std::getenv("DUMP_CS_DLSS")) {
                        struct Pt { const char* name; uint32_t x, y; };
                        const Pt pts[] = {
                            {"sky", 300, 100}, {"sky_r", 960, 100}, {"vine_arch", 1450, 200},
                            {"vine_ghost", 1650, 200}, {"sky_far_r", 1850, 200}, {"hill", 960, 300},
                            {"subject_head", 900, 560}, {"subject_body", 870, 650}, {"ghost_subject_l1", 800, 620},
                            {"grass_right", 1200, 620}, {"ground", 960, 900}
                        };
                        for (const auto& pt : pts) {
                            if (pt.x >= e.width || pt.y >= e.height) continue;
                            size_t idx = (size_t(pt.y) * e.width + pt.x) * 2u;
                            std::printf("MV42 %-16s (%4u,%4u): mv=(%+.4f, %+.4f)\n",
                                        pt.name, pt.x, pt.y, f16_to_f(src16[idx]), f16_to_f(src16[idx + 1]));
                        }
                    }
                    for (size_t k = 0; k < n; ++k) {
                        const uint8_t r = clamp8(0.5f + f16_to_f(src16[k * 2u + 0u]) * 0.025f);
                        const uint8_t g = clamp8(0.5f + f16_to_f(src16[k * 2u + 1u]) * 0.25f);
                        rgba[k] = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) |
                                  (128u << 16) | 0xFF000000u;
                    }
                } else {
                    const auto* src32 = reinterpret_cast<const uint32_t*>(rb + e.offset);
                    if (e.format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
                        for (size_t k = 0; k < n; ++k) {
                            const uint32_t w = src32[k];
                            const uint8_t r = clamp8(u11_to_f(w & 0x7FFu));
                            const uint8_t g = clamp8(u11_to_f((w >> 11) & 0x7FFu));
                            const uint8_t b = clamp8(u10_to_f((w >> 22) & 0x3FFu));
                            rgba[k] = static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) |
                                      (static_cast<uint32_t>(b) << 16) | 0xFF000000u;
                        }
                    } else {
                        std::memcpy(rgba.data(), src32, n * 4u);
                    }
                }
                char pbuf[512];
                char checkpoint[32]{};
                if (e.after_draws) std::snprintf(checkpoint, sizeof(checkpoint), "_after%05u", e.after_draws);
                std::snprintf(pbuf, sizeof(pbuf), "%s/%s_%03u_%s%u_%llx%s.png", dump_pass_dir,
                              e.compute ? "cs" : "p", e.pass, is_depth ? "z" : "rt", e.rt,
                              (unsigned long long)e.va, checkpoint);
                const VkFormat wf = (is_depth || is_r8 || is_rg8 || is_f16x4 || is_u16x4 || is_f16x2 || is_f16x1 ||
                                     e.format == VK_FORMAT_B10G11R11_UFLOAT_PACK32)
                                        ? VK_FORMAT_R8G8B8A8_UNORM : e.format;
                WritePng(pbuf, rgba.data(), e.width, e.height, wf);
            }
        }
        if (depth_window.count) {
            uint32_t seen = 0;
            const auto plane = depth_window.color ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
            for (const auto& e : rec.AllPassImages())
                if (e.pass == depth_window.pass && e.after_draws && e.aspect == plane &&
                    e.after_draws == depth_window.first + seen * depth_window.step) ++seen;
            if (seen != depth_window.count) {
                std::fprintf(stderr, "replay: incomplete %s checkpoints %u/%u\n",
                             depth_window.color ? "color" : "depth", seen, depth_window.count);
                return 1;
            }
        }
        const auto* pixels = rec.ReadbackRgbaPtr();
        constexpr size_t count = gpu::ParallelRecorder::kRtWidth * gpu::ParallelRecorder::kRtHeight;
        if (!pixels) { stable = false; break; }
        if (expect_nonblack && std::none_of(pixels, pixels + count, [](auto p) { return p & 0xffffffu; }))
            stable = false;
        if (compare) {
            const bool matches = replay::ComparePixels(mf.reference, mf.reference_format, pixels,
                                                        rec.ReadbackFormat(), "live", diff_out ? &diff : nullptr);
            const bool pass_match = replay::CompareProbes(mf.probes, probes, "live", compare_passes);
            if (expect_reference) stable &= matches && pass_match;
            if (diff_out && !WritePng(diff_out, diff.data(), 1920, 1080, VK_FORMAT_R8G8B8A8_UNORM)) stable = false;
        }
        if (expect_stable) {
            if (i == 0) {
                reference.assign(pixels, pixels + count);
                initial_probes = probes;
            } else {
                stable &= replay::ComparePixels(reference, rec.ReadbackFormat(), pixels, rec.ReadbackFormat(),
                                                "restored", nullptr);
                if (direct) stable &= replay::CompareProbes(initial_probes, probes, "restored", compare_passes);
            }
        }
        std::printf("replay: %s %d restore=%.2f resolve=%.2f checks=%.2f record=%.2f submit+wait=%.2f "
                    "gpu=%.2f render+readback=%.2f iteration=%.2f ms\n",
                    !i ? "cold" : restored ? "restored" : "warm", i + 1, (start - begin) / 1e6,
                    (resolved - start) / 1e6, (recording - resolved) / 1e6,
                    ft.cpu_record_ms, ft.cpu_submit_wait_ms, ft.gpu_busy_ms, (finish - recording) / 1e6,
                    (finish - begin) / 1e6);
    }
    const uint64_t tr1 = platform::NowNs();

    bool success = false;
    if (ft.ok && rec.ReadbackRgbaPtr()) {
        const auto* pixels = rec.ReadbackRgbaPtr();
        const size_t count = gpu::ParallelRecorder::kRtWidth * gpu::ParallelRecorder::kRtHeight;
        size_t i = 0;
        while (i < count && (pixels[i] & 0x00ffffffu) == 0u) ++i;
        if (i == count) {
            std::fprintf(stderr, "replay: black RGB output, check missing capture inputs\n");
        }
        if (WritePng(out_png, rec.ReadbackRgbaPtr(), gpu::ParallelRecorder::kRtWidth,
                     gpu::ParallelRecorder::kRtHeight, rec.ReadbackFormat())) {
            success = stable && (!expect_nonblack || i < count);
            std::printf("replay: rendered -> %s (%ux%u) | total=%.1f ms (runs=%d, gpu=%.2f ms, passes=%u, draws=%u)\n",
                        out_png, gpu::ParallelRecorder::kRtWidth, gpu::ParallelRecorder::kRtHeight,
                        static_cast<double>(tr1 - t0) / 1e6,
                        repeat,
                        ft.gpu_busy_ms, ft.passes_recorded, ft.draws_recorded);
        } else {
            std::fprintf(stderr, "replay: could not write %s\n", out_png);
        }
    } else {
        std::fprintf(stderr, "replay: RenderFrameParallel failed\n");
    }

    rec.Shutdown();
    vk.Shutdown();
    munmap(fm_raw, kArenaSize);
    return success ? 0 : 1;
}
