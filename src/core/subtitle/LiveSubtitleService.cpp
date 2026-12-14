#pragma execution_character_set("utf-8")
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include "LiveSubtitleService.hpp"
#include "core/I18n.hpp"
#include "core/Logger.hpp"
#include "core/audio/AudioFileDecoder.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"
#include "engine/CohereAsrEngine.hpp"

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
    auto toLower = [](std::string s) {
        for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    };
    std::string det = toLower(detectedLang);
    std::string targetCode = toLower(LanguageHelper::GetCodeName(targetLang));
    if (det == targetCode) return true;
    auto isChineseCode = [](const std::string& c) {
        return c == "zh" || c == "zh-cn" || c == "zh-hans" || c == "zh-hant" || c == "zh-tw";
    };
    if (isChineseCode(det) && isChineseCode(targetCode)) return true;
    return false;
}

bool LiveSubtitleService::ShouldSkipTranslation(const std::string& detectedLang,
                                                const std::string& sourceText,
                                                LanguageCode configuredSourceLang,
                                                LanguageCode targetLang) {
    // 1. 若用户显式指定了源语种且与目标语种相同，直接跳过翻译
    if (configuredSourceLang != LanguageCode::AutoDetect) {
        if (IsSameLanguage(LanguageHelper::GetCodeName(configuredSourceLang), targetLang)) {
            return true;
        }
    }

    // 2. ASR 检出的语种标签与目标语种一致，直接跳过翻译
    if (IsSameLanguage(detectedLang, targetLang)) {
        return true;
    }

    // 3. 文本脚本兜底：当目标为中文且 ASR 未返回语种标签（或短句偶发误标）时，
    //    若文本主体为汉字且不含日文假名 / 韩文谚文，同样判定为中文并跳过翻译
    if (targetLang == LanguageCode::Chinese || targetLang == LanguageCode::TraditionalChinese) {
        size_t hanCount = 0;
        size_t kanaOrHangulCount = 0;
        size_t latinCount = 0;

        for (size_t i = 0; i < sourceText.size();) {
            unsigned char b0 = static_cast<unsigned char>(sourceText[i]);
            uint32_t cp = 0;
            size_t step = 1;
            if (b0 < 0x80) {
                cp = b0;
            } else if ((b0 & 0xE0) == 0xC0 && i + 1 < sourceText.size()) {
                cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(sourceText[i + 1]) & 0x3F);
                step = 2;
            } else if ((b0 & 0xF0) == 0xE0 && i + 2 < sourceText.size()) {
                cp = ((b0 & 0x0F) << 12) |
                     ((static_cast<unsigned char>(sourceText[i + 1]) & 0x3F) << 6) |
                     (static_cast<unsigned char>(sourceText[i + 2]) & 0x3F);
                step = 3;
            } else if ((b0 & 0xF8) == 0xF0 && i + 3 < sourceText.size()) {
                cp = ((b0 & 0x07) << 18) |
                     ((static_cast<unsigned char>(sourceText[i + 1]) & 0x3F) << 12) |
                     ((static_cast<unsigned char>(sourceText[i + 2]) & 0x3F) << 6) |
                     (static_cast<unsigned char>(sourceText[i + 3]) & 0x3F);
                step = 4;
            }
            i += step;

            if ((cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF)) {
                ++hanCount;
            } else if ((cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0xAC00 && cp <= 0xD7AF)) {
                ++kanaOrHangulCount;
            } else if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
                ++latinCount;
            }
        }

        size_t totalLetters = hanCount + kanaOrHangulCount + latinCount;
        if (hanCount >= 2 && kanaOrHangulCount == 0 && totalLetters > 0 &&
            (hanCount * 10 >= totalLetters * 6)) {
            return true;
        }
    } else if (detectedLang.empty() && targetLang == LanguageCode::English) {
        size_t latinCount = 0;
        size_t nonAsciiLetters = 0;
        for (size_t i = 0; i < sourceText.size(); ++i) {
            unsigned char b = static_cast<unsigned char>(sourceText[i]);
            if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z')) {
                ++latinCount;
            } else if (b >= 0x80) {
                ++nonAsciiLetters;
            }
        }
        if (latinCount >= 3 && nonAsciiLetters == 0) {
            return true;
        }
    }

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
        asrCfg.modelPath = (cfg.asrEngineType == 1) ? cfg.cohereAsrModelPath : cfg.asrModelPath;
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

    SubtitleSessionOptions effectiveOpts = options;
    // Cohere Transcribe 2.0 Nano 为自回归解码器，默认预览周期放宽至 680ms 以兼顾实时性与 CPU 占用
    if (cfg.asrEngineType == 1 && effectiveOpts.previewIntervalMs > 0 && effectiveOpts.previewIntervalMs < 680) {
        effectiveOpts.previewIntervalMs = 680;
    }

    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        m_options = effectiveOpts;
    }

    // 若开启翻译且源/目标语种并非显式同语种，提前异步预热本地翻译大模型
    bool explicitSameLang = (options.sourceLang != LanguageCode::AutoDetect &&
                             IsSameLanguage(LanguageHelper::GetCodeName(options.sourceLang), options.targetLang));
    if (options.enableTranslation && !explicitSameLang) {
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
        m_pendingReadPos = 0;
    }
    {
        std::lock_guard<std::mutex> lock(m_asrMutex);
        m_finalQueue.clear();
        m_hasLatestPreview = false;
        m_latestPreviewJob = {};
        m_lastEmittedDraftSegId = 0;
        m_lastEmittedDraftText.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_trimMutex);
        m_pendingTrim = {};
    }
    {
        std::lock_guard<std::mutex> lock(m_stickyLangMutex);
        m_stickyCohereLang.clear();
        m_cohereFinalCountSinceProbe = 0;
    }
    {
        std::lock_guard<std::mutex> lock(m_draftTransMutex);
        m_lastDraftTransSegId = 0;
        m_lastDraftTransLen = 0;
        m_prevDraftStableSegId = 0;
        m_prevDraftStableText.clear();
        m_lastDraftTransTime = {};
        m_inFlightStartTime = {};
    }
    {
        std::lock_guard<std::mutex> lock(m_transCacheMutex);
        m_transCache.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_lastFinalTextMutex);
        m_lastFinalizedTextSegId = 0;
        m_lastFinalizedText.clear();
    }
    m_latestFinalizedSegId.store(0, std::memory_order_release);
    m_translationInFlight.store(false, std::memory_order_release);
    m_inFlightIsFinal.store(false, std::memory_order_release);

    m_stopRequested.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_asrThread = std::thread(&LiveSubtitleService::AsrWorkerLoop, this);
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
                // 防止极端阻塞时内存无限增长（未读样本上限 15 秒）
                size_t unread = (m_pendingPcm.size() > m_pendingReadPos) ? (m_pendingPcm.size() - m_pendingReadPos) : 0;
                if (unread < 16000 * 15) {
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

std::vector<OfflineAudioSegment> LiveSubtitleService::MergeOfflineSegments(const std::vector<OfflineAudioSegment>& segments,
                                                                           int maxMergedDurationMs,
                                                                           int maxGapMs) {
    std::vector<OfflineAudioSegment> merged;
    if (segments.empty()) return merged;
    merged.reserve(segments.size());

    OfflineAudioSegment cur = segments.front();
    for (size_t i = 1; i < segments.size(); ++i) {
        const auto& next = segments[i];
        int64_t gapMs = next.startMs - cur.endMs;
        int64_t combinedDurMs = next.endMs - cur.startMs;
        if (gapMs <= maxGapMs && combinedDurMs <= maxMergedDurationMs) {
            cur.endSample = next.endSample;
            cur.endMs = next.endMs;
        } else {
            merged.push_back(cur);
            cur = next;
        }
    }
    merged.push_back(cur);
    return merged;
}

std::vector<TimedTextSentence> LiveSubtitleService::SplitRecognizedTextByTimestamps(
    const std::string& text,
    const std::vector<AsrTokenSpan>& spans,
    int64_t segmentStartMs,
    int64_t segmentEndMs) {
    std::vector<TimedTextSentence> out;
    if (text.empty()) return out;

    const int64_t segDurMs = std::max<int64_t>(0, segmentEndMs - segmentStartMs);
    const size_t totalBytes = text.size();

    // 收集所有句末标点切分边界（按从左到右顺序逐句切开）
    std::vector<std::pair<size_t, size_t>> byteRanges;
    size_t cursor = 0;
    while (cursor < totalBytes) {
        // 跳过前导空白
        while (cursor < totalBytes && (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '\n')) {
            ++cursor;
        }
        if (cursor >= totalBytes) break;

        std::string tail = text.substr(cursor);
        // 在剩余子串中寻找最早的一个完整句末切点（逐步向左收缩或直接扫描）
        size_t firstSplit = std::string::npos;
        size_t probeEnd = tail.size();
        while (probeEnd > 0) {
            size_t found = FindSentenceSplitIndex(tail.substr(0, probeEnd), false);
            if (found == std::string::npos) break;
            firstSplit = found;
            probeEnd = found;
        }

        if (firstSplit != std::string::npos && firstSplit > 0) {
            size_t segEnd = cursor + firstSplit;
            while (segEnd > cursor && (text[segEnd - 1] == ' ' || text[segEnd - 1] == '\t' || text[segEnd - 1] == '\n')) {
                --segEnd;
            }
            if (segEnd > cursor) {
                byteRanges.emplace_back(cursor, segEnd);
            }
            cursor += firstSplit;
        } else {
            size_t segEnd = totalBytes;
            while (segEnd > cursor && (text[segEnd - 1] == ' ' || text[segEnd - 1] == '\t' || text[segEnd - 1] == '\n')) {
                --segEnd;
            }
            if (segEnd > cursor) {
                byteRanges.emplace_back(cursor, segEnd);
            }
            break;
        }
    }

    if (byteRanges.size() <= 1) {
        out.push_back({text, segmentStartMs, segmentEndMs});
        return out;
    }

    out.reserve(byteRanges.size());
    for (size_t i = 0; i < byteRanges.size(); ++i) {
        size_t bStart = byteRanges[i].first;
        size_t bEnd = byteRanges[i].second;

        int64_t relStartMs = -1;
        int64_t relEndMs = -1;
        for (const auto& sp : spans) {
            if (sp.byteEnd <= bStart) continue;
            if (sp.byteStart >= bEnd) break;
            if (relStartMs < 0) relStartMs = sp.startMs;
            relEndMs = std::max(relEndMs, sp.endMs);
        }

        int64_t sMs = (relStartMs >= 0)
                          ? std::clamp(segmentStartMs + relStartMs, segmentStartMs, segmentEndMs)
                          : (segmentStartMs + static_cast<int64_t>((segDurMs * bStart) / std::max<size_t>(1, totalBytes)));
        int64_t eMs = (relEndMs >= 0)
                          ? std::clamp(segmentStartMs + relEndMs, sMs, segmentEndMs)
                          : (segmentStartMs + static_cast<int64_t>((segDurMs * bEnd) / std::max<size_t>(1, totalBytes)));

        // 保证时间轴严格单调且覆盖整个父段尾端
        if (!out.empty() && sMs < out.back().endMs) {
            sMs = out.back().endMs;
        }
        if (i + 1 == byteRanges.size()) {
            eMs = std::max(eMs, segmentEndMs);
        }
        if (eMs < sMs) eMs = sMs;

        out.push_back({text.substr(bStart, bEnd - bStart), sMs, eMs});
    }

    return out;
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
        std::string resolvedAsr;
        std::string resolveErr;
        if (cfg.asrEngineType == 1) {
            CohereAsrEngine::ResolvedModelFiles files;
            if (CohereAsrEngine::ResolveModelFiles(cfg.cohereAsrModelPath, files, resolveErr)) {
                resolvedAsr = files.rootDir;
            }
        } else {
            resolvedAsr = SenseVoiceAsrEngine::ResolveModelPath(cfg.asrModelPath);
        }
        if (resolvedAsr.empty()) {
            NotifyState(false, resolveErr.empty() ? TR_STD("subtitle.err.asr_unconfigured") : resolveErr);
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

    bool explicitSameLang = (options.sourceLang != LanguageCode::AutoDetect &&
                             IsSameLanguage(LanguageHelper::GetCodeName(options.sourceLang), options.targetLang));
    if (options.enableTranslation && !explicitSameLang) {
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
        bool isCohereFileEngine = (m_modelManager && m_modelManager->GetConfigManager() &&
                                   m_modelManager->GetConfigManager()->GetConfig().asrEngineType == 1);
        // SenseVoiceSmall 保持 14s/1.2s；Cohere 原生支持 35s 且官方建议合并 <4s 短段，放宽至 24s/1.5s
        int mergeMaxMs = isCohereFileEngine ? 24000 : 14000;
        int mergeMaxGapMs = isCohereFileEngine ? 1500 : 1200;
        auto rawSegs = SegmentAudioOffline(decoded.pcm16k, vad.get(), 0.45f, 500, mergeMaxMs);
        auto segs = MergeOfflineSegments(rawSegs, mergeMaxMs, mergeMaxGapMs);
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

            // 将 merge_vad 大段识别出的多句文本按标点与 CTC 时间戳重新拆分为独立字幕条，兼顾高精度与精准试听高亮
            auto sentences = SplitRecognizedTextByTimestamps(r.text, r.tokenSpans, span.startMs, span.endMs);
            for (const auto& sent : sentences) {
                if (m_stopRequested.load(std::memory_order_acquire)) {
                    break;
                }
                if (sent.text.empty()) {
                    continue;
                }

                SubtitleSegment seg;
                seg.id = m_nextSegmentId.fetch_add(1, std::memory_order_relaxed);
                seg.isFinal = true;
                seg.startMs = sent.startMs;
                seg.endMs = sent.endMs;
                seg.timestamp = FormatMsClock(sent.startMs);
                seg.sourceText = sent.text;
                seg.detectedLang = r.detectedLanguage;
                seg.asrElapsedMs = r.elapsedMs;

                bool skipTrans = !opts.enableTranslation ||
                                 ShouldSkipTranslation(seg.detectedLang, seg.sourceText, opts.sourceLang, opts.targetLang);
                seg.translationSkipped = skipTrans;

                NotifySubtitle(seg);
                ++emittedCount;

                if (!skipTrans) {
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
    m_asrCv.notify_all();
    if (m_workerThread.joinable()) {
        m_workerThread.join();
    }
    m_asrCv.notify_all();
    if (m_asrThread.joinable()) {
        m_asrThread.join();
    }

    {
        std::lock_guard<std::mutex> lock(m_audioMutex);
        m_pendingPcm.clear();
        m_pendingReadPos = 0;
    }
    {
        std::lock_guard<std::mutex> lock(m_asrMutex);
        m_finalQueue.clear();
        m_hasLatestPreview = false;
        m_latestPreviewJob = {};
        m_lastEmittedDraftSegId = 0;
        m_lastEmittedDraftText.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_trimMutex);
        m_pendingTrim = {};
    }
    {
        std::lock_guard<std::mutex> lock(m_stickyLangMutex);
        m_stickyCohereLang.clear();
        m_cohereFinalCountSinceProbe = 0;
    }
    {
        std::lock_guard<std::mutex> lock(m_draftTransMutex);
        m_prevDraftStableSegId = 0;
        m_prevDraftStableText.clear();
        m_inFlightStartTime = {};
    }
    {
        std::lock_guard<std::mutex> lock(m_transCacheMutex);
        m_transCache.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_lastFinalTextMutex);
        m_lastFinalizedTextSegId = 0;
        m_lastFinalizedText.clear();
    }
    m_translationInFlight.store(false, std::memory_order_release);
    m_inFlightIsFinal.store(false, std::memory_order_release);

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

void LiveSubtitleService::SetTargetLanguage(LanguageCode targetLang) {
    LanguageCode effectiveTarget = (targetLang == LanguageCode::AutoDetect) ? LanguageCode::Chinese : targetLang;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        m_options.targetLang = effectiveTarget;
    }
    // 目标语言切换时，取消旧目标语种的在途翻译任务，避免错语种译文刷上屏
    std::lock_guard<std::mutex> lock(m_transCancelMutex);
    if (m_activeTransCancel) {
        m_activeTransCancel->store(true, std::memory_order_release);
        m_activeTransCancel.reset();
    }
    m_translationInFlight.store(false, std::memory_order_release);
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

void LiveSubtitleService::EnqueuePreviewJob(uint64_t segId,
                                            uint64_t startStreamSample,
                                            const std::vector<float>& audio) {
    // 锁外拷贝音频快照，锁内仅 O(1) move 替换，降低与 ASR 线程的锁竞争
    PreviewJob snapshot;
    snapshot.segId = segId;
    snapshot.startStreamSample = startStreamSample;
    snapshot.audio = audio;
    {
        std::lock_guard<std::mutex> lock(m_asrMutex);
        m_latestPreviewJob = std::move(snapshot);
        m_hasLatestPreview = true;
    }
    m_asrCv.notify_one();
}

void LiveSubtitleService::EnqueueFinalJob(uint64_t segId, std::vector<float> audio) {
    {
        std::lock_guard<std::mutex> lock(m_asrMutex);
        // 极端背压保护：最多保留 4 条待定稿片段，避免长时间过载导致内存膨胀与无限滞后
        while (m_finalQueue.size() >= 4) {
            m_finalQueue.pop_front();
        }
        m_finalQueue.push_back({segId, std::move(audio)});
        if (m_hasLatestPreview && m_latestPreviewJob.segId <= segId) {
            m_hasLatestPreview = false;
            m_latestPreviewJob.audio.clear();
        }
    }
    m_asrCv.notify_one();
}

void LiveSubtitleService::AsrWorkerLoop() {
    while (true) {
        bool hasFinal = false;
        FinalJob finalJob;
        bool hasPreview = false;
        PreviewJob previewJob;

        {
            std::unique_lock<std::mutex> lock(m_asrMutex);
            m_asrCv.wait(lock, [this]() {
                return m_stopRequested.load(std::memory_order_acquire) ||
                       !m_finalQueue.empty() || m_hasLatestPreview;
            });

            if (m_stopRequested.load(std::memory_order_acquire) && m_finalQueue.empty()) {
                break;
            }

            if (!m_finalQueue.empty()) {
                finalJob = std::move(m_finalQueue.front());
                m_finalQueue.pop_front();
                hasFinal = true;
            } else if (m_hasLatestPreview) {
                previewJob = std::move(m_latestPreviewJob);
                m_hasLatestPreview = false;
                hasPreview = true;
            }
        }

        if (hasFinal) {
            m_latestFinalizedSegId.store(finalJob.segId, std::memory_order_release);
            FinalizeSegment(finalJob.segId, std::move(finalJob.audio), true);
        } else if (hasPreview) {
            if (!m_stopRequested.load(std::memory_order_acquire)) {
                ProcessPreviewJobAsync(std::move(previewJob));
            }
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
    uint64_t speechStartStreamSample = 0;

    std::vector<float> chunk(kVadChunkSamples);

    while (!m_stopRequested.load(std::memory_order_acquire)) {
        size_t remainingPcm = 0;
        {
            std::unique_lock<std::mutex> lock(m_audioMutex);
            m_audioCv.wait(lock, [this]() {
                return m_stopRequested.load(std::memory_order_acquire) ||
                       (m_pendingPcm.size() - m_pendingReadPos) >= kVadChunkSamples;
            });
            if (m_stopRequested.load(std::memory_order_acquire)) {
                break;
            }
            auto beginIt = m_pendingPcm.begin() + static_cast<std::ptrdiff_t>(m_pendingReadPos);
            std::copy(beginIt, beginIt + static_cast<std::ptrdiff_t>(kVadChunkSamples), chunk.begin());
            m_pendingReadPos += kVadChunkSamples;

            // 均摊 O(1) 压缩：读完直接 O(1) clear，或已读前缀超过 16000 样本且过半时一次性前移
            if (m_pendingReadPos >= m_pendingPcm.size()) {
                m_pendingPcm.clear();
                m_pendingReadPos = 0;
            } else if (m_pendingReadPos >= 16000 && m_pendingReadPos * 2 >= m_pendingPcm.size()) {
                m_pendingPcm.erase(m_pendingPcm.begin(),
                                   m_pendingPcm.begin() + static_cast<std::ptrdiff_t>(m_pendingReadPos));
                m_pendingReadPos = 0;
            }
            remainingPcm = m_pendingPcm.size() - m_pendingReadPos;
        }

        ProcessVadChunk(chunk.data(), preRoll, speechBuf, inSpeech, silenceMs, msSincePreview,
                        currentSegId, speechStartStreamSample, true, remainingPcm);
    }

    // 停止时若仍有未结束的语音片段，进行最后一次定稿
    if (inSpeech && speechBuf.size() >= kMinSpeechSamples) {
        EnqueueFinalJob(currentSegId, std::move(speechBuf));
    }
}

void LiveSubtitleService::ProcessVadChunk(const float* chunk512,
                                          std::deque<std::vector<float>>& preRoll,
                                          std::vector<float>& speechBuf,
                                          bool& inSpeech,
                                          int& silenceMs,
                                          int& msSincePreview,
                                          uint64_t& currentSegId,
                                          uint64_t& speechStartStreamSample,
                                          bool asyncAsr,
                                          size_t pendingAudioSamples) {
    // 若异步 ASR 线程刚刚完成标点提前切句，优先按真实采样位置无损裁剪 speechBuf 前半段
    if (asyncAsr && inSpeech) {
        PendingTrim trim;
        {
            std::lock_guard<std::mutex> lock(m_trimMutex);
            if (m_pendingTrim.active && m_pendingTrim.targetSegId == currentSegId) {
                trim = m_pendingTrim;
                m_pendingTrim.active = false;
            }
        }
        if (trim.active) {
            uint64_t eraseCount = (trim.absoluteCutSample > speechStartStreamSample)
                                      ? (trim.absoluteCutSample - speechStartStreamSample)
                                      : 0;
            size_t clampedErase = static_cast<size_t>(std::min<uint64_t>(eraseCount, speechBuf.size()));
            if (clampedErase > 0) {
                speechBuf.erase(speechBuf.begin(), speechBuf.begin() + static_cast<std::ptrdiff_t>(clampedErase));
                speechStartStreamSample += clampedErase;
            }
            currentSegId = trim.newSegId;
            silenceMs = 0;
            msSincePreview = 0;
        }
    }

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
            speechStartStreamSample = 0;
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

    if (hitNaturalPause || hitSoftBreathPause) {
        // 裁掉句末多余的纯静音尾帧（保留约 120ms 安全气口），减少约 10%~15% 无效 LFR 推理帧
        if (silenceMs > 160) {
            size_t excessSilenceSamples = static_cast<size_t>((silenceMs - 120) * 16);
            if (speechBuf.size() > kMinSpeechSamples + excessSilenceSamples) {
                speechBuf.resize(speechBuf.size() - excessSilenceSamples);
            }
        }
        if (speechBuf.size() >= kMinSpeechSamples) {
            if (asyncAsr) {
                EnqueueFinalJob(currentSegId, std::move(speechBuf));
            } else {
                FinalizeSegment(currentSegId, speechBuf, true);
            }
        }
        speechBuf.clear();
        inSpeech = false;
        silenceMs = 0;
        msSincePreview = 0;
        currentSegId = 0;
        speechStartStreamSample = 0;
    } else if (hitMaxLength) {
        // 超长兜底不腰斩单词：向前回溯最近 800ms 内的最低能量谷底切分，并把尾部语音无缝留给下一句
        size_t cutPos = FindTailEnergyValley(speechBuf, 16000 * 800 / 1000);
        if (cutPos >= kMinSpeechSamples && cutPos < speechBuf.size()) {
            std::vector<float> headAudio(speechBuf.begin(), speechBuf.begin() + static_cast<std::ptrdiff_t>(cutPos));
            if (asyncAsr) {
                EnqueueFinalJob(currentSegId, std::move(headAudio));
            } else {
                FinalizeSegment(currentSegId, std::move(headAudio), true);
            }
            speechBuf.erase(speechBuf.begin(), speechBuf.begin() + static_cast<std::ptrdiff_t>(cutPos));
            speechStartStreamSample += cutPos;
            currentSegId = m_nextSegmentId.fetch_add(1, std::memory_order_relaxed);
            silenceMs = 0;
            msSincePreview = 0;
        } else {
            if (speechBuf.size() >= kMinSpeechSamples) {
                if (asyncAsr) {
                    EnqueueFinalJob(currentSegId, std::move(speechBuf));
                } else {
                    FinalizeSegment(currentSegId, speechBuf, true);
                }
            }
            speechBuf.clear();
            inSpeech = false;
            silenceMs = 0;
            msSincePreview = 0;
            currentSegId = 0;
            speechStartStreamSample = 0;
        }
    } else if (opts.previewIntervalMs > 0 && msSincePreview >= opts.previewIntervalMs && speechBuf.size() >= 8000) {
        msSincePreview = 0;
        if (asyncAsr) {
            // 自适应背压：若待处理音频积压超过 400ms，跳过本次预览优先追平实时进度
            if (pendingAudioSamples < 16000 * 4 / 10) {
                EnqueuePreviewJob(currentSegId, speechStartStreamSample, speechBuf);
            }
        } else {
            if (TryPreviewOrPunctuationSplit(currentSegId, speechBuf)) {
                silenceMs = 0;
            }
        }
    }
}

bool LiveSubtitleService::EndsWithDanglingWord(const std::string& text) {
    if (text.empty()) return false;

    size_t end = text.size();
    while (end > 0) {
        unsigned char c = static_cast<unsigned char>(text[end - 1]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == '"' || c == '\'' || c == ')' || c == ']') {
            --end;
        } else {
            break;
        }
    }
    if (end == 0) return false;

    // 非 ASCII 结尾：检测中文常见悬空功能词/否定词（若以中文全角标点结尾则放行）
    unsigned char lastByte = static_cast<unsigned char>(text[end - 1]);
    if (lastByte >= 0x80) {
        auto endsWithUtf8 = [&](const char* suffix) -> bool {
            size_t slen = std::strlen(suffix);
            return end >= slen && std::memcmp(text.data() + end - slen, suffix, slen) == 0;
        };
        static const char* kCjkPuncts[] = {
            "。", "？", "！", "，", "；", "：", "、", "…", "》", "」", "』", "）", "】"
        };
        for (const char* p : kCjkPuncts) {
            if (endsWithUtf8(p)) return false;
        }
        static const char* kCjkDanglingWords[] = {
            // 双字否定词 / 程度词 / 连词 / 介词
            "没有", "不是", "不能", "不会", "不要", "非常", "十分",
            "因为", "虽然", "但是", "不过", "如果", "所以", "而且", "并且", "或者",
            "关于", "对于", "通过",
            // 单字否定词 / 助词 / 介词 / 程度副词
            "不", "没", "的", "地", "得", "在", "和", "与", "把", "被",
            "对", "给", "向", "从", "将", "很", "太", "更", "最"
        };
        for (const char* w : kCjkDanglingWords) {
            if (endsWithUtf8(w)) return true;
        }
        return false;
    }

    if (lastByte == '.' || lastByte == '?' || lastByte == '!' ||
        lastByte == ',' || lastByte == ';' || lastByte == ':') {
        return false;
    }

    size_t start = end;
    while (start > 0) {
        unsigned char c = static_cast<unsigned char>(text[start - 1]);
        if (std::isalpha(c) || c == '\'') {
            --start;
        } else {
            break;
        }
    }
    if (start == end) return false;

    std::string word;
    word.reserve(end - start);
    for (size_t i = start; i < end; ++i) {
        word.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(text[i]))));
    }

    static const char* kDanglingWords[] = {
        // 否定词（后方核心动词/宾语未出时禁止切分或盲译）
        "not", "no", "never", "without", "cannot",
        "don't", "doesn't", "didn't", "won't", "wouldn't", "can't", "couldn't",
        "shouldn't", "isn't", "aren't", "wasn't", "weren't", "haven't", "hasn't", "hadn't", "mustn't",
        // 冠词 / 介词 / 助动词 / 从句引导词 / 连词
        "a", "an", "the", "to", "of", "in", "on", "at", "for", "with", "from", "by", "about", "into", "through",
        "is", "are", "was", "were", "be", "am", "will", "would", "shall", "should", "can", "could", "may", "might", "must",
        "have", "has", "had", "do", "does", "did",
        "that", "which", "who", "whom", "whose", "where", "when", "while", "if", "because", "although", "though",
        "unless", "until", "since", "and", "but", "or", "nor", "so", "yet", "than", "as",
        "very", "really", "quite", "just", "also", "only"
    };
    for (const char* w : kDanglingWords) {
        if (word == w) return true;
    }
    return false;
}

std::string LiveSubtitleService::StripBoundaryOverlap(const std::string& prevFinalText, const std::string& curText) {
    if (prevFinalText.empty() || curText.empty()) {
        return curText;
    }

    // 1. 英文/ASCII 边界词去重（支持 2 词重叠或 >=3 字母的单实词重叠）
    auto isAsciiWordChar = [](unsigned char c) {
        return std::isalnum(c) || c == '\'';
    };
    auto trimLeadingJunk = [](const std::string& s, size_t pos) -> size_t {
        while (pos < s.size()) {
            unsigned char c = static_cast<unsigned char>(s[pos]);
            if (c == ' ' || c == '\t' || c == ',' || c == '.' || c == ';' || c == ':' || c == '-') {
                ++pos;
            } else if (pos + 2 < s.size() &&
                       static_cast<unsigned char>(s[pos]) == 0xEF &&
                       static_cast<unsigned char>(s[pos + 1]) == 0xBC &&
                       (static_cast<unsigned char>(s[pos + 2]) == 0x8C ||
                        static_cast<unsigned char>(s[pos + 2]) == 0x9B ||
                        static_cast<unsigned char>(s[pos + 2]) == 0x9A)) {
                pos += 3;
            } else {
                break;
            }
        }
        return pos;
    };

    // 提取 prev 末尾最多 2 个英文词
    struct WordToken {
        std::string lower;
        size_t endPos{0};
    };
    std::vector<WordToken> prevTail;
    {
        size_t p = prevFinalText.size();
        while (p > 0 && prevTail.size() < 2) {
            while (p > 0 && !isAsciiWordChar(static_cast<unsigned char>(prevFinalText[p - 1]))) {
                // 若遇到中文字符则停止英文词提取
                if (static_cast<unsigned char>(prevFinalText[p - 1]) >= 0x80) {
                    p = 0;
                    break;
                }
                --p;
            }
            if (p == 0) break;
            size_t wEnd = p;
            while (p > 0 && isAsciiWordChar(static_cast<unsigned char>(prevFinalText[p - 1]))) {
                --p;
            }
            std::string w;
            w.reserve(wEnd - p);
            for (size_t k = p; k < wEnd; ++k) {
                w.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(prevFinalText[k]))));
            }
            prevTail.push_back({std::move(w), wEnd});
        }
        std::reverse(prevTail.begin(), prevTail.end());
    }

    // 提取 cur 开头最多 2 个英文词
    std::vector<WordToken> curHead;
    {
        size_t p = trimLeadingJunk(curText, 0);
        while (p < curText.size() && curHead.size() < 2) {
            if (!isAsciiWordChar(static_cast<unsigned char>(curText[p]))) {
                break;
            }
            size_t wStart = p;
            while (p < curText.size() && isAsciiWordChar(static_cast<unsigned char>(curText[p]))) {
                ++p;
            }
            std::string w;
            w.reserve(p - wStart);
            for (size_t k = wStart; k < p; ++k) {
                w.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(curText[k]))));
            }
            curHead.push_back({std::move(w), p});
            p = trimLeadingJunk(curText, p);
        }
    }

    if (!prevTail.empty() && !curHead.empty()) {
        // 优先匹配 2 词重叠
        if (prevTail.size() == 2 && curHead.size() == 2 &&
            prevTail[0].lower == curHead[0].lower && prevTail[1].lower == curHead[1].lower) {
            size_t nextPos = trimLeadingJunk(curText, curHead[1].endPos);
            if (nextPos < curText.size() && curText.size() - nextPos >= 3) {
                return curText.substr(nextPos);
            }
        }
        // 单实词重叠（长度 >= 3 避免误删 a/I/in/to 等短功能词）
        if (prevTail.back().lower.size() >= 3 && prevTail.back().lower == curHead[0].lower) {
            size_t nextPos = trimLeadingJunk(curText, curHead[0].endPos);
            if (nextPos < curText.size() && curText.size() - nextPos >= 3) {
                return curText.substr(nextPos);
            }
        }
    }

    // 2. 中文/CJK 2~3 字精确边界重叠去重（如上句末尾 "在这种情况下，"，下句开头 "情况下我们..." 或 "情况我们..."）
    size_t prevEnd = prevFinalText.size();
    while (prevEnd >= 3) {
        unsigned char b0 = static_cast<unsigned char>(prevFinalText[prevEnd - 3]);
        unsigned char b1 = static_cast<unsigned char>(prevFinalText[prevEnd - 2]);
        unsigned char b2 = static_cast<unsigned char>(prevFinalText[prevEnd - 1]);
        bool isCjkPunct = (b0 == 0xE3 && b1 == 0x80 && (b2 == 0x82 || b2 == 0x81)) ||
                          (b0 == 0xEF && b1 == 0xBC && (b2 == 0x8C || b2 == 0x9F || b2 == 0x81 || b2 == 0x9B || b2 == 0x9A));
        if (isCjkPunct) {
            prevEnd -= 3;
        } else {
            break;
        }
    }
    size_t curStart = trimLeadingJunk(curText, 0);
    for (size_t overlapBytes : {size_t{9}, size_t{6}}) {
        if (prevEnd >= overlapBytes && curText.size() - curStart >= overlapBytes + 6) {
            bool all3ByteUtf8 = true;
            for (size_t off = 0; off < overlapBytes; off += 3) {
                if ((static_cast<unsigned char>(prevFinalText[prevEnd - overlapBytes + off]) & 0xF0) != 0xE0) {
                    all3ByteUtf8 = false;
                    break;
                }
            }
            if (all3ByteUtf8 &&
                std::memcmp(prevFinalText.data() + prevEnd - overlapBytes, curText.data() + curStart, overlapBytes) == 0) {
                size_t nextPos = trimLeadingJunk(curText, curStart + overlapBytes);
                if (nextPos < curText.size() && curText.size() - nextPos >= 6) {
                    return curText.substr(nextPos);
                }
            }
        }
    }

    return curText;
}

