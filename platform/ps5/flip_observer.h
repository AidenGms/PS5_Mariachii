#pragma once

#include <cstdint>

namespace mariachii::platform {

#ifdef MARIACHII_HOST_BUILD
inline void StartFlipObserver() {}
inline void StopFlipObserver() {}
inline void ExpectFlip(uint64_t, uint32_t) {}
inline void CancelFlip(uint64_t, uint32_t) {}
#else
void SetFlipCadence(uint32_t refresh_millihz, uint32_t divisor);
void StartFlipObserver();
void StopFlipObserver();
void ExpectFlip(uint64_t seq, uint32_t image);
void CancelFlip(uint64_t seq, uint32_t image);
#endif

} // namespace mariachii::platform
