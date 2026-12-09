#pragma execution_character_set("utf-8")
#include "LiveSubtitleService.hpp"
#include "core/I18n.hpp"
#include "core/Logger.hpp"
#include "core/audio/AudioFileDecoder.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <limits>
#include <sstream>

namespace LinguaAlpaca {

namespace {
constexpr size_t kVadChunkSamples = SileroVadEngine::kWindowSamples16k; // 512 samples = 32 ms @ 16kHz
constexpr int kChunkMs = 32;
constexpr size_t kPreRollChunks = 8; // ~256 ms pre-roll
constexpr size_t kMinSpeechSamples = 16000 / 4; // 250 ms minimum speech segment
} // namespace

LiveSubtitleService::LiveSubtitleService(std::shared_ptr<ModelManager> modelManager)
    : m_modelManager(std::move(modelManager))
    , m_audioCapture(std::make_unique<AudioCaptureService>()) {
}

LiveSubtitleService::~LiveSubtitleService() {
    Stop();
}

std::string LiveSubtitleService::CurrentTimeString() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
#ifdef _WIN32
    localtime_s(&tmBuf, &t);
#else
    localtime_r(&t, &tmBuf);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tmBuf, "%H:%M:%S");
    return oss.str();
}

bool LiveSubtitleService::IsSameLanguage(const std::string& detectedLang, LanguageCode targetLang) {
    if (detectedLang.empty()) return false;
    std::string targetCode = LanguageHelper::GetCodeName(targetLang);
    if (detectedLang == targetCode) return true;
    if (detectedLang == "zh" && (targetCode == "zh" || targetCode == "zh-Hant")) return true;
    return false;
}

bool LiveSubtitleService::Start(const SubtitleSessionOptions& options) {
    Stop();

    if (!m_modelManager) {
        NotifyState(false, TR_STD("subtitle.err.manager_uninit"));
        return false;
    }

    auto asrEngine = m_modelManager->GetAsrEngine();
    auto cfgMgr = m_modelManager->GetConfigManager();
    if (!asrEngine || !cfgMgr) {
        NotifyState(false, TR_STD("subtitle.err.asr_unconfigured"));
        return false;
    }

    auto cfg = cfgMgr->GetConfig();
    if (!asrEngine->IsLoaded()) {
        AsrConfig asrCfg;
        asrCfg.modelPath = cfg.asrModelPath;
        asrCfg.executionProvider = cfg.asrExecutionProvider;
        asrCfg.threads = cfg.asrThreads;
        asrCfg.useItn = true;
        if (!asrEngine->Initialize(asrCfg)) {
            NotifyState(false, TR_FMT_STD("subtitle.err.asr_load_failed", asrEngine->GetLastError()));
            return false;
        }
    }

    // 按需初始化 Silero VAD（若未配置或路径无效，静默降级至能量 VAD，不阻塞主功能）
    auto vadEngine = m_modelManager->GetVadEngine();
    if (vadEngine) {
        if (!cfg.vadModelPath.empty() && (!vadEngine->IsLoaded() || vadEngine->GetModelPath() != SileroVadEngine::ResolveVadModelPath(cfg.vadModelPath))) {
            vadEngine->Initialize(cfg.vadModelPath, 1);
        }
        vadEngine->ResetState();
    }

    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        m_options = options;
    }

    // 若开启翻译，提前异步预热本地翻译大模型
    if (options.enableTranslation) {
        m_modelManager->EnsureModelAsync(TargetModelType::Translation);
    }

    {
        std::lock_guard<std::mutex> lock(m_transCancelMutex);
        if (m_activeTransCancel) {
            m_activeTransCancel->store(true, std::memory_order_release);
            m_activeTransCancel.reset();
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_audioMutex);
        m_pendingPcm.clear();
    }

    m_stopRequested.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_workerThread = std::thread(&LiveSubtitleService::WorkerLoop, this);

    bool started = m_audioCapture->Start(
        options.audioSource,
        [this](const float* samples, size_t count) {
            if (!m_running.load(std::memory_order_acquire) || !samples || count == 0) return;

            // 限频上报音量电平 (~20Hz)
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastLevelEmit).count() >= 50) {
                m_lastLevelEmit = now;
                float rms = SileroVadEngine::ComputeRms(samples, count);
                // 视觉非线性放大，让正常人声在 [0.1, 0.9] 区间有清晰律动
                float displayLevel = std::clamp(std::sqrt(rms * 8.0f), 0.0f, 1.0f);
                NotifyLevel(displayLevel);
            }

            {
                std::lock_guard<std::mutex> lock(m_audioMutex);
                // 防止极端阻塞时内存无限增长（上限 15 秒）
                if (m_pendingPcm.size() < 16000 * 15) {
                    m_pendingPcm.insert(m_pendingPcm.end(), samples, samples + count);
                }
            }
            m_audioCv.notify_one();
        },
        [this](const std::string& errMsg) {
            LOG_ERROR("LiveSubtitleService", "Audio capture error: " + errMsg);
            NotifyState(false, errMsg);
        });

    if (!started) {
        Stop();
        return false;
    }

    NotifyState(true, TR_STD("subtitle.status.listening"));
    LOG_INFO("LiveSubtitleService", "Live subtitle session started.");
    return true;
}

