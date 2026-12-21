// Exercise inline constant ownership and render-target selection without a renderer.
#include "gpu/stage1_front.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>

namespace {
using namespace mariachii::gpu;
constexpr uint32_t base = 0x120000;
constexpr uint64_t ring_base = 0x40000000;
std::array<uint8_t, 128 * 1024> guest{};
std::array<uint8_t, 128 * 1024> ring{};
size_t cursor = 0;

void check(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "stage1 inline check failed at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(expr) check((expr), __LINE__)

constexpr uint32_t packet(uint32_t method, uint32_t count, uint32_t mode = 1) {
    return (mode << 29) | (count << 16) | method;
}

uint32_t snapshot(const DrawResources& draw, uint32_t stage, uint32_t slot, uint32_t offset) {
    CHECK(draw.CbufValidMask(stage) & (1u << slot));
    CHECK(offset + 4 <= draw.CbufSize(stage, slot));
    const uint64_t start = draw.CbufGpuVa(stage, slot) - ring_base;
    CHECK(start < ring.size() && start + offset + 4 <= ring.size());
    uint32_t word;
    std::memcpy(&word, ring.data() + start + offset, 4);
    return word;
}
} // namespace

// The isolated test links Stage 1 against a CPU bump buffer.
namespace mariachii::gpu {
bool DeviceBumpBuffer::EnsureSparseRangeCommitted(size_t, size_t) { return true; }
void DeviceBumpBuffer::LogOverflow(size_t, size_t, size_t, bool) const {}
void DeviceBumpBuffer::Shutdown() {}
} // namespace mariachii::gpu

int main() {
    DeviceBumpBuffer ubo;
    ubo.InitHostMock(ring.data(), ring_base, ring.size());
    (void)cursor;
    auto fe = std::make_unique<Stage1FrontEnd>();
    fe->Init(&ubo, 256);
    fe->SetGpuVaMapper([](uint64_t address, void*) -> uint8_t* {
        return address >= base && address - base < guest.size() ? guest.data() + address - base : nullptr;
    }, nullptr);
    uint32_t le[6]{};
    Mme64Interpreter::EncodeInsn(le, true, 0, 1, 28, 24, 0x8e4, 5, 1);
    Mme64Interpreter::EncodeInsn(le + 3, false, 0, 24, 24, 24, 0, 0, 0);
    const uint32_t macro[] = {le[2], le[1], le[0], le[5], le[4], le[3]};
    std::array<uint32_t, 256> positions;
    positions.fill(UINT32_MAX);
    positions[0] = 0;
    fe->RestoreGraphicsMacros(macro, 6, positions.data(), positions.size());
    auto send = [&](std::initializer_list<uint32_t> words) {
        fe->ProcessPushbuffer(words.begin(), words.size());
    };
    auto draw = [&]() {
        send({packet(0x35e, 1), 3, packet(0x586, 1), 4, packet(0x585, 1), 0});
    };
    fe->BeginFrame();
    for (uint32_t path = 0; path < 8; ++path) {
        const uint32_t address = base + 256 * path;
        const uint32_t before = 0x4567, after = 0x1234;
        std::memcpy(guest.data() + address - base + 20, &before, 4);
        send({packet(0x8e0, 4), 256, 0, address, 20, packet(0x904, 1), 1, packet(0x924, 1), 0x21});
        const size_t index = fe->Draws().size();
        draw();
        draw();
        const auto& list = fe->DrawResourcesList();
        CHECK(list.size() == index + 2);
        CHECK(!(list[index].CbufValidMask(0) & 1u));
        CHECK(list[index].cbufs != nullptr && list[index].cbufs == list[index + 1].cbufs);
        CHECK(list[index].state != nullptr && list[index].state == list[index + 1].state);
        switch (path) {
        case 0: send({packet(0x8e3, 2), 20, after}); break;
        case 1: send({packet(0x8e4, 2), after, 42}); break;
        case 2: send({packet(0x8e4, 2, 3), after, 42}); break;
        case 3: send({packet(0x8e4, after, 4)}); break;
        case 4: send({packet(0x8e3, 3, 5), 20, after, 42}); break;
        case 5: send({packet(0xe00, 1, 5), after}); break;
        case 6: send({packet(0xe00, after, 4), packet(0x8e3, 1), 24}); break;
        case 7: send({packet(0xe00, 1, 5), after, packet(0x8e3, 1), 24}); break;
        }
        draw();
        CHECK(list.size() == index + 3);
        for (size_t i = index; i < index + 3; ++i) {
            const uint32_t expected = i < index + 2 ? before : after;
            CHECK(snapshot(list[i], 0, 0, 20) == expected);
            CHECK(snapshot(list[i], 1, 2, 20) == expected);
        }
    }
    // A different binding can span a writer already seen earlier this frame.
    const uint32_t writer = base + 0x4000;
    send({packet(0x8e0, 4), 256, 0, writer, 20, packet(0x8e4, 1), 101});
    send({packet(0x8e0, 4), 512, 0, writer - 256, 20, packet(0x904, 1), 1, packet(0x924, 1), 0x21});
    const size_t first = fe->Draws().size();
    draw();
    const auto& list = fe->DrawResourcesList();
    CHECK(list.size() == first + 1 && !(list[first].CbufValidMask(0) & 1u));
    for (uint32_t value : {102u, 103u}) {
        send({packet(0x8e0, 4), 256, 0, writer, 20, packet(0x8e4, 1), value});
        draw();
    }
    CHECK(list.size() == first + 3);
    for (uint32_t i = 0; i < 3; ++i) {
        CHECK(snapshot(list[first + i], 0, 0, 276) == 101 + i);
        CHECK(snapshot(list[first + i], 1, 2, 276) == 101 + i);
    }
    // An immediate reader can also straddle the writer's first page.
    const uint32_t other = base + 0x10000;
    send({packet(0x8e0, 4), 512, 0, other - 256, 276, packet(0x8e4, 1), 501,
          packet(0x904, 1), 1, packet(0x924, 1), 0x21});
    const size_t other_first = fe->Draws().size();
    draw();
    send({packet(0x8e0, 4), 256, 0, other, 20, packet(0x8e4, 1), 502});
    draw();
    CHECK(list.size() == other_first + 2);
    CHECK(snapshot(list[other_first], 0, 0, 276) == 501);
    CHECK(snapshot(list[other_first + 1], 0, 0, 276) == 502);
    CHECK(snapshot(list[other_first], 1, 2, 276) == 501);
    CHECK(snapshot(list[other_first + 1], 1, 2, 276) == 502);
    fe->EndFrame();

    // Check the pass selected by the register write, before the first draw
    // refreshes its state from the full render-target register file.
    fe->BeginFrame();
    constexpr uint32_t color0 = 0x510000, color3 = 0x520000, depth = 0x530000;
    send({packet(0x200, 5), 0, color0, 640, 360, 0xd5,
          packet(0x230, 9), 0, color3, 128, 64, 0xd0, 0, 4, 1024, 2,
          packet(0x270, 5), 0, 0x540000, 32, 16, 0,
          packet(0x48a, 3), 320, 180, 1, packet(0x3f8, 2), 0, depth});
    auto check_pass = [&](uint32_t count, uint64_t a, uint64_t b, uint64_t c, uint32_t srgb) {
        CHECK(!fe->Passes().empty());
        const auto& pass = fe->Passes().back();
        CHECK(pass.rt_count == count && pass.rt_va == a && pass.rt_srgb_mask == srgb);
        CHECK(pass.rt_vas[0] == a && pass.rt_vas[1] == b && pass.rt_vas[2] == c);
        CHECK(pass.zeta_va == depth);
    };
    check_pass(1, color0, 0, 0, 0);
    draw();
    send({packet(0x487, 0x31, 4)}); // Single target mapped to slot 3.
    check_pass(1, color3, 0, 0, 1);
    CHECK(fe->Passes().back().width == 128 && fe->Passes().back().height == 64);
    CHECK(fe->Passes().back().rt_depth == 4 && fe->Passes().back().rt_base_layer == 2);
    CHECK(fe->Passes().back().rt_layer_stride == 4096);
    draw();
    send({packet(0x234, 0, 4)}); // An address with a disabled format is inactive.
    check_pass(1, 0, 0, 0, 0);
    draw();
    send({packet(0x234, 1, 3), 0xd0, packet(0x487, 1), 3 | (7 << 7) | (3 << 10)});
    check_pass(3, color0, 0, color3, 4);
    CHECK(fe->Passes().back().width == 640 && fe->Passes().back().height == 360);
    draw();
    send({packet(0x487, 0x10, 4)}); // Nonzero control with zero color outputs.
    check_pass(1, 0, 0, 0, 0);
    draw();
    CHECK(fe->Passes().back().width == 320 && fe->Passes().back().height == 180);
    fe->EndFrame();
    // The active draw remains mutable. Previous packets stay in the same
    // storage across arena exchange, including the last full batch.
    fe->BeginFrame();
    struct PrefixProbe {
        Stage1FrontEnd::DrawPrefix seen{};
        uint32_t calls = 0;
    } probe;
    fe->SetDrawPrefixCallback([](Stage1FrontEnd::DrawPrefix prefix, void* user) {
        auto& p = *static_cast<PrefixProbe*>(user);
        CHECK(prefix.count == (++p.calls * Stage1FrontEnd::kBatchDraws));
        CHECK(prefix.draws[prefix.count - 1u].vertex_count == 3u);
        CHECK(prefix.passes && prefix.draws[prefix.count - 1].pass_index < prefix.pass_count);
        if (p.seen.count) {
            CHECK(prefix.passes == p.seen.passes);
            CHECK(prefix.draws == p.seen.draws);
            CHECK(prefix.resources == p.seen.resources);
        }
        p.seen = prefix;
    }, &probe);
    for (uint32_t i = 0; i < 2 * Stage1FrontEnd::kBatchDraws; ++i) draw();
    CHECK(probe.calls == 1);
    draw();
    CHECK(probe.calls == 2);
    fe->EndFrame();
    Stage1FrontEnd::FrameArena sealed;
    fe->ExchangeFrame(sealed);
    fe->BeginFrame();
    draw();
    CHECK(probe.seen.draws == sealed.draws.data());
    CHECK(probe.seen.passes == sealed.passes.data());
    CHECK(probe.seen.resources == sealed.resources.data());
    CHECK(fe->Draws().data() != sealed.draws.data());
    CHECK(sealed.draws.size() == probe.seen.count + 1u);
    fe->SetDrawPrefixCallback(nullptr, nullptr);
    fe->EndFrame();
    // Read a report range into the macro FIFO, then write its first four
    // words to guest constants. Exercise split spans and an input crossing
    // the occupancy filter's 256-byte boundary.
    std::array<uint32_t, 15> fifo{};
    for (unsigned i = 0; i < 5; ++i) {
        uint32_t bits[3];
        Mme64Interpreter::EncodeInsn(bits, i == 3, 0, 1, 28, 24, i ? 0x8e4 : 0x158, 5, 1);
        for (int k = 0; k < 3; ++k) fifo[3 * i + k] = bits[2 - k];
    }
    fe->RestoreGraphicsMacros(fifo.data(), fifo.size(), positions.data(), positions.size());
    struct Reports {
        uint32_t count = 0;
        ReleasePoint point = ReleasePoint::Completion;
        bool long_report = false;
    } reports;
    fe->SetSemaphoreCallback([](uint64_t, uint32_t, bool large, ReleasePoint point, void* user) {
        auto& r = *static_cast<Reports*>(user);
        r = {r.count + 1u, point, large};
    }, &reports);
    constexpr uint32_t src = base + 0x80fc, output = base + 0x10000;
    auto expect = [&](uint32_t size, uint32_t b, uint32_t c) {
        send({packet(0x154, 2), 0, src, packet(0x8e0, 4), 256, 0, output, 0,
              packet(0xe00, 1, 5), size, packet(0x8e3, 1), 0});
        uint32_t actual[4]{};
        std::memcpy(actual, guest.data() + output - base, 16);
        CHECK(actual[0] == 81 && actual[1] == b && actual[2] == c && actual[3] == 84);
    };
    constexpr uint32_t raw[] = {81, 82, 83, 84};
    std::memcpy(guest.data() + src - base, raw, sizeof(raw));
    fe->BeginFrame();
    {
        const uint32_t va = base + 0x8200;
        send({packet(4, 4), 0, va, 1, 0x01100002u});
        CHECK(reports.count == 1 && reports.point == ReleasePoint::InputsConsumed && !reports.long_report);
        send({packet(4, 4), 0, va, 2, 0x00100002u});
        CHECK(reports.count == 2 && reports.point == ReleasePoint::InputsConsumed && reports.long_report);
        send({packet(4, 4), 0, va, 3, 0x01000002u});
        CHECK(reports.count == 3 && reports.point == ReleasePoint::Completion && !reports.long_report);
        send({packet(0x6c0, 4), 0, va, 4, 0x1000f014u});
        CHECK(reports.count == 4 && reports.point == ReleasePoint::Completion);
        SemaphoreOrder order;
        CHECK(!order.Defer(ReleasePoint::InputsConsumed, va, false));
        CHECK(order.Defer(ReleasePoint::Completion, va, true));
        CHECK(order.Defer(ReleasePoint::InputsConsumed, va + 0x100c, false));
        CHECK(!order.Defer(ReleasePoint::InputsConsumed, va + 16, false));
        CHECK(order.Defer(ReleasePoint::InputsConsumed, va - 4, true));
        CHECK(order.Defer(ReleasePoint::InputsConsumed, va - 4, false));
        CHECK(order.Defer(ReleasePoint::Completion, 0x1ffcu, true));
        CHECK(order.Defer(ReleasePoint::InputsConsumed, 0x3008u, false));
    }
    expect(4, 82, 83);
    send({packet(0x6c0, 4), 0, src + 4, 123, 1u << 28});
    expect(4, 123, 83);
    fe->SetGpuVaSpanMapper([](uint64_t address, uint64_t* length, void*) -> uint8_t* {
        *length = 3;
        return address >= base && address - base + 3 < guest.size() ? guest.data() + address - base : nullptr;
    }, nullptr);
    send({packet(0x6c0, 4), 0, src + 4, 37, 2u | (21u << 23)});
    expect(4, 0, 0);
    expect(65, 0, 0);
    fe->EndFrame();
    fe->BeginFrame();
    expect(4, 123, 83);
    expect(65, 82, 83);
    fe->EndFrame();

    // DeferredPage 1-KiB bitmask isolation: an inline write to another 1-KiB chunk in the
    // same 64-KiB page must not force an earlier deferred draw to snapshot, whereas an
    // overlapping write to the same 1-KiB chunk must snapshot the pre-write value.
    fe->BeginFrame();
    const uint32_t def_va = base + 0x14000;
    const uint32_t sibling_va = base + 0x16000; // same 64 KiB page, distinct 1 KiB chunk
    const uint32_t v_init = 0xCAFE0001u, v_sib = 0xBEEF0002u, v_over = 0xDEAD0003u;
    std::memcpy(guest.data() + def_va - base + 16, &v_init, 4);
    std::memcpy(guest.data() + sibling_va - base + 16, &v_init, 4);
    send({packet(0x8e0, 4), 256, 0, def_va, 16, packet(0x904, 1), 1, packet(0x924, 1), 0x21});
    draw();
    CHECK(fe->DrawResourcesList().size() == 1 && !(fe->DrawResourcesList()[0].CbufValidMask(0) & 1u));
    // Write to sibling 1 KiB chunk in same 64 KiB page: draw 0 must remain deferred.
    send({packet(0x8e0, 4), 256, 0, sibling_va, 16, packet(0x8e4, 1), v_sib});
    CHECK(!(fe->DrawResourcesList()[0].CbufValidMask(0) & 1u));
    // Now overwrite def_va itself: draw 0 must snapshot v_init, and draw 1 gets v_over.
    send({packet(0x8e0, 4), 256, 0, def_va, 16, packet(0x8e4, 1), v_over});
    draw();
    CHECK(fe->DrawResourcesList().size() == 2);
    CHECK(snapshot(fe->DrawResourcesList()[0], 0, 0, 16) == v_init);
    CHECK(snapshot(fe->DrawResourcesList()[1], 0, 0, 16) == v_over);
    fe->EndFrame();

    // Multi-channel 3D state isolation: a secondary 3D channel initializing its own
    // constant buffers, render target, TIC pool, and subchannel classes must not clobber
    // the primary rendering channel, and I2M writes must mark cbufs inline across re-binds.
    fe->BeginFrame();
    const uint32_t ch1_cb = base + 0x18000;
    const uint32_t ch2_cb = base + 0x18400;
    const uint32_t ch1_val = 0x11223344u, ch2_val = 0xFFFFFFFFu;
    std::memcpy(guest.data() + ch1_cb - base + 0x20, &ch1_val, 4);
    std::memcpy(guest.data() + ch2_cb - base + 0x20, &ch2_val, 4);
    fe->SelectChannel(25);
    send({packet(0x000, 1), 0xC797u,
          packet(0x200, 5), 0, 0x610000u, 640, 360, 0xd5,
          packet(0x55d, 2), 0, 0x710000u,
          packet(0x8e0, 4), 256, 0, ch1_cb, 0,
          packet(0x924, 1), 0x21});
    // Secondary 3D channel binds its own FS cb[2], RT0, TIC pool, and DMA on subch 0.
    fe->SelectChannel(40);
    send({packet(0x000, 1), 0xC7B5u,
          packet(0x200, 5), 0, 0x620000u, 320, 180, 0xd5,
          packet(0x55d, 2), 0, 0x720000u,
          packet(0x8e0, 4), 256, 0, ch2_cb, 0,
          packet(0x924, 1), 0x21});
    // Switch back to primary channel 25 and draw: must retain ch1_cb, RT 0x610000, TIC 0x710000.
    fe->SelectChannel(25);
    draw();
    CHECK(fe->DrawResourcesList().size() == 1);
    CHECK(fe->DrawResourcesList()[0].GuestCbufVa(1, 2) == ch1_cb);
    CHECK(fe->DrawResourcesList()[0].tic_pool_va == 0x710000ull);
    CHECK(!fe->Passes().empty() && fe->Passes().back().rt_va == 0x610000ull);
    // I2M upload to ch1_cb before re-binding FS cb[2] must keep ch1_cb inline (snapshotted on draw).
    const uint32_t i2m_val = 0x55667788u;
    send({packet(0x060, 5), 4, 1, 0, ch1_cb + 0x20, 4,
          packet(0x06c, 1), 1,
          packet(0x06d, 1, 3), i2m_val,
          packet(0x8e0, 4), 256, 0, ch1_cb, 0,
          packet(0x924, 1), 0x21});
    draw();
    CHECK(fe->DrawResourcesList().size() == 2);
    CHECK(snapshot(fe->DrawResourcesList()[1], 1, 2, 0x20) == i2m_val);
    fe->EndFrame();

    // Pitch-linear Maxwell3D RT decoding (tile_mode bit 12), MaxwellDMA CopyBlockLinearToPitch
    // GPU copy emission + layered SW fallback, and Fermi2D src/dst layer + pitch-linear capture.
    fe->BeginFrame();
    fe->SelectChannel(0);
    send({packet(0x000, 1), 0xC797u});
    // RT0: pitch-linear RGBA16F (0xCA, 8 Bpp), regs_[0x202] = 128 byte pitch, height = 184 -> width = 16 px.
    constexpr uint32_t lin_rt = base + 0x1A000;
    send({packet(0x200, 6), 0, lin_rt, 128, 184, 0xCAu, (1u << 12),
          packet(0x487, 1), 1u});
    draw();
    CHECK(!fe->Passes().empty());
    {
        const auto& lp = fe->Passes().back();
        CHECK(lp.rt_va == lin_rt);
        CHECK(lp.width == 16u && lp.height == 184u);
        CHECK(lp.rt_linear_mask == 1u && lp.rt_linear_pitch == 128u);
    }
    // MaxwellDMA CopyBlockLinearToPitch on subchannel 4 (0xC7B5) with depth=3, layer=2, pitch_out=128.
    constexpr uint32_t dma_src = base + 0x1000;
    constexpr uint32_t dma_dst = base + 0x6000;
    // Populate 2-slice CPU block-linear source (16x8, 4 Bpp -> 512 B/slice) with distinct slice bytes.
    std::memset(guest.data() + (dma_src - base), 0x11, 512);
    std::memset(guest.data() + (dma_src - base) + 512, 0x77, 512);
    std::memset(guest.data() + (dma_dst - base), 0x00, 512);
    auto packet_sc = [](uint32_t method, uint32_t count, uint32_t subch, uint32_t mode = 1) {
        return (mode << 29) | (count << 16) | ((subch & 7u) << 13) | method;
    };
    send({packet_sc(0x000, 1, 4), 0xC7B5u,
          packet_sc(0x100, 8, 4), 0, dma_src, 0, dma_dst, 0, 128, 64, 8,
          packet_sc(0x1CA, 6, 4), 0, 64, 8, 2, 1, 0, // block=0(bh=1), sw=64B, sh=8, depth=2, layer=1, origin=(0,0)
          packet_sc(0x0C0, 1, 4), 0x302u});          // xfer=2, dst_pitch=1, multi_line=1
    CHECK(!fe->GpuCopies().empty());
    {
        const auto& gp = fe->GpuCopies().back();
        CHECK(gp.kind == GpuCopyKind::DmaImageToBuffer);
        CHECK(gp.dst_linear == 1u && gp.dst_pitch == 128u);
        CHECK(gp.src_layer == 1u && gp.src_va == dma_src && gp.dst_va == dma_dst);
        CHECK(gp.src_w == 64u && gp.src_h == 8u && gp.sx0 == 0 && gp.sx1 == 64 && gp.sy1 == 8 && gp.bpp == 1u);
        // SW fallback for CPU-resident source must have read slice 1 (0x77), leaving row padding [64..127] zero.
        for (uint32_t y = 0; y < 8u; ++y) {
            for (uint32_t x = 0; x < 64u; ++x) CHECK(guest[(dma_dst - base) + y * 128u + x] == 0x77u);
            for (uint32_t x = 64u; x < 128u; ++x) CHECK(guest[(dma_dst - base) + y * 128u + x] == 0x00u);
        }
    }
    // Fermi2D pitch-linear blit from 2D-array slice 2 on subchannel 3 (0x902D).
    const size_t copies_before_f2d = fe->GpuCopies().size();
    send({packet_sc(0x000, 1, 3), 0x902Du,
          packet_sc(0x080, 10, 3), 0xCAu, 1u, 0u, 1u, 0u, 128u, 10u, 4u, 0u, dma_dst,
          packet_sc(0x08C, 10, 3), 0xCAu, 0u, 0u, 3u, 2u, 0u, 10u, 4u, 0u, dma_src,
          packet_sc(0x223, 1, 3), 0u,
          packet_sc(0x22C, 12, 3), 0u, 0u, 10u, 4u, 0u, 1u, 0u, 1u, 0u, 0u, 0u, 0u});
    CHECK(fe->GpuCopies().size() == copies_before_f2d + 1u);
    {
        const auto& gp = fe->GpuCopies().back();
        CHECK(gp.kind == GpuCopyKind::Fermi2DBlit);
        CHECK(gp.dst_linear == 1u && gp.dst_pitch == 128u);
        CHECK(gp.src_layer == 2u && gp.dst_layer == 0u);
        CHECK(gp.src_rt_fmt == 0xCAu && gp.dst_rt_fmt == 0xCAu);
        CHECK(gp.sx0 == 0 && gp.sx1 == 10 && gp.sy0 == 0 && gp.sy1 == 4);
    }
    fe->EndFrame();

    // Switch 1 Maxwell3D (0xB197) MME32 interpreter + falcon[4] + Maxwell shader VA + QMD v01.07
    {
        fe->BeginFrame();
        fe->SelectChannel(55);
        // Bind Maxwell3D (0xB197) on subch 0 and MaxwellCompute (0xB1C0) on subch 1.
        auto m32_addimm = [](uint32_t rop, bool exit, uint32_t dst, uint32_t sa, int32_t imm) {
            return 1u | (rop << 4) | (exit ? (1u << 7) : 0u) | (dst << 8) | (sa << 11) |
                   ((static_cast<uint32_t>(imm) & 0x3FFFFu) << 14);
        };
        auto m32_alu = [](uint32_t rop, bool exit, uint32_t dst, uint32_t sa, uint32_t sb, uint32_t alu) {
            return 0u | (rop << 4) | (exit ? (1u << 7) : 0u) | (dst << 8) | (sa << 11) | (sb << 14) | (alu << 17);
        };
        auto m32_read = [](uint32_t rop, bool exit, uint32_t dst, uint32_t sa, int32_t imm) {
            return 5u | (rop << 4) | (exit ? (1u << 7) : 0u) | (dst << 8) | (sa << 11) |
                   ((static_cast<uint32_t>(imm) & 0x3FFFFu) << 14);
        };
        auto m32_br = [](bool nz, bool annul, uint32_t sa, int32_t rel_words) {
            return 7u | (nz ? (1u << 4) : 0u) | (annul ? (1u << 5) : 0u) | (sa << 11) |
                   ((static_cast<uint32_t>(rel_words) & 0x3FFFFu) << 14);
        };
        // Macro slot 0 at word 0:
        //   0: R2 = Read(0xD00) [shadow_scratch[0] set by falcon[4]]
        //   1: R3 = FetchParam (params[1])
        //   2: R2 = R2 + R3 (Add)
        //   3: SetMethod(0x35E | (0 << 12)), Send(R2)  [MoveAndSetMethod -> then MoveAndSend]
        //   4: Branch if R1 != 0 to +2 (skip word 6 via delay slot 5)
        //   5 (delay): R4 = R1 + 10
        //   6 (skipped): R4 = 0xDEAD
        //   7 (exit): SetMethod(0xD01), Move -> R5
        //   8 (exit delay): MoveAndSend(R4) -> writes regs_[0xD01] = params[0] + 10!
        const uint32_t mme_prog[] = {
            m32_read(1, false, 2, 0, 0xD00),          // 0: R2 = regs_[0xD00] (1)
            m32_addimm(0, false, 3, 0, 0),            // 1: IgnoreAndFetch -> R3 = params[1] (5)
            m32_alu(1, false, 2, 2, 3, 0),            // 2: R2 = R2 + R3 (6)
            m32_addimm(2, false, 0, 0, 0x35E),        // 3: MoveAndSetMethod(0x35E, inc=0)
            m32_alu(4, false, 0, 2, 0, 0),            // 4: MoveAndSend(R2) -> regs_[0x35E] = 6
            m32_br(true, false, 1, 3),                // 5: if (R1 != 0) branch to 5+3=8 (exec delay 6)
            m32_addimm(1, false, 4, 1, 10),           // 6 (delay): R4 = R1 + 10 (17)
            m32_addimm(1, false, 4, 0, 0x777),        // 7 (skipped)
            m32_addimm(2, true, 0, 0, 0xD01),         // 8 (exit): SetMethod(0xD01)
            m32_alu(4, false, 0, 4, 0, 0),            // 9 (exit delay): Send(R4 = 17) -> regs_[0xD01] = 17
        };
        send({packet(0x000, 1), 0xB197u,
              packet(0x8C4, 1), 0u, // falcon[4] -> shadow_scratch[0] = 1
              packet(0x045, 1), 0u, // instruction_ptr = 0 (1x words in Maxwell3D!)
              packet(0x046, 10, 3), // non-increasing upload of 10 MME32 words
              mme_prog[0], mme_prog[1], mme_prog[2], mme_prog[3], mme_prog[4],
              mme_prog[5], mme_prog[6], mme_prog[7], mme_prog[8], mme_prog[9],
              packet(0x047, 1), 0u, // bind slot 0
              packet(0x048, 1), 0u, // start word 0
              packet(0xE00, 2, 5), 7u, 5u, // call slot 0 with params={7, 5}
              // Program region + Maxwell3D pipeline offsets (VS=0x100, FS=0x200)
              packet(0x582, 2), 0u, 0x200000u,
              packet(0x810, 2), 1u, 0x100u, // VertexB enabled, offset=0x100
              packet(0x850, 2), 1u, 0x200u, // Fragment enabled, offset=0x200
              packet(0x586, 1), 4u,         // DrawBegin(Triangles) -> emits 6 vertices from macro!
              packet(0x585, 1), 0u});
        CHECK(fe->Draws().size() == 1u);
        CHECK(fe->Draws()[0].vertex_count == 6u);
        CHECK(fe->Draws()[0].vs_gpu_va == 0x200100ull);
        CHECK(fe->Draws()[0].fs_gpu_va == 0x200200ull);
        CHECK(fe->DrawResourcesList()[0].is_maxwell_sass);
        // Verify regs_[0xD01] == 17 via a Read-back macro at slot 1 (word 10)
        const uint32_t mme_readback[] = {
            m32_read(1, false, 2, 0, 0xD01),    // 10: R2 = regs_[0xD01] (17)
            m32_addimm(2, true, 0, 0, 0x35E),   // 11 (exit): SetMethod(0x35E)
            m32_alu(4, false, 0, 2, 0, 0),      // 12 (exit delay): Send(17) -> regs_[0x35E] = 17
        };
        send({packet(0x045, 1), 10u,
              packet(0x046, 3, 3), mme_readback[0], mme_readback[1], mme_readback[2],
              packet(0x047, 1), 1u,
              packet(0x048, 1), 10u,
              packet(0xE02, 1, 5), 0u,
              packet(0x586, 1), 4u,
              packet(0x585, 1), 0u});
        CHECK(fe->Draws().size() == 2u);
        CHECK(fe->Draws()[1].vertex_count == 17u);

        // MaxwellCompute (0xB1C0) QMD v01.07 launch on subchannel 1
        constexpr uint32_t qmd_va = base + 0x1C000u;
        uint32_t qmd[64]{};
        qmd[8] = 0x400u;                   // program_start offset
        qmd[12] = 4u;                      // grid_x = 4
        qmd[13] = (3u << 16) | 2u;         // grid_y = 2, grid_z = 3
        qmd[17] = 0x4000u;                 // shared_alloc
        qmd[18] = (32u << 16);             // block_x = 32
        qmd[19] = (1u << 16) | 2u;         // block_y = 2, block_z = 1
        qmd[20] = 0x1u;                    // cbuf 0 enabled
        qmd[29] = base + 0x18000u;         // cb0 addr_lo
        qmd[30] = (256u << 15);            // cb0 size=256, addr_hi=0
        std::memcpy(guest.data() + (qmd_va - base), qmd, sizeof(qmd));
        send({packet_sc(0x000, 1, 1), 0xB1C0u,
              packet_sc(0x582, 2, 1), 0u, 0x300000u, // code_loc
              packet_sc(0x982, 1, 1), 2u,            // tex_cb_index
              packet_sc(0x0AD, 1, 1), qmd_va >> 8,   // launch_desc_loc
              packet_sc(0x0AF, 1, 1), 0u});          // launch (value=0 still fires on Maxwell!)
        CHECK(fe->Computes().size() == 1u);
        CHECK(fe->Computes()[0].is_maxwell_sass);
        CHECK(fe->Computes()[0].code_va == 0x300400ull);
        CHECK(fe->Computes()[0].grid[0] == 4u && fe->Computes()[0].grid[1] == 2u && fe->Computes()[0].grid[2] == 3u);
        CHECK(fe->Computes()[0].block[0] == 32u && fe->Computes()[0].block[1] == 2u && fe->Computes()[0].block[2] == 1u);
        CHECK(fe->Computes()[0].guest_cbuf_va[0] == base + 0x18000u && fe->Computes()[0].cbuf_size[0] == 256u);
        qmd[12] = 0;
        std::memcpy(guest.data() + (qmd_va - base), qmd, sizeof(qmd));
        send({packet_sc(0x0AF, 1, 1), 0u});
        CHECK(fe->Computes().size() == 1u);
        qmd[12] = 7;
        qmd[20] = 0;
        std::memcpy(guest.data() + (qmd_va - base), qmd, sizeof(qmd));
        send({packet_sc(0x0AF, 1, 1), 0u});
        CHECK(fe->Computes().size() == 2u);
        CHECK(fe->Computes()[1].grid[0] == 7u);
        CHECK(fe->Computes()[1].guest_cbuf_va[0] == 0u && fe->Computes()[1].cbuf_size[0] == 0u);
        fe->EndFrame();
    }

    // A readiness hint is consumed exactly once. The pause must preserve
    // an incomplete packet whose payload continues in the next entry.
    {
        fe->BeginFrame();
        fe->SetSubmissionStamp({40, 7, 8, 1});
        std::array<uint32_t, 64> words{}, lengths{};
        lengths.fill(1);
        for (size_t i = 0; i < words.size(); i += 2) {
            words[i] = packet(0x35e, 1);
            words[i + 1] = 3;
        }
        words[30] = 0;
        words[31] = packet(0x35e, 2);
        words[32] = 3;
        words[33] = 4;
        struct Pause {
            Stage1FrontEnd* fe;
            uint32_t seen = 0;
        } pause{fe.get()};
        std::atomic<bool> ready{true};
        Stage1FrontEnd::Progress progress{ready, [](void* p) {
            auto& s = *static_cast<Pause*>(p);
            CHECK(s.fe->CurrentSubmission().seq == 40u);
            CHECK(s.fe->Stats().submits == 32u);
            ++s.seen;
        }, &pause};
        fe->ProcessSubmissionEntries(words.data(), words.size(), lengths.data(), nullptr,
                                     0, lengths.size(), &progress);
        CHECK(!ready.load() && pause.seen == 1u && fe->Stats().submits == 64u);
        CHECK(fe->CurrentSubmission().seq == 40u);
        fe->EndFrame();
    }

    // Channel 40 parks twice, and queues a second submit while blocked. Neither
    // the waking channel nor a later submit may take ownership of its releases.
    {
        fe->BeginFrame();
        struct Trace {
            Stage1FrontEnd* front;
            uint32_t count = 0;
        } trace{fe.get()};
        fe->SetSemaphoreExCallback([](uint64_t, uint32_t value, bool, ReleasePoint,
                                      uint8_t, int32_t channel, void* ctx) {
            auto& t = *static_cast<Trace*>(ctx);
            const auto s = t.front->CurrentSubmission();
            if (channel == 40) {
                CHECK(value == 10u + t.count);
                CHECK(s.syncpt == 2 && s.seq == (value < 12 ? 41u : 42u));
                CHECK(s.before == (value < 12 ? 9u : 11u) && s.after == (value < 12 ? 11u : 12u));
                ++t.count;
            } else {
                CHECK(channel == 25 && s.syncpt == 1 && s.seq == 43);
            }
        }, &trace);
        constexpr uint32_t wake = base + 0x1d000, report = wake + 64;
        fe->SelectChannel(40);
        fe->SetSubmissionStamp({41, 9, 11, 2});
        send({packet(4, 4), 0, wake, 1, 1, packet(4, 4), 0, report, 10, 0x01000002u,
              packet(4, 4), 0, wake, 2, 1, packet(4, 4), 0, report, 11, 0x01000002u});
        CHECK(fe->CurrentChannelParked());
        fe->SetSubmissionStamp({42, 11, 12, 2});
        send({packet(4, 4), 0, report, 12, 0x01000002u});
        CHECK(trace.count == 0);
        fe->SelectChannel(25);
        fe->SetSubmissionStamp({43, 0, 2, 1});
        send({packet(4, 4), 0, wake, 1, 0x01000002u});
        CHECK(trace.count == 1 && fe->HasParkedChannels() && fe->CurrentSubmission().seq == 43);
        send({packet(4, 4), 0, wake, 2, 0x01000002u});
        CHECK(trace.count == 3 && !fe->HasParkedChannels() && fe->CurrentSubmission().seq == 43);
        fe->SetSemaphoreExCallback(nullptr, nullptr);
        fe->EndFrame();
    }
    // A later rebind must not change an earlier, already published draw.
    fe->SelectChannel(48);
    fe->BeginFrame();
    constexpr uint32_t changes = 2 * Stage1FrontEnd::kBatchDraws + 1;
    for (uint32_t i = 0; i < changes; ++i) {
        const uint32_t addr = base + 0x1000 + (i % 32) * 1024;
        send({packet(0x8e0, 4), 256, 0, addr, 0, packet(0x904, 1), 0x11,
              packet(0x924, 1), 0x71, packet(0x8e0, 4), 512, 0, addr + 256, 0,
              packet(0x904, 1), 0x81, packet(0x924, 1), 0x21});
        draw();
    }
    CHECK(list.size() == changes);
    for (uint32_t i = 0; i < changes; ++i) {
        const auto* blk = list[i].cbufs;
        CHECK(blk && blk->owner_draw == i && blk->count == 4);
        CHECK(blk->stage_off[0] == 0 && blk->stage_off[1] == 2 && blk->stage_off[2] == 4);
        const uint32_t addr = base + 0x1000 + (i % 32) * 1024;
        CHECK(blk->Entry(0, 1).guest_va == addr && blk->Entry(0, 1).size == 256);
        CHECK(blk->Entry(0, 8).guest_va == addr + 256 && blk->Entry(0, 8).size == 512);
        CHECK(blk->Entry(1, 2).guest_va == addr + 256 && blk->Entry(1, 2).slot == 2);
        CHECK(blk->Entry(1, 7).guest_va == addr && blk->Entry(1, 7).stage == 1);
    }
    fe->EndFrame();
    // Both an immediate with a continuation and an increment-once packet
    // must deliver two ordered FIFO words, including at entry boundaries.
    {
        auto parser = std::make_unique<Stage1FrontEnd>();
        parser->Init(&ubo, 256);
        parser->SetGpuVaMapper([](uint64_t address, void*) -> uint8_t* {
            return address >= base && address - base < guest.size() ? guest.data() + address - base : nullptr;
        }, nullptr);
        std::array<uint32_t, 6> pair{};
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t bits[3]{};
            Mme64Interpreter::EncodeInsn(bits, i == 0, 0, 1, 28, 24, 0x8e4, 5, 1);
            for (unsigned k = 0; k < 3; ++k) pair[3 * i + k] = bits[2 - k];
        }
        parser->RestoreGraphicsMacros(pair.data(), pair.size(), positions.data(), positions.size());
        const uint32_t address = base + 0x17000;
        const uint32_t setup[] = {packet(0x8e0, 4), 256, 0, address, 0};
        const uint32_t words[] = {packet(0xe00, 17, 4), packet(0xe01, 22, 4),
                                  packet(0xe00, 2, 5), 35, 46, packet(0x8e3, 1), 0};
        for (uint32_t split = 1; split <= 7; ++split) {
            parser->BeginFrame();
            std::memset(guest.data() + address - base, 0, 16);
            parser->ProcessPushbuffer(setup, 5);
            const uint32_t lengths[] = {split, 7u - split};
            parser->ProcessSubmissionEntries(words, 7, lengths, nullptr, 0, split == 7 ? 1 : 2);
            parser->EndFrame();
            CHECK(parser->Stats().macro_calls == 2);
            uint32_t result[4]{};
            std::memcpy(result, guest.data() + address - base, 16);
            CHECK(result[0] == 17 && result[1] == 22 && result[2] == 35 && result[3] == 46);
        }
        // Split a run at every packet boundary and payload word. The last
        // call of each shape has a continuation and must use both words.
        const uint32_t run[] = {
            packet(0xe00, 1, 4), packet(0xe00, 2, 4), packet(0xe00, 3, 4), packet(0xe01, 4, 4),
            packet(0xe00, 1, 5), 5, packet(0xe00, 1, 5), 6, packet(0xe00, 1, 5), 7,
            packet(0xe01, 8, 4), packet(0xe00, 2, 5), 9, 10, packet(0xe00, 2, 5), 11, 12,
            packet(0x8e3, 1), 0};
        constexpr uint32_t wanted[] = {1, 0, 2, 0, 3, 4, 5, 0, 6, 0, 7, 8, 9, 10, 11, 12};
        constexpr uint32_t n = std::size(run);
        for (uint32_t split = 1; split <= n; ++split) {
            parser->BeginFrame();
            std::memset(guest.data() + address - base, 0xff, sizeof(wanted));
            parser->ProcessPushbuffer(setup, std::size(setup));
            const uint32_t lengths[] = {split, n - split};
            parser->ProcessSubmissionEntries(run, n, lengths, nullptr, 0, split == n ? 1 : 2);
            parser->EndFrame();
            CHECK(parser->Stats().macro_calls == 8);
            CHECK(std::memcmp(guest.data() + address - base, wanted, sizeof(wanted)) == 0);
        }
    }
    std::puts("Stage 1 inline constants and render-target transitions passed");
}
