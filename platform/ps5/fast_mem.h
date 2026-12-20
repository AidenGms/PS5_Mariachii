#pragma once

namespace mariachii::platform {

// Verifies AVX2 memcmp correctness across alignments/sizes and reports throughput.
bool FastMemSelfCheck();

} // namespace mariachii::platform