std::string LiveSubtitleService::FormatMsClock(int64_t ms) {
    if (ms < 0) ms = 0;
    int64_t totalSec = ms / 1000;
    int h = static_cast<int>(totalSec / 3600);
    int m = static_cast<int>((totalSec % 3600) / 60);
    int s = static_cast<int>(totalSec % 60);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", h, m, s);
    return buf;
}

std::vector<OfflineAudioSegment> LiveSubtitleService::SegmentAudioOffline(const std::vector<float>& pcm16k,
                                                                          SileroVadEngine* vadEngine,
                                                                          float vadThreshold,
                                                                          int silenceDurationMs,
                                                                          int maxSegmentMs) {
    std::vector<OfflineAudioSegment> segments;
    if (pcm16k.size() < kMinSpeechSamples) {
        return segments;
    }

    if (vadEngine) {
        vadEngine->ResetState();
    }

    constexpr size_t kPreRollSamples = kPreRollChunks * kVadChunkSamples; // 256ms
    bool inSpeech = false;
    size_t segStartSample = 0;
    int silenceMs = 0;

    for (size_t offset = 0; offset + kVadChunkSamples <= pcm16k.size(); offset += kVadChunkSamples) {
        float prob = vadEngine
            ? vadEngine->ProcessChunk(pcm16k.data() + offset, kVadChunkSamples, 16000)
            : SileroVadEngine::EstimateEnergySpeechProb(pcm16k.data() + offset, kVadChunkSamples);
        bool isSpeech = (prob >= vadThreshold);

        if (!inSpeech) {
            if (isSpeech) {
                inSpeech = true;
                silenceMs = 0;
                segStartSample = (offset > kPreRollSamples) ? (offset - kPreRollSamples) : 0;
            }
        } else {
            if (isSpeech) {
                silenceMs = 0;
            } else {
                silenceMs += kChunkMs;
            }

            size_t curEnd = offset + kVadChunkSamples;
            int durMs = static_cast<int>(((curEnd - segStartSample) * 1000ULL) / 16000ULL);
            bool hitPause = (silenceMs >= silenceDurationMs);
            bool hitSoftPause = (durMs >= 8000 && silenceMs >= 200);
            bool hitMax = (durMs >= maxSegmentMs);

            if (hitPause || hitSoftPause || hitMax) {
                if (curEnd - segStartSample >= kMinSpeechSamples) {
                    OfflineAudioSegment seg;
                    seg.startSample = segStartSample;
                    seg.endSample = curEnd;
                    seg.startMs = static_cast<int64_t>((seg.startSample * 1000ULL) / 16000ULL);
                    seg.endMs = static_cast<int64_t>((seg.endSample * 1000ULL) / 16000ULL);
                    segments.push_back(seg);
                }
                inSpeech = false;
                silenceMs = 0;
            }
        }
    }

    if (inSpeech && pcm16k.size() - segStartSample >= kMinSpeechSamples) {
        OfflineAudioSegment seg;
        seg.startSample = segStartSample;
        seg.endSample = pcm16k.size();
        seg.startMs = static_cast<int64_t>((seg.startSample * 1000ULL) / 16000ULL);
        seg.endMs = static_cast<int64_t>((seg.endSample * 1000ULL) / 16000ULL);
        segments.push_back(seg);
    }

    return segments;
}

