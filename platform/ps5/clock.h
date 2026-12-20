#pragma once

namespace mariachii::platform {

// Verifies CLOCK_MONOTONIC and CLOCK_REALTIME accuracy, monotonicity, and rdtsc latency.
// Returns true if all checks pass.
bool ClockSelfCheck();

} // namespace mariachii::platform
