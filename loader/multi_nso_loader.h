#pragma once

#include "loader/nso_loader.h"
#include "memory/guest_memory.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mariachii::loader {

struct NsoModuleInput {
    std::string name;
    const uint8_t* data = nullptr;
    size_t size = 0;
};

struct LoadedMultiNso {
    bool ok = false;
    uint64_t entry_pc = 0;
    uint64_t stack_top = 0;
    uint64_t tls_va = 0;
    uint32_t relocations_applied = 0;
    std::vector<LoadedNso> modules;
};

class NupArchive;

// Loads an ordered chain of Switch NSO0 modules (rtld, main, subsdk*, sdk) into contiguous
// 16 KiB-aligned GuestMemory fastmem regions, parsing MOD0 headers and applying DT_RELA
// R_AARCH64_RELATIVE relocations.
class MultiNsoLoader {
public:
    static constexpr uint64_t kBaseVa = 0x08000000ull;
    static constexpr uint64_t kStackVa = 0x40000000ull;
    static constexpr size_t kStackSize = 1024 * 1024; // 1 MiB stack for retail Switch 2 titles
    static constexpr uint64_t kTlsVa = 0x40200000ull;

    static LoadedMultiNso LoadChain(memory::GuestMemory& mem,
                                    const std::vector<NsoModuleInput>& inputs,
                                    size_t first_backing_unit = 32768);
    static LoadedMultiNso LoadFromExefsDir(memory::GuestMemory& mem, const char* exefs_dir,
                                           size_t first_backing_unit = 32768);
    static LoadedMultiNso LoadFromNup(memory::GuestMemory& mem, const NupArchive& nup,
                                      size_t first_backing_unit = 32768);
};

} // namespace mariachii::loader
