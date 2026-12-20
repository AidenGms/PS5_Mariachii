#pragma once

#include "gpu/draw_packet.h"
#include "gpu/gmmu_table.h"
#include "gpu/image_history.h"

#include <cstdint>
#include <vector>

namespace mariachii::gpu {

// Version 2 appends fenced buffer inputs and ordered copy/query data after guest pages.
// Version 4 wraps the core packets with checksummed prior images, textures and the corresponding output.
constexpr uint32_t kMframePageLimit = 1u;
constexpr uint32_t kMframeBufferLimit = 2u;
constexpr uint32_t kMframeGeometryLimit = 4u;
struct MframeHeader {
    char magic[8] = {'M', 'F', 'R', 'A', 'M', 'E', '0', '1'};
    uint32_t version = 2;
    uint32_t flags = 0;
    uint64_t frame_num = 0;
    uint64_t present_rt_va = 0;
    uint32_t shown_w = 1920;
    uint32_t shown_h = 1080;
    uint32_t flip_v = 0;
    uint32_t vertex_slices = 0; // v3 preserves offsets in the recorded vertex ring
    uint64_t orig_ubo_base = 0;
    uint64_t ubo_slot_start = 0;
    uint64_t ubo_slice_bytes = 0;
    uint32_t pass_count = 0;
    uint32_t draw_count = 0;
    uint32_t dres_count = 0;
    uint32_t comp_count = 0;
    uint32_t copy_count = 0;
    uint32_t gmmu_count = 0;
    uint32_t page_count = 0;
    uint32_t ssbo_patch_count = 0;
};

struct MframePageRecord {
    uint64_t cpu_va = 0; // 4 KiB aligned guest CPU VA
    // followed by 4096 raw bytes
};

struct MframeSsboPatch {
    uint64_t gpu_va = 0;
    uint32_t size = 0;
    uint32_t reserved = 0;
    // followed by `size` raw bytes (live GPU-written SSBO contents)
};

struct MframeTail {
    uint32_t inline_bytes = 0;
    uint32_t span_count = 0;
    uint32_t query_count = 0;
};

// Snapshot inputs are byte offsets in the live pools, independent of device addresses.
enum MframeStorageFlags : uint32_t {
    kStorageWritten = 1, kStorageCpuPatch = 2, kStorageProbed = 4,
};
struct MframeBufferInfo {
    uint64_t offset = 0, checksum = 0;
};
struct MframeBindingSlot {
    uint64_t gpu_va = 0, key = 0;  // texture view key or byte offset in the storage pool
    uint32_t index = 0, size = 0;
    uint16_t binding = 0;
    uint8_t type = 0, compute = 0;
    uint32_t fallback = 0;
};
struct MframeBinding : MframeBindingSlot {
    uint64_t source = 0; // logical shader lookup, zero in older captures
};
static_assert(sizeof(MframeBindingSlot) == 32 && sizeof(MframeBinding) == 40);
struct MframeProbe {
    uint64_t gpu_va = 0;
    uint32_t index = 0, binding = 0, format = 0, width = 0, height = 0, compute = 0;
    uint8_t samples[16][16]{};
};
struct MframeTexture {
    ImageHistory image{};
    uint64_t view_key = 0, guest_bytes = 0;
    uint32_t width = 0, height = 0, block_height = 0, view_type = 0, base_mip = 0, view_mips = 0;
    VkComponentMapping components{};
};
struct MframeTextureData {
    MframeTexture descriptor{};
    std::vector<uint8_t> resident;
    std::vector<ImageHistoryRecord> stripes;
};
struct MframeCaptureInput {
    struct Buffer {
        uint64_t gpu_va;
        uint32_t size;
        const uint8_t* data;
        uint64_t pool_offset = 0;
        uint32_t flags = 0;
    };
    bool extended = false;
    const class CaptureReads* reads = nullptr;
    std::vector<MframeBinding> bindings;
    bool (*send_chunk)(void*, uint32_t, const uint8_t*, size_t) = nullptr;
    void* chunk_user = nullptr;
    uint32_t request = 0;
    std::vector<Buffer> buffers;
    std::vector<Buffer> vertex_slices;
    std::vector<std::pair<uint64_t, uint64_t>> texture_ranges;
    const std::vector<uint8_t>* inline_data = nullptr;
    OccQueryFrame occ{};
    const uint8_t* (*read_guest)(const uint8_t*, size_t, uint8_t*, void*) = nullptr;
    uint64_t frame_num = 0;
    uint64_t present_rt_va = 0;
    uint32_t shown_w = 1920;
    uint32_t shown_h = 1080;
    bool flip_v = false;
    const uint8_t* fastmem_base = nullptr;
    const std::vector<PassBatch>* passes = nullptr;
    const std::vector<DrawPacket>* draws = nullptr;
    const std::vector<DrawResources>* draw_res = nullptr;
    const std::vector<ComputeDispatchPacket>* computes = nullptr;
    const std::vector<GpuCopyPacket>* gpu_copies = nullptr;
    const GmmuTable::MapEntry* gmmu_maps = nullptr;
    size_t gmmu_count = 0;
    uint64_t orig_ubo_base = 0;
    const uint8_t* ubo_mapped = nullptr;
    size_t ubo_slot_start = 0;
    size_t ubo_slice_bytes = 0;
    uint64_t (*translate_span)(uint64_t gpu_va, uint64_t* out_contig, void* user) = nullptr;
    void* translate_user = nullptr;
};

struct MframeData {
    MframeHeader hdr{};
    std::vector<PassBatch> passes;
    std::vector<DrawPacket> draws;
    std::vector<DrawResources> draw_res;
    DrawFrameArenas arenas;
    std::vector<ComputeDispatchPacket> computes;
    std::vector<GpuCopyPacket> gpu_copies;
    std::vector<GmmuTable::MapEntry> gmmu_maps;
    std::vector<uint8_t> ubo_slice;
    struct Page {
        uint64_t cpu_va = 0;
        uint8_t data[4096]{};
    };
    std::vector<Page> pages;
    struct SsboPatch {
        uint64_t gpu_va = 0;
        MframeBufferInfo info{};
        uint32_t flags = 0;
        std::vector<uint8_t> data;
    };
    std::vector<SsboPatch> ssbo_patches;
    std::vector<SsboPatch> vertex_slices;
    std::vector<uint8_t> inline_data;
    std::vector<OccSpan> spans;
    std::vector<OcclusionQueryOp> queries;
    std::vector<ImageHistoryRecord> history;
    std::vector<MframeTextureData> textures;
    std::vector<MframeBinding> bindings;
    std::vector<MframeProbe> probes;
    std::vector<uint32_t> reference;
    VkFormat reference_format = VK_FORMAT_UNDEFINED;
    uint64_t capture_ns = 0;
    double decompress_ms = 0;
};

uint64_t MframeChecksum(const void* data, size_t size);

// During a live capture the only retained output is one transport chunk.
class MframeStream {
public:
    MframeStream() = default;
    ~MframeStream();
    MframeStream(const MframeStream&) = delete;
    MframeStream& operator=(const MframeStream&) = delete;
    bool Begin(const MframeCaptureInput& input);
    static bool SaveHistory(void* user, const ImageHistory& h, const uint8_t* data, size_t size);
    static bool SaveStripe(void* user, const ImageHistory& h, uint8_t* data, size_t size);
    bool SaveTexture(const MframeTexture& texture, const uint8_t* resident);
    bool SaveCore(MframeCaptureInput& input);
    bool SaveOutput(const uint32_t* rgba, VkFormat format, const std::vector<MframeProbe>& probes);
    bool Finish();
    std::vector<std::vector<uint8_t>> TakeChunks() { return std::move(chunks_); }
private:
    bool Put(const void* data, size_t size);
    bool Flush();
    bool Section(uint32_t type, const void* meta, size_t meta_size, const void* bytes, size_t size);
    uint64_t start_ = 0, total_ = 0, frame_ = 0, checksum_ = 0;
    size_t used_ = 0;
    uint32_t count_ = 0, request_ = 0;
    void* ctx_ = nullptr;
    void* user_ = nullptr;
    bool (*send_)(void*, uint32_t, const uint8_t*, size_t) = nullptr;
    std::vector<std::vector<uint8_t>> chunks_;
};

// Keep each compressed block independent in the heap while sending one zstd stream.
bool CaptureMframeChunks(const MframeCaptureInput& in, std::vector<std::vector<uint8_t>>* chunks,
                         size_t max_page_bytes);

// Serializes & Zstd-compresses a live frame into `out_zstd` (caps raw page payload at `max_page_bytes`).
bool CaptureMframeToBuffer(const MframeCaptureInput& in, std::vector<uint8_t>* out_zstd,
                           size_t max_page_bytes = 192ull * 1024 * 1024);

// Decompresses & parses a `.mframe` file or buffer for offline Linux Vulkan replay.
bool LoadMframeFromBuffer(const uint8_t* data, size_t size, MframeData* out);
bool LoadMframeFromFile(const char* path, MframeData* out);

} // namespace mariachii::gpu