bool LiveSubtitleService::StartFileTranscription(const std::string& filePath,
                                                 const SubtitleSessionOptions& options,
                                                 FileProgressCallback onProgress) {
    // 无论上次任务是运行中还是已自然结束（m_workerThread 仍为 joinable），都必须先 Stop() 回收旧线程
    Stop();

    if (!m_modelManager) {
        NotifyState(false, TR_STD("subtitle.err.manager_uninit"));
        return false;
    }

    auto asrEngine = m_modelManager->GetAsrEngine();
    if (!asrEngine || !asrEngine->IsLoaded()) {
        auto cfg = m_modelManager->GetConfigManager() ? m_modelManager->GetConfigManager()->GetConfig() : AppConfig{};
        std::string resolvedAsr = SenseVoiceAsrEngine::ResolveModelPath(cfg.asrModelPath);
        if (resolvedAsr.empty()) {
            NotifyState(false, TR_STD("subtitle.err.asr_unconfigured"));
            return false;
        }
        AsrConfig asrCfg;
        asrCfg.modelPath = resolvedAsr;
        asrCfg.executionProvider = cfg.asrExecutionProvider;
        asrCfg.threads = cfg.asrThreads;
        asrCfg.useItn = true;
        if (!asrEngine->Initialize(asrCfg)) {
            NotifyState(false, TR_FMT_STD("subtitle.err.asr_load_failed", asrEngine->GetLastError()));
            return false;
        }
    }

    auto vadEngine = m_modelManager->GetVadEngine();
    if (vadEngine && !vadEngine->IsLoaded()) {
        auto cfg = m_modelManager->GetConfigManager() ? m_modelManager->GetConfigManager()->GetConfig() : AppConfig{};
        std::string resolvedVad = SileroVadEngine::ResolveVadModelPath(cfg.vadModelPath);
        if (!resolvedVad.empty()) {
            vadEngine->Initialize(resolvedVad, 1);
        }
    }

    if (options.enableTranslation) {
        auto transStatus = m_modelManager->GetHealthStatus(TargetModelType::Translation);
        if (transStatus.state == ServerHealthState::Offline) {
            m_modelManager->EnsureModelAsync(TargetModelType::Translation);
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        m_options = options;
    }

    m_stopRequested.store(false, std::memory_order_release);
    m_isFileMode.store(true, std::memory_order_release);
    m_running.store(true, std::memory_order_release);

    NotifyState(true, TR_STD("subtitle.file.status_decoding"));

    m_workerThread = std::thread([this, filePath, onProgress]() {
        auto emitProgress = [&](float prog, int64_t procMs, int64_t totalMs,
                                size_t doneCnt, size_t totalCnt, const std::string& msg) {
            if (onProgress) {
                onProgress(prog, procMs, totalMs, doneCnt, totalCnt, msg);
            }
        };

        emitProgress(0.02f, 0, 0, 0, 0, TR_STD("subtitle.file.status_decoding"));
        DecodedAudio decoded = AudioFileDecoder::DecodeTo16kMono(filePath);
        if (m_stopRequested.load(std::memory_order_acquire)) {
            m_running.store(false, std::memory_order_release);
            m_isFileMode.store(false, std::memory_order_release);
            NotifyState(false, TR_STD("subtitle.file.status_cancelled"));
            return;
        }

        if (!decoded.success || decoded.pcm16k.empty()) {
            m_running.store(false, std::memory_order_release);
            m_isFileMode.store(false, std::memory_order_release);
            NotifyState(false, TR_FMT_STD("subtitle.file.err_decode", decoded.error));
            return;
        }

        emitProgress(0.08f, 0, decoded.durationMs, 0, 0, TR_STD("subtitle.file.status_segmenting"));
        auto vad = m_modelManager ? m_modelManager->GetVadEngine() : nullptr;
        auto segs = SegmentAudioOffline(decoded.pcm16k, vad.get(), 0.45f, 500, 14000);
        if (segs.empty()) {
            constexpr size_t kFallbackStep = 16000 * 10;
            for (size_t pos = 0; pos < decoded.pcm16k.size(); pos += kFallbackStep) {
                size_t end = std::min(decoded.pcm16k.size(), pos + kFallbackStep);
                if (end - pos >= kMinSpeechSamples) {
                    OfflineAudioSegment s;
                    s.startSample = pos;
                    s.endSample = end;
                    s.startMs = static_cast<int64_t>((pos * 1000ULL) / 16000ULL);
                    s.endMs = static_cast<int64_t>((end * 1000ULL) / 16000ULL);
                    segs.push_back(s);
                }
            }
        }

        auto asr = m_modelManager ? m_modelManager->GetAsrEngine() : nullptr;
        const size_t totalSegs = segs.size();
        size_t emittedCount = 0;

        for (size_t i = 0; i < totalSegs; ++i) {
            if (m_stopRequested.load(std::memory_order_acquire)) {
                break;
            }

            SubtitleSessionOptions opts;
            {
                std::lock_guard<std::mutex> lock(m_optMutex);
                opts = m_options;
            }

            const auto& span = segs[i];
            float progress = 0.10f + 0.90f * (static_cast<float>(i) / static_cast<float>(std::max<size_t>(1, totalSegs)));
            emitProgress(progress, span.startMs, decoded.durationMs, i, totalSegs,
                         TR_FMT_STD("subtitle.file.status_processing",
                                    FormatMsClock(span.startMs), FormatMsClock(span.endMs)));

            if (!asr || !asr->IsLoaded()) break;

            std::string langHint = LanguageHelper::GetCodeName(opts.sourceLang);
            AsrResult r = asr->Transcribe(decoded.pcm16k.data() + span.startSample,
                                          span.endSample - span.startSample,
                                          16000, langHint);
            if (m_stopRequested.load(std::memory_order_acquire)) {
                break;
            }

            if (!r.success || r.text.empty()) {
                continue;
            }

            SubtitleSegment seg;
            seg.id = m_nextSegmentId.fetch_add(1, std::memory_order_relaxed);
            seg.isFinal = true;
            seg.startMs = span.startMs;
            seg.endMs = span.endMs;
            seg.timestamp = FormatMsClock(span.startMs);
            seg.sourceText = r.text;
            seg.detectedLang = r.detectedLanguage;
            seg.asrElapsedMs = r.elapsedMs;

            NotifySubtitle(seg);
            ++emittedCount;

            if (opts.enableTranslation && !IsSameLanguage(seg.detectedLang, opts.targetLang)) {
                auto health = m_modelManager->GetHealthStatus(TargetModelType::Translation);
                if (health.state == ServerHealthState::Ready) {
                    LanguageCode srcCode = opts.sourceLang;
                    if (srcCode == LanguageCode::AutoDetect && !seg.detectedLang.empty()) {
                        srcCode = LanguageHelper::FromCodeName(seg.detectedLang);
                    }

                    auto cancelToken = std::make_shared<std::atomic<bool>>(false);
                    {
                        std::lock_guard<std::mutex> lock(m_transCancelMutex);
                        m_activeTransCancel = cancelToken;
                    }

                    std::mutex doneMtx;
                    std::condition_variable doneCv;
                    bool transDone = false;
                    std::string translated;

                    TranslationTask task(seg.sourceText, srcCode, opts.targetLang);
                    m_modelManager->ExecuteTranslationStream(
                        task,
                        nullptr,
                        [&](bool ok, const std::string& fullText, const std::string&) {
                            {
                                std::lock_guard<std::mutex> lk(doneMtx);
                                if (ok && !fullText.empty()) {
                                    translated = fullText;
                                }
                                transDone = true;
                            }
                            doneCv.notify_one();
                        },
                        cancelToken);

                    std::unique_lock<std::mutex> lk(doneMtx);
                    doneCv.wait_for(lk, std::chrono::seconds(30), [&]() {
                        return transDone || m_stopRequested.load(std::memory_order_acquire);
                    });

                    if (!m_stopRequested.load(std::memory_order_acquire) && !translated.empty()) {
                        seg.translatedText = translated;
                        NotifySubtitle(seg);
                    }
                }
            }
        }

        bool cancelled = m_stopRequested.load(std::memory_order_acquire);
        m_running.store(false, std::memory_order_release);
        m_isFileMode.store(false, std::memory_order_release);

        if (cancelled) {
            NotifyState(false, TR_STD("subtitle.file.status_cancelled"));
        } else {
            emitProgress(1.0f, decoded.durationMs, decoded.durationMs, totalSegs, totalSegs,
                         TR_FMT_STD("subtitle.file.status_done", emittedCount));
            NotifyState(false, TR_FMT_STD("subtitle.file.status_done", emittedCount));
        }
    });

    return true;
}

void LiveSubtitleService::Stop() {
    bool wasRunning = m_running.exchange(false, std::memory_order_acq_rel);
    bool wasFileMode = m_isFileMode.exchange(false, std::memory_order_acq_rel);
    m_stopRequested.store(true, std::memory_order_release);

    if (m_audioCapture) {
        m_audioCapture->Stop();
    }

    {
        std::lock_guard<std::mutex> lock(m_transCancelMutex);
        if (m_activeTransCancel) {
            m_activeTransCancel->store(true, std::memory_order_release);
            m_activeTransCancel.reset();
        }
    }

    m_audioCv.notify_all();
    if (m_workerThread.joinable()) {
        m_workerThread.join();
    }

    {
        std::lock_guard<std::mutex> lock(m_audioMutex);
        m_pendingPcm.clear();
    }

    NotifyLevel(0.0f);
    if (wasRunning && !wasFileMode) {
        NotifyState(false, TR_STD("subtitle.status.stopped"));
        LOG_INFO("LiveSubtitleService", "Live subtitle session stopped.");
    }
}

void LiveSubtitleService::UpdateLiveOptions(LanguageCode sourceLang, LanguageCode targetLang, bool enableTranslation) {
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        m_options.sourceLang = sourceLang;
        m_options.targetLang = targetLang;
        m_options.enableTranslation = enableTranslation;
    }
    if (!enableTranslation) {
        std::lock_guard<std::mutex> lock(m_transCancelMutex);
        if (m_activeTransCancel) {
            m_activeTransCancel->store(true, std::memory_order_release);
            m_activeTransCancel.reset();
        }
    }
}

