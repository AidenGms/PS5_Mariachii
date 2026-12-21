#include "platform/ps5/audio_out.h"
#include "kernel/deadline_sched.h"
#include "platform/hot_config.h"
#include "platform/ps5/log.h"

#include <algorithm>
#include <cstring>

#ifndef MARIACHII_HOST_BUILD
extern "C" {
int sceAudioOutInit(void);
int sceAudioOutOpen(int user_id, int type, int index, uint32_t length, uint32_t frequency, uint32_t format);
int sceAudioOutClose(int handle);
int sceAudioOutOutput(int handle, const void* samples);
int sceAudioOutSetVolume(int handle, int flags, const int* volumes);
int scePthreadSetaffinity(pthread_t thread, uint64_t mask);
int scePthreadSetprio(pthread_t thread, int prio);
}
#endif

namespace mariachii::platform {

bool Ps5AudioOut::Init(ConsumedCallback on_consumed, void* user) {
    if (running_.load(std::memory_order_acquire)) {
        return true;
    }
    on_consumed_ = on_consumed;
    on_consumed_user_ = user;
    read_pos_ = 0;
    write_pos_ = 0;
    buffered_ = 0;
    frames_pushed_.store(0, std::memory_order_relaxed);
    frames_output_.store(0, std::memory_order_relaxed);
    underrun_grains_.store(0, std::memory_order_relaxed);
    stop_.store(false, std::memory_order_release);

#ifndef MARIACHII_HOST_BUILD
    // sceAudioOutInit() is process-global on PS5 and returns SCE_AUDIO_OUT_ERROR_ALREADY_INIT
    // (0x80260009) on subsequent calls (e.g. launching a title after Home UI MenuAudio ran).
    // Initialize once per process and treat ALREADY_INIT as success.
    static pthread_mutex_t s_init_mtx = PTHREAD_MUTEX_INITIALIZER;
    static bool s_audio_out_inited = false;
    pthread_mutex_lock(&s_init_mtx);
    if (!s_audio_out_inited) {
        const int init_rc = sceAudioOutInit();
        const uint32_t urc = static_cast<uint32_t>(init_rc);
        if (init_rc < 0 && urc != 0x80260009u && urc != 0x80260001u) {
            pthread_mutex_unlock(&s_init_mtx);
            Log("audio_out: sceAudioOutInit failed: 0x%08x", urc);
            return false;
        }
        s_audio_out_inited = true;
    }
    pthread_mutex_unlock(&s_init_mtx);
    // user_id=0xff (system default), type=0 (MAIN), index=0, grain=256, rate=48000, format=1 (S16_STEREO)
    port_handle_ = sceAudioOutOpen(0xff, 0, 0, kGrainFrames, kSampleRate, 1u);
    if (port_handle_ < 0) {
        Log("audio_out: sceAudioOutOpen failed: 0x%08x", static_cast<uint32_t>(port_handle_));
        port_handle_ = -1;
        return false;
    }
    int vols[8]{};
    for (int i = 0; i < 8; ++i) vols[i] = 0x8000;
    (void)sceAudioOutSetVolume(port_handle_, 3, vols);

    if (pthread_create(&thread_, nullptr, ThreadEntry, this) != 0) {
        (void)sceAudioOutClose(port_handle_);
        port_handle_ = -1;
        Log("audio_out: pthread_create failed");
        return false;
    }
    thread_started_ = true;
    running_.store(true, std::memory_order_release);
    Log("audio_out: PS5 libSceAudioOut ready (handle=%d, 48000 Hz stereo S16, grain=%u)",
        port_handle_, kGrainFrames);
    return true;
#else
    running_.store(true, std::memory_order_release);
    return true;
#endif
}

void Ps5AudioOut::Shutdown() {
    if (!running_.exchange(false, std::memory_order_acq_rel) && !thread_started_ && port_handle_ < 0) {
        return;
    }
    stop_.store(true, std::memory_order_release);
#ifndef MARIACHII_HOST_BUILD
    if (thread_started_) {
        pthread_join(thread_, nullptr);
        thread_started_ = false;
    }
    if (port_handle_ >= 0) {
        (void)sceAudioOutOutput(port_handle_, nullptr);
        (void)sceAudioOutClose(port_handle_);
        port_handle_ = -1;
    }
#endif
}

void Ps5AudioOut::SetMasterVolume(float vol) {
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;
    master_vol_.store(vol, std::memory_order_relaxed);
}

size_t Ps5AudioOut::BufferedFrames() const {
    pthread_mutex_lock(&ring_mtx_);
    const size_t b = buffered_;
    pthread_mutex_unlock(&ring_mtx_);
    return b;
}

void Ps5AudioOut::PushStereoS16(const int16_t* interleaved_lr, size_t stereo_frames) {
    if (!interleaved_lr || stereo_frames == 0) return;
    frames_pushed_.fetch_add(stereo_frames, std::memory_order_relaxed);
#ifdef MARIACHII_HOST_BUILD
    frames_output_.fetch_add(stereo_frames, std::memory_order_relaxed);
    return;
#endif
    if (!running_.load(std::memory_order_acquire)) return;

    pthread_mutex_lock(&ring_mtx_);
    // Cap ring lag (default ~80 ms) so audio never drifts behind gameplay after a pause or load spike.
    const size_t lat_ms = HOT_PARAM(hle_audio_latency_ms);
    const size_t max_latency_frames =
        std::clamp<size_t>(lat_ms * (kSampleRate / 1000u), kGrainFrames, kRingFrames - kGrainFrames);
    if (buffered_ + stereo_frames > max_latency_frames) {
        const size_t target = max_latency_frames > stereo_frames ? (max_latency_frames - stereo_frames) : 0u;
        if (buffered_ > target) {
            const size_t drop = buffered_ - target;
            read_pos_ = (read_pos_ + drop) & (kRingFrames - 1u);
            buffered_ -= drop;
        }
    }
    const size_t take = (stereo_frames <= kRingFrames - buffered_) ? stereo_frames : (kRingFrames - buffered_);
    size_t wp = write_pos_;
    const size_t first = std::min(take, kRingFrames - wp);
    std::memcpy(ring_ + wp * kChannels, interleaved_lr, first * kChannels * sizeof(int16_t));
    if (take > first) {
        std::memcpy(ring_, interleaved_lr + first * kChannels, (take - first) * kChannels * sizeof(int16_t));
    }
    write_pos_ = (wp + take) & (kRingFrames - 1u);
    buffered_ += take;
    pthread_mutex_unlock(&ring_mtx_);
}

void* Ps5AudioOut::ThreadEntry(void* arg) {
    static_cast<Ps5AudioOut*>(arg)->ThreadLoop();
    return nullptr;
}

void Ps5AudioOut::ThreadLoop() {
#ifndef MARIACHII_HOST_BUILD
    uint64_t audio_mask = sched::SanitizeAffinityMask(HOT_PARAM(aff_audio_mask), sched::kAudioCpuMask);
    (void)scePthreadSetaffinity(pthread_self(), audio_mask); // Dedicated off CPU 5 and off solo CPU 12
    (void)scePthreadSetprio(pthread_self(), sched::kPrioAudio); // Above guest (600) so audio never starves; below GPU (384)
    int16_t grain[kGrainFrames * kChannels]{};
    while (!stop_.load(std::memory_order_acquire)) {
        const uint64_t want_mask = sched::SanitizeAffinityMask(HOT_PARAM(aff_audio_mask), sched::kAudioCpuMask);
        if (want_mask != audio_mask) {
            audio_mask = want_mask;
            (void)scePthreadSetaffinity(pthread_self(), audio_mask);
        }
        size_t got = 0;
        pthread_mutex_lock(&ring_mtx_);
        got = (buffered_ >= kGrainFrames) ? kGrainFrames : buffered_;
        if (got > 0) {
            const size_t rp = read_pos_;
            const size_t first = std::min(got, kRingFrames - rp);
            std::memcpy(grain, ring_ + rp * kChannels, first * kChannels * sizeof(int16_t));
            if (got > first) {
                std::memcpy(grain + first * kChannels, ring_, (got - first) * kChannels * sizeof(int16_t));
            }
            read_pos_ = (rp + got) & (kRingFrames - 1u);
            buffered_ -= got;
        }
        pthread_mutex_unlock(&ring_mtx_);

        if (got < kGrainFrames) {
            std::memset(grain + got * kChannels, 0, (kGrainFrames - got) * kChannels * sizeof(int16_t));
            if (frames_pushed_.load(std::memory_order_relaxed) > 0) {
                underrun_grains_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        const float vol = master_vol_.load(std::memory_order_relaxed);
        if (vol < 0.999f && got > 0) {
            for (size_t i = 0; i < got * kChannels; ++i) {
                grain[i] = static_cast<int16_t>(static_cast<float>(grain[i]) * vol);
            }
        }
        if (sceAudioOutOutput(port_handle_, grain) < 0) {
            running_.store(false, std::memory_order_release);
            break;
        }
        frames_output_.fetch_add(kGrainFrames, std::memory_order_relaxed);
        if (on_consumed_ != nullptr) {
            on_consumed_(kGrainFrames, on_consumed_user_);
        }
    }
#endif
}

} // namespace mariachii::platform
