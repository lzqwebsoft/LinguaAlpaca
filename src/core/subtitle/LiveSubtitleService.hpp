#pragma once
#pragma execution_character_set("utf-8")

#include "core/ModelManager.hpp"
#include "core/Types.hpp"
#include "core/audio/AudioCaptureService.hpp"
#include "engine/IAsrEngine.hpp"
#include "engine/SileroVadEngine.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace LinguaAlpaca {

struct SubtitleSegment {
    uint64_t id{0};
    bool isFinal{false};
    std::string timestamp;      // "HH:MM:SS"
    int64_t startMs{-1};        // 音频文件转写时的精确起始毫秒（实时模式为 -1）
    int64_t endMs{-1};          // 音频文件转写时的精确结束毫秒（实时模式为 -1）
    std::string sourceText;
    std::string translatedText;
    std::string detectedLang;
    int64_t asrElapsedMs{0};
    bool translationSkipped{false};   // 当识别语种与目标语种一致或已关闭翻译时为 true
    bool isTranslationPartial{false}; // 流式译文中间增量帧（悬浮窗实时刷新，历史文本框仅在定稿时写入）
};

struct OfflineAudioSegment {
    size_t startSample{0};
    size_t endSample{0};
    int64_t startMs{0};
    int64_t endMs{0};
};

struct TimedTextSentence {
    std::string text;
    int64_t startMs{0};
    int64_t endMs{0};
};

struct SubtitleSessionOptions {
    AudioCaptureSource audioSource{AudioCaptureSource::SystemOutput};
    LanguageCode sourceLang{LanguageCode::AutoDetect};
    LanguageCode targetLang{LanguageCode::Chinese};
    bool enableTranslation{true};
    float vadThreshold{0.45f};
    int silenceDurationMs{360};
    int softSilenceDurationMs{160}; // 连续讲话超过 softSegmentMs 后，遇到短气口即提前自然断句
    int softSegmentMs{2800};
    int maxSegmentMs{5500};
    int previewIntervalMs{480};
};

using SubtitleUpdateCallback = std::function<void(const SubtitleSegment& seg)>;
using AudioLevelCallback = std::function<void(float rmsLevel)>;
using SubtitleStateCallback = std::function<void(bool running, const std::string& statusMsg)>;
using FileProgressCallback = std::function<void(float progress, int64_t processedMs, int64_t totalMs,
                                                size_t doneSegments, size_t totalSegments,
                                                const std::string& stageMsg)>;

/**
 * @brief 实时语音识别与双语翻译字幕编排服务
 *
 * 串联 AudioCaptureService -> SileroVadEngine (ONNX/能量降级) -> IAsrEngine (SenseVoiceSmall)
 * -> ModelManager (Hy-MT3 翻译)，通过观察者回调向 SubtitleView 与 SubtitleOverlayFrame 同步分发字幕。
 */
class LiveSubtitleService {
public:
    explicit LiveSubtitleService(std::shared_ptr<ModelManager> modelManager);
    ~LiveSubtitleService();

    LiveSubtitleService(const LiveSubtitleService&) = delete;
    LiveSubtitleService& operator=(const LiveSubtitleService&) = delete;

    /// 启动/停止实时字幕监听（停止后彻底释放采集流与后台线程，进入 0% CPU 休眠）
    bool Start(const SubtitleSessionOptions& options);
    /// 启动本地音频/视频文件离线转写（复用 Silero VAD + SenseVoice + Hy-MT3，可随时 Stop() 取消）
    bool StartFileTranscription(const std::string& filePath,
                                const SubtitleSessionOptions& options,
                                FileProgressCallback onProgress = nullptr);
    void Stop();
    bool IsRunning() const { return m_running.load(std::memory_order_acquire); }
    bool IsFileMode() const { return m_isFileMode.load(std::memory_order_acquire); }

    /// 运行时动态更新语言与翻译开关（无需重启音频流；关闭翻译时会立即取消进行中的翻译任务）
    void UpdateLiveOptions(LanguageCode sourceLang, LanguageCode targetLang, bool enableTranslation);
    void SetTargetLanguage(LanguageCode targetLang);
    void SetTranslationEnabled(bool enabled);

    /// 订阅/注销实时字幕、音量电平与运行状态事件（支持多视图同时监听）
    size_t AddSubtitleListener(SubtitleUpdateCallback cb);
    void RemoveSubtitleListener(size_t id);

    size_t AddLevelListener(AudioLevelCallback cb);
    void RemoveLevelListener(size_t id);

    size_t AddStateListener(SubtitleStateCallback cb);
    void RemoveStateListener(size_t id);

    /// 离线推送一段 16kHz PCM 进行分句与识别测试（供单元测试验证完整流水线）
    std::vector<SubtitleSegment> ProcessOfflinePcm(const std::vector<float>& pcm16k,
                                                   const SubtitleSessionOptions& options);