void LiveSubtitleService::SetTranslationEnabled(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        m_options.enableTranslation = enabled;
    }
    if (!enabled) {
        std::lock_guard<std::mutex> lock(m_transCancelMutex);
        if (m_activeTransCancel) {
            m_activeTransCancel->store(true, std::memory_order_release);
            m_activeTransCancel.reset();
        }
    }
}

void LiveSubtitleService::WorkerLoop() {
    std::deque<std::vector<float>> preRoll;
    std::vector<float> speechBuf;
    speechBuf.reserve(16000 * 10);

    bool inSpeech = false;
    int silenceMs = 0;
    int msSincePreview = 0;
    uint64_t currentSegId = 0;

    std::vector<float> chunk(kVadChunkSamples);

    while (!m_stopRequested.load(std::memory_order_acquire)) {
        {
            std::unique_lock<std::mutex> lock(m_audioMutex);
            m_audioCv.wait(lock, [this]() {
                return m_stopRequested.load(std::memory_order_acquire) || m_pendingPcm.size() >= kVadChunkSamples;
            });
            if (m_stopRequested.load(std::memory_order_acquire)) {
                break;
            }
            std::copy(m_pendingPcm.begin(), m_pendingPcm.begin() + kVadChunkSamples, chunk.begin());
            m_pendingPcm.erase(m_pendingPcm.begin(), m_pendingPcm.begin() + kVadChunkSamples);
        }

        ProcessVadChunk(chunk.data(), preRoll, speechBuf, inSpeech, silenceMs, msSincePreview, currentSegId);
    }

    // 停止时若仍有未结束的语音片段，进行最后一次定稿
    if (inSpeech && speechBuf.size() >= kMinSpeechSamples) {
        FinalizeSegment(currentSegId, std::move(speechBuf), true);
    }
}

