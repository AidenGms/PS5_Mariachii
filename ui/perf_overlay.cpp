#include "ui/perf_overlay.h"
#include "ui/creator.h"
#include "platform/ps5/log.h"
#ifndef MARIACHII_PUBLIC_BUILD
#include "platform/hot_config.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace mariachii::ui {

namespace {
struct ScopedPthreadLock {
    pthread_mutex_t* m;
    explicit ScopedPthreadLock(pthread_mutex_t* mu) : m(mu) { pthread_mutex_lock(m); }
    ~ScopedPthreadLock() { pthread_mutex_unlock(m); }
};
} // namespace

PerfOverlay::PerfOverlay() {
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
    pthread_mutex_init(&mtx_, &ma);
    pthread_mutexattr_destroy(&ma);
}

PerfOverlay::~PerfOverlay() {
    pthread_mutex_destroy(&mtx_);
}

void PerfOverlay::Configure(UiRenderer* renderer, const MariachiiConfig& cfg, const char* title_name) {
    ScopedPthreadLock lk(&mtx_);
    renderer_ = renderer;
    mode_.store(static_cast<uint32_t>(cfg.overlay_mode), std::memory_order_release);
    pos_ = cfg.overlay_pos;
    interface_language_ = cfg.interface_language;
    hotkey_ = cfg.overlay_hotkey;
    opacity_ = std::clamp(static_cast<float>(cfg.overlay_opacity_pct) / 100.0f, 0.45f, 0.96f);
    std::snprintf(title_buf_, sizeof(title_buf_), "%s", (title_name && title_name[0]) ? title_name : "Mariachii");
    std::memset(dt_history_, 0, sizeof(dt_history_));
    hist_head_ = 0;
    hist_count_ = 0;
    ema_dt_ms_ = 16.67f;
    ema_cpu_ms_ = 0.0f;
    ema_gpu_ms_ = 0.0f;
    sample_count_ = 0;
    shader_active_until_ns_ = 0;
    recent_shader_compiled_ = 0;
    recent_shader_ms_ = 0.0f;
    fg_mode_.store(0u, std::memory_order_release);
    fg_base_fps_x10_.store(0u, std::memory_order_release);
    fg_output_fps_x10_.store(0u, std::memory_order_release);
    fg_target_fps_.store(cfg.frame_gen_target_fps, std::memory_order_release);
}

void PerfOverlay::SetFrameGenStatus(FrameGenMode mode, float base_fps, float output_fps,
                                    uint32_t target_fps) {
    fg_mode_.store(static_cast<uint32_t>(mode), std::memory_order_release);
    const uint32_t bx10 = static_cast<uint32_t>(std::clamp(base_fps, 0.0f, 999.9f) * 10.0f + 0.5f);
    const uint32_t ox10 = static_cast<uint32_t>(std::clamp(output_fps, 0.0f, 999.9f) * 10.0f + 0.5f);
    fg_base_fps_x10_.store(bx10, std::memory_order_release);
    fg_output_fps_x10_.store(ox10, std::memory_order_release);
    fg_target_fps_.store(target_fps, std::memory_order_release);
}

void PerfOverlay::CycleMode() {
    const uint32_t cur = mode_.load(std::memory_order_acquire);
    const uint32_t next = (cur + 1u) % static_cast<uint32_t>(OverlayMode::Count);
    mode_.store(next, std::memory_order_release);
    last_toast_ns_ = platform::NowNs();
}

void PerfOverlay::PushFrameSample(const PerfFrameSample& s) {
    ScopedPthreadLock lk(&mtx_);
    last_ = s;
    const float dt = std::clamp(s.frame_dt_ms, 1.0f, 100.0f);
    dt_history_[hist_head_] = dt;
    hist_head_ = (hist_head_ + 1u) % kHistoryLen;
    if (hist_count_ < kHistoryLen) ++hist_count_;

    const float a = (sample_count_ < 15u) ? 0.25f : 0.08f;
    ema_dt_ms_ = ema_dt_ms_ * (1.0f - a) + dt * a;
    ema_cpu_ms_ = ema_cpu_ms_ * (1.0f - a) + s.cpu_total_ms * a;
    ema_gpu_ms_ = ema_gpu_ms_ * (1.0f - a) + s.gpu_busy_ms * a;
    ema_parse_ms_ = ema_parse_ms_ * (1.0f - a) + s.parse_ms * a;
    ema_vb_ms_ = ema_vb_ms_ * (1.0f - a) + s.vb_ms * a;
    ema_tex_ms_ = ema_tex_ms_ * (1.0f - a) + s.tex_ms * a;
    ema_rec_ms_ = ema_rec_ms_ * (1.0f - a) + s.rec_ms * a;
    ++sample_count_;

    const uint64_t now_ns = platform::NowNs();
    if (s.shaders_compiling > 0u || s.shaders_compiled_frame > 0u || s.shader_compile_ms >= 0.5f) {
        if (now_ns > shader_active_until_ns_) {
            recent_shader_compiled_ = 0u;
            recent_shader_ms_ = 0.0f;
        }
        recent_shader_compiled_ += s.shaders_compiled_frame;
        recent_shader_ms_ += s.shader_compile_ms;
        shader_active_until_ns_ = now_ns + 750000000ull; // 750 ms readable hold window
    } else if (now_ns > shader_active_until_ns_) {
        recent_shader_compiled_ = 0u;
        recent_shader_ms_ = 0.0f;
    }
}