    /// 标点引导提前切句：若文本中已出现完整句末标点（长句时可放宽至从句逗号/分号或连词前）且后续已有新句内容，返回切分字节位置
    static size_t FindSentenceSplitIndex(const std::string& text,
                                         bool allowClauseSplit = false,
                                         bool allowConjunctionSplit = false);

    /// 检测英文/中文文本末尾是否停在悬空功能词或否定词（如 not/don't/the/不/没有/因为），避免半截语法结构误译
    static bool EndsWithDanglingWord(const std::string& text);

    /// 跨句边界重叠词去重：若新句开头与上一条定稿句末尾完全重复（连读切点轻微偏前导致），自动剥离重复前缀
    static std::string StripBoundaryOverlap(const std::string& prevFinalText, const std::string& curText);

    /// 计算两段 UTF-8 文本的最长公共前缀字节长度（LocalAgreement-2 稳定前缀判定，不截断多字节字符）
    static size_t ComputeCommonPrefixLen(const std::string& a, const std::string& b);

    /// 生成翻译缓存归一化 Key（区分目标语种，忽略首尾空白、多余空格与末尾标点差异）
    static std::string NormalizeTranslationCacheKey(const std::string& text, LanguageCode targetLang);

    /// 在目标切分比例附近搜索最低能量谷底，将音频裁剪点对齐到句间气口
    static size_t FindBestAudioCutPoint(const std::vector<float>& pcm16k, double targetRatio);

    /// 优先利用 SenseVoice CTC 词元时间戳定位句间间隙；无 CTC 时间戳时优先对齐 Cohere 10ms 词边界，最后回退比例估算
    static size_t FindBestAudioCutPointWithSpans(const std::vector<float>& pcm16k,
                                                 size_t splitBytePos,
                                                 size_t totalTextBytes,
                                                 const std::vector<AsrTokenSpan>& spans,
                                                 const std::vector<int64_t>& boundaryTimesMs = {});

    /// 在音频尾部指定窗口内搜索最低能量谷底，供超长语句无缝衔接切分使用，避免拦腰截断单词
    static size_t FindTailEnergyValley(const std::vector<float>& pcm16k, size_t searchTailSamples);

    /// 对整段 16kHz PCM 进行离线 VAD 语音切段，返回带精确起止毫秒的片段列表
    static std::vector<OfflineAudioSegment> SegmentAudioOffline(const std::vector<float>& pcm16k,
                                                                SileroVadEngine* vadEngine,
                                                                float vadThreshold = 0.45f,
                                                                int silenceDurationMs = 500,
                                                                int maxSegmentMs = 14000);

    /// 官方 SenseVoice merge_vad 策略：将相邻过碎短段合并为完整上下文大段（默认上限 14s），大幅提升识别与标点准确率
    static std::vector<OfflineAudioSegment> MergeOfflineSegments(const std::vector<OfflineAudioSegment>& segments,
                                                                 int maxMergedDurationMs = 14000,
                                                                 int maxGapMs = 1200);

    /// 利用 CTC 词元时间戳将 merge_vad 大段识别出的多句文本重新拆分为带精准起止毫秒的独立字幕条
    static std::vector<TimedTextSentence> SplitRecognizedTextByTimestamps(const std::string& text,
                                                                          const std::vector<AsrTokenSpan>& spans,
                                                                          int64_t segmentStartMs,
                                                                          int64_t segmentEndMs);

    /// 格式化毫秒为 "HH:MM:SS"
    static std::string FormatMsClock(int64_t ms);

    /// 判断识别结果与目标翻译语言是否为同语种（同语种时直接跳过 LLM 翻译以节约算力）
    static bool ShouldSkipTranslation(const std::string& detectedLang,
                                      const std::string& sourceText,
                                      LanguageCode configuredSourceLang,
                                      LanguageCode targetLang);

private:
    struct PreviewJob {
        uint64_t segId{0};
        uint64_t startStreamSample{0};
        std::vector<float> audio;
    };

    struct FinalJob {
        uint64_t segId{0};
        std::vector<float> audio;
    };

    struct PendingTrim {
        bool active{false};
        uint64_t targetSegId{0};
        uint64_t absoluteCutSample{0};
        uint64_t newSegId{0};
    };