void LiveSubtitleService::ProcessVadChunk(const float* chunk512,
                                          std::deque<std::vector<float>>& preRoll,
                                          std::vector<float>& speechBuf,
                                          bool& inSpeech,
                                          int& silenceMs,
                                          int& msSincePreview,
                                          uint64_t& currentSegId) {
    SubtitleSessionOptions opts;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        opts = m_options;
    }

    auto vadEngine = m_modelManager ? m_modelManager->GetVadEngine() : nullptr;
    float speechProb = vadEngine
                           ? vadEngine->ProcessChunk(chunk512, kVadChunkSamples, 16000)
                           : SileroVadEngine::EstimateEnergySpeechProb(chunk512, kVadChunkSamples);

    bool isSpeechFrame = (speechProb >= opts.vadThreshold);

    if (!inSpeech) {
        preRoll.emplace_back(chunk512, chunk512 + kVadChunkSamples);
        if (preRoll.size() > kPreRollChunks) {
            preRoll.pop_front();
        }
        if (isSpeechFrame) {
            inSpeech = true;
            silenceMs = 0;
            msSincePreview = 0;
            currentSegId = m_nextSegmentId.fetch_add(1, std::memory_order_relaxed);
            speechBuf.clear();
            for (const auto& pr : preRoll) {
                speechBuf.insert(speechBuf.end(), pr.begin(), pr.end());
            }
            preRoll.clear();
        }
        return;
    }

    // 正在说话状态：持续累加当前语句音频
    speechBuf.insert(speechBuf.end(), chunk512, chunk512 + kVadChunkSamples);
    msSincePreview += kChunkMs;

    if (isSpeechFrame) {
        silenceMs = 0;
    } else {
        silenceMs += kChunkMs;
    }

    const int speechDurationMs = static_cast<int>((speechBuf.size() * 1000) / 16000);
    bool hitNaturalPause = (silenceMs >= opts.silenceDurationMs);
    bool hitSoftBreathPause = (speechDurationMs >= opts.softSegmentMs && silenceMs >= opts.softSilenceDurationMs);
    bool hitMaxLength = (speechDurationMs >= opts.maxSegmentMs);
    bool shouldFinalize = hitNaturalPause || hitSoftBreathPause || hitMaxLength;

    if (shouldFinalize) {
        if (speechBuf.size() >= kMinSpeechSamples) {
            FinalizeSegment(currentSegId, speechBuf, true);
        }
        speechBuf.clear();
        inSpeech = false;
        silenceMs = 0;
        msSincePreview = 0;
        currentSegId = 0;
    } else if (opts.previewIntervalMs > 0 && msSincePreview >= opts.previewIntervalMs && speechBuf.size() >= 9600) {
        msSincePreview = 0;
        if (TryPreviewOrPunctuationSplit(currentSegId, speechBuf)) {
            silenceMs = 0;
        }
    }
}

