#pragma execution_character_set("utf-8")
#include "CohereAsrEngine.hpp"
#include "SenseVoiceAsrEngine.hpp"
#include "core/Logger.hpp"

#include <nlohmann/json.hpp>
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#include <wx/string.h>
#endif

namespace LinguaAlpaca {

namespace {

constexpr int kTargetSampleRate = 16000;
constexpr double kPi = 3.14159265358979323846;
constexpr float kLogZeroGuard = 5.960464477539063e-8f; // 2^-24 (NeMo / CohereAsrFeatureExtractor)

// IEEE 754 float32 -> float16 转换（供 q4f16 ONNX 变体使用）
uint16_t FloatToHalf(float f) {
    uint32_t x = 0;
    std::memcpy(&x, &f, sizeof(x));
    uint32_t sign = (x >> 16) & 0x8000u;
    int exp = static_cast<int>((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant |= 0x00800000u;
        uint32_t shift = static_cast<uint32_t>(14 - exp);
        return static_cast<uint16_t>(sign | (mant >> shift));
    }
    if (exp >= 31) {
        return static_cast<uint16_t>(sign | 0x7C00u);
    }
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

float HalfToFloat(uint16_t h) {
    uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            exp = 1;
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x03FFu;
            bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

// Slaney Mel scale (librosa / Hugging Face audio_utils default)
inline double HzToMelSlaney(double freq) {
    constexpr double fMin = 0.0;
    constexpr double fSp = 200.0 / 3.0;
    constexpr double minLogHz = 1000.0;
    constexpr double minLogMel = (minLogHz - fMin) / fSp;
    const double logStep = std::log(6.4) / 27.0;
    if (freq >= minLogHz) {
        return minLogMel + std::log(freq / minLogHz) / logStep;
    }
    return (freq - fMin) / fSp;
}

inline double MelToHzSlaney(double mel) {
    constexpr double fMin = 0.0;
    constexpr double fSp = 200.0 / 3.0;
    constexpr double minLogHz = 1000.0;
    constexpr double minLogMel = (minLogHz - fMin) / fSp;
    const double logStep = std::log(6.4) / 27.0;
    if (mel >= minLogMel) {
        return minLogHz * std::exp(logStep * (mel - minLogMel));
    }
    return fMin + fSp * mel;
}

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

struct CohereMelTables {
    int nFft{512};
    int winLength{400};
    int numMelBins{128};
    std::vector<float> hannWindow; // 长度 nFft（两端对称补零）
    std::vector<std::vector<float>> melFilters;
    std::vector<std::pair<int, int>> melBinRanges;

    CohereMelTables(int fftSize, int winLen, int nMels)
        : nFft(fftSize), winLength(winLen), numMelBins(nMels) {
        hannWindow.assign(static_cast<size_t>(nFft), 0.0f);
        int leftPad = (nFft - winLength) / 2;
        for (int i = 0; i < winLength; ++i) {
            // PyTorch / NeMo torch.hann_window(win_length, periodic=False)
            double val = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(winLength - 1));
            hannWindow[static_cast<size_t>(leftPad + i)] = static_cast<float>(val);
        }

        const int numBins = nFft / 2 + 1;
        const double fMin = 0.0;
        const double fMax = static_cast<double>(kTargetSampleRate) * 0.5;
        const double minMel = HzToMelSlaney(fMin);
        const double maxMel = HzToMelSlaney(fMax);

        std::vector<double> melPts(static_cast<size_t>(numMelBins + 2));
        for (int i = 0; i < numMelBins + 2; ++i) {
            double mel = minMel + (maxMel - minMel) * static_cast<double>(i) / static_cast<double>(numMelBins + 1);
            melPts[static_cast<size_t>(i)] = MelToHzSlaney(mel);
        }

        std::vector<double> fftFreqs(static_cast<size_t>(numBins));
        for (int k = 0; k < numBins; ++k) {
            fftFreqs[static_cast<size_t>(k)] = (static_cast<double>(k) * fMax) / static_cast<double>(numBins - 1);
        }

        melFilters.assign(static_cast<size_t>(numMelBins), std::vector<float>(static_cast<size_t>(numBins), 0.0f));
        melBinRanges.assign(static_cast<size_t>(numMelBins), {0, 0});

        for (int m = 0; m < numMelBins; ++m) {
            double fLeft = melPts[static_cast<size_t>(m)];
            double fCenter = melPts[static_cast<size_t>(m + 1)];
            double fRight = melPts[static_cast<size_t>(m + 2)];
            // Slaney 面积归一化因子: 2.0 / (fRight - fLeft)
            double enorm = 2.0 / std::max(1e-12, fRight - fLeft);

            int firstNz = numBins;
            int lastNz = -1;
            for (int k = 0; k < numBins; ++k) {
                double freq = fftFreqs[static_cast<size_t>(k)];
                double lower = (freq - fLeft) / std::max(1e-12, fCenter - fLeft);
                double upper = (fRight - freq) / std::max(1e-12, fRight - fCenter);
                double w = std::max(0.0, std::min(lower, upper)) * enorm;
                float wf = static_cast<float>(w);
                melFilters[static_cast<size_t>(m)][static_cast<size_t>(k)] = wf;
                if (wf > 0.0f) {
                    if (k < firstNz) firstNz = k;
                    lastNz = k;
                }
            }
            if (lastNz >= firstNz) {
                melBinRanges[static_cast<size_t>(m)] = {firstNz, lastNz + 1};
            }
        }
    }

    static const CohereMelTables& GetDefault() {
        static const CohereMelTables instance(512, 400, 128);
        return instance;
    }
};

bool IsGitLfsPointer(const std::filesystem::path& filePath) {
    std::error_code ec;
    auto fsize = std::filesystem::file_size(filePath, ec);
    if (ec || fsize >= 1024) return false;
    std::ifstream f(filePath);
    std::string firstLine;
    return std::getline(f, firstLine) && firstLine.find("version https://git-lfs") != std::string::npos;
}

bool IsSupportedCohereLang(const std::string& code) {
    static const char* kLangs[] = {
        "ar", "de", "el", "en", "es", "fr", "it", "ja", "ko", "nl", "pl", "pt", "vi", "zh"
    };
    for (const char* l : kLangs) {
        if (code == l) return true;
    }
    return false;
}

bool ParseHexByteToken(const std::string& token, unsigned char& outByte) {
    // SentencePiece ByteFallback 格式: "<0xE4>"
    if (token.size() == 6 && token[0] == '<' && token[1] == '0' &&
        (token[2] == 'x' || token[2] == 'X') && token[5] == '>') {
        auto hexVal = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int hi = hexVal(token[3]);
        int lo = hexVal(token[4]);
        if (hi >= 0 && lo >= 0) {
            outByte = static_cast<unsigned char>((hi << 4) | lo);
            return true;
        }
    }
    return false;
}

std::string InferLanguageFromText(const std::string& text) {
    size_t han = 0, kana = 0, hangul = 0, arabic = 0, greek = 0, latin = 0;
    for (size_t i = 0; i < text.size();) {
        unsigned char b0 = static_cast<unsigned char>(text[i]);
        uint32_t cp = 0;
        size_t step = 1;
        if (b0 < 0x80) {
            cp = b0;
        } else if ((b0 & 0xE0) == 0xC0 && i + 1 < text.size()) {
            cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
            step = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < text.size()) {
            cp = ((b0 & 0x0F) << 12) |
                 ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(text[i + 2]) & 0x3F);
            step = 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < text.size()) {
            cp = ((b0 & 0x07) << 18) |
                 ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(text[i + 3]) & 0x3F);
            step = 4;
        }
        i += step;

        if ((cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF)) ++han;
        else if (cp >= 0x3040 && cp <= 0x30FF) ++kana;
        else if (cp >= 0xAC00 && cp <= 0xD7AF) ++hangul;
        else if (cp >= 0x0600 && cp <= 0x06FF) ++arabic;
        else if (cp >= 0x0370 && cp <= 0x03FF) ++greek;
        else if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) ++latin;
    }