size_t LiveSubtitleService::ComputeCommonPrefixLen(const std::string& a, const std::string& b) {
    const size_t minLen = std::min(a.size(), b.size());
    size_t i = 0;
    while (i < minLen && a[i] == b[i]) {
        ++i;
    }
    // 回退到完整的 UTF-8 字符边界，避免截断多字节中文字符
    while (i > 0 && i < minLen && (static_cast<unsigned char>(a[i]) & 0xC0) == 0x80) {
        --i;
    }
    return i;
}

std::string LiveSubtitleService::NormalizeTranslationCacheKey(const std::string& text, LanguageCode targetLang) {
    std::string norm;
    norm.reserve(text.size() + 12);
    norm += std::to_string(static_cast<int>(targetLang));
    norm.push_back('|');

    bool prevSpace = true;
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prevSpace) {
                norm.push_back(' ');
                prevSpace = true;
            }
        } else {
            if (c < 0x80) {
                norm.push_back(static_cast<char>(std::tolower(c)));
            } else {
                norm.push_back(static_cast<char>(c));
            }
            prevSpace = false;
        }
    }

    // 去除末尾空白及孤立句末/从句标点，使 "Hello world" 与 "Hello world." 命中同一缓存
    while (!norm.empty()) {
        unsigned char last = static_cast<unsigned char>(norm.back());
        if (last == ' ' || last == '.' || last == ',' || last == '?' || last == '!' || last == ';' || last == ':') {
            norm.pop_back();
        } else if (norm.size() >= 3) {
            unsigned char b0 = static_cast<unsigned char>(norm[norm.size() - 3]);
            unsigned char b1 = static_cast<unsigned char>(norm[norm.size() - 2]);
            unsigned char b2 = static_cast<unsigned char>(norm[norm.size() - 1]);
            bool isCjkPunct = (b0 == 0xE3 && b1 == 0x80 && b2 == 0x82) || // 。
                              (b0 == 0xEF && b1 == 0xBC &&
                               (b2 == 0x8C || b2 == 0x9F || b2 == 0x81 || b2 == 0x9B || b2 == 0x9A)); // ，？！；：
            if (isCjkPunct) {
                norm.resize(norm.size() - 3);
            } else {
                break;
            }
        } else {
            break;
        }
    }
    return norm;
}