    void WorkerLoop();
    void AsrWorkerLoop();
    void EnqueuePreviewJob(uint64_t segId, uint64_t startStreamSample, const std::vector<float>& audio);
    void EnqueueFinalJob(uint64_t segId, std::vector<float> audio);
    void ProcessPreviewJobAsync(PreviewJob job);
    void ProcessVadChunk(const float* chunk512,
                         std::deque<std::vector<float>>& preRoll,
                         std::vector<float>& speechBuf,
                         bool& inSpeech,
                         int& silenceMs,
                         int& msSincePreview,
                         uint64_t& currentSegId,
                         uint64_t& speechStartStreamSample,
                         bool asyncAsr,
                         size_t pendingAudioSamples);
    void FinalizeSegment(uint64_t segId, std::vector<float> audioData, bool isFinal);
    bool TryPreviewOrPunctuationSplit(uint64_t& currentSegId, std::vector<float>& speechBuf);
    void EmitRecognizedSegment(uint64_t segId,
                               const std::string& text,
                               const std::string& detectedLang,
                               int64_t elapsedMs,
                               bool isFinal,
                               const SubtitleSessionOptions& opts);
    void DispatchTranslation(SubtitleSegment seg, bool isDraft = false);

    std::string ResolveAsrLangHint(const IAsrEngine* asrEngine,
                                   const SubtitleSessionOptions& opts,
                                   size_t audioSamples,
                                   bool isFinal);
    void RecordDetectedLangForCohere(const IAsrEngine* asrEngine,
                                     const std::string& detectedLang,
                                     size_t audioSamples,
                                     bool isFinal);
    void NotifySubtitle(const SubtitleSegment& seg);
    void NotifyLevel(float level);
    void NotifyState(bool running, const std::string& msg);
    bool LookupTranslationCache(const std::string& key, std::string& outTranslated) const;
    void StoreTranslationCache(const std::string& key, const std::string& translated);
    static std::string CurrentTimeString();
    static bool IsSameLanguage(const std::string& detectedLang, LanguageCode targetLang);

    std::shared_ptr<ModelManager> m_modelManager;
    std::unique_ptr<AudioCaptureService> m_audioCapture;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_isFileMode{false};
    std::atomic<bool> m_stopRequested{false};
    std::thread m_workerThread; // VAD 实时采集消费线程（轻量零阻塞）
    std::thread m_asrThread;    // ASR 异步推理线程（优先定稿 + Latest-Only 预览）

    // 音频 PCM 缓冲队列（带读游标，避免每 32ms 头部 erase 引发 O(N) memmove）
    std::mutex m_audioMutex;
    std::condition_variable m_audioCv;
    std::vector<float> m_pendingPcm;
    size_t m_pendingReadPos{0};

    // 异步 ASR 调度队列（Final 优先队列 + Latest-Only 单槽预览快照）
    std::mutex m_asrMutex;
    std::condition_variable m_asrCv;
    std::deque<FinalJob> m_finalQueue;
    bool m_hasLatestPreview{false};
    PreviewJob m_latestPreviewJob;
    std::atomic<uint64_t> m_latestFinalizedSegId{0};
    uint64_t m_lastEmittedDraftSegId{0};
    std::string m_lastEmittedDraftText;
    mutable std::mutex m_lastFinalTextMutex;
    uint64_t m_lastFinalizedTextSegId{0};
    std::string m_lastFinalizedText;

    // Cohere 专属短片段语种惯性缓存（仅 Cohere 引擎在 AutoDetect 模式下生效，不影响 SenseVoiceSmall）
    mutable std::mutex m_stickyLangMutex;
    std::string m_stickyCohereLang;
    int m_cohereFinalCountSinceProbe{0};

    // ASR 标点切句后通知 VAD 线程无缝裁剪 speechBuf 的跨线程指令
    std::mutex m_trimMutex;
    PendingTrim m_pendingTrim;

    // 运行期会话参数
    mutable std::mutex m_optMutex;
    SubtitleSessionOptions m_options;
    std::atomic<uint64_t> m_nextSegmentId{1};
    std::atomic<uint64_t> m_latestTransSegId{0};
    std::atomic<bool> m_translationInFlight{false};
    std::atomic<bool> m_inFlightIsFinal{false};
    std::mutex m_draftTransMutex;
    uint64_t m_lastDraftTransSegId{0};
    size_t m_lastDraftTransLen{0};
    uint64_t m_prevDraftStableSegId{0};
    std::string m_prevDraftStableText;
    std::chrono::steady_clock::time_point m_lastDraftTransTime{};
    std::chrono::steady_clock::time_point m_inFlightStartTime{};
    std::mutex m_transCancelMutex;
    std::shared_ptr<std::atomic<bool>> m_activeTransCancel;
    mutable std::mutex m_transCacheMutex;
    std::deque<std::pair<std::string, std::string>> m_transCache; // 轻量 LRU 翻译缓存 (上限 32 条)
    std::chrono::steady_clock::time_point m_lastLevelEmit{};

    // 观察者列表
    mutable std::mutex m_listenerMutex;
    size_t m_nextListenerId{1};
    std::vector<std::pair<size_t, SubtitleUpdateCallback>> m_subtitleListeners;
    std::vector<std::pair<size_t, AudioLevelCallback>> m_levelListeners;
    std::vector<std::pair<size_t, SubtitleStateCallback>> m_stateListeners;
};

} // namespace LinguaAlpaca
