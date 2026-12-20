#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <pthread.h>

namespace mariachii::platform {

// Real PS5 libSceAudioOut 48 kHz stereo S16LE output pump (256-sample grains = 5.33 ms).
// Runs on a dedicated background thread (CPUs 4,6,8,10, prio 550) so audio never blocks
// guest threads or GPU frame pacing. No-op ring sink on MARIACHII_HOST_BUILD.
class Ps5AudioOut {
public:
    static constexpr uint32_t kSampleRate = 48000u;
    static constexpr uint32_t kChannels = 2u;
    static constexpr uint32_t kGrainFrames = 256u;
    static constexpr size_t kRingFrames = 16384u; // ~341 ms capacity (power of 2)
    static constexpr size_t kMaxLatencyFrames = 3840u; // ~80 ms cap to prevent drift buildup

    using ConsumedCallback = void (*)(uint32_t stereo_frames, void* user);

    Ps5AudioOut() = default;
    ~Ps5AudioOut() { Shutdown(); }

    Ps5AudioOut(const Ps5AudioOut&) = delete;
    Ps5AudioOut& operator=(const Ps5AudioOut&) = delete;

    bool Init(ConsumedCallback on_consumed = nullptr, void* user = nullptr);
    void Shutdown();

    // Appends interleaved stereo S16LE frames into the output ring (non-blocking).
    void PushStereoS16(const int16_t* interleaved_lr, size_t stereo_frames);

    // Optional volume scale [0.0 .. 1.0].
    void SetMasterVolume(float vol);

    bool IsRunning() const { return running_.load(std::memory_order_acquire); }
    uint64_t TotalFramesPushed() const { return frames_pushed_.load(std::memory_order_relaxed); }
    uint64_t TotalFramesOutput() const { return frames_output_.load(std::memory_order_relaxed); }
    uint64_t UnderrunGrains() const { return underrun_grains_.load(std::memory_order_relaxed); }
    size_t BufferedFrames() const;

private:
    static void* ThreadEntry(void* arg);
    void ThreadLoop();

    int32_t port_handle_ = -1;
    pthread_t thread_{};
    bool thread_started_ = false;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};

    mutable pthread_mutex_t ring_mtx_ = PTHREAD_MUTEX_INITIALIZER;
    int16_t ring_[kRingFrames * kChannels]{};
    size_t read_pos_ = 0;
    size_t write_pos_ = 0;
    size_t buffered_ = 0;

    std::atomic<float> master_vol_{1.0f};
    std::atomic<uint64_t> frames_pushed_{0};
    std::atomic<uint64_t> frames_output_{0};
    std::atomic<uint64_t> underrun_grains_{0};

    ConsumedCallback on_consumed_ = nullptr;
    void* on_consumed_user_ = nullptr;
};

} // namespace mariachii::platform
