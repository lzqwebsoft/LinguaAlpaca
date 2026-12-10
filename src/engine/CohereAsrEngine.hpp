#pragma once
#pragma execution_character_set("utf-8")

#include "IAsrEngine.hpp"
#include <memory>
#include <string>
#include <vector>

namespace LinguaAlpaca {

/**
 * @brief Cohere Transcribe 2.0 Nano ONNX 语音识别引擎
 *
 * 兼容 Hugging Face `onnx-community/cohere-transcribe-2.0-nano-ONNX` 导出格式：
 * - FastConformer 声学编码器 (onnx/encoder_model*.onnx)
 * - 带 Self/Cross KV-Cache 的合并自回归解码器 (onnx/decoder_model_merged*.onnx)
 * - 纯 C++ NeMo 128-bin Slaney Log-Mel 前端与 tokenizer.json (SentencePiece + ByteFallback) 解码
 */
class CohereAsrEngine : public IAsrEngine {
public:
    struct ResolvedModelFiles {
        std::string rootDir;
        std::string encoderPath;
        std::string decoderPath;
        std::string tokenizerPath;
        std::string configPath;
        std::string preprocessorConfigPath;
        std::string variant; // "q4", "fp32", "q4f16", "int8", "quantized"
    };

    CohereAsrEngine();
    ~CohereAsrEngine() override;

    CohereAsrEngine(const CohereAsrEngine&) = delete;
    CohereAsrEngine& operator=(const CohereAsrEngine&) = delete;

    bool Initialize(const AsrConfig& config) override;
    bool IsLoaded() const override;
    void Unload() override;

    AsrResult Transcribe(const float* samples,
                         size_t numSamples,
                         int sampleRate = 16000,
                         const std::string& langHint = "auto") override;

    std::string GetEngineName() const override { return "Cohere-Transcribe-2.0-Nano-ONNX"; }
    std::string GetModelPath() const override { return m_modelPath; }
    std::string GetLastError() const override { return m_lastError; }

    /// 解析模型目录或单个 .onnx 文件，定位成对的编码器/解码器权重及 tokenizer.json / config.json
    static bool ResolveModelFiles(const std::string& path,
                                  ResolvedModelFiles& outFiles,
                                  std::string& outError);

    /// 计算 NeMo 128-bin Slaney Log-Mel 特征（输出形状: [numFrames, 128]）
    static bool ComputeMelFeatures(const float* pcm16k,
                                   size_t numSamples,
                                   std::vector<float>& outFeatures,
                                   int& outNumFrames,
                                   int nFft = 512,
                                   int winLength = 400,
                                   int hopLength = 160,
                                   int numMelBins = 128,
                                   float preemphasis = 0.97f);

    /// 解析 Hugging Face tokenizer.json 并还原 BPE / SentencePiece + ByteFallback 文本
    static std::string DecodeTokenIds(const std::vector<int64_t>& tokenIds,
                                      const std::vector<std::string>& idToToken,
                                      std::string& outDetectedLang);

    /// 解析编码器 word_boundary_logits ([1, frames, 2]) 为 10ms 精度词边界毫秒时间戳列表
    static std::vector<int64_t> ExtractWordBoundariesMs(const float* logits,
                                                        size_t numFrames,
                                                        float probThreshold = 0.45f,
                                                        int minDurationFrames = 6,
                                                        int frameShiftMs = 10);

    /// 将 LinguaAlpaca 语言提示规范化为 Cohere 支持的 14 语种代码（未知或 auto 返回空字符串 -> <|unklang|>）
    static std::string NormalizeLanguageHint(const std::string& langHint);

private:
    std::string m_modelPath;
    std::string m_lastError;
    int m_executionProvider{0};
    int m_threads{0};
    bool m_isLoaded{false};

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace LinguaAlpaca