    if (kana > 0) return "ja";
    if (hangul > 0) return "ko";
    if (arabic > 0) return "ar";
    if (greek > 0) return "el";
    if (han >= 2 && han * 10 >= (han + latin) * 5) return "zh";
    if (latin >= 3 && han == 0) return "en";
    return {};
}

bool HasRepetitionLoop(const std::vector<int64_t>& ids) {
    const size_t n = ids.size();
    if (n >= 10) {
        bool sameTail = true;
        for (size_t i = n - 10; i < n; ++i) {
            if (ids[i] != ids[n - 1]) {
                sameTail = false;
                break;
            }
        }
        if (sameTail) return true;
    }
    // 检查长度 2..4 的短周期复读超过 5 次
    for (size_t period = 2; period <= 4; ++period) {
        if (n >= period * 5) {
            bool loop = true;
            for (size_t rep = 1; rep < 5 && loop; ++rep) {
                for (size_t k = 0; k < period; ++k) {
                    if (ids[n - 1 - k] != ids[n - 1 - rep * period - k]) {
                        loop = false;
                        break;
                    }
                }
            }
            if (loop) return true;
        }
    }
    return false;
}

#ifdef _WIN32
std::wstring Utf8ToWidePath(const std::string& s) {
    return wxString::FromUTF8(s.c_str()).ToStdWstring();
}
#endif

} // namespace

struct CohereAsrEngine::Impl {
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> encoderSession;
    std::unique_ptr<Ort::Session> decoderSession;
    std::mutex sessionMutex;

    // 编码器 I/O 元数据
    std::string encInputName{"input_features"};
    ONNXTensorElementDataType encInputType{ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT};
    std::vector<std::string> encOutputNames;

    // 解码器 I/O 元数据
    std::vector<std::string> decInputNames;
    std::vector<ONNXTensorElementDataType> decInputTypes;
    std::vector<std::string> decOutputNames;
    std::vector<ONNXTensorElementDataType> decOutputTypes;

    // 架构配置 (来自 config.json)
    int numDecoderLayers{4};
    int numDecKvHeads{4};
    int numEncKvHeads{8};
    int headDim{128};
    int vocabSize{16384};
    int64_t padTokenId{2};
    int64_t eosTokenId{3};
    int64_t bosTokenId{4};
    int64_t decoderStartTokenId{13764}; // "▁"

    // 前端特征参数 (来自 preprocessor_config.json)
    int nFft{512};
    int winLength{400};
    int hopLength{160};
    int numMelBins{128};
    float preemphasis{0.97f};

    // 词表与特殊控制词元 ID (来自 tokenizer.json)
    std::vector<std::string> idToToken;
    std::unordered_map<std::string, int64_t> specialTokenToId;
    int64_t startOfContextId{7};
    int64_t startOfTranscriptId{4};
    int64_t pncId{5};
    int64_t cleanModeId{222};
    int64_t verbatimModeId{221};
    int64_t unkLangId{21};
    int64_t noSpeechId{1};
};

CohereAsrEngine::CohereAsrEngine() : m_impl(std::make_unique<Impl>()) {}

CohereAsrEngine::~CohereAsrEngine() {
    Unload();
}

bool CohereAsrEngine::IsLoaded() const {
    return m_isLoaded && m_impl && m_impl->encoderSession && m_impl->decoderSession;
}

void CohereAsrEngine::Unload() {
    if (m_impl) {
        std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
        m_impl->encoderSession.reset();
        m_impl->decoderSession.reset();
        m_impl->idToToken.clear();
        m_impl->specialTokenToId.clear();
    }
    m_isLoaded = false;
}

std::vector<int64_t> CohereAsrEngine::ExtractWordBoundariesMs(const float* logits,
                                                              size_t numFrames,
                                                              float probThreshold,
                                                              int minDurationFrames,
                                                              int frameShiftMs) {
    std::vector<int64_t> boundaries;
    if (!logits || numFrames == 0) return boundaries;

    const int safeMinDist = std::max(1, minDurationFrames);
    const int safeShiftMs = (frameShiftMs > 0) ? frameShiftMs : 10;

    std::vector<float> probs(numFrames, 0.0f);
    for (size_t f = 0; f < numFrames; ++f) {
        float l0 = logits[f * 2];
        float l1 = logits[f * 2 + 1];
        float diff = std::clamp(l0 - l1, -40.0f, 40.0f);
        probs[f] = 1.0f / (1.0f + std::exp(diff));
    }

    int lastPeakFrame = -safeMinDist;
    for (size_t f = 1; f + 1 < numFrames; ++f) {
        if (probs[f] >= probThreshold && probs[f] >= probs[f - 1] && probs[f] >= probs[f + 1]) {
            int curFrame = static_cast<int>(f);
            if (curFrame - lastPeakFrame >= safeMinDist) {
                boundaries.push_back(static_cast<int64_t>(curFrame) * safeShiftMs);
                lastPeakFrame = curFrame;
            } else if (!boundaries.empty() && probs[f] > probs[static_cast<size_t>(lastPeakFrame)]) {
                boundaries.back() = static_cast<int64_t>(curFrame) * safeShiftMs;
                lastPeakFrame = curFrame;
            }
        }
    }
    return boundaries;
}

