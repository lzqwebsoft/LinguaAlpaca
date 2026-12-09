#pragma once
#pragma execution_character_set("utf-8")

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace LinguaAlpaca {

enum class AudioCaptureSource {
    SystemOutput = 0, // 捕获电脑系统外放音频 (macOS ScreenCaptureKit / Windows WASAPI Loopback)
    Microphone = 1    // 捕获麦克风输入 (macOS AVAudioEngine / Windows WASAPI Capture)
};

using AudioPcmCallback = std::function<void(const float* samples16k, size_t numSamples)>;
using AudioErrorCallback = std::function<void(const std::string& errorMsg)>;

/**
 * @brief 跨平台系统外放/麦克风音频采集服务
 *
 * 统一输出 16kHz 单声道 Float32 PCM ([-1.0, 1.0])，供 Silero VAD 与 ASR 引擎直接消费。
 */
class AudioCaptureService {
public:
    AudioCaptureService();
    ~AudioCaptureService();

    AudioCaptureService(const AudioCaptureService&) = delete;
    AudioCaptureService& operator=(const AudioCaptureService&) = delete;

    bool Start(AudioCaptureSource source,
               AudioPcmCallback onPcm,
               AudioErrorCallback onError = nullptr);
    void Stop();
    bool IsRunning() const { return m_running.load(std::memory_order_acquire); }
    AudioCaptureSource GetSource() const { return m_source; }

    /// 系统外放音频捕获权限检测（Windows 恒为 true；macOS 检测 ScreenCapture 权限）
    static bool HasSystemAudioPermission();

    /// 引导/请求打开系统音频录制权限设置（macOS 跳转系统设置 -> 屏幕与系统音频录制）
    static void RequestOrOpenSystemAudioPermission();

private:
    std::atomic<bool> m_running{false};
    AudioCaptureSource m_source{AudioCaptureSource::SystemOutput};

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace LinguaAlpaca
