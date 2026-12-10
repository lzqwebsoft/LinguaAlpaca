#pragma once
#pragma execution_character_set("utf-8")

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace LinguaAlpaca {

struct AsrConfig {
    std::string modelPath;
    int executionProvider{0}; // 0: CPU, 1: DirectML / CoreML
    int threads{0};           // 0: default (4)
    bool useItn{true};        // Inverse Text Normalization (punctuation & numbers)
};

struct AsrTokenSpan {
    size_t byteStart{0}; // 在 AsrResult::text 中的起始字节偏移
    size_t byteEnd{0};   // 在 AsrResult::text 中的结束字节偏移（开区间）
    int64_t startMs{0};  // 对应音频起始毫秒
    int64_t endMs{0};    // 对应音频结束毫秒
};

struct AsrResult {
    bool success{false};
    std::string text;
    std::string detectedLanguage; // e.g. "zh", "en", "ja", "ko", "yue", ""
    std::string detectedEvent;    // e.g. "Speech", "BGM", "Applause", "Laughter", ""
    std::string error;
    int64_t elapsedMs{0};
    std::vector<AsrTokenSpan> tokenSpans; // CTC 帧级词元时间戳（SenseVoice 使用）
    std::vector<int64_t> boundaryTimesMs; // 10ms 级词边界时间戳（Cohere word_boundary_logits 使用）
};

/**
 * @brief 通用离线语音识别 (ASR) 引擎抽象接口
 *
 * 通过统一接口解耦底层模型实现：
 * - 一期内置 SenseVoiceAsrEngine (SenseVoiceSmall ONNX, 极速单图 CTC)
 * - 后续可无缝扩展 WhisperAsrEngine (99 语种) / CohereAsrEngine (14 语种)
 */
class IAsrEngine {
public:
    virtual ~IAsrEngine() = default;

    virtual bool Initialize(const AsrConfig& config) = 0;
    virtual bool IsLoaded() const = 0;
    virtual void Unload() = 0;

    /**
     * @brief 对单声道 PCM 浮点音频 ([-1.0, 1.0]) 执行离线识别
     * @param samples    音频采样数据指针
     * @param numSamples 采样点数
     * @param sampleRate 采样率 (推荐 16000Hz，其他采样率内部自动重采样)
     * @param langHint   语种提示 ("auto", "zh", "en", "ja", "ko", "yue")
     */
    virtual AsrResult Transcribe(const float* samples,
                                 size_t numSamples,
                                 int sampleRate = 16000,
                                 const std::string& langHint = "auto") = 0;

    virtual std::string GetEngineName() const = 0;
    virtual std::string GetModelPath() const = 0;
    virtual std::string GetLastError() const = 0;
};

} // namespace LinguaAlpaca