std::string CohereAsrEngine::NormalizeLanguageHint(const std::string& langHint) {
    if (langHint.empty() || langHint == "auto") return {};
    std::string lower = langHint;
    for (char& ch : lower) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    if (lower == "zh-hant" || lower == "zh-cn" || lower == "zh-tw" || lower == "yue") {
        return "zh";
    }
    if (IsSupportedCohereLang(lower)) {
        return lower;
    }
    return {};
}

bool CohereAsrEngine::ResolveModelFiles(const std::string& path,
                                        ResolvedModelFiles& outFiles,
                                        std::string& outError) {
    outFiles = {};
    outError.clear();
    if (path.empty()) {
        outError = "未配置 Cohere Transcribe 2.0 Nano 模型目录";
        return false;
    }

    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::u8path(path);
    if (!fs::exists(p, ec)) {
        outError = "模型路径不存在: " + path;
        return false;
    }

    fs::path rootDir;
    fs::path onnxDir;
    std::string preferredSuffix; // "", "_q4", "_q4f16", "_int8", "_quantized"

    if (fs::is_regular_file(p, ec)) {
        std::string fname = p.filename().u8string();
        fs::path parent = p.parent_path();
        if (parent.filename().u8string() == "onnx" && fs::exists(parent.parent_path() / "tokenizer.json", ec)) {
            rootDir = parent.parent_path();
            onnxDir = parent;
        } else {
            rootDir = parent;
            onnxDir = fs::is_directory(parent / "onnx", ec) ? (parent / "onnx") : parent;
        }

        // 若用户显式选中了某个量化后缀的 .onnx，则成对匹配相同量化版本
        auto extractSuffix = [](const std::string& name, const std::string& prefix) -> std::string {
            if (name.rfind(prefix, 0) == 0 && name.size() > prefix.size() + 5 &&
                name.substr(name.size() - 5) == ".onnx") {
                return name.substr(prefix.size(), name.size() - prefix.size() - 5);
            }
            return "__none__";
        };
        std::string s1 = extractSuffix(fname, "encoder_model");
        std::string s2 = extractSuffix(fname, "decoder_model_merged");
        if (s1 != "__none__") preferredSuffix = s1;
        else if (s2 != "__none__") preferredSuffix = s2;
    } else if (fs::is_directory(p, ec)) {
        if (p.filename().u8string() == "onnx" && fs::exists(p.parent_path() / "tokenizer.json", ec)) {
            rootDir = p.parent_path();
            onnxDir = p;
        } else {
            rootDir = p;
            onnxDir = fs::is_directory(p / "onnx", ec) ? (p / "onnx") : p;
        }
    }

    outFiles.rootDir = rootDir.u8string();
    fs::path tokPath = rootDir / "tokenizer.json";
    fs::path cfgPath = rootDir / "config.json";
    fs::path prepPath = rootDir / "preprocessor_config.json";

    std::vector<std::string> missing;
    if (!fs::is_regular_file(tokPath, ec)) {
        missing.push_back("tokenizer.json");
    } else {
        outFiles.tokenizerPath = tokPath.u8string();
    }

    if (!fs::is_regular_file(cfgPath, ec)) {
        missing.push_back("config.json");
    } else {
        outFiles.configPath = cfgPath.u8string();
    }

    if (fs::is_regular_file(prepPath, ec)) {
        outFiles.preprocessorConfigPath = prepPath.u8string();
    }

    // 优先匹配用户指定的量化后缀，否则按 q4 -> fp32 -> q4f16 -> int8 顺序自动配对
    std::vector<std::string> candidateSuffixes;
    if (!preferredSuffix.empty() || fs::is_regular_file(p, ec)) {
        candidateSuffixes.push_back(preferredSuffix);
    }
    for (const char* sfx : {"_q4", "", "_q4f16", "_int8", "_quantized"}) {
        if (std::find(candidateSuffixes.begin(), candidateSuffixes.end(), sfx) == candidateSuffixes.end()) {
            candidateSuffixes.emplace_back(sfx);
        }
    }

    for (const auto& sfx : candidateSuffixes) {
        fs::path enc = onnxDir / ("encoder_model" + sfx + ".onnx");
        fs::path dec = onnxDir / ("decoder_model_merged" + sfx + ".onnx");
        if (fs::is_regular_file(enc, ec) && fs::is_regular_file(dec, ec)) {
            outFiles.encoderPath = enc.u8string();
            outFiles.decoderPath = dec.u8string();
            if (sfx.empty()) {
                outFiles.variant = "fp32";
            } else if (sfx[0] == '_') {
                outFiles.variant = sfx.substr(1);
            } else {
                outFiles.variant = sfx;
            }
            break;
        }
    }

    if (outFiles.encoderPath.empty() || outFiles.decoderPath.empty()) {
        missing.push_back("onnx/encoder_model*.onnx 与 onnx/decoder_model_merged*.onnx");
    }

    if (!missing.empty()) {
        outError = "Cohere 模型目录缺少必需文件: ";
        for (size_t i = 0; i < missing.size(); ++i) {
            if (i > 0) outError += ", ";
            outError += missing[i];
        }
        return false;
    }

    return true;
}

