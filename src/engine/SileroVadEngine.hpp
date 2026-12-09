#pragma once
#pragma execution_character_set("utf-8")

#include <cstddef>
#include <memory>
#include <string>

namespace LinguaAlpaca {

/**
 * @brief Silero VAD ONNX 语音活动检测引擎 (兼容 onnx-community/silero-vad v5 与 v4)
 *
 * 采用 PIMPL 隔离 ONNX Runtime 头文件。
 * - 加载 ONNX 模型后使用神经网路 RNN 状态流式推理 (每帧 512 采样点 = 32ms @ 16kHz)
 * - 未配置 ONNX 模型时可降级使用能量 RMS 估算，保障实时字幕在零额外配置下亦可运行
 */
class SileroVadEngine {
public:
    static constexpr size_t kWindowSamples16k = 512; // 32ms @ 16kHz
    static constexpr size_t kContextSamples16k = 64; // Silero v5 context prepending

    SileroVadEngine();
    ~SileroVadEngine();

    SileroVadEngine(const SileroVadEngine&) = delete;
    SileroVadEngine& operator=(const SileroVadEngine&) = delete;

    bool Initialize(const std::string& modelPath, int threads = 1);
    bool IsLoaded() const;
    void Unload();

    /// 重置 RNN 隐状态与上下文窗口（新会话开始或静音重置时调用）
    void ResetState();

    /**
     * @brief 检测单帧 512 采样点 (32ms @ 16kHz) 的人声概率 [0.0, 1.0]
     * 若模型未加载，则自动回退到 RMS 能量概率估算。
     */
    float ProcessChunk(const float* samples512, size_t numSamples, int sampleRate = 16000);

    /// 纯能量 RMS 估算人声概率（用于未加载 VAD 模型时的兜底降级与音量电平计算）
    static float ComputeRms(const float* samples, size_t numSamples);
    static float EstimateEnergySpeechProb(const float* samples, size_t numSamples);

    /// 路径解析：支持直接指定 .onnx 文件或包含 silero-vad onnx 的目录
    static std::string ResolveVadModelPath(const std::string& path);

    const std::string& GetModelPath() const { return m_modelPath; }
    const std::string& GetLastError() const { return m_lastError; }

private:
    std::string m_modelPath;
    std::string m_lastError;
    bool m_isLoaded{false};

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace LinguaAlpaca