void PerfOverlay::Render(VkCommandBuffer cb, VkImageView target_view,
                         uint32_t w, uint32_t h, uint32_t frame_slot) {
    ScopedPthreadLock lk(&mtx_);
    const OverlayMode m = Mode();
    if (!renderer_ || !renderer_->IsReady() || m == OverlayMode::Off) return;

    renderer_->BeginBuild();

    const float fps = std::min(999.9f, 1000.0f / std::max(ema_dt_ms_, 1.0f));
    const Color fps_col = (fps >= 58.0f) ? Color::Hex(0x1EE08A)
                        : ((fps >= 45.0f) ? Color::Hex(0xFFC83D) : Color::Hex(0xFF3E64));
    const Color panel_bg = Color::Hex(0x0D0F17, opacity_);
    const Color border_c = Color::Hex(0x34394E, std::min(1.0f, opacity_ + 0.12f));
    const Color text_hi = Color::Hex(0xF5F6FA);
    const Color text_sub = Color::Hex(0xA6ACC2);
    const Color coral = Color::Hex(0xFF2E5B);
    const Color amber = Color::Hex(0xFF8A2B);

    const auto fg_m = static_cast<FrameGenMode>(fg_mode_.load(std::memory_order_acquire));
    const float fg_base_raw = static_cast<float>(fg_base_fps_x10_.load(std::memory_order_acquire)) * 0.1f;
    const float fg_out_raw = static_cast<float>(fg_output_fps_x10_.load(std::memory_order_acquire)) * 0.1f;
    const uint32_t fg_tgt = fg_target_fps_.load(std::memory_order_acquire);
    const bool fg_active = (fg_m != FrameGenMode::Off);
    const float base_fps = (fg_active && fg_base_raw > 1.0f) ? fg_base_raw : fps;
    const float gen_fps = (fg_active && fg_out_raw > 1.0f) ? fg_out_raw : base_fps;
    const char* fg_name = MariachiiConfig::FrameGenModeName(fg_m);
    const Color fg_accent = (fg_m == FrameGenMode::Lsfg4) ? Color::Hex(0x4DABF7) : Color::Hex(0x38D9A9);
    const Color fg_text = (fg_m == FrameGenMode::Lsfg4) ? Color::Hex(0x74C0FC) : Color::Hex(0x6CE5B8);

    // Panel dimensions per mode (1920x1080 virtual pixels)
    float pw = fg_active ? 386.0f : 178.0f, ph = fg_active ? 54.0f : 52.0f;
    if (m == OverlayMode::Compact) { pw = fg_active ? 470.0f : 372.0f; ph = fg_active ? 92.0f : 86.0f; }
    else if (m == OverlayMode::Full) { pw = 468.0f; ph = fg_active ? 308.0f : 274.0f; }

#ifndef MARIACHII_PUBLIC_BUILD
    const uint32_t sim_dm_cfg = HOT_PARAM(sim_dm_ballast_mib);
    const uint32_t sim_gpu_cfg = HOT_PARAM(sim_gpu_scale_pct);
    const bool sim_fat_active = (sim_dm_cfg > 0u) || (sim_gpu_cfg > 100u);
    const auto sim_tel = ::mariachii::hot::GlobalHotConfig().TelemetrySnapshot();
    const uint32_t sim_dm_act = sim_tel.sim_dm_ballast_actual_mib;
    const Color hw_fill = sim_fat_active ? Color::Hex(0xFF8A2B, 0.28f) : Color::Hex(0x4DABF7, 0.18f);
    const Color hw_border = sim_fat_active ? Color::Hex(0xFFC83D, 0.85f) : Color::Hex(0x4DABF7, 0.58f);
    const Color hw_text = sim_fat_active ? Color::Hex(0xFFE066) : Color::Hex(0x8CE9FF);
    const char* hw_short = sim_fat_active ? "PS5 FAT/SLIM" : "PS5 PRO";
    char hw_full[48];
    if (!sim_fat_active) {
        std::snprintf(hw_full, sizeof(hw_full), "PS5 PRO");
    } else if (sim_dm_act > 0u && sim_gpu_cfg > 100u) {
        if ((sim_dm_act % 1024u) == 0u) {
            std::snprintf(hw_full, sizeof(hw_full), "PS5 FAT/SLIM -%uG %u%%", sim_dm_act / 1024u, sim_gpu_cfg);
        } else {
            std::snprintf(hw_full, sizeof(hw_full), "PS5 FAT/SLIM -%.1fG %u%%",
                          static_cast<float>(sim_dm_act) / 1024.0f, sim_gpu_cfg);
        }
    } else if (sim_dm_act > 0u) {
        std::snprintf(hw_full, sizeof(hw_full), "PS5 FAT/SLIM -%uM", sim_dm_act);
    } else if (sim_gpu_cfg > 100u) {
        std::snprintf(hw_full, sizeof(hw_full), "PS5 FAT/SLIM %u%%", sim_gpu_cfg);
    } else {
        std::snprintf(hw_full, sizeof(hw_full), "PS5 FAT/SLIM");
    }
    const float hw_short_w = sim_fat_active ? 124.0f : 90.0f;
    if (m == OverlayMode::Minimal) {
        pw += hw_short_w + 14.0f;
    } else if (m == OverlayMode::Compact) {
        pw = fg_active ? (470.0f + (sim_fat_active ? 68.0f : 38.0f)) : 418.0f;
    }
#endif

    constexpr float kMargin = 28.0f;
    float px = kMargin;
    float py = kMargin;
    if (pos_ == OverlayPos::TopRight || pos_ == OverlayPos::BottomRight) {
        px = static_cast<float>(UiRenderer::kVirtualW) - kMargin - pw;
    }
    if (pos_ == OverlayPos::BottomLeft || pos_ == OverlayPos::BottomRight) {
        py = static_cast<float>(UiRenderer::kVirtualH) - kMargin - ph;
    }

    // Subtle shadow + glassmorphic container + Mariachii coral-to-amber top accent bar
    renderer_->DrawShadow(px, py + 4.0f, pw, ph, 14.0f, Color::Hex(0x000000, 0.45f), 14.0f);
    renderer_->DrawRect(px, py, pw, ph, 14.0f, panel_bg, border_c, 1.5f);
    renderer_->DrawGradientRect(px + 12.0f, py + 1.0f, pw - 24.0f, 3.0f, 1.5f, coral, amber, 1.0f);

    auto draw_fg_badge = [&](float bx, float by, float bw, float bh, float font_px) {
        renderer_->DrawRect(bx, by, bw, bh, 7.0f, fg_accent.WithAlpha(0.18f),
                            fg_accent.WithAlpha(0.55f), 1.0f);
        const float ty = by + (bh - font_px) * 0.5f - 1.0f;
        renderer_->DrawText(bx + bw * 0.5f, ty, fg_name, font_px, fg_text, true, TextAlign::Center);
    };
#ifndef MARIACHII_PUBLIC_BUILD
    auto draw_hw_badge = [&](float bx, float by, float bw, float bh, const char* label, float max_font_px) {
        renderer_->DrawRect(bx, by, bw, bh, 7.0f, hw_fill, hw_border, 1.2f);
        const float room = std::max(1.0f, bw - 12.0f);
        const float tw = std::max(1.0f, renderer_->MeasureText(label, max_font_px, true));
        const float font_px = max_font_px * std::min(1.0f, room / tw);
        const float ty = by + (bh - font_px) * 0.5f - 1.0f;
        renderer_->DrawText(bx + bw * 0.5f, ty, label, font_px, hw_text, true, TextAlign::Center);
    };
#endif

    char buf[128];
    if (m == OverlayMode::Minimal) {
        // Status dot + bold FPS readout (+ base -> generated FPS and engine badge when FrameGen is active)
        renderer_->DrawRect(px + 16.0f, py + 21.0f, 12.0f, 12.0f, 6.0f, fps_col);
        if (fg_active) {
            std::snprintf(buf, sizeof(buf), "%.0f -> %.0f FPS", base_fps, gen_fps);
#ifndef MARIACHII_PUBLIC_BUILD
            const float hw_x = px + pw - 14.0f - hw_short_w;
            const float fg_x = hw_x - 8.0f - 108.0f;
            const float room = fg_x - (px + 44.0f);
            const float sz = 23.0f * std::min(1.0f, room / std::max(1.0f, renderer_->MeasureText(buf, 23.0f, true)));
            renderer_->DrawText(px + 36.0f, py + 13.0f, buf, sz, fps_col, true);
            draw_fg_badge(fg_x, py + 12.0f, 108.0f, 30.0f, 15.0f);
            draw_hw_badge(hw_x, py + 12.0f, hw_short_w, 30.0f, hw_short, 14.0f);
#else
            const float room = pw - 166.0f;
            const float sz = 23.0f * std::min(1.0f, room / std::max(1.0f, renderer_->MeasureText(buf, 23.0f, true)));
            renderer_->DrawText(px + 36.0f, py + 13.0f, buf, sz, fps_col, true);
            draw_fg_badge(px + pw - 122.0f, py + 12.0f, 108.0f, 30.0f, 15.0f);
#endif
        } else {
            std::snprintf(buf, sizeof(buf), "%.1f", fps);
            renderer_->DrawText(px + 38.0f, py + 9.0f, buf, 30.0f, fps_col, true);
            renderer_->DrawText(px + 118.0f, py + 15.0f, "FPS", 18.0f, text_sub, true);
#ifndef MARIACHII_PUBLIC_BUILD
            draw_hw_badge(px + pw - 14.0f - hw_short_w, py + 12.0f, hw_short_w, 28.0f, hw_short, 14.0f);
#endif
        }
    } else if (m == OverlayMode::Compact) {
        renderer_->DrawRect(px + 16.0f, py + 19.0f, 10.0f, 10.0f, 5.0f, fps_col);
        if (fg_active) {
            std::snprintf(buf, sizeof(buf), "Base %.0f -> %.0f FPS", base_fps, gen_fps);
#ifndef MARIACHII_PUBLIC_BUILD
            const float hw_x = px + pw - 114.0f - hw_short_w;
            const float room = std::max(40.0f, hw_x - (px + 42.0f));
            const float sz = 22.5f * std::min(1.0f, room / std::max(1.0f, renderer_->MeasureText(buf, 22.5f, true)));
            renderer_->DrawText(px + 34.0f, py + 11.0f, buf, sz, fps_col, true);
            draw_hw_badge(hw_x, py + 12.0f, hw_short_w, 26.0f, hw_short, 13.5f);
#else
            const float room = pw - 150.0f;
            const float sz = 22.5f * std::min(1.0f, room / std::max(1.0f, renderer_->MeasureText(buf, 22.5f, true)));
            renderer_->DrawText(px + 34.0f, py + 11.0f, buf, sz, fps_col, true);
#endif
            std::snprintf(buf, sizeof(buf), "%.2f ms", ema_dt_ms_);
            renderer_->DrawText(px + pw - 16.0f, py + 13.0f, buf, 20.0f, text_hi, true, TextAlign::Right);

            draw_fg_badge(px + 16.0f, py + 50.0f, 104.0f, 26.0f, 14.0f);
            std::snprintf(buf, sizeof(buf), "Tgt %u  |  CPU %.1fms  |  GPU %.1fms",
                          fg_tgt, ema_cpu_ms_, ema_gpu_ms_);
            const float r2 = pw - 144.0f;
            const float s2 = 16.0f * std::min(1.0f, r2 / std::max(1.0f, renderer_->MeasureText(buf, 16.0f)));
            renderer_->DrawText(px + 130.0f, py + 54.0f, buf, s2, text_sub, false);
        } else {
            std::snprintf(buf, sizeof(buf), "%.1f FPS", fps);
            renderer_->DrawText(px + 34.0f, py + 10.0f, buf, 25.0f, fps_col, true);
#ifndef MARIACHII_PUBLIC_BUILD
            draw_hw_badge(px + 158.0f, py + 12.0f, hw_short_w, 26.0f, hw_short, 13.5f);
#endif
            std::snprintf(buf, sizeof(buf), "%.2f ms", ema_dt_ms_);
            renderer_->DrawText(px + pw - 18.0f, py + 12.0f, buf, 22.0f, text_hi, true, TextAlign::Right);
            std::snprintf(buf, sizeof(buf), "CPU %.1fms  |  GPU %.1fms  |  %u draws",
                          ema_cpu_ms_, ema_gpu_ms_, last_.draws);
            renderer_->DrawText(px + 16.0f, py + 50.0f, buf, 17.0f, text_sub, false);
        }
    } else {
        // Full HUD: Header + FPS + 120-frame live frame-time sparkline + CPU/GPU/VRAM/Shader/FrameGen breakdown
        renderer_->DrawRect(px + 16.0f, py + 20.0f, 10.0f, 10.0f, 5.0f, fps_col);
        if (fg_active) {
            std::snprintf(buf, sizeof(buf), "%.1f -> %.1f", base_fps, gen_fps);
            const float w_num = renderer_->MeasureText(buf, 26.0f, true);
            renderer_->DrawText(px + 34.0f, py + 11.0f, buf, 26.0f, fps_col, true);
            renderer_->DrawText(px + 41.0f + w_num, py + 17.0f, "FPS", 16.0f, text_sub, true);
#ifndef MARIACHII_PUBLIC_BUILD
            const float bw = sim_fat_active ? 114.0f : 86.0f;
            draw_hw_badge(px + pw - 114.0f - bw, py + 13.0f, bw, 26.0f, hw_short, 13.5f);
#endif
        } else {
            std::snprintf(buf, sizeof(buf), "%.1f", fps);
            renderer_->DrawText(px + 34.0f, py + 9.0f, buf, 30.0f, fps_col, true);
            renderer_->DrawText(px + 108.0f, py + 16.0f, "FPS", 17.0f, text_sub, true);
#ifndef MARIACHII_PUBLIC_BUILD
            const float bw = sim_fat_active ? 190.0f : 94.0f;
            draw_hw_badge(px + 154.0f, py + 13.0f, bw, 26.0f, hw_full, 14.0f);
#endif
        }

        std::snprintf(buf, sizeof(buf), "%.2f ms", ema_dt_ms_);
        renderer_->DrawText(px + pw - 18.0f, py + 13.0f, buf, 22.0f, text_hi, true, TextAlign::Right);

        // Sparkline box (120 frames, 0..33.3ms vertical scale with 16.67ms emerald target line)
        const float gx = px + 16.0f;
        const float gy = py + 52.0f;
        const float gw = pw - 32.0f;
        const float gh = 68.0f;
        renderer_->DrawRect(gx, gy, gw, gh, 8.0f, Color::Hex(0x07080D, 0.78f), Color::Hex(0x252A3C, 0.9f), 1.0f);

        // 16.67 ms target line (halfway down the 33.33 ms scale)
        const float y60 = gy + gh * 0.5f;
        renderer_->DrawRect(gx + 4.0f, y60, gw - 8.0f, 1.2f, 0.0f, Color::Hex(0x1EE08A, 0.35f));
        renderer_->DrawText(gx + gw - 6.0f, y60 - 15.0f, "16.7ms", 12.0f, Color::Hex(0x1EE08A, 0.7f),
                            false, TextAlign::Right);

        if (hist_count_ >= 2u) {
            const uint32_t n = hist_count_;
            const float step_x = (gw - 10.0f) / static_cast<float>(kHistoryLen - 1u);
            const uint32_t start = (hist_head_ + kHistoryLen - n) % kHistoryLen;
            for (uint32_t i = 0; i < n; ++i) {
                const float v = dt_history_[(start + i) % kHistoryLen];
                const float norm = std::clamp(v / 33.33f, 0.04f, 1.0f);
                const float bar_h = norm * (gh - 8.0f);
                const float bx = gx + 5.0f + static_cast<float>(kHistoryLen - n + i) * step_x;
                const float by = gy + gh - 4.0f - bar_h;
                const Color bc = (v <= 17.5f) ? Color::Hex(0x1EE08A, 0.88f)
                               : ((v <= 24.0f) ? Color::Hex(0xFFC83D, 0.90f) : Color::Hex(0xFF2E5B, 0.95f));
                renderer_->DrawRect(bx, by, std::max(step_x - 0.8f, 2.0f), bar_h, 1.0f, bc);
            }
        }

        // Row 1: CPU stage breakdown
        std::snprintf(buf, sizeof(buf), "CPU  %.1f ms   (P %.1f  VB %.1f  T %.1f  4W %.1f)",
                      ema_cpu_ms_, ema_parse_ms_, ema_vb_ms_, ema_tex_ms_, ema_rec_ms_);
        renderer_->DrawText(px + 16.0f, py + 132.0f, buf, 16.5f, text_hi, false);

        const auto& words = Words(interface_language_);
        auto line = [&](float y, Color color) {
            const float room = pw - 32;
            const float scale = std::min(1.f, room / std::max(1.f, renderer_->MeasureText(buf, 16.5f)));
            renderer_->DrawText(px + 16, py + y, buf, 16.5f * scale, color);
        };
        std::snprintf(buf, sizeof(buf), "GPU  %.1f ms   |   %u %s   |   %u %s",
                      ema_gpu_ms_, last_.draws, words.draws, last_.passes, words.passes);
        line(158, Color::Hex(0xFFC83D));
        if (last_.dm_packed_mib > 0u) {
            std::snprintf(buf, sizeof(buf), "VRAM %u MiB   |   DM %s %u MiB  (Z %u)",
                          last_.tex_vram_mib, words.free_memory, last_.dm_free_mib, last_.dm_packed_mib);
        } else {
            std::snprintf(buf, sizeof(buf), "VRAM %u MiB   |   DM %s %u MiB",
                          last_.tex_vram_mib, words.free_memory, last_.dm_free_mib);
        }
        line(184, text_sub);

        // Row 4: Live shader compilation indicator (helps users immediately recognize shader-compile hitches)
        const uint64_t now_ns = platform::NowNs();
        const bool compiling_now = (last_.shaders_compiling > 0u) || (now_ns <= shader_active_until_ns_);
        const Color shd_dot = compiling_now ? amber : Color::Hex(0x1EE08A, 0.85f);
        const Color shd_txt = compiling_now ? Color::Hex(0xFFC83D) : text_sub;
        renderer_->DrawRect(px + 16.0f, py + 214.0f, 8.0f, 8.0f, 4.0f, shd_dot);
        if (last_.shaders_compiling > 0u) {
            std::snprintf(buf, sizeof(buf), "SHADERS  Compiling (%u queued)   |   %u cached",
                          last_.shaders_compiling, last_.shaders_cached);
        } else if (compiling_now) {
            if (recent_shader_compiled_ > 0u) {
                std::snprintf(buf, sizeof(buf), "SHADERS  Compiling +%u (%.0f ms)   |   %u cached",
                              recent_shader_compiled_, recent_shader_ms_, last_.shaders_cached);
            } else {
                std::snprintf(buf, sizeof(buf), "SHADERS  Compiling (%.0f ms)   |   %u cached",
                              recent_shader_ms_, last_.shaders_cached);
            }
        } else {
            std::snprintf(buf, sizeof(buf), "SHADERS  Ready   |   %u cached", last_.shaders_cached);
        }
        {
            const float room = pw - 46.0f;
            const float scale = std::min(1.0f, room / std::max(1.0f, renderer_->MeasureText(buf, 16.0f)));
            renderer_->DrawText(px + 30.0f, py + 209.0f, buf, 16.0f * scale, shd_txt, compiling_now);
        }

        float foot_y = 238.0f;
        if (fg_active) {
            draw_fg_badge(px + 16.0f, py + 235.0f, 104.0f, 26.0f, 14.0f);
            std::snprintf(buf, sizeof(buf), "Base %.1f  ->  FG %.1f FPS  (Tgt %u)",
                          base_fps, gen_fps, fg_tgt);
            const float room = pw - 146.0f;
            const float scale = std::min(1.0f, room / std::max(1.0f, renderer_->MeasureText(buf, 16.0f, true)));
            renderer_->DrawText(px + 130.0f, py + 239.0f, buf, 16.0f * scale, fg_text, true);
            foot_y = 270.0f;
        }

        renderer_->DrawRect(px + 16, py + foot_y, pw - 32, 1, 0, Color::Hex(0x282D3F, .8f));
        renderer_->DrawText(px + 16, py + foot_y + 7.0f, "Mariachii", 13.5f, coral, true);
        DrawXCredit(*renderer_, px + 98, py + foot_y + 17.0f, 13.5f, text_hi);
        if (hotkey_ < 2) {
            std::snprintf(buf, sizeof(buf), "%s   %s", hotkey_ ? words.touchpad : "L3+R3", words.mode);
            renderer_->DrawText(px + pw - 16, py + foot_y + 7.0f, buf, 13.5f, text_sub, false, TextAlign::Right, 224);
        }
    }

    renderer_->RecordOverlayPass(cb, target_view, w, h, frame_slot);
}

} // namespace mariachii::ui