bool CohereAsrEngine::ComputeMelFeatures(const float* pcm16k,
                                         size_t numSamples,
                                         std::vector<float>& outFeatures,
                                         int& outNumFrames,
                                         int nFft,
                                         int winLength,
                                         int hopLength,
                                         int numMelBins,
                                         float preemphasis) {
    outFeatures.clear();
    outNumFrames = 0;
    if (!pcm16k || numSamples == 0 || nFft <= 0 || winLength <= 0 || hopLength <= 0 || numMelBins <= 0) {
        return false;
    }

    // 1. Pre-emphasis (y[t] = x[t] - alpha * x[t-1])
    std::vector<float> pre(numSamples);
    pre[0] = pcm16k[0];
    for (size_t i = 1; i < numSamples; ++i) {
        pre[i] = pcm16k[i] - preemphasis * pcm16k[i - 1];
    }

    // 2. Center reflect padding by nFft / 2 (与 PyTorch torch.stft(..., center=True) / NeMo 对齐)
    const int pad = nFft / 2;
    const size_t paddedLen = numSamples + static_cast<size_t>(pad) * 2;
    std::vector<float> padded(paddedLen, 0.0f);
    for (size_t i = 0; i < paddedLen; ++i) {
        int64_t idx = static_cast<int64_t>(i) - pad;
        if (idx < 0) {
            idx = -idx;
            if (idx >= static_cast<int64_t>(numSamples)) idx = static_cast<int64_t>(numSamples) - 1;
        } else if (idx >= static_cast<int64_t>(numSamples)) {
            idx = 2 * static_cast<int64_t>(numSamples) - 2 - idx;
            if (idx < 0) idx = 0;
        }
        padded[i] = pre[static_cast<size_t>(idx)];
    }

    // NeMo / CohereAsrFeatureExtractor 帧数: numSamples / hopLength
    const int numFrames = std::max(1, static_cast<int>(numSamples / static_cast<size_t>(hopLength)));
    const int numBins = nFft / 2 + 1;

    const bool useDefaultTables = (nFft == 512 && winLength == 400 && numMelBins == 128);
    std::unique_ptr<CohereMelTables> customTables;
    if (!useDefaultTables) {
        customTables = std::make_unique<CohereMelTables>(nFft, winLength, numMelBins);
    }
    const CohereMelTables& tables = useDefaultTables ? CohereMelTables::GetDefault() : *customTables;

    outNumFrames = numFrames;
    outFeatures.assign(static_cast<size_t>(numFrames) * static_cast<size_t>(numMelBins), 0.0f);

    std::vector<std::complex<float>> fftBuf(static_cast<size_t>(nFft));
    std::vector<float> powerSpec(static_cast<size_t>(numBins), 0.0f);

    for (int f = 0; f < numFrames; ++f) {
        const size_t offset = static_cast<size_t>(f) * static_cast<size_t>(hopLength);
        for (int i = 0; i < nFft; ++i) {
            float sample = (offset + static_cast<size_t>(i) < paddedLen) ? padded[offset + static_cast<size_t>(i)] : 0.0f;
            fftBuf[static_cast<size_t>(i)] = std::complex<float>(sample * tables.hannWindow[static_cast<size_t>(i)], 0.0f);
        }
        FftInPlace(fftBuf);

        for (int k = 0; k < numBins; ++k) {
            float re = fftBuf[static_cast<size_t>(k)].real();
            float im = fftBuf[static_cast<size_t>(k)].imag();
            powerSpec[static_cast<size_t>(k)] = re * re + im * im;
        }

        float* dst = outFeatures.data() + static_cast<size_t>(f) * static_cast<size_t>(numMelBins);
        for (int m = 0; m < numMelBins; ++m) {
            float energy = 0.0f;
            const auto& filt = tables.melFilters[static_cast<size_t>(m)];
            const auto [binStart, binEnd] = tables.melBinRanges[static_cast<size_t>(m)];
            for (int k = binStart; k < binEnd; ++k) {
                energy += powerSpec[static_cast<size_t>(k)] * filt[static_cast<size_t>(k)];
            }
            dst[m] = std::log(energy + kLogZeroGuard);
        }
    }

    // 3. Per-feature 零均值单位方差归一化 (NeMo normalize="per_feature", std 使用 N-1 贝塞尔校正 + 1e-5)
    if (numFrames > 1) {
        for (int m = 0; m < numMelBins; ++m) {
            double sum = 0.0;
            for (int f = 0; f < numFrames; ++f) {
                sum += outFeatures[static_cast<size_t>(f) * static_cast<size_t>(numMelBins) + static_cast<size_t>(m)];
            }
            double mean = sum / static_cast<double>(numFrames);

            double varSum = 0.0;
            for (int f = 0; f < numFrames; ++f) {
                double diff = outFeatures[static_cast<size_t>(f) * static_cast<size_t>(numMelBins) + static_cast<size_t>(m)] - mean;
                varSum += diff * diff;
            }
            double stdVal = std::sqrt(varSum / static_cast<double>(numFrames - 1)) + 1e-5;
            float invStd = static_cast<float>(1.0 / stdVal);
            float meanF = static_cast<float>(mean);
            for (int f = 0; f < numFrames; ++f) {
                float& v = outFeatures[static_cast<size_t>(f) * static_cast<size_t>(numMelBins) + static_cast<size_t>(m)];
                v = (v - meanF) * invStd;
            }
        }
    }

    return true;
}

std::string CohereAsrEngine::DecodeTokenIds(const std::vector<int64_t>& tokenIds,
                                            const std::vector<std::string>& idToToken,
                                            std::string& outDetectedLang) {
    outDetectedLang.clear();
    if (tokenIds.empty() || idToToken.empty()) return {};

    std::string raw;
    raw.reserve(tokenIds.size() * 4);

    for (int64_t id : tokenIds) {
        if (id < 0 || static_cast<size_t>(id) >= idToToken.size()) continue;
        const std::string& piece = idToToken[static_cast<size_t>(id)];
        if (piece.empty()) continue;

        if (piece == "<|nospeech|>") {
            outDetectedLang = "nospeech";
            return {};
        }

        // 过滤特殊控制词元，并提取可能出现的语种标签
        if (piece.size() >= 4 && piece.rfind("<|", 0) == 0 && piece.substr(piece.size() - 2) == "|>") {
            std::string tag = piece.substr(2, piece.size() - 4);
            if (IsSupportedCohereLang(tag)) {
                outDetectedLang = tag;
            }
            continue;
        }
        if (piece == "<unk>" || piece == "<pad>" || piece == "<s>" || piece == "</s>") {
            continue;
        }

        // ByteFallback (<0xHH>) -> 原始字节
        unsigned char rawByte = 0;
        if (ParseHexByteToken(piece, rawByte)) {
            raw.push_back(static_cast<char>(rawByte));
            continue;
        }

        // SentencePiece Metaspace ▁ (\xE2\x96\x81) -> 空格
        for (size_t i = 0; i < piece.size();) {
            if (i + 2 < piece.size() &&
                static_cast<unsigned char>(piece[i]) == 0xE2 &&
                static_cast<unsigned char>(piece[i + 1]) == 0x96 &&
                static_cast<unsigned char>(piece[i + 2]) == 0x81) {
                raw.push_back(' ');
                i += 3;
            } else {
                raw.push_back(piece[i]);
                ++i;
            }
        }
    }

    // 去除首尾空白（遵循 tokenizer.json Strip start=1）
    size_t start = 0;
    while (start < raw.size() && (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\n' || raw[start] == '\r')) {
        ++start;
    }
    size_t end = raw.size();
    while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == '\t' || raw[end - 1] == '\n' || raw[end - 1] == '\r')) {
        --end;
    }
    return raw.substr(start, end - start);
}