size_t LiveSubtitleService::FindSentenceSplitIndex(const std::string& text) {
    if (text.size() < 12) return std::string::npos;

    auto isCommonAbbrev = [&](size_t dotPos) -> bool {
        // 向前提取紧邻句点之前的连续字母
        size_t start = dotPos;
        while (start > 0 && std::isalpha(static_cast<unsigned char>(text[start - 1]))) {
            --start;
        }
        size_t wordLen = dotPos - start;
        if (wordLen == 0) return false;
        // 单字母缩写（如 U.S. / e.g. / i.e. / A.B.）
        if (wordLen == 1) return true;
        std::string w;
        w.reserve(wordLen);
        for (size_t k = start; k < dotPos; ++k) {
            w.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(text[k]))));
        }
        static const char* kAbbrevs[] = {
            "mr", "mrs", "ms", "dr", "prof", "sr", "jr", "st", "vs", "etc", "approx", "fig", "no"
        };
        for (const char* ab : kAbbrevs) {
            if (w == ab) return true;
        }
        return false;
    };

    auto countTrailingNonSpace = [&](size_t pos) -> size_t {
        size_t cnt = 0;
        for (size_t k = pos; k < text.size(); ++k) {
            unsigned char c = static_cast<unsigned char>(text[k]);
            if (c > ' ' && c != '"' && c != '\'' && c != ')' && c != ']') {
                ++cnt;
            }
        }
        return cnt;
    };

    size_t bestSplit = std::string::npos;
    const size_t n = text.size();
    for (size_t i = 0; i < n; ) {
        size_t punctEnd = std::string::npos;
        unsigned char c = static_cast<unsigned char>(text[i]);

        if (c == '?' || c == '!') {
            punctEnd = i + 1;
        } else if (c == '.') {
            bool prevDigit = (i > 0 && std::isdigit(static_cast<unsigned char>(text[i - 1])));
            bool nextDigit = (i + 1 < n && std::isdigit(static_cast<unsigned char>(text[i + 1])));
            bool isDecimal = prevDigit && nextDigit;
            bool isEllipsis = (i + 1 < n && text[i + 1] == '.') || (i > 0 && text[i - 1] == '.');
            if (!isDecimal && !isEllipsis && !isCommonAbbrev(i)) {
                // 英文句号后需紧跟空白或结束，避免切在域名/文件名（如 llama.cpp）中间
                if (i + 1 < n && (text[i + 1] == ' ' || text[i + 1] == '\t' || text[i + 1] == '\n' ||
                                  text[i + 1] == '"' || text[i + 1] == '\'')) {
                    punctEnd = i + 1;
                }
            }
        } else if (i + 2 < n) {
            // UTF-8 中文全角句末标点: 。(\xE3\x80\x82) ？(\xEF\xBC\x9F) ！(\xEF\xBC\x81)
            unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            unsigned char c2 = static_cast<unsigned char>(text[i + 2]);
            if ((c == 0xE3 && c1 == 0x80 && c2 == 0x82) ||
                (c == 0xEF && c1 == 0xBC && (c2 == 0x9F || c2 == 0x81))) {
                punctEnd = i + 3;
            }
        }

        if (punctEnd != std::string::npos) {
            // 吸收紧随标点后的闭合引号
            while (punctEnd < n && (text[punctEnd] == '"' || text[punctEnd] == '\'')) {
                ++punctEnd;
            }
            // 前缀达到一定长度，且后方已有明确的新句内容（>= 4 字节非空白），才确认可安全提前切句
            if (punctEnd >= 8 && countTrailingNonSpace(punctEnd) >= 4) {
                bestSplit = punctEnd;
            }
            i = punctEnd;
        } else {
            ++i;
        }
    }

    return bestSplit;
}

size_t LiveSubtitleService::FindBestAudioCutPoint(const std::vector<float>& pcm16k, double targetRatio) {
    const size_t n = pcm16k.size();
    constexpr size_t kMinKeepHead = 2560; // 160ms
    constexpr size_t kMinKeepTail = 3200; // 200ms
    if (n <= kMinKeepHead + kMinKeepTail) {
        return n / 2;
    }

    double clampedRatio = std::clamp(targetRatio, 0.15, 0.85);
    size_t center = static_cast<size_t>(n * clampedRatio);
    constexpr size_t kSearchHalfWin = 5600; // +/- 350ms @ 16kHz
    constexpr size_t kRmsWin = 320;         // 20ms window
    constexpr size_t kStep = 160;           // 10ms step

    size_t lo = (center > kSearchHalfWin) ? (center - kSearchHalfWin) : kMinKeepHead;
    size_t hi = std::min(n - kMinKeepTail, center + kSearchHalfWin);
    lo = std::max(lo, kMinKeepHead);
    if (lo >= hi) {
        return std::clamp(center, kMinKeepHead, n - kMinKeepTail);
    }

    size_t bestIdx = std::clamp(center, lo, hi);
    float bestRms = std::numeric_limits<float>::max();

    for (size_t pos = lo; pos + kRmsWin <= hi; pos += kStep) {
        float rms = SileroVadEngine::ComputeRms(pcm16k.data() + pos, kRmsWin);
        if (rms < bestRms) {
            bestRms = rms;
            bestIdx = pos + kRmsWin / 2;
        }
    }
    return bestIdx;
}

void LiveSubtitleService::EmitRecognizedSegment(uint64_t segId,
                                                const std::string& text,
                                                const std::string& detectedLang,
                                                int64_t elapsedMs,
                                                bool isFinal,
                                                const SubtitleSessionOptions& opts) {
    if (text.empty()) return;

    SubtitleSegment seg;
    seg.id = segId;
    seg.isFinal = isFinal;
    seg.timestamp = CurrentTimeString();
    seg.sourceText = text;
    seg.detectedLang = detectedLang;
    seg.asrElapsedMs = elapsedMs;

    NotifySubtitle(seg);

    if (isFinal && opts.enableTranslation && !IsSameLanguage(seg.detectedLang, opts.targetLang)) {
        DispatchTranslation(seg);
    }
}

