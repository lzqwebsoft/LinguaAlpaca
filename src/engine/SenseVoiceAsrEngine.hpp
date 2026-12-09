#pragma once
#pragma execution_character_set("utf-8")

#include "IAsrEngine.hpp"
#include <memory>
#include <string>
#include <vector>

namespace LinguaAlpaca {

/**
 * @brief SenseVoiceSmall ONNX 语音识别引擎 (兼容 haixuantao/SenseVoiceSmall-onnx 与 sherpa-onnx 包)
 *
 * 采用 PIMPL 隔离 ONNX Runtime 头文件，内置纯 C++ 16kHz 80-bin Log-Mel Fbank、
 * LFR (m=7, n=6) 堆叠、am.mvn CMVN 归一化及 CTC Greedy + SentencePiece 解码。
 */
class SenseVoiceAsrEngine : public IAsrEngine {
public:
    SenseVoiceAsrEngine();
    ~SenseVoiceAsrEngine() override;

    SenseVoiceAsrEngine(const SenseVoiceAsrEngine&) = delete;
    SenseVoiceAsrEngine& operator=(const SenseVoiceAsrEngine&) = delete;

    bool Initialize(const AsrConfig& config) override;
    bool IsLoaded() const override;
    void Unload() override;

    AsrResult Transcribe(const float* samples,
                         size_t numSamples,
                         int sampleRate = 16000,
                         const std::string& langHint = "auto") override;

    std::string GetEngineName() const override { return "SenseVoiceSmall-ONNX"; }
    std::string GetModelPath() const override { return m_modelPath; }
    std::string GetLastError() const override { return m_lastError; }

    /// 路径解析：支持直接指定 .onnx 文件或模型所在目录
    static std::string ResolveModelPath(const std::string& path);

    /// 解析 Kaldi/FunASR 格式 am.mvn 文件 (输出 560 维 AddShift 与 Rescale 向量)
    static bool ParseAmMvn(const std::string& mvnPath,
                           std::vector<float>& outAddShift,
                           std::vector<float>& outRescale);

    /// 加载 tokens.json 或 tokens.txt 词表
    static bool LoadVocab(const std::string& modelDir, std::vector<std::string>& outTokens);

    /// 简单线性重采样到 16kHz
    static std::vector<float> ResampleTo16k(const float* samples, size_t numSamples, int srcSampleRate);

    /// 计算 80-bin Log-Mel Fbank + LFR(7, 6) + CMVN 特征 (输出形状: [numLfrFrames, 560])
    static bool ComputeLfrFeatures(const float* pcm16k,
                                   size_t numSamples,
                                   const std::vector<float>& addShift,
                                   const std::vector<float>& rescale,
                                   std::vector<float>& outFeatures,
                                   int& outNumFrames);

    /// SenseVoice CTC token ID 序列解码（去重、去 blank、提取语种标签、还原 BPE 空格）
    static std::string DecodeCtcTokens(const std::vector<int>& tokenIds,
                                       const std::vector<std::string>& vocab,
                                       std::string& outDetectedLang);

    /// SenseVoice CTC 解码并同步输出每个词元在结果文本中的字节范围、真实音频毫秒时间戳与事件标签
    static std::string DecodeCtcTokensWithTimestamps(const std::vector<int>& tokenIds,
                                                     const std::vector<std::string>& vocab,
                                                     int prefixFrames,
                                                     int frameShiftMs,
                                                     std::string& outDetectedLang,
                                                     std::vector<AsrTokenSpan>& outSpans,
                                                     std::string* outDetectedEvent = nullptr);

    /// 将语言代码转换为 SenseVoice 语言条件 ID
    static int MapLanguageToId(const std::string& langHint);

private:
    std::string m_modelPath;
    std::string m_lastError;
    int m_executionProvider{0};
    int m_threads{0};
    bool m_useItn{true};
    bool m_isLoaded{false};

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace LinguaAlpaca