bool CohereAsrEngine::Initialize(const AsrConfig& config) {
    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    m_lastError.clear();
    m_isLoaded = false;
    m_impl->encoderSession.reset();
    m_impl->decoderSession.reset();
    m_impl->idToToken.clear();
    m_impl->specialTokenToId.clear();

    ResolvedModelFiles files;
    if (!ResolveModelFiles(config.modelPath, files, m_lastError)) {
        LOG_WARN("CohereAsrEngine", m_lastError);
        return false;
    }

    namespace fs = std::filesystem;
    if (IsGitLfsPointer(fs::u8path(files.encoderPath)) || IsGitLfsPointer(fs::u8path(files.decoderPath))) {
        m_lastError = "ONNX 权重文件是 Git LFS 占位指针而非真实模型权重，请重新下载完整文件";
        LOG_ERROR("CohereAsrEngine", m_lastError);
        return false;
    }

    // 1. 解析 config.json
    try {
        std::ifstream cf(fs::u8path(files.configPath));
        nlohmann::json cfgJson = nlohmann::json::parse(cf);
        m_impl->vocabSize = cfgJson.value("vocab_size", 16384);
        m_impl->padTokenId = cfgJson.value("pad_token_id", 2);
        m_impl->eosTokenId = cfgJson.value("eos_token_id", 3);
        m_impl->bosTokenId = cfgJson.value("bos_token_id", 4);
        m_impl->decoderStartTokenId = cfgJson.value("decoder_start_token_id", 13764);
        if (cfgJson.contains("decoder_config") && cfgJson["decoder_config"].is_object()) {
            const auto& dc = cfgJson["decoder_config"];
            m_impl->numDecoderLayers = dc.value("num_hidden_layers", 4);
            m_impl->numDecKvHeads = dc.value("num_key_value_heads", 4);
            m_impl->numEncKvHeads = dc.value("num_attention_heads", 8);
            m_impl->headDim = dc.value("head_dim", 128);
        }
    } catch (const std::exception& e) {
        m_lastError = std::string("解析 config.json 失败: ") + e.what();
        LOG_ERROR("CohereAsrEngine", m_lastError);
        return false;
    }

    // 2. 可选解析 preprocessor_config.json
    if (!files.preprocessorConfigPath.empty()) {
        try {
            std::ifstream pf(fs::u8path(files.preprocessorConfigPath));
            nlohmann::json pJson = nlohmann::json::parse(pf);
            m_impl->numMelBins = pJson.value("feature_size", 128);
            m_impl->nFft = pJson.value("n_fft", 512);
            m_impl->winLength = pJson.value("win_length", 400);
            m_impl->hopLength = pJson.value("hop_length", 160);
            m_impl->preemphasis = pJson.value("preemphasis", 0.97f);
        } catch (...) {
            // 回退默认 NeMo 128-bin 参数
        }
    }

    // 3. 解析 tokenizer.json
    try {
        std::ifstream tf(fs::u8path(files.tokenizerPath));
        nlohmann::json tokJson = nlohmann::json::parse(tf);

        size_t maxId = static_cast<size_t>(std::max(1, m_impl->vocabSize));
        m_impl->idToToken.assign(maxId, "");

        if (tokJson.contains("model") && tokJson["model"].contains("vocab") && tokJson["model"]["vocab"].is_object()) {
            for (const auto& [tokenStr, idVal] : tokJson["model"]["vocab"].items()) {
                if (!idVal.is_number_integer()) continue;
                size_t id = static_cast<size_t>(idVal.get<int64_t>());
                if (id >= m_impl->idToToken.size()) {
                    m_impl->idToToken.resize(id + 1);
                }
                m_impl->idToToken[id] = tokenStr;
                if (tokenStr == "\xE2\x96\x81") {
                    m_impl->decoderStartTokenId = static_cast<int64_t>(id);
                }
            }
        }
        if (tokJson.contains("added_tokens") && tokJson["added_tokens"].is_array()) {
            for (const auto& item : tokJson["added_tokens"]) {
                if (!item.is_object() || !item.contains("id") || !item.contains("content")) continue;
                int64_t id = item["id"].get<int64_t>();
                std::string content = item["content"].get<std::string>();
                if (id >= 0) {
                    if (static_cast<size_t>(id) >= m_impl->idToToken.size()) {
                        m_impl->idToToken.resize(static_cast<size_t>(id) + 1);
                    }
                    m_impl->idToToken[static_cast<size_t>(id)] = content;
                    m_impl->specialTokenToId[content] = id;
                }
            }
        }

        auto findSpecial = [&](const std::string& tok, int64_t fallback) -> int64_t {
            auto it = m_impl->specialTokenToId.find(tok);
            return (it != m_impl->specialTokenToId.end()) ? it->second : fallback;
        };
        m_impl->noSpeechId = findSpecial("<|nospeech|>", 1);
        m_impl->eosTokenId = findSpecial("<|endoftext|>", m_impl->eosTokenId);
        m_impl->startOfTranscriptId = findSpecial("<|startoftranscript|>", 4);
        m_impl->pncId = findSpecial("<|pnc|>", 5);
        m_impl->startOfContextId = findSpecial("<|startofcontext|>", 7);
        m_impl->unkLangId = findSpecial("<|unklang|>", 21);
        m_impl->verbatimModeId = findSpecial("<|verbatim|>", 221);
        m_impl->cleanModeId = findSpecial("<|clean|>", 222);
    } catch (const std::exception& e) {
        m_lastError = std::string("解析 tokenizer.json 失败: ") + e.what();
        LOG_ERROR("CohereAsrEngine", m_lastError);
        return false;
    }

    // 4. 加载 ONNX Encoder 与 Merged Decoder 会话
    try {
        if (!m_impl->env) {
            m_impl->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "CohereAsrEngine");
            m_impl->env->DisableTelemetryEvents();
        }
        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(config.threads > 0 ? config.threads : 4);
        opts.SetInterOpNumThreads(1);
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

#ifdef _WIN32
        std::wstring encW = Utf8ToWidePath(files.encoderPath);
        std::wstring decW = Utf8ToWidePath(files.decoderPath);
        m_impl->encoderSession = std::make_unique<Ort::Session>(*m_impl->env, encW.c_str(), opts);
        m_impl->decoderSession = std::make_unique<Ort::Session>(*m_impl->env, decW.c_str(), opts);
#else
        m_impl->encoderSession = std::make_unique<Ort::Session>(*m_impl->env, files.encoderPath.c_str(), opts);
        m_impl->decoderSession = std::make_unique<Ort::Session>(*m_impl->env, files.decoderPath.c_str(), opts);
#endif

        Ort::AllocatorWithDefaultOptions alloc;

        // 编码器元数据
        if (m_impl->encoderSession->GetInputCount() > 0) {
            auto inName = m_impl->encoderSession->GetInputNameAllocated(0, alloc);
            m_impl->encInputName = inName.get();
            m_impl->encInputType = m_impl->encoderSession->GetInputTypeInfo(0)
                                       .GetTensorTypeAndShapeInfo()
                                       .GetElementType();
        }
        m_impl->encOutputNames.clear();
        size_t encOutCount = m_impl->encoderSession->GetOutputCount();
        for (size_t i = 0; i < encOutCount; ++i) {
            auto outName = m_impl->encoderSession->GetOutputNameAllocated(i, alloc);
            m_impl->encOutputNames.emplace_back(outName.get());
        }

        // 解码器元数据
        m_impl->decInputNames.clear();
        m_impl->decInputTypes.clear();
        size_t decInCount = m_impl->decoderSession->GetInputCount();
        for (size_t i = 0; i < decInCount; ++i) {
            auto inName = m_impl->decoderSession->GetInputNameAllocated(i, alloc);
            m_impl->decInputNames.emplace_back(inName.get());
            m_impl->decInputTypes.push_back(m_impl->decoderSession->GetInputTypeInfo(i)
                                                .GetTensorTypeAndShapeInfo()
                                                .GetElementType());
        }

        m_impl->decOutputNames.clear();
        m_impl->decOutputTypes.clear();
        size_t decOutCount = m_impl->decoderSession->GetOutputCount();
        for (size_t i = 0; i < decOutCount; ++i) {
            auto outName = m_impl->decoderSession->GetOutputNameAllocated(i, alloc);
            m_impl->decOutputNames.emplace_back(outName.get());
            m_impl->decOutputTypes.push_back(m_impl->decoderSession->GetOutputTypeInfo(i)
                                                 .GetTensorTypeAndShapeInfo()
                                                 .GetElementType());
        }

        m_modelPath = files.rootDir;
        m_executionProvider = config.executionProvider;
        m_threads = config.threads;
        m_isLoaded = true;

        LOG_INFO("CohereAsrEngine",
                 "Loaded Cohere Transcribe 2.0 Nano ONNX: enc=" + files.encoderPath +
                 " dec=" + files.decoderPath +
                 " vocab=" + std::to_string(m_impl->idToToken.size()));
        return true;
    } catch (const Ort::Exception& e) {
        m_lastError = std::string("ONNX Runtime 加载 Cohere 模型失败: ") + e.what();
        LOG_ERROR("CohereAsrEngine", m_lastError);
        m_impl->encoderSession.reset();
        m_impl->decoderSession.reset();
        return false;
    } catch (const std::exception& e) {
        m_lastError = std::string("初始化 Cohere 模型失败: ") + e.what();
        LOG_ERROR("CohereAsrEngine", m_lastError);
        m_impl->encoderSession.reset();
        m_impl->decoderSession.reset();
        return false;
    }
}