bool LiveSubtitleService::TryPreviewOrPunctuationSplit(uint64_t& currentSegId, std::vector<float>& speechBuf) {
    auto asrEngine = m_modelManager ? m_modelManager->GetAsrEngine() : nullptr;
    if (!asrEngine || !asrEngine->IsLoaded()) {
        return false;
    }

    SubtitleSessionOptions opts;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        opts = m_options;
    }

    std::string langHint = LanguageHelper::GetCodeName(opts.sourceLang);
    AsrResult asr = asrEngine->Transcribe(speechBuf.data(), speechBuf.size(), 16000, langHint);
    if (!asr.success || asr.text.empty()) {
        return false;
    }

    // 标点引导提前切句：若已出现完整句末标点且说话人已进入下一句，立即定稿前句并裁剪已消费音频
    size_t splitPos = FindSentenceSplitIndex(asr.text);
    if (splitPos != std::string::npos && speechBuf.size() >= 16000) {
        std::string completedText = asr.text.substr(0, splitPos);
        while (!completedText.empty() && completedText.back() == ' ') {
            completedText.pop_back();
        }

        double ratio = static_cast<double>(splitPos) / static_cast<double>(asr.text.size());
        size_t cutSample = FindBestAudioCutPoint(speechBuf, ratio);

        EmitRecognizedSegment(currentSegId, completedText, asr.detectedLanguage, asr.elapsedMs, true, opts);

        // 裁剪已定稿句子的音频，保留句间能量谷底之后的剩余语音继续识别
        if (cutSample > 0 && cutSample < speechBuf.size()) {
            speechBuf.erase(speechBuf.begin(), speechBuf.begin() + static_cast<std::ptrdiff_t>(cutSample));
        } else {
            speechBuf.clear();
        }

        // 为后半段新句分配新的句号（暂不在同一毫秒推送草稿，给刚定稿句留出翻译上屏与阅读窗口）
        currentSegId = m_nextSegmentId.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // 未出现可切分的句末标点，推送常规实时草稿预览
    EmitRecognizedSegment(currentSegId, asr.text, asr.detectedLanguage, asr.elapsedMs, false, opts);
    return false;
}

void LiveSubtitleService::FinalizeSegment(uint64_t segId, std::vector<float> audioData, bool isFinal) {
    auto asrEngine = m_modelManager ? m_modelManager->GetAsrEngine() : nullptr;
    if (!asrEngine || !asrEngine->IsLoaded()) {
        return;
    }

    SubtitleSessionOptions opts;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        opts = m_options;
    }

    std::string langHint = LanguageHelper::GetCodeName(opts.sourceLang);
    AsrResult asr = asrEngine->Transcribe(audioData.data(), audioData.size(), 16000, langHint);
    if (!asr.success || asr.text.empty()) {
        return;
    }

    EmitRecognizedSegment(segId, asr.text, asr.detectedLanguage, asr.elapsedMs, isFinal, opts);
}

void LiveSubtitleService::DispatchTranslation(SubtitleSegment seg) {
    if (!m_modelManager) return;

    SubtitleSessionOptions opts;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        opts = m_options;
    }

    // 确认翻译服务已就绪才执行翻译，避免在未配置翻译模型时刷报错
    auto health = m_modelManager->GetHealthStatus(TargetModelType::Translation);
    if (health.state != ServerHealthState::Ready) {
        return;
    }

    LanguageCode srcCode = opts.sourceLang;
    if (srcCode == LanguageCode::AutoDetect && !seg.detectedLang.empty()) {
        srcCode = LanguageHelper::FromCodeName(seg.detectedLang);
    }

    // 取消积压的旧句翻译，确保翻译算力始终服务于最新语音，不落后于实时进度
    m_latestTransSegId.store(seg.id, std::memory_order_release);
    auto cancelToken = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lock(m_transCancelMutex);
        if (m_activeTransCancel) {
            m_activeTransCancel->store(true, std::memory_order_release);
        }
        m_activeTransCancel = cancelToken;
    }

    auto streamedText = std::make_shared<std::string>();
    auto lastEmitTime = std::make_shared<std::chrono::steady_clock::time_point>(std::chrono::steady_clock::now());

    TranslationTask task(seg.sourceText, srcCode, opts.targetLang);
    m_modelManager->ExecuteTranslationStream(
        task,
        [this, seg, cancelToken, streamedText, lastEmitTime](const std::string& token) mutable {
            if (cancelToken->load(std::memory_order_acquire) ||
                seg.id < m_latestTransSegId.load(std::memory_order_acquire)) {
                return;
            }
            streamedText->append(token);
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - *lastEmitTime).count() >= 80) {
                *lastEmitTime = now;
                SubtitleSegment partial = seg;
                partial.translatedText = *streamedText;
                NotifySubtitle(partial);
            }
        },
        [this, seg, cancelToken](bool success, const std::string& fullText, const std::string&) mutable {
            if (cancelToken->load(std::memory_order_acquire)) {
                return;
            }
            if (success && !fullText.empty()) {
                seg.translatedText = fullText;
                NotifySubtitle(seg);
            }
        },
        cancelToken);
}