bool LiveSubtitleService::LookupTranslationCache(const std::string& key, std::string& outTranslated) const {
    if (key.empty()) return false;
    std::lock_guard<std::mutex> lock(m_transCacheMutex);
    for (auto it = m_transCache.rbegin(); it != m_transCache.rend(); ++it) {
        if (it->first == key) {
            outTranslated = it->second;
            return true;
        }
    }
    return false;
}

void LiveSubtitleService::StoreTranslationCache(const std::string& key, const std::string& translated) {
    if (key.empty() || translated.empty()) return;
    constexpr size_t kMaxCacheEntries = 32;
    std::lock_guard<std::mutex> lock(m_transCacheMutex);
    for (auto it = m_transCache.begin(); it != m_transCache.end(); ++it) {
        if (it->first == key) {
            m_transCache.erase(it);
            break;
        }
    }
    m_transCache.emplace_back(key, translated);
    while (m_transCache.size() > kMaxCacheEntries) {
        m_transCache.pop_front();
    }
}

size_t LiveSubtitleService::FindSentenceSplitIndex(const std::string& text,
                                                   bool allowClauseSplit,
                                                   bool allowConjunctionSplit) {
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

    size_t bestTerminalSplit = std::string::npos;
    size_t bestClauseSplit = std::string::npos;
    const size_t n = text.size();
    for (size_t i = 0; i < n; ) {
        size_t punctEnd = std::string::npos;
        bool isClausePunct = false;
        unsigned char c = static_cast<unsigned char>(text[i]);

        if (c == '?' || c == '!') {
            punctEnd = i + 1;
        } else if (c == '.') {
            bool prevDigit = (i > 0 && std::isdigit(static_cast<unsigned char>(text[i - 1])));
            bool nextDigit = (i + 1 < n && std::isdigit(static_cast<unsigned char>(text[i + 1])));
            bool isDecimal = prevDigit && nextDigit;
            bool isEllipsis = (i + 1 < n && text[i + 1] == '.') || (i > 0 && text[i - 1] == '.');
            if (!isDecimal && !isEllipsis && !isCommonAbbrev(i)) {
                // 英文句号后需紧跟空白或引号，避免切在域名/文件名（如 llama.cpp）中间
                if (i + 1 < n && (text[i + 1] == ' ' || text[i + 1] == '\t' || text[i + 1] == '\n' ||
                                  text[i + 1] == '"' || text[i + 1] == '\'')) {
                    punctEnd = i + 1;
                }
            }
        } else if (allowClauseSplit && (c == ',' || c == ';' || c == ':')) {
            bool prevDigit = (i > 0 && std::isdigit(static_cast<unsigned char>(text[i - 1])));
            bool nextDigit = (i + 1 < n && std::isdigit(static_cast<unsigned char>(text[i + 1])));
            bool isFormattedNum = (c == ',' || c == ':') && prevDigit && nextDigit;
            if (!isFormattedNum && i + 1 < n && (text[i + 1] == ' ' || text[i + 1] == '\t' || text[i + 1] == '\n')) {
                punctEnd = i + 1;
                isClausePunct = true;
            }
        } else if (i + 2 < n) {
            // UTF-8 中文全角句末标点: 。(\xE3\x80\x82) ？(\xEF\xBC\x9F) ！(\xEF\xBC\x81)
            unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
            unsigned char c2 = static_cast<unsigned char>(text[i + 2]);
            if ((c == 0xE3 && c1 == 0x80 && c2 == 0x82) ||
                (c == 0xEF && c1 == 0xBC && (c2 == 0x9F || c2 == 0x81))) {
                punctEnd = i + 3;
            } else if (allowClauseSplit && c == 0xEF && c1 == 0xBC && (c2 == 0x8C || c2 == 0x9B || c2 == 0x9A)) {
                // UTF-8 中文全角从句标点: ，(\xEF\xBC\x8C) ；(\xEF\xBC\x9B) ：(\xEF\xBC\x9A)
                punctEnd = i + 3;
                isClausePunct = true;
            }
        }

        if (punctEnd != std::string::npos) {
            // 吸收紧随标点后的闭合引号
            while (punctEnd < n && (text[punctEnd] == '"' || text[punctEnd] == '\'')) {
                ++punctEnd;
            }
            if (!isClausePunct) {
                if (punctEnd >= 8 && countTrailingNonSpace(punctEnd) >= 4) {
                    bestTerminalSplit = punctEnd;
                }
            } else {
                // 从句软切分：放宽至前缀 >= 12B 且后文 >= 4 非空字符，同时避开悬空功能词/否定词结尾
                if (punctEnd >= 12 && countTrailingNonSpace(punctEnd) >= 4 &&
                    !EndsWithDanglingWord(text.substr(0, i))) {
                    bestClauseSplit = punctEnd;
                }
            }
            i = punctEnd;
        } else {
            ++i;
        }
    }

    if (bestTerminalSplit != std::string::npos) {
        return bestTerminalSplit;
    }
    if (bestClauseSplit != std::string::npos) {
        return bestClauseSplit;
    }

    // 超长无标点英语句兜底：在从属/并列连词前按自然意群软切（顺句驱动），连词归属后半句
    if (allowConjunctionSplit && n >= 30) {
        static const char* kSplitConjunctions[] = {
            "because", "although", "though", "while", "when", "where", "which",
            "unless", "however", "whereas", "but", "so"
        };
        size_t bestConjSplit = std::string::npos;
        for (size_t i = 20; i < n; ++i) {
            if (text[i - 1] != ' ' || !std::isalpha(static_cast<unsigned char>(text[i]))) {
                continue;
            }
            size_t wordEnd = i;
            while (wordEnd < n && std::isalpha(static_cast<unsigned char>(text[wordEnd]))) {
                ++wordEnd;
            }
            if (wordEnd >= n || text[wordEnd] != ' ') {
                continue;
            }
            std::string w;
            w.reserve(wordEnd - i);
            for (size_t k = i; k < wordEnd; ++k) {
                w.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(text[k]))));
            }
            bool matched = false;
            for (const char* conj : kSplitConjunctions) {
                if (w == conj) {
                    matched = true;
                    break;
                }
            }
            if (!matched) continue;

            size_t splitAt = i;
            if (countTrailingNonSpace(splitAt) >= 8 && !EndsWithDanglingWord(text.substr(0, splitAt))) {
                bestConjSplit = splitAt;
            }
        }
        if (bestConjSplit != std::string::npos) {
            return bestConjSplit;
        }

        // 中文无标点长句兜底：在常见中文连词前软切（前缀 >= 18B 即 6 汉字，后文 >= 12B 即 4 汉字）
        static const char* kCjkConjunctions[] = {
            "但是", "不过", "因为", "所以", "然后", "而且", "如果", "虽然", "可是", "并且"
        };
        size_t bestCjkConjSplit = std::string::npos;
        for (const char* conj : kCjkConjunctions) {
            size_t clen = std::strlen(conj);
            size_t pos = text.find(conj, 18);
            while (pos != std::string::npos) {
                if (pos >= 18 && n - pos >= 12 && !EndsWithDanglingWord(text.substr(0, pos))) {
                    if (bestCjkConjSplit == std::string::npos || pos > bestCjkConjSplit) {
                        bestCjkConjSplit = pos;
                    }
                }
                pos = text.find(conj, pos + clen);
            }
        }
        return bestCjkConjSplit;
    }

    return std::string::npos;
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

