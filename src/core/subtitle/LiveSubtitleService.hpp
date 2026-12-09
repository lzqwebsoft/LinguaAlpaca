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
};

struct OfflineAudioSegment {
    size_t startSample{0};
    size_t endSample{0};
    int64_t startMs{0};
    int64_t endMs{0};
};

struct SubtitleSessionOptions {
    AudioCaptureSource audioSource{AudioCaptureSource::SystemOutput};
    LanguageCode sourceLang{LanguageCode::AutoDetect};
    LanguageCode targetLang{LanguageCode::Chinese};
    bool enableTranslation{true};
    float vadThreshold{0.45f};
    int silenceDurationMs{380};
    int softSilenceDurationMs{180}; // 连续讲话超过 softSegmentMs 后，遇到短气口即提前自然断句
    int softSegmentMs{3200};
    int maxSegmentMs{5000};
    int previewIntervalMs{800};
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

    /// 标点引导提前切句：若文本中已出现完整句末标点且后续已有新句内容，返回切分字节位置（否则返回 npos）
    static size_t FindSentenceSplitIndex(const std::string& text);

    /// 在目标切分比例附近搜索最低能量谷底，将音频裁剪点对齐到句间气口
    static size_t FindBestAudioCutPoint(const std::vector<float>& pcm16k, double targetRatio);

    /// 对整段 16kHz PCM 进行离线 VAD 语音切段，返回带精确起止毫秒的片段列表
    static std::vector<OfflineAudioSegment> SegmentAudioOffline(const std::vector<float>& pcm16k,
                                                                SileroVadEngine* vadEngine,
                                                                float vadThreshold = 0.45f,
                                                                int silenceDurationMs = 500,
                                                                int maxSegmentMs = 14000);

    /// 格式化毫秒为 "HH:MM:SS"
    static std::string FormatMsClock(int64_t ms);

private:
    void WorkerLoop();
    void ProcessVadChunk(const float* chunk512,
                         std::deque<std::vector<float>>& preRoll,
                         std::vector<float>& speechBuf,
                         bool& inSpeech,
                         int& silenceMs,
                         int& msSincePreview,
                         uint64_t& currentSegId);
    void FinalizeSegment(uint64_t segId, std::vector<float> audioData, bool isFinal);
    bool TryPreviewOrPunctuationSplit(uint64_t& currentSegId, std::vector<float>& speechBuf);
    void EmitRecognizedSegment(uint64_t segId,
                               const std::string& text,
                               const std::string& detectedLang,
                               int64_t elapsedMs,
                               bool isFinal,
                               const SubtitleSessionOptions& opts);
    void DispatchTranslation(SubtitleSegment seg);

    void NotifySubtitle(const SubtitleSegment& seg);
    void NotifyLevel(float level);
    void NotifyState(bool running, const std::string& msg);
    static std::string CurrentTimeString();
    static bool IsSameLanguage(const std::string& detectedLang, LanguageCode targetLang);

    std::shared_ptr<ModelManager> m_modelManager;
    std::unique_ptr<AudioCaptureService> m_audioCapture;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_isFileMode{false};
    std::atomic<bool> m_stopRequested{false};
    std::thread m_workerThread;

    // 音频 PCM 缓冲队列
    std::mutex m_audioMutex;
    std::condition_variable m_audioCv;
    std::vector<float> m_pendingPcm;

    // 运行期会话参数
    mutable std::mutex m_optMutex;
    SubtitleSessionOptions m_options;
    std::atomic<uint64_t> m_nextSegmentId{1};
    std::atomic<uint64_t> m_latestTransSegId{0};
    std::mutex m_transCancelMutex;
    std::shared_ptr<std::atomic<bool>> m_activeTransCancel;
    std::chrono::steady_clock::time_point m_lastLevelEmit{};

    // 观察者列表
    mutable std::mutex m_listenerMutex;
    size_t m_nextListenerId{1};
    std::vector<std::pair<size_t, SubtitleUpdateCallback>> m_subtitleListeners;
    std::vector<std::pair<size_t, AudioLevelCallback>> m_levelListeners;
    std::vector<std::pair<size_t, SubtitleStateCallback>> m_stateListeners;
};

} // namespace LinguaAlpaca