std::vector<SubtitleSegment> LiveSubtitleService::ProcessOfflinePcm(const std::vector<float>& pcm16k,
                                                                    const SubtitleSessionOptions& options) {
    std::vector<SubtitleSegment> collected;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        m_options = options;
    }

    size_t listenerId = AddSubtitleListener([&](const SubtitleSegment& seg) {
        if (seg.isFinal) {
            collected.push_back(seg);
        }
    });

    auto vadEngine = m_modelManager ? m_modelManager->GetVadEngine() : nullptr;
    if (vadEngine) vadEngine->ResetState();

    std::deque<std::vector<float>> preRoll;
    std::vector<float> speechBuf;
    bool inSpeech = false;
    int silenceMs = 0;
    int msSincePreview = 0;
    uint64_t currentSegId = 0;

    for (size_t offset = 0; offset + kVadChunkSamples <= pcm16k.size(); offset += kVadChunkSamples) {
        ProcessVadChunk(pcm16k.data() + offset, preRoll, speechBuf, inSpeech, silenceMs, msSincePreview, currentSegId);
    }
    if (inSpeech && speechBuf.size() >= kMinSpeechSamples) {
        FinalizeSegment(currentSegId, std::move(speechBuf), true);
    }

    RemoveSubtitleListener(listenerId);
    return collected;
}

size_t LiveSubtitleService::AddSubtitleListener(SubtitleUpdateCallback cb) {
    std::lock_guard<std::mutex> lock(m_listenerMutex);
    size_t id = m_nextListenerId++;
    m_subtitleListeners.emplace_back(id, std::move(cb));
    return id;
}

void LiveSubtitleService::RemoveSubtitleListener(size_t id) {
    std::lock_guard<std::mutex> lock(m_listenerMutex);
    m_subtitleListeners.erase(
        std::remove_if(m_subtitleListeners.begin(), m_subtitleListeners.end(),
                       [id](const auto& p) { return p.first == id; }),
        m_subtitleListeners.end());
}

size_t LiveSubtitleService::AddLevelListener(AudioLevelCallback cb) {
    std::lock_guard<std::mutex> lock(m_listenerMutex);
    size_t id = m_nextListenerId++;
    m_levelListeners.emplace_back(id, std::move(cb));
    return id;
}

void LiveSubtitleService::RemoveLevelListener(size_t id) {
    std::lock_guard<std::mutex> lock(m_listenerMutex);
    m_levelListeners.erase(
        std::remove_if(m_levelListeners.begin(), m_levelListeners.end(),
                       [id](const auto& p) { return p.first == id; }),
        m_levelListeners.end());
}

size_t LiveSubtitleService::AddStateListener(SubtitleStateCallback cb) {
    std::lock_guard<std::mutex> lock(m_listenerMutex);
    size_t id = m_nextListenerId++;
    m_stateListeners.emplace_back(id, std::move(cb));
    return id;
}

void LiveSubtitleService::RemoveStateListener(size_t id) {
    std::lock_guard<std::mutex> lock(m_listenerMutex);
    m_stateListeners.erase(
        std::remove_if(m_stateListeners.begin(), m_stateListeners.end(),
                       [id](const auto& p) { return p.first == id; }),
        m_stateListeners.end());
}

void LiveSubtitleService::NotifySubtitle(const SubtitleSegment& seg) {
    std::vector<SubtitleUpdateCallback> cbs;
    {
        std::lock_guard<std::mutex> lock(m_listenerMutex);
        for (const auto& p : m_subtitleListeners) {
            if (p.second) cbs.push_back(p.second);
        }
    }
    for (const auto& cb : cbs) cb(seg);
}

void LiveSubtitleService::NotifyLevel(float level) {
    std::vector<AudioLevelCallback> cbs;
    {
        std::lock_guard<std::mutex> lock(m_listenerMutex);
        for (const auto& p : m_levelListeners) {
            if (p.second) cbs.push_back(p.second);
        }
    }
    for (const auto& cb : cbs) cb(level);
}

void LiveSubtitleService::NotifyState(bool running, const std::string& msg) {
    std::vector<SubtitleStateCallback> cbs;
    {
        std::lock_guard<std::mutex> lock(m_listenerMutex);
        for (const auto& p : m_stateListeners) {
            if (p.second) cbs.push_back(p.second);
        }
    }
    for (const auto& cb : cbs) cb(running, msg);
}

} // namespace LinguaAlpaca