size_t LiveSubtitleService::FindBestAudioCutPointWithSpans(const std::vector<float>& pcm16k,
                                                           size_t splitBytePos,
                                                           size_t totalTextBytes,
                                                           const std::vector<AsrTokenSpan>& spans,
                                                           const std::vector<int64_t>& boundaryTimesMs) {
    const size_t n = pcm16k.size();
    constexpr size_t kMinKeepHead = 2560; // 160ms
    constexpr size_t kMinKeepTail = 2560; // 160ms
    if (n <= kMinKeepHead + kMinKeepTail) {
        return n / 2;
    }

    if (!spans.empty()) {
        int64_t leftEndMs = -1;
        int64_t rightStartMs = -1;
        for (const auto& sp : spans) {
            if (sp.byteStart < splitBytePos) {
                leftEndMs = std::max(leftEndMs, sp.endMs);
            } else if (rightStartMs < 0) {
                rightStartMs = sp.startMs;
                break;
            }
        }

        if (leftEndMs >= 0) {
            int64_t midMs = (rightStartMs >= leftEndMs) ? ((leftEndMs + rightStartMs) / 2) : leftEndMs;
            size_t center = static_cast<size_t>(std::max<int64_t>(0, midMs) * 16);
            if (center >= kMinKeepHead && center <= n - kMinKeepTail) {
                // 有精确 CTC 帧时间戳时，仅在句间间隙 ±120ms 紧致窗口内寻找能量谷底，杜绝吞词与重词
                constexpr size_t kTightHalfWin = 1920; // +/- 120ms @ 16kHz
                constexpr size_t kRmsWin = 320;        // 20ms
                constexpr size_t kStep = 160;          // 10ms
                size_t lo = (center > kTightHalfWin) ? (center - kTightHalfWin) : kMinKeepHead;
                size_t hi = std::min(n - kMinKeepTail, center + kTightHalfWin);
                lo = std::max(lo, kMinKeepHead);
                if (lo < hi) {
                    size_t bestIdx = center;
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
                return center;
            }
        }
    }

    double ratio = (totalTextBytes > 0) ? (static_cast<double>(splitBytePos) / static_cast<double>(totalTextBytes)) : 0.5;

    // 若引擎提供 10ms 词边界时间戳（Cohere word_boundary_logits），将切点吸附到最近的真实词边界再微调谷底
    if (!boundaryTimesMs.empty()) {
        double clampedRatio = std::clamp(ratio, 0.15, 0.85);
        int64_t approxMs = static_cast<int64_t>((static_cast<double>(n) * clampedRatio) / 16.0);
        int64_t bestBoundaryMs = -1;
        int64_t bestDistMs = 450; // 仅在 ±450ms 合理邻域内吸附
        for (int64_t bMs : boundaryTimesMs) {
            size_t bSample = static_cast<size_t>(std::max<int64_t>(0, bMs) * 16);
            if (bSample < kMinKeepHead || bSample > n - kMinKeepTail) continue;
            int64_t dist = std::abs(bMs - approxMs);
            if (dist < bestDistMs) {
                bestDistMs = dist;
                bestBoundaryMs = bMs;
            }
        }
        if (bestBoundaryMs >= 0) {
            size_t center = static_cast<size_t>(bestBoundaryMs * 16);
            constexpr size_t kMicroHalfWin = 960; // +/- 60ms 精调
            constexpr size_t kRmsWin = 320;
            constexpr size_t kStep = 160;
            size_t lo = (center > kMicroHalfWin) ? (center - kMicroHalfWin) : kMinKeepHead;
            size_t hi = std::min(n - kMinKeepTail, center + kMicroHalfWin);
            lo = std::max(lo, kMinKeepHead);
            if (lo < hi) {
                size_t bestIdx = center;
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
            return center;
        }
    }

    return FindBestAudioCutPoint(pcm16k, ratio);
}

size_t LiveSubtitleService::FindTailEnergyValley(const std::vector<float>& pcm16k, size_t searchTailSamples) {
    const size_t n = pcm16k.size();
    constexpr size_t kMinKeepTail = 2560; // 至少保留 160ms 给下一句衔接
    constexpr size_t kRmsWin = 320;       // 20ms
    constexpr size_t kStep = 160;         // 10ms
    if (n <= kMinSpeechSamples + kMinKeepTail) {
        return n;
    }

    size_t lo = (n > searchTailSamples) ? (n - searchTailSamples) : kMinSpeechSamples;
    lo = std::max(lo, kMinSpeechSamples);
    size_t hi = n - kMinKeepTail;
    if (lo >= hi) {
        return hi;
    }

    size_t bestIdx = hi;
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

    // 跨句边界重复词自动去重（仅对新句 segId > 上一条定稿 segId 生效）
    std::string cleanedText = text;
    {
        std::lock_guard<std::mutex> lock(m_lastFinalTextMutex);
        if (!m_lastFinalizedText.empty() && segId > m_lastFinalizedTextSegId) {
            cleanedText = StripBoundaryOverlap(m_lastFinalizedText, text);
        }
        if (isFinal) {
            m_lastFinalizedTextSegId = segId;
            m_lastFinalizedText = cleanedText;
        }
    }
    if (cleanedText.empty()) return;

    SubtitleSegment seg;
    seg.id = segId;
    seg.isFinal = isFinal;
    seg.timestamp = CurrentTimeString();
    seg.sourceText = cleanedText;
    seg.detectedLang = detectedLang;
    seg.asrElapsedMs = elapsedMs;

    bool skipTranslation = !opts.enableTranslation ||
                           ShouldSkipTranslation(seg.detectedLang, seg.sourceText, opts.sourceLang, opts.targetLang);
    seg.translationSkipped = skipTranslation;

    NotifySubtitle(seg);

    if (skipTranslation) {
        // 同语种跳过翻译时，顺带取消仍在执行的旧句翻译以立刻释放算力
        if (m_translationInFlight.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(m_transCancelMutex);
            if (m_activeTransCancel) {
                m_activeTransCancel->store(true, std::memory_order_release);
                m_activeTransCancel.reset();
            }
            m_translationInFlight.store(false, std::memory_order_release);
        }
        return;
    }

    if (isFinal) {
        DispatchTranslation(seg, false);
    } else {
        // LocalAgreement-2：更新同句稳定前缀并计算本次与上次预览的公共前缀长度
        size_t stablePrefixLen = 0;
        bool shouldDraftTranslate = false;
        auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(m_draftTransMutex);
            if (segId == m_prevDraftStableSegId) {
                stablePrefixLen = ComputeCommonPrefixLen(m_prevDraftStableText, cleanedText);
            }
            m_prevDraftStableSegId = segId;
            m_prevDraftStableText = cleanedText;

            // 若上一句的定稿翻译正在收尾（< 1500ms），草稿不抢占取消它，避免上句译文腰斩
            bool finalProtected = m_translationInFlight.load(std::memory_order_acquire) &&
                                  m_inFlightIsFinal.load(std::memory_order_acquire) &&
                                  std::chrono::duration_cast<std::chrono::milliseconds>(now - m_inFlightStartTime).count() < 1500;

            // 若英文/中文末尾停在悬空功能词/否定词，延迟一拍等实词出现再译
            if (!finalProtected && !m_translationInFlight.load(std::memory_order_acquire) &&
                !EndsWithDanglingWord(cleanedText)) {
                bool newSeg = (segId != m_lastDraftTransSegId);
                int64_t elapsedSinceLast = std::chrono::duration_cast<std::chrono::milliseconds>(
                                               now - m_lastDraftTransTime)
                                               .count();
                if (newSeg) {
                    shouldDraftTranslate = (cleanedText.size() >= 12 && (stablePrefixLen >= 8 || cleanedText.size() >= 20));
                } else if (cleanedText.size() >= m_lastDraftTransLen + 22 &&
                           (stablePrefixLen >= m_lastDraftTransLen + 8 || elapsedSinceLast >= 900)) {
                    shouldDraftTranslate = true;
                } else if (cleanedText.size() != m_lastDraftTransLen && elapsedSinceLast >= 1000) {
                    shouldDraftTranslate = true;
                }
                if (shouldDraftTranslate) {
                    m_lastDraftTransSegId = segId;
                    m_lastDraftTransLen = cleanedText.size();
                    m_lastDraftTransTime = now;
                }
            }
        }
        if (shouldDraftTranslate) {
            DispatchTranslation(seg, true);
        }
    }
}

std::string LiveSubtitleService::ResolveAsrLangHint(const IAsrEngine* asrEngine,
                                                    const SubtitleSessionOptions& opts,
                                                    size_t audioSamples,
                                                    bool isFinal) {
    if (opts.sourceLang != LanguageCode::AutoDetect) {
        return LanguageHelper::GetCodeName(opts.sourceLang);
    }
    // 仅对 Cohere 引擎启用短片段 (<4s) 语种惯性锁定；SenseVoiceSmall 严格保持原 "auto" 行为不变
    if (!asrEngine || asrEngine->GetEngineName().find("Cohere") == std::string::npos) {
        return "auto";
    }

    std::lock_guard<std::mutex> lock(m_stickyLangMutex);
    if (m_stickyCohereLang.empty()) {
        return "auto";
    }
    // 长句 (>= 4s) 或每 5 条定稿放开一次 auto 探测，自动感知语种切换
    if (audioSamples >= 16000 * 4) {
        return "auto";
    }
    if (isFinal && m_cohereFinalCountSinceProbe >= 5) {
        m_cohereFinalCountSinceProbe = 0;
        return "auto";
    }
    return m_stickyCohereLang;
}

void LiveSubtitleService::RecordDetectedLangForCohere(const IAsrEngine* asrEngine,
                                                      const std::string& detectedLang,
                                                      size_t audioSamples,
                                                      bool isFinal) {
    if (!asrEngine || asrEngine->GetEngineName().find("Cohere") == std::string::npos) {
        return;
    }
    if (detectedLang.empty() || detectedLang == "nospeech") {
        return;
    }
    std::lock_guard<std::mutex> lock(m_stickyLangMutex);
    if (isFinal) {
        ++m_cohereFinalCountSinceProbe;
    }
    // 仅由定稿句或 >= 2.5s 的较长预览更新语种惯性，防止极短误判污染缓存
    if (isFinal || audioSamples >= 16000 * 25 / 10) {
        m_stickyCohereLang = detectedLang;
    }
}

void LiveSubtitleService::ProcessPreviewJobAsync(PreviewJob job) {
    if (job.audio.size() < 8000 || job.segId <= m_latestFinalizedSegId.load(std::memory_order_acquire)) {
        return;
    }

    auto asrEngine = m_modelManager ? m_modelManager->GetAsrEngine() : nullptr;
    if (!asrEngine || !asrEngine->IsLoaded()) {
        return;
    }

    SubtitleSessionOptions opts;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        opts = m_options;
    }

    std::string langHint = ResolveAsrLangHint(asrEngine.get(), opts, job.audio.size(), false);
    AsrResult asr = asrEngine->Transcribe(job.audio.data(), job.audio.size(), 16000, langHint);
    if (!asr.success || asr.text.empty() || m_stopRequested.load(std::memory_order_acquire)) {
        return;
    }
    RecordDetectedLangForCohere(asrEngine.get(), asr.detectedLanguage, job.audio.size(), false);

    // 若本句在推理期间已被 VAD 定稿，丢弃过期预览避免倒退
    if (job.segId <= m_latestFinalizedSegId.load(std::memory_order_acquire)) {
        return;
    }

    bool allowClauseSplit = (job.audio.size() >= 16000 * 18 / 10); // >= 1.8s 启用从句逗号/分号早切
    bool allowConjSplit = (job.audio.size() >= 16000 * 32 / 10);   // >= 3.2s 无标点时启用连词前意群软切
    size_t splitPos = FindSentenceSplitIndex(asr.text, allowClauseSplit, allowConjSplit);
    if (splitPos != std::string::npos && job.audio.size() >= 16000) {
        std::string completedText = asr.text.substr(0, splitPos);
        while (!completedText.empty() && completedText.back() == ' ') {
            completedText.pop_back();
        }

        size_t cutSample = FindBestAudioCutPointWithSpans(
            job.audio, splitPos, asr.text.size(), asr.tokenSpans, asr.boundaryTimesMs);
        uint64_t newSegId = m_nextSegmentId.fetch_add(1, std::memory_order_relaxed);
        m_latestFinalizedSegId.store(job.segId, std::memory_order_release);

        {
            std::lock_guard<std::mutex> lock(m_trimMutex);
            m_pendingTrim.active = true;
            m_pendingTrim.targetSegId = job.segId;
            m_pendingTrim.absoluteCutSample = job.startStreamSample + cutSample;
            m_pendingTrim.newSegId = newSegId;
        }

        EmitRecognizedSegment(job.segId, completedText, asr.detectedLanguage, asr.elapsedMs, true, opts);
        return;
    }

    // 连续预览文本无变化时跳过重复推送，避免无意义的跨线程 UI 重绘与排版开销
    if (job.segId == m_lastEmittedDraftSegId && asr.text == m_lastEmittedDraftText) {
        return;
    }
    m_lastEmittedDraftSegId = job.segId;
    m_lastEmittedDraftText = asr.text;

    EmitRecognizedSegment(job.segId, asr.text, asr.detectedLanguage, asr.elapsedMs, false, opts);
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

    // 标点引导提前切句：若已出现完整句末标点（>=1.8s 放宽至逗号，>=3.2s 放宽至连词前）立即定稿前句并精准裁剪音频
    bool allowClauseSplit = (speechBuf.size() >= 16000 * 18 / 10);
    bool allowConjSplit = (speechBuf.size() >= 16000 * 32 / 10);
    size_t splitPos = FindSentenceSplitIndex(asr.text, allowClauseSplit, allowConjSplit);
    if (splitPos != std::string::npos && speechBuf.size() >= 16000) {
        std::string completedText = asr.text.substr(0, splitPos);
        while (!completedText.empty() && completedText.back() == ' ') {
            completedText.pop_back();
        }

        size_t cutSample = FindBestAudioCutPointWithSpans(speechBuf, splitPos, asr.text.size(), asr.tokenSpans);

        EmitRecognizedSegment(currentSegId, completedText, asr.detectedLanguage, asr.elapsedMs, true, opts);

        // 裁剪已定稿句子的音频，保留 CTC 句间谷底之后的剩余语音继续识别
        if (cutSample > 0 && cutSample < speechBuf.size()) {
            speechBuf.erase(speechBuf.begin(), speechBuf.begin() + static_cast<std::ptrdiff_t>(cutSample));
        } else {
            speechBuf.clear();
        }

        currentSegId = m_nextSegmentId.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // 未出现可切分的标点，推送常规实时草稿预览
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

    std::string langHint = ResolveAsrLangHint(asrEngine.get(), opts, audioData.size(), isFinal);
    AsrResult asr = asrEngine->Transcribe(audioData.data(), audioData.size(), 16000, langHint);
    if (!asr.success || asr.text.empty()) {
        return;
    }
    RecordDetectedLangForCohere(asrEngine.get(), asr.detectedLanguage, audioData.size(), isFinal);

    EmitRecognizedSegment(segId, asr.text, asr.detectedLanguage, asr.elapsedMs, isFinal, opts);
}

void LiveSubtitleService::DispatchTranslation(SubtitleSegment seg, bool isDraft) {
    if (!m_modelManager) return;

    SubtitleSessionOptions opts;
    {
        std::lock_guard<std::mutex> lock(m_optMutex);
        opts = m_options;
    }

    // 1. 优先查归一化翻译 LRU 缓存（如定稿文本与刚译完的最后一次草稿一致，0 耗时直接复用，避免重复 LLM 推理）
    const std::string cacheKey = NormalizeTranslationCacheKey(seg.sourceText, opts.targetLang);
    std::string cachedTranslation;
    if (LookupTranslationCache(cacheKey, cachedTranslation)) {
        if (!isDraft) {
            m_latestTransSegId.store(seg.id, std::memory_order_release);
        }
        seg.translatedText = std::move(cachedTranslation);
        NotifySubtitle(seg);
        return;
    }

    // 确认翻译服务已就绪才执行翻译，避免在未配置翻译模型时刷报错
    auto health = m_modelManager->GetHealthStatus(TargetModelType::Translation);
    if (health.state != ServerHealthState::Ready) {
        return;
    }

    // 2. 若正在收尾的是定稿翻译且未超时 (<1500ms)，拒绝草稿抢占取消
    if (isDraft && m_translationInFlight.load(std::memory_order_acquire) &&
        m_inFlightIsFinal.load(std::memory_order_acquire)) {
        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(m_draftTransMutex);
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - m_inFlightStartTime).count() < 1500) {
            return;
        }
    }

    LanguageCode srcCode = opts.sourceLang;
    if (srcCode == LanguageCode::AutoDetect && !seg.detectedLang.empty()) {
        srcCode = LanguageHelper::FromCodeName(seg.detectedLang);
    }

    // 若为定稿翻译，立即取消积压的旧句或草稿翻译，确保算力始终优先服务于最新定稿
    if (!isDraft) {
        m_latestTransSegId.store(seg.id, std::memory_order_release);
    } else if (seg.id < m_latestTransSegId.load(std::memory_order_acquire)) {
        return;
    } else {
        m_latestTransSegId.store(seg.id, std::memory_order_release);
    }

    auto cancelToken = std::make_shared<std::atomic<bool>>(false);
    {
        std::lock_guard<std::mutex> lock(m_transCancelMutex);
        if (m_activeTransCancel) {
            m_activeTransCancel->store(true, std::memory_order_release);
        }
        m_activeTransCancel = cancelToken;
    }
    {
        std::lock_guard<std::mutex> lock(m_draftTransMutex);
        m_inFlightStartTime = std::chrono::steady_clock::now();
    }
    m_inFlightIsFinal.store(!isDraft, std::memory_order_release);
    m_translationInFlight.store(true, std::memory_order_release);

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
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - *lastEmitTime).count() >= 60) {
                *lastEmitTime = now;
                SubtitleSegment partial = seg;
                partial.translatedText = *streamedText;
                partial.isTranslationPartial = true;
                NotifySubtitle(partial);
            }
        },
        [this, seg, cancelToken, cacheKey](bool success, const std::string& fullText, const std::string&) mutable {
            {
                std::lock_guard<std::mutex> lock(m_transCancelMutex);
                if (m_activeTransCancel == cancelToken) {
                    m_translationInFlight.store(false, std::memory_order_release);
                    m_inFlightIsFinal.store(false, std::memory_order_release);
                }
            }
            if (cancelToken->load(std::memory_order_acquire)) {
                return;
            }
            if (success && !fullText.empty()) {
                StoreTranslationCache(cacheKey, fullText);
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
    uint64_t speechStartStreamSample = 0;

    for (size_t offset = 0; offset + kVadChunkSamples <= pcm16k.size(); offset += kVadChunkSamples) {
        ProcessVadChunk(pcm16k.data() + offset, preRoll, speechBuf, inSpeech, silenceMs, msSincePreview,
                        currentSegId, speechStartStreamSample, false, 0);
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