AsrResult CohereAsrEngine::Transcribe(const float* samples,
                                      size_t numSamples,
                                      int sampleRate,
                                      const std::string& langHint) {
    AsrResult result;
    auto t0 = std::chrono::steady_clock::now();

    if (!IsLoaded()) {
        result.error = "Cohere ASR 模型尚未加载";
        return result;
    }
    if (!samples || numSamples == 0) {
        result.success = true;
        return result;
    }

    // 1. 重采样至 16kHz 单声道
    std::vector<float> resampled;
    const float* pcm16k = samples;
    size_t pcmLen = numSamples;
    if (sampleRate != kTargetSampleRate) {
        resampled = SenseVoiceAsrEngine::ResampleTo16k(samples, numSamples, sampleRate);
        pcm16k = resampled.data();
        pcmLen = resampled.size();
    }

    // 限制单次最大音频长度 <= 35 秒（模型 max_audio_clip_s）
    constexpr size_t kMaxSamples = 16000 * 35;
    if (pcmLen > kMaxSamples) {
        pcmLen = kMaxSamples;
    }

    // 2. 提取 NeMo 128-bin Log-Mel 特征 [1, T, 128]
    std::vector<float> melFeatures;
    int numFrames = 0;
    if (!ComputeMelFeatures(pcm16k, pcmLen, melFeatures, numFrames,
                            m_impl->nFft, m_impl->winLength, m_impl->hopLength,
                            m_impl->numMelBins, m_impl->preemphasis)) {
        result.error = "音频过短，无法提取 Mel 特征";
        return result;
    }

    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    if (!m_impl->encoderSession || !m_impl->decoderSession) {
        result.error = "Cohere ONNX 会话已卸载";
        return result;
    }

    try {
        Ort::MemoryInfo memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

        // 3. 运行声学编码器（同步拉取 last_hidden_state 与 10ms 词边界头 word_boundary_logits）
        std::array<int64_t, 3> featShape{1, static_cast<int64_t>(numFrames), static_cast<int64_t>(m_impl->numMelBins)};
        std::vector<Ort::Float16_t> melHalf;
        Ort::Value encInputTensor{nullptr};
        if (m_impl->encInputType == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
            melHalf.resize(melFeatures.size());
            for (size_t i = 0; i < melFeatures.size(); ++i) {
                melHalf[i] = Ort::Float16_t::FromBits(FloatToHalf(melFeatures[i]));
            }
            encInputTensor = Ort::Value::CreateTensor<Ort::Float16_t>(
                memInfo, melHalf.data(), melHalf.size(), featShape.data(), featShape.size());
        } else {
            encInputTensor = Ort::Value::CreateTensor<float>(
                memInfo, melFeatures.data(), melFeatures.size(), featShape.data(), featShape.size());
        }

        const char* encInNames[] = {m_impl->encInputName.c_str()};
        std::vector<const char*> encOutNames;
        encOutNames.push_back(m_impl->encOutputNames.empty() ? "last_hidden_state" : m_impl->encOutputNames[0].c_str());
        int boundaryOutIdx = -1;
        for (const auto& name : m_impl->encOutputNames) {
            if (name == "word_boundary_logits") {
                boundaryOutIdx = static_cast<int>(encOutNames.size());
                encOutNames.push_back(name.c_str());
                break;
            }
        }

        auto encOutputs = m_impl->encoderSession->Run(
            Ort::RunOptions{nullptr},
            encInNames, &encInputTensor, 1,
            encOutNames.data(), encOutNames.size());

        if (encOutputs.empty()) {
            result.error = "Cohere 编码器未返回隐状态";
            return result;
        }
        Ort::Value& encoderHidden = encOutputs[0];

        if (boundaryOutIdx > 0 && static_cast<size_t>(boundaryOutIdx) < encOutputs.size()) {
            const auto& bTensor = encOutputs[static_cast<size_t>(boundaryOutIdx)];
            auto bInfo = bTensor.GetTensorTypeAndShapeInfo();
            auto bShape = bInfo.GetShape();
            if (bShape.size() >= 3 && bShape[1] > 0 && bShape[2] == 2) {
                size_t bFrames = static_cast<size_t>(bShape[1]);
                if (bInfo.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
                    const Ort::Float16_t* raw16 = bTensor.GetTensorData<Ort::Float16_t>();
                    std::vector<float> tmp32(bFrames * 2);
                    for (size_t k = 0; k < bFrames * 2; ++k) {
                        tmp32[k] = HalfToFloat(raw16[k].val);
                    }
                    result.boundaryTimesMs = ExtractWordBoundariesMs(tmp32.data(), bFrames);
                } else {
                    const float* raw32 = bTensor.GetTensorData<float>();
                    result.boundaryTimesMs = ExtractWordBoundariesMs(raw32, bFrames);
                }
            }
        }

        // 4. 构造官方 Prompt 序列: ["▁", "<|startofcontext|>", "<|startoftranscript|>", "<|pnc|>", "<|clean|>", "<|lang|>"]
        std::string normLang = NormalizeLanguageHint(langHint);
        int64_t langTokId = m_impl->unkLangId;
        if (!normLang.empty()) {
            auto it = m_impl->specialTokenToId.find("<|" + normLang + "|>");
            if (it != m_impl->specialTokenToId.end()) {
                langTokId = it->second;
            }
        }

        std::vector<int64_t> promptIds = {
            m_impl->decoderStartTokenId,
            m_impl->startOfContextId,
            m_impl->startOfTranscriptId,
            m_impl->pncId,
            m_impl->cleanModeId,
            langTokId
        };

        // 准备解码器输入输出名数组
        std::vector<const char*> decInPtrs;
        decInPtrs.reserve(m_impl->decInputNames.size());
        for (const auto& s : m_impl->decInputNames) decInPtrs.push_back(s.c_str());

        std::vector<const char*> decOutPtrs;
        decOutPtrs.reserve(m_impl->decOutputNames.size());
        for (const auto& s : m_impl->decOutputNames) decOutPtrs.push_back(s.c_str());

        // 建立 past_key_values.* 输入与 present.* 输出的索引映射（零拷贝传递 KV-Cache）
        const size_t decInCount = m_impl->decInputNames.size();
        const size_t decOutCount = m_impl->decOutputNames.size();
        std::vector<int> pastToPresentIdx(decInCount, -1);
        std::vector<bool> pastIsEncoder(decInCount, false);
        for (size_t i = 0; i < decInCount; ++i) {
            const std::string& inName = m_impl->decInputNames[i];
            if (inName.rfind("past_key_values.", 0) == 0) {
                std::string presentName = "present." + inName.substr(16);
                pastIsEncoder[i] = (inName.find(".encoder.") != std::string::npos);
                for (size_t o = 0; o < decOutCount; ++o) {
                    if (m_impl->decOutputNames[o] == presentName) {
                        pastToPresentIdx[i] = static_cast<int>(o);
                        break;
                    }
                }
            }
        }

        // 构造初始空 KV-Cache (seq_len = 0)
        std::vector<float> dummyF32;
        std::vector<Ort::Float16_t> dummyF16;
        auto makeEmptyKvTensor = [&](size_t inputIdx) -> Ort::Value {
            int64_t heads = pastIsEncoder[inputIdx] ? m_impl->numEncKvHeads : m_impl->numDecKvHeads;
            std::array<int64_t, 4> kvShape{1, heads, 0, static_cast<int64_t>(m_impl->headDim)};
            if (m_impl->decInputTypes[inputIdx] == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
                return Ort::Value::CreateTensor<Ort::Float16_t>(
                    memInfo, dummyF16.data(), 0, kvShape.data(), kvShape.size());
            }
            return Ort::Value::CreateTensor<float>(
                memInfo, dummyF32.data(), 0, kvShape.data(), kvShape.size());
        };

        auto argmaxLastLogit = [](const Ort::Value& logitsVal) -> int64_t {
            auto info = logitsVal.GetTensorTypeAndShapeInfo();
            auto shape = info.GetShape();
            if (shape.size() < 3 || shape[1] <= 0 || shape[2] <= 0) return -1;
            int64_t seqLen = shape[1];
            int64_t vocab = shape[2];
            int64_t offset = (seqLen - 1) * vocab;
            int64_t bestId = 0;
            float bestVal = -std::numeric_limits<float>::infinity();
            if (info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
                const Ort::Float16_t* data = logitsVal.GetTensorData<Ort::Float16_t>() + offset;
                for (int64_t v = 0; v < vocab; ++v) {
                    float val = HalfToFloat(data[v].val);
                    if (val > bestVal) {
                        bestVal = val;
                        bestId = v;
                    }
                }
            } else {
                const float* data = logitsVal.GetTensorData<float>() + offset;
                for (int64_t v = 0; v < vocab; ++v) {
                    if (data[v] > bestVal) {
                        bestVal = data[v];
                        bestId = v;
                    }
                }
            }
            return bestId;
        };

        // 5. 自回归 KV-Cache 贪心解码循环
        const double audioSec = static_cast<double>(pcmLen) / static_cast<double>(kTargetSampleRate);
        const int maxNewTokens = std::clamp(static_cast<int>(audioSec * 12.0) + 24, 32, 448);

        std::vector<int64_t> generatedIds;
        generatedIds.reserve(static_cast<size_t>(maxNewTokens));

        std::vector<Ort::Value> prevOutputs;
        std::vector<Ort::Value> cachedEncOutputs;
        std::vector<int64_t> stepIds = promptIds;

        for (int step = 0; step < maxNewTokens; ++step) {
            std::array<int64_t, 2> idShape{1, static_cast<int64_t>(stepIds.size())};
            Ort::Value idTensor = Ort::Value::CreateTensor<int64_t>(
                memInfo, stepIds.data(), stepIds.size(), idShape.data(), idShape.size());

            // 构造编码器隐状态视图（非拥有，零拷贝复用 encoderHidden 缓冲区）
            auto encInfo = encoderHidden.GetTensorTypeAndShapeInfo();
            auto encShape = encInfo.GetShape();
            size_t encElems = encInfo.GetElementCount();
            Ort::Value encHiddenView{nullptr};
            if (encInfo.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
                encHiddenView = Ort::Value::CreateTensor<Ort::Float16_t>(
                    memInfo, encoderHidden.GetTensorMutableData<Ort::Float16_t>(),
                    encElems, encShape.data(), encShape.size());
            } else {
                encHiddenView = Ort::Value::CreateTensor<float>(
                    memInfo, encoderHidden.GetTensorMutableData<float>(),
                    encElems, encShape.data(), encShape.size());
            }

            std::vector<Ort::Value> decInputs;
            decInputs.reserve(decInCount);
            for (size_t i = 0; i < decInCount; ++i) {
                const std::string& inName = m_impl->decInputNames[i];
                if (inName == "input_ids") {
                    decInputs.push_back(std::move(idTensor));
                } else if (inName == "encoder_hidden_states") {
                    decInputs.push_back(std::move(encHiddenView));
                } else if (pastToPresentIdx[i] >= 0) {
                    if (step == 0) {
                        decInputs.push_back(makeEmptyKvTensor(i));
                    } else if (pastIsEncoder[i]) {
                        // Cross-Attention KV 始终复用首步结果（零拷贝非拥有视图）
                        Ort::Value& src = cachedEncOutputs[static_cast<size_t>(pastToPresentIdx[i])];
                        auto kvInfo = src.GetTensorTypeAndShapeInfo();
                        auto kvShape = kvInfo.GetShape();
                        size_t kvElems = kvInfo.GetElementCount();
                        if (kvInfo.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16) {
                            decInputs.push_back(Ort::Value::CreateTensor<Ort::Float16_t>(
                                memInfo, src.GetTensorMutableData<Ort::Float16_t>(),
                                kvElems, kvShape.data(), kvShape.size()));
                        } else {
                            decInputs.push_back(Ort::Value::CreateTensor<float>(
                                memInfo, src.GetTensorMutableData<float>(),
                                kvElems, kvShape.data(), kvShape.size()));
                        }
                    } else {
                        // Self-Attention KV 直接移动上一步的 present
                        decInputs.push_back(std::move(prevOutputs[static_cast<size_t>(pastToPresentIdx[i])]));
                    }
                } else {
                    decInputs.push_back(makeEmptyKvTensor(i));
                }
            }

            auto curOutputs = m_impl->decoderSession->Run(
                Ort::RunOptions{nullptr},
                decInPtrs.data(), decInputs.data(), decInputs.size(),
                decOutPtrs.data(), decOutPtrs.size());

            if (curOutputs.empty()) {
                break;
            }

            int64_t nextTok = argmaxLastLogit(curOutputs[0]);
            if (nextTok < 0 || nextTok == m_impl->eosTokenId || nextTok == m_impl->padTokenId) {
                break;
            }
            if (nextTok == m_impl->noSpeechId) {
                generatedIds.clear();
                break;
            }

            generatedIds.push_back(nextTok);
            if (HasRepetitionLoop(generatedIds)) {
                break;
            }

            if (step == 0) {
                // 首步后把 encoder cross-attention present 缓存保存下来，后续所有步复用
                cachedEncOutputs.resize(decOutCount);
                for (size_t i = 0; i < decInCount; ++i) {
                    if (pastIsEncoder[i] && pastToPresentIdx[i] >= 0) {
                        size_t oIdx = static_cast<size_t>(pastToPresentIdx[i]);
                        cachedEncOutputs[oIdx] = std::move(curOutputs[oIdx]);
                    }
                }
            }

            prevOutputs = std::move(curOutputs);
            stepIds = {nextTok};
        }

        // 6. 解码生成文本与语种（auto 模式下 Cohere 直接吐出文本，若无显式语种标签则按脚本回填）
        result.text = DecodeTokenIds(generatedIds, m_impl->idToToken, result.detectedLanguage);
        if (result.detectedLanguage.empty()) {
            if (!normLang.empty()) {
                result.detectedLanguage = normLang;
            } else if (!result.text.empty()) {
                result.detectedLanguage = InferLanguageFromText(result.text);
            }
        }
        result.success = true;
    } catch (const Ort::Exception& e) {
        result.error = std::string("Cohere ONNX 推理失败: ") + e.what();
        LOG_ERROR("CohereAsrEngine", result.error);
    } catch (const std::exception& e) {
        result.error = std::string("Cohere ASR 推理异常: ") + e.what();
        LOG_ERROR("CohereAsrEngine", result.error);
    }

    auto t1 = std::chrono::steady_clock::now();
    result.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    return result;
}

} // namespace LinguaAlpaca
