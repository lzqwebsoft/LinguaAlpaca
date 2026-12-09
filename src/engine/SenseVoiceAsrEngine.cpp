#pragma execution_character_set("utf-8")
#include "SenseVoiceAsrEngine.hpp"
#include "core/Logger.hpp"
#include "core/ModelPresets.hpp"

#include <nlohmann/json.hpp>
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#include <wx/string.h>
#endif

namespace LinguaAlpaca {

namespace {

constexpr int kTargetSampleRate = 16000;
constexpr int kFrameLen = 400;   // 25 ms @ 16kHz
constexpr int kFrameShift = 160; // 10 ms @ 16kHz
constexpr int kFftSize = 512;
constexpr int kNumBins = kFftSize / 2 + 1; // 257
constexpr int kNumMelBins = 80;
constexpr int kLfrM = 7;
constexpr int kLfrN = 6;
constexpr int kLfrDim = kNumMelBins * kLfrM; // 560
constexpr double kPi = 3.14159265358979323846;

inline float HzToMel(float hz) {
    return 1127.0f * std::log(1.0f + hz / 700.0f);
}

inline float MelToHz(float mel) {
    return 700.0f * (std::exp(mel / 1127.0f) - 1.0f);
}

// 原地 Radix-2 Cooley-Tukey FFT (长度必须为 2 的幂)
void FftInPlace(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * kPi / static_cast<double>(len);
        std::complex<float> wlen(static_cast<float>(std::cos(ang)), static_cast<float>(std::sin(ang)));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (size_t j = 0; j < len / 2; ++j) {
                auto u = a[i + j];
                auto v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

struct FbankTables {
    std::vector<float> hammingWindow;
    std::vector<std::vector<float>> melFilters; // [80][257]
    std::vector<std::pair<int, int>> melBinRanges; // [80] 非零频点区间 [startBin, endBin)

    FbankTables() {
        hammingWindow.resize(kFrameLen);
        for (int n = 0; n < kFrameLen; ++n) {
            hammingWindow[n] = static_cast<float>(0.54 - 0.46 * std::cos(2.0 * kPi * n / (kFrameLen - 1)));
        }

        const float lowMel = HzToMel(20.0f);
        const float highMel = HzToMel(static_cast<float>(kTargetSampleRate) * 0.5f);
        const float melDelta = (highMel - lowMel) / static_cast<float>(kNumMelBins + 1);
        const float fftBinWidth = static_cast<float>(kTargetSampleRate) / static_cast<float>(kFftSize);

        melFilters.assign(kNumMelBins, std::vector<float>(kNumBins, 0.0f));
        melBinRanges.assign(kNumMelBins, {0, 0});
        for (int m = 0; m < kNumMelBins; ++m) {
            float leftMel = lowMel + m * melDelta;
            float centerMel = lowMel + (m + 1) * melDelta;
            float rightMel = lowMel + (m + 2) * melDelta;
            int firstNz = kNumBins;
            int lastNz = -1;

            for (int bin = 0; bin < kNumBins; ++bin) {
                float freq = bin * fftBinWidth;
                float mel = HzToMel(freq);
                float weight = 0.0f;
                if (mel > leftMel && mel < centerMel) {
                    weight = (mel - leftMel) / (centerMel - leftMel);
                } else if (mel >= centerMel && mel < rightMel) {
                    weight = (rightMel - mel) / (rightMel - centerMel);
                }
                melFilters[m][bin] = weight;
                if (weight > 0.0f) {
                    if (bin < firstNz) firstNz = bin;
                    lastNz = bin;
                }
            }
            if (lastNz >= firstNz) {
                melBinRanges[m] = {firstNz, lastNz + 1};
            }
        }
    }

    static const FbankTables& Get() {
        static const FbankTables instance;
        return instance;
    }
};

std::vector<float> ParseFloatListString(const std::string& text) {
    std::vector<float> vals;
    std::string cleaned = text;
    for (char& ch : cleaned) {
        if (ch == ',' || ch == '[' || ch == ']') {
            ch = ' ';
        }
    }
    std::istringstream iss(cleaned);
    float v = 0.0f;
    while (iss >> v) {
        vals.push_back(v);
    }
    return vals;
}

bool IsUtf8CjkChar(const std::string& s, size_t pos) {
    if (pos + 2 >= s.size()) return false;
    unsigned char c0 = static_cast<unsigned char>(s[pos]);
    unsigned char c1 = static_cast<unsigned char>(s[pos + 1]);
    unsigned char c2 = static_cast<unsigned char>(s[pos + 2]);
    if ((c0 & 0xF0) != 0xE0) return false;
    uint32_t cp = ((c0 & 0x0F) << 12) | ((c1 & 0x3F) << 6) | (c2 & 0x3F);
    return (cp >= 0x3000 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

} // namespace

struct SenseVoiceAsrEngine::Impl {
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    std::vector<std::string> inputNames;
    std::vector<ONNXTensorElementDataType> inputTypes;
    std::vector<std::string> outputNames;
    std::vector<std::string> vocab;
    std::vector<float> cmvnAddShift;
    std::vector<float> cmvnRescale;
    std::mutex sessionMutex;
};

SenseVoiceAsrEngine::SenseVoiceAsrEngine()
    : m_impl(std::make_unique<Impl>()) {
}

SenseVoiceAsrEngine::~SenseVoiceAsrEngine() {
    Unload();
}

std::string SenseVoiceAsrEngine::ResolveModelPath(const std::string& path) {
    if (path.empty()) return {};
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::u8path(path);
    if (fs::is_regular_file(p, ec)) {
        return p.u8string();
    }
    if (fs::is_directory(p, ec)) {
        for (const auto& name : ModelPresets::Asr::CandidateFileNames()) {
            fs::path candidate = p / name;
            if (fs::is_regular_file(candidate, ec)) {
                return candidate.u8string();
            }
        }
        for (const auto& entry : fs::directory_iterator(p, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".onnx") {
                return entry.path().u8string();
            }
        }
    }
    return {};
}

bool SenseVoiceAsrEngine::ParseAmMvn(const std::string& mvnPath,
                                     std::vector<float>& outAddShift,
                                     std::vector<float>& outRescale) {
    outAddShift.clear();
    outRescale.clear();

    namespace fs = std::filesystem;
    std::ifstream ifs(fs::u8path(mvnPath));
    if (!ifs.is_open()) {
        return false;
    }

    std::string line;
    enum class Section { None, AddShift, Rescale };
    Section sec = Section::None;

    while (std::getline(ifs, line)) {
        if (line.find("<AddShift>") != std::string::npos) {
            sec = Section::AddShift;
            continue;
        }
        if (line.find("<Rescale>") != std::string::npos) {
            sec = Section::Rescale;
            continue;
        }
        if (sec == Section::None) {
            continue;
        }
        size_t lb = line.find('[');
        size_t rb = line.find(']');
        if (lb != std::string::npos) {
            std::string body = (rb != std::string::npos && rb > lb)
                                   ? line.substr(lb + 1, rb - lb - 1)
                                   : line.substr(lb + 1);
            auto vals = ParseFloatListString(body);
            if (!vals.empty()) {
                if (sec == Section::AddShift) {
                    outAddShift = std::move(vals);
                } else if (sec == Section::Rescale) {
                    outRescale = std::move(vals);
                }
                sec = Section::None;
            }
        }
    }

    return !outAddShift.empty() && outAddShift.size() == outRescale.size();
}

bool SenseVoiceAsrEngine::LoadVocab(const std::string& modelDir, std::vector<std::string>& outTokens) {
    outTokens.clear();
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path dir = fs::u8path(modelDir);

    // 1. 优先尝试 tokens.json (haixuantao/SenseVoiceSmall-onnx 标准格式)
    fs::path tokensJson = dir / "tokens.json";
    if (fs::is_regular_file(tokensJson, ec)) {
        try {
            std::ifstream ifs(tokensJson);
            nlohmann::json j = nlohmann::json::parse(ifs);
            if (j.is_array()) {
                outTokens.reserve(j.size());
                for (const auto& item : j) {
                    outTokens.push_back(item.is_string() ? item.get<std::string>() : "");
                }
                if (!outTokens.empty()) {
                    return true;
                }
            } else if (j.is_object()) {
                int maxId = -1;
                std::vector<std::pair<int, std::string>> pairs;
                for (auto it = j.begin(); it != j.end(); ++it) {
                    if (it.value().is_number_integer()) {
                        int id = it.value().get<int>();
                        if (id >= 0) {
                            maxId = (std::max)(maxId, id);
                            pairs.emplace_back(id, it.key());
                        }
                    } else if (it.value().is_string()) {
                        try {
                            int id = std::stoi(it.key());
                            if (id >= 0) {
                                maxId = (std::max)(maxId, id);
                                pairs.emplace_back(id, it.value().get<std::string>());
                            }
                        } catch (...) {}
                    }
                }
                if (maxId >= 0) {
                    outTokens.assign(static_cast<size_t>(maxId + 1), "");
                    for (const auto& kv : pairs) {
                        outTokens[static_cast<size_t>(kv.first)] = kv.second;
                    }
                    return true;
                }
            }
        } catch (const std::exception& e) {
            LOG_ERROR("SenseVoiceAsrEngine", std::string("Failed to parse tokens.json: ") + e.what());
        }
    }

    // 2. 回退尝试 tokens.txt (sherpa-onnx 标准格式: "<token> <id>")
    fs::path tokensTxt = dir / "tokens.txt";
    if (fs::is_regular_file(tokensTxt, ec)) {
        std::ifstream ifs(tokensTxt);
        std::string line;
        int maxId = -1;
        std::vector<std::pair<int, std::string>> pairs;
        while (std::getline(ifs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            size_t lastSpace = line.rfind(' ');
            if (lastSpace != std::string::npos && lastSpace + 1 < line.size()) {
                try {
                    int id = std::stoi(line.substr(lastSpace + 1));
                    std::string piece = line.substr(0, lastSpace);
                    if (id >= 0) {
                        maxId = (std::max)(maxId, id);
                        pairs.emplace_back(id, std::move(piece));
                    }
                } catch (...) {}
            }
        }
        if (maxId >= 0) {
            outTokens.assign(static_cast<size_t>(maxId + 1), "");
            for (const auto& kv : pairs) {
                outTokens[static_cast<size_t>(kv.first)] = kv.second;
            }
            return true;
        }
    }

    return false;
}

std::vector<float> SenseVoiceAsrEngine::ResampleTo16k(const float* samples, size_t numSamples, int srcSampleRate) {
    if (!samples || numSamples == 0) return {};
    if (srcSampleRate <= 0 || srcSampleRate == kTargetSampleRate) {
        return std::vector<float>(samples, samples + numSamples);
    }

    const double ratio = static_cast<double>(srcSampleRate) / static_cast<double>(kTargetSampleRate);
    const size_t outLen = static_cast<size_t>(std::floor(static_cast<double>(numSamples) / ratio));
    std::vector<float> out(outLen);
    for (size_t i = 0; i < outLen; ++i) {
        double srcPos = static_cast<double>(i) * ratio;
        size_t idx = static_cast<size_t>(srcPos);
        double frac = srcPos - static_cast<double>(idx);
        float s0 = samples[idx];
        float s1 = (idx + 1 < numSamples) ? samples[idx + 1] : s0;
        out[i] = static_cast<float>(s0 + (s1 - s0) * frac);
    }
    return out;
}

bool SenseVoiceAsrEngine::ComputeLfrFeatures(const float* pcm16k,
                                             size_t numSamples,
                                             const std::vector<float>& addShift,
                                             const std::vector<float>& rescale,
                                             std::vector<float>& outFeatures,
                                             int& outNumFrames) {
    outFeatures.clear();
    outNumFrames = 0;
    if (!pcm16k || numSamples < static_cast<size_t>(kFrameLen)) {
        return false;
    }

    const auto& tables = FbankTables::Get();
    const int numRawFrames = static_cast<int>((numSamples - kFrameLen) / kFrameShift + 1);
    if (numRawFrames <= 0) {
        return false;
    }

    std::vector<float> fbank(static_cast<size_t>(numRawFrames) * kNumMelBins, 0.0f);
    std::vector<float> frameBuf(kFrameLen, 0.0f);
    std::vector<std::complex<float>> fftBuf(kFftSize);

    for (int f = 0; f < numRawFrames; ++f) {
        const size_t offset = static_cast<size_t>(f) * kFrameShift;

        // 1. 按 FunASR/Kaldi 规范缩放至 16-bit PCM 幅度并去直流偏移
        double mean = 0.0;
        for (int i = 0; i < kFrameLen; ++i) {
            float val = pcm16k[offset + i] * 32768.0f;
            frameBuf[i] = val;
            mean += val;
        }
        mean /= static_cast<double>(kFrameLen);
        for (int i = 0; i < kFrameLen; ++i) {
            frameBuf[i] -= static_cast<float>(mean);
        }

        // 2. 预加重 (0.97) 与 Hamming 窗
        for (int i = kFrameLen - 1; i >= 1; --i) {
            frameBuf[i] = (frameBuf[i] - 0.97f * frameBuf[i - 1]) * tables.hammingWindow[i];
        }
        frameBuf[0] = (frameBuf[0] - 0.97f * frameBuf[0]) * tables.hammingWindow[0];

        // 3. 512 点 FFT 与功率谱
        for (int i = 0; i < kFrameLen; ++i) {
            fftBuf[i] = std::complex<float>(frameBuf[i], 0.0f);
        }
        for (int i = kFrameLen; i < kFftSize; ++i) {
            fftBuf[i] = std::complex<float>(0.0f, 0.0f);
        }
        FftInPlace(fftBuf);

        float powerSpec[kNumBins];
        for (int k = 0; k < kNumBins; ++k) {
            float re = fftBuf[k].real();
            float im = fftBuf[k].imag();
            powerSpec[k] = re * re + im * im;
        }

        // 4. 80 维 Mel 滤波器组对数能量（仅遍历各滤波器非零频点区间，提速 ~20x）
        float* dst = fbank.data() + static_cast<size_t>(f) * kNumMelBins;
        for (int m = 0; m < kNumMelBins; ++m) {
            float energy = 0.0f;
            const auto& filt = tables.melFilters[m];
            const auto [binStart, binEnd] = tables.melBinRanges[m];
            for (int k = binStart; k < binEnd; ++k) {
                energy += powerSpec[k] * filt[k];
            }
            dst[m] = std::log((std::max)(energy, 1e-10f));
        }
    }

    // 5. LFR 堆叠 (lfr_m = 7, lfr_n = 6): 左侧填充 (m - 1)/2 = 3 帧第 0 帧
    const int leftPad = (kLfrM - 1) / 2;
    const int paddedFrames = numRawFrames + leftPad;
    const int numLfrFrames = static_cast<int>(std::ceil(static_cast<double>(numRawFrames) / static_cast<double>(kLfrN)));
    outNumFrames = numLfrFrames;
    outFeatures.resize(static_cast<size_t>(numLfrFrames) * kLfrDim);

    const bool hasCmvn = (addShift.size() == kLfrDim && rescale.size() == kLfrDim);

    for (int i = 0; i < numLfrFrames; ++i) {
        float* outRow = outFeatures.data() + static_cast<size_t>(i) * kLfrDim;
        for (int k = 0; k < kLfrM; ++k) {
            int paddedIdx = i * kLfrN + k;
            int rawIdx = paddedIdx - leftPad;
            if (rawIdx < 0) rawIdx = 0;
            if (rawIdx >= numRawFrames) rawIdx = numRawFrames - 1;
            const float* srcRow = fbank.data() + static_cast<size_t>(rawIdx) * kNumMelBins;
            std::copy(srcRow, srcRow + kNumMelBins, outRow + k * kNumMelBins);
        }
        if (hasCmvn) {
            for (int d = 0; d < kLfrDim; ++d) {
                outRow[d] = (outRow[d] + addShift[d]) * rescale[d];
            }
        }
    }
    (void)paddedFrames;
    return true;
}

int SenseVoiceAsrEngine::MapLanguageToId(const std::string& langHint) {
    if (langHint == "zh" || langHint == "zh-Hant") return 3;
    if (langHint == "en") return 4;
    if (langHint == "yue") return 7;
    if (langHint == "ja") return 11;
    if (langHint == "ko") return 12;
    if (langHint == "nospeech") return 13;
    return 0; // auto
}

std::string SenseVoiceAsrEngine::DecodeCtcTokens(const std::vector<int>& tokenIds,
                                                 const std::vector<std::string>& vocab,
                                                 std::string& outDetectedLang) {
    std::vector<AsrTokenSpan> unusedSpans;
    return DecodeCtcTokensWithTimestamps(tokenIds, vocab, 0, 60, outDetectedLang, unusedSpans);
}

std::string SenseVoiceAsrEngine::DecodeCtcTokensWithTimestamps(const std::vector<int>& tokenIds,
                                                               const std::vector<std::string>& vocab,
                                                               int prefixFrames,
                                                               int frameShiftMs,
                                                               std::string& outDetectedLang,
                                                               std::vector<AsrTokenSpan>& outSpans,
                                                               std::string* outDetectedEvent) {
    outDetectedLang.clear();
    outSpans.clear();
    if (outDetectedEvent) outDetectedEvent->clear();
    if (tokenIds.empty() || vocab.empty()) return {};

    struct CollapsedToken {
        int id{0};
        int startFrame{0};
        int endFrame{0};
    };

    // 1. CTC 去重与跳过 blank (id == 0)，同时记录每个词元占用的首尾帧号
    std::vector<CollapsedToken> collapsed;
    collapsed.reserve(tokenIds.size());
    int prev = -1;
    for (size_t t = 0; t < tokenIds.size(); ++t) {
        int id = tokenIds[t];
        int frameIdx = static_cast<int>(t);
        if (id == prev) {
            if (!collapsed.empty() && id > 0) {
                collapsed.back().endFrame = frameIdx;
            }
        } else {
            if (id > 0 && static_cast<size_t>(id) < vocab.size()) {
                collapsed.push_back({id, frameIdx, frameIdx});
            }
            prev = id;
        }
    }

    // 2. 拼接词元并还原 SentencePiece ▁ (\xE2\x96\x81) 为空格，同时逐字节记录归属词元索引
    std::string text;
    std::vector<int> byteTokenIdx;
    text.reserve(collapsed.size() * 4);
    byteTokenIdx.reserve(collapsed.size() * 4);
    std::string detectedEvent;

    for (size_t tokIdx = 0; tokIdx < collapsed.size(); ++tokIdx) {
        const std::string& piece = vocab[static_cast<size_t>(collapsed[tokIdx].id)];
        if (piece.empty()) continue;

        if (piece.size() >= 4 && piece.rfind("<|", 0) == 0 && piece.substr(piece.size() - 2) == "|>") {
            std::string tag = piece.substr(2, piece.size() - 4);
            if (tag == "zh" || tag == "en" || tag == "ja" || tag == "ko" || tag == "yue" || tag == "nospeech") {
                outDetectedLang = tag;
            } else if (tag == "Speech" || tag == "BGM" || tag == "Music" || tag == "Applause" ||
                       tag == "Laughter" || tag == "Crying" || tag == "Sneeze" || tag == "Cough" ||
                       tag == "Event_UNK") {
                detectedEvent = tag;
            }
            continue;
        }
        if (piece == "<blank>" || piece == "<unk>" || piece == "<s>" || piece == "</s>") {
            continue;
        }

        for (size_t i = 0; i < piece.size();) {
            if (i + 2 < piece.size() &&
                static_cast<unsigned char>(piece[i]) == 0xE2 &&
                static_cast<unsigned char>(piece[i + 1]) == 0x96 &&
                static_cast<unsigned char>(piece[i + 2]) == 0x81) {
                text.push_back(' ');
                byteTokenIdx.push_back(static_cast<int>(tokIdx));
                i += 3;
            } else {
                text.push_back(piece[i]);
                byteTokenIdx.push_back(static_cast<int>(tokIdx));
                ++i;
            }
        }
    }

    if (outDetectedEvent) {
        *outDetectedEvent = detectedEvent;
    }

    // 若检出纯无语音标签，直接返回空文本
    if (outDetectedLang == "nospeech") {
        return {};
    }

    // 3. 清理多余空白及 CJK 字符之间多余空格，同步维护每个保留字节的归属词元
    std::string cleaned;
    std::vector<int> cleanedTokenIdx;
    cleaned.reserve(text.size());
    cleanedTokenIdx.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == ' ') {
            if (cleaned.empty() || cleaned.back() == ' ') continue;
            bool nextIsCjk = (i + 1 < text.size()) && IsUtf8CjkChar(text, i + 1);
            bool prevIsCjk = (cleaned.size() >= 3) && IsUtf8CjkChar(cleaned, cleaned.size() - 3);
            if (prevIsCjk && nextIsCjk) continue;
            cleaned.push_back(' ');
            cleanedTokenIdx.push_back(byteTokenIdx[i]);
        } else {
            cleaned.push_back(text[i]);
            cleanedTokenIdx.push_back(byteTokenIdx[i]);
        }
    }

    while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '\t' || cleaned.back() == '\n')) {
        cleaned.pop_back();
        cleanedTokenIdx.pop_back();
    }
    size_t start = 0;
    while (start < cleaned.size() && (cleaned[start] == ' ' || cleaned[start] == '\t' || cleaned[start] == '\n')) {
        ++start;
    }

    std::string finalText = cleaned.substr(start);
    if (finalText.empty()) {
        return {};
    }

    // 纯背景音乐/掌声/笑声等非语音事件下的短幻觉过滤（避免片头曲/配乐误刷 "嗯" / "Thank you."）
    bool isNonSpeechEvent = (detectedEvent == "BGM" || detectedEvent == "Music" ||
                             detectedEvent == "Applause" || detectedEvent == "Laughter" ||
                             detectedEvent == "Crying" || detectedEvent == "Sneeze" ||
                             detectedEvent == "Cough");
    if (isNonSpeechEvent) {
        size_t meaningfulBytes = 0;
        for (unsigned char ch : finalText) {
            if (ch > ' ' && ch != '.' && ch != ',' && ch != '!' && ch != '?' && ch != '-' && ch != '~') {
                ++meaningfulBytes;
            }
        }
        if (meaningfulBytes <= 12) {
            return {};
        }
    }

    // 4. 按连续归属词元聚合字节区间与真实毫秒时间戳
    const int safeShiftMs = (frameShiftMs > 0) ? frameShiftMs : 60;
    size_t pos = 0;
    while (pos < finalText.size()) {
        int tokIdx = cleanedTokenIdx[start + pos];
        size_t endPos = pos + 1;
        while (endPos < finalText.size() && cleanedTokenIdx[start + endPos] == tokIdx) {
            ++endPos;
        }
        const auto& ct = collapsed[static_cast<size_t>(tokIdx)];
        int sf = std::max(0, ct.startFrame - prefixFrames);
        int ef = std::max(sf, ct.endFrame - prefixFrames);
        AsrTokenSpan span;
        span.byteStart = pos;
        span.byteEnd = endPos;
        span.startMs = static_cast<int64_t>(sf) * safeShiftMs;
        span.endMs = static_cast<int64_t>(ef + 1) * safeShiftMs;
        outSpans.push_back(span);
        pos = endPos;
    }

    return finalText;
}

bool SenseVoiceAsrEngine::Initialize(const AsrConfig& config) {
    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    m_lastError.clear();
    m_isLoaded = false;
    m_impl->session.reset();
    m_impl->inputNames.clear();
    m_impl->inputTypes.clear();
    m_impl->outputNames.clear();
    m_impl->vocab.clear();
    m_impl->cmvnAddShift.clear();
    m_impl->cmvnRescale.clear();

    std::string actualPath = ResolveModelPath(config.modelPath);
    if (actualPath.empty()) {
        m_lastError = "ASR model file not found: " + config.modelPath;
        LOG_WARN("SenseVoiceAsrEngine", m_lastError);
        return false;
    }

    namespace fs = std::filesystem;
    fs::path modelFile = fs::u8path(actualPath);
    std::string modelDir = modelFile.parent_path().u8string();

    // Git LFS 占位指针校验
    try {
        std::error_code ec;
        auto fsize = fs::file_size(modelFile, ec);
        if (!ec && fsize < 1024) {
            std::ifstream checkFile(modelFile);
            std::string firstLine;
            if (std::getline(checkFile, firstLine) && firstLine.find("version https://git-lfs") != std::string::npos) {
                m_lastError = "Model file is a Git LFS pointer rather than actual ONNX weights: " + actualPath;
                LOG_ERROR("SenseVoiceAsrEngine", m_lastError);
                return false;
            }
            m_lastError = "Model file is too small to be a valid ONNX model: " + actualPath;
            LOG_ERROR("SenseVoiceAsrEngine", m_lastError);
            return false;
        }
    } catch (...) {}

    // 1. 加载词表 (tokens.json / tokens.txt)
    if (!LoadVocab(modelDir, m_impl->vocab)) {
        m_lastError = "Missing tokens.json or tokens.txt in model directory: " + modelDir;
        LOG_ERROR("SenseVoiceAsrEngine", m_lastError);
        return false;
    }

    // 2. 尝试加载外部 am.mvn
    fs::path mvnPath = modelFile.parent_path() / "am.mvn";
    std::error_code ec;
    if (fs::is_regular_file(mvnPath, ec)) {
        if (ParseAmMvn(mvnPath.u8string(), m_impl->cmvnAddShift, m_impl->cmvnRescale)) {
            LOG_INFO("SenseVoiceAsrEngine", "Loaded CMVN stats from am.mvn (" +
                     std::to_string(m_impl->cmvnAddShift.size()) + " dims)");
        }
    }

    // 3. 创建 ONNX Runtime Session (按需延迟创建 Ort::Env 并禁用遥测)
    try {
        if (!m_impl->env) {
            m_impl->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "SenseVoiceAsrEngine");
            m_impl->env->DisableTelemetryEvents();
        }
        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(config.threads > 0 ? config.threads : 4);
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

#ifdef _WIN32
        std::wstring wModelPath = wxString::FromUTF8(actualPath).ToStdWstring();
        m_impl->session = std::make_unique<Ort::Session>(*m_impl->env, wModelPath.c_str(), opts);
#else
        m_impl->session = std::make_unique<Ort::Session>(*m_impl->env, actualPath.c_str(), opts);
#endif

        Ort::AllocatorWithDefaultOptions allocator;
        size_t numInputs = m_impl->session->GetInputCount();
        for (size_t i = 0; i < numInputs; ++i) {
            auto name = m_impl->session->GetInputNameAllocated(i, allocator);
            m_impl->inputNames.emplace_back(name.get());
            auto typeInfo = m_impl->session->GetInputTypeInfo(i);
            m_impl->inputTypes.push_back(typeInfo.GetTensorTypeAndShapeInfo().GetElementType());
        }

        size_t numOutputs = m_impl->session->GetOutputCount();
        for (size_t i = 0; i < numOutputs; ++i) {
            auto name = m_impl->session->GetOutputNameAllocated(i, allocator);
            m_impl->outputNames.emplace_back(name.get());
        }

        // 若外部 am.mvn 不存在，尝试从 ONNX 模型元数据读取 neg_mean / inv_stddev (兼容 sherpa-onnx 导出包)
        if (m_impl->cmvnAddShift.empty()) {
            try {
                auto meta = m_impl->session->GetModelMetadata();
                auto negMeanVal = meta.LookupCustomMetadataMapAllocated("neg_mean", allocator);
                auto invStdVal = meta.LookupCustomMetadataMapAllocated("inv_stddev", allocator);
                if (negMeanVal && invStdVal) {
                    auto shift = ParseFloatListString(negMeanVal.get());
                    auto scale = ParseFloatListString(invStdVal.get());
                    if (shift.size() == kLfrDim && scale.size() == kLfrDim) {
                        m_impl->cmvnAddShift = std::move(shift);
                        m_impl->cmvnRescale = std::move(scale);
                        LOG_INFO("SenseVoiceAsrEngine", "Loaded CMVN stats from ONNX model metadata.");
                    }
                }
            } catch (...) {}
        }

        m_modelPath = actualPath;
        m_executionProvider = config.executionProvider;
        m_threads = config.threads;
        m_useItn = config.useItn;
        m_isLoaded = true;

        LOG_INFO("SenseVoiceAsrEngine", "Loaded SenseVoiceSmall ONNX successfully: " + actualPath +
                 " (vocab=" + std::to_string(m_impl->vocab.size()) + ")");
        return true;
    } catch (const Ort::Exception& e) {
        m_lastError = std::string("ONNX Runtime error: ") + e.what();
        LOG_ERROR("SenseVoiceAsrEngine", m_lastError);
        return false;
    } catch (const std::exception& e) {
        m_lastError = std::string("Failed to load SenseVoice model: ") + e.what();
        LOG_ERROR("SenseVoiceAsrEngine", m_lastError);
        return false;
    }
}

bool SenseVoiceAsrEngine::IsLoaded() const {
    return m_isLoaded && m_impl && m_impl->session != nullptr;
}

void SenseVoiceAsrEngine::Unload() {
    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    m_impl->session.reset();
    m_impl->inputNames.clear();
    m_impl->inputTypes.clear();
    m_impl->outputNames.clear();
    m_isLoaded = false;
}

AsrResult SenseVoiceAsrEngine::Transcribe(const float* samples,
                                          size_t numSamples,
                                          int sampleRate,
                                          const std::string& langHint) {
    AsrResult result;
    auto t0 = std::chrono::steady_clock::now();

    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    if (!m_isLoaded || !m_impl->session) {
        result.error = "SenseVoice ASR model is not loaded";
        return result;
    }
    if (!samples || numSamples == 0) {
        result.success = true;
        return result;
    }

    // 1. 重采样至 16kHz
    std::vector<float> resampled;
    const float* pcm16k = samples;
    size_t pcmLen = numSamples;
    if (sampleRate != kTargetSampleRate && sampleRate > 0) {
        resampled = ResampleTo16k(samples, numSamples, sampleRate);
        pcm16k = resampled.data();
        pcmLen = resampled.size();
    }

    // 2. 提取 80-bin Fbank + LFR(7,6) + CMVN -> [1, T_lfr, 560]
    std::vector<float> lfrFeats;
    int numLfrFrames = 0;
    if (!ComputeLfrFeatures(pcm16k, pcmLen, m_impl->cmvnAddShift, m_impl->cmvnRescale, lfrFeats, numLfrFrames) ||
        numLfrFrames <= 0) {
        result.success = true;
        return result;
    }

    try {
        Ort::MemoryInfo memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

        std::vector<const char*> inNamePtrs;
        std::vector<Ort::Value> inTensors;
        inNamePtrs.reserve(m_impl->inputNames.size());
        inTensors.reserve(m_impl->inputNames.size());

        // 为 int32 / int64 标量输入保留持久存储区
        std::vector<int32_t> i32Storage;
        std::vector<int64_t> i64Storage;
        i32Storage.reserve(4);
        i64Storage.reserve(4);

        const int langId = MapLanguageToId(langHint);
        const int textnormId = m_useItn ? 14 : 15;

        auto pushIntTensor = [&](int64_t value, ONNXTensorElementDataType elemType) {
            std::array<int64_t, 1> shape{1};
            if (elemType == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) {
                i64Storage.push_back(value);
                inTensors.push_back(Ort::Value::CreateTensor<int64_t>(memInfo, &i64Storage.back(), 1, shape.data(), 1));
            } else {
                i32Storage.push_back(static_cast<int32_t>(value));
                inTensors.push_back(Ort::Value::CreateTensor<int32_t>(memInfo, &i32Storage.back(), 1, shape.data(), 1));
            }
        };

        std::array<int64_t, 3> speechShape{1, static_cast<int64_t>(numLfrFrames), kLfrDim};

        for (size_t i = 0; i < m_impl->inputNames.size(); ++i) {
            const std::string& name = m_impl->inputNames[i];
            const auto dtype = m_impl->inputTypes[i];
            inNamePtrs.push_back(name.c_str());

            if (name == "speech" || name == "x" || i == 0) {
                inTensors.push_back(Ort::Value::CreateTensor<float>(
                    memInfo, lfrFeats.data(), lfrFeats.size(), speechShape.data(), speechShape.size()));
            } else if (name.find("length") != std::string::npos || i == 1) {
                pushIntTensor(numLfrFrames, dtype);
            } else if (name.find("lang") != std::string::npos || i == 2) {
                pushIntTensor(langId, dtype);
            } else {
                pushIntTensor(textnormId, dtype);
            }
        }

        std::vector<const char*> outNamePtrs;
        outNamePtrs.reserve(m_impl->outputNames.size());
        for (const auto& name : m_impl->outputNames) {
            outNamePtrs.push_back(name.c_str());
        }

        auto outputs = m_impl->session->Run(
            Ort::RunOptions{nullptr},
            inNamePtrs.data(),
            inTensors.data(),
            inTensors.size(),
            outNamePtrs.data(),
            outNamePtrs.size());

        if (outputs.empty()) {
            result.error = "ONNX session returned no outputs";
            return result;
        }

        // 解析输出 ctc_logits: [1, T_out, vocab_size]
        auto& logitsTensor = outputs[0];
        auto shape = logitsTensor.GetTensorTypeAndShapeInfo().GetShape();
        if (shape.size() < 3) {
            result.error = "Unexpected CTC logits tensor rank";
            return result;
        }

        int64_t tOut = shape[1];
        int64_t vocabSize = shape[2];
        if (outputs.size() >= 2) {
            auto& lenTensor = outputs[1];
            auto lenType = lenTensor.GetTensorTypeAndShapeInfo().GetElementType();
            int64_t validLen = tOut;
            if (lenType == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) {
                validLen = lenTensor.GetTensorData<int64_t>()[0];
            } else if (lenType == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32) {
                validLen = lenTensor.GetTensorData<int32_t>()[0];
            }
            if (validLen > 0 && validLen <= tOut) {
                tOut = validLen;
            }
        }

        const float* logits = logitsTensor.GetTensorData<float>();
        std::vector<int> argmaxIds;
        argmaxIds.reserve(static_cast<size_t>(tOut));

        for (int64_t t = 0; t < tOut; ++t) {
            const float* row = logits + t * vocabSize;
            int bestId = 0;
            float bestVal = -std::numeric_limits<float>::infinity();
            for (int64_t v = 0; v < vocabSize; ++v) {
                if (row[v] > bestVal) {
                    bestVal = row[v];
                    bestId = static_cast<int>(v);
                }
            }
            argmaxIds.push_back(bestId);
        }

        // SenseVoice 编码器前部会拼接若干条件提示帧（通常为 4 帧），扣除后每 LFR 帧对应 60ms 音频
        int prefixFrames = static_cast<int>(std::max<int64_t>(0, tOut - static_cast<int64_t>(numLfrFrames)));
        result.text = DecodeCtcTokensWithTimestamps(argmaxIds, m_impl->vocab, prefixFrames, 60,
                                                    result.detectedLanguage, result.tokenSpans,
                                                    &result.detectedEvent);
        result.success = true;
    } catch (const Ort::Exception& e) {
        result.error = std::string("ONNX inference error: ") + e.what();
        LOG_ERROR("SenseVoiceAsrEngine", result.error);
    } catch (const std::exception& e) {
        result.error = std::string("ASR error: ") + e.what();
        LOG_ERROR("SenseVoiceAsrEngine", result.error);
    }

    auto t1 = std::chrono::steady_clock::now();
    result.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    return result;
}

} // namespace LinguaAlpaca
