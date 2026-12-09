#pragma execution_character_set("utf-8")
#include "SileroVadEngine.hpp"
#include "core/Logger.hpp"
#include "core/ModelPresets.hpp"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

#ifdef _WIN32
#include <wx/string.h>
#endif

namespace LinguaAlpaca {

struct SileroVadEngine::Impl {
    std::unique_ptr<Ort::Env> env;
    std::unique_ptr<Ort::Session> session;
    std::vector<std::string> inputNames;
    std::vector<std::string> outputNames;

    bool isV5{true};
    bool srIsScalar{false};
    int64_t expectedInputSamples{-1};

    // Silero v5 state: [2, 1, 128]
    std::vector<float> stateV5;
    std::vector<float> contextV5;

    // Silero v4 state: h [2, 1, 64], c [2, 1, 64]
    std::vector<float> hV4;
    std::vector<float> cV4;

    std::mutex sessionMutex;

    void ResetStatesLocked() {
        stateV5.assign(2 * 1 * 128, 0.0f);
        contextV5.assign(kContextSamples16k, 0.0f);
        hV4.assign(2 * 1 * 64, 0.0f);
        cV4.assign(2 * 1 * 64, 0.0f);
    }
};

SileroVadEngine::SileroVadEngine()
    : m_impl(std::make_unique<Impl>()) {
    m_impl->ResetStatesLocked();
}

SileroVadEngine::~SileroVadEngine() {
    Unload();
}

std::string SileroVadEngine::ResolveVadModelPath(const std::string& path) {
    if (path.empty()) return {};
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::u8path(path);
    if (fs::is_regular_file(p, ec)) {
        return p.u8string();
    }
    if (fs::is_directory(p, ec)) {
        std::vector<fs::path> searchDirs{p};
        if (fs::is_directory(p / "onnx", ec)) {
            searchDirs.push_back(p / "onnx");
        }
        for (const auto& dir : searchDirs) {
            for (const auto& name : ModelPresets::Vad::CandidateFileNames()) {
                fs::path candidate = dir / name;
                if (fs::is_regular_file(candidate, ec)) {
                    return candidate.u8string();
                }
            }
            for (const auto& entry : fs::directory_iterator(dir, ec)) {
                if (entry.is_regular_file(ec) && entry.path().extension() == ".onnx") {
                    return entry.path().u8string();
                }
            }
        }
    }
    return {};
}

bool SileroVadEngine::Initialize(const std::string& modelPath, int threads) {
    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    m_lastError.clear();
    m_isLoaded = false;
    m_impl->session.reset();
    m_impl->inputNames.clear();
    m_impl->outputNames.clear();

    std::string actualPath = ResolveVadModelPath(modelPath);
    if (actualPath.empty()) {
        m_lastError = "Silero VAD model file not found: " + modelPath;
        LOG_WARN("SileroVadEngine", m_lastError);
        return false;
    }

    namespace fs = std::filesystem;
    fs::path modelFile = fs::u8path(actualPath);
    try {
        std::error_code ec;
        auto fsize = fs::file_size(modelFile, ec);
        if (!ec && fsize < 1024) {
            m_lastError = "Silero VAD file is invalid or a Git LFS pointer: " + actualPath;
            LOG_ERROR("SileroVadEngine", m_lastError);
            return false;
        }
    } catch (...) {}

    try {
        if (!m_impl->env) {
            m_impl->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "SileroVadEngine");
            m_impl->env->DisableTelemetryEvents();
        }
        Ort::SessionOptions opts;
        opts.SetIntraOpNumThreads(threads > 0 ? threads : 1);
        opts.SetInterOpNumThreads(1);
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

#ifdef _WIN32
        std::wstring wModelPath = wxString::FromUTF8(actualPath).ToStdWstring();
        m_impl->session = std::make_unique<Ort::Session>(*m_impl->env, wModelPath.c_str(), opts);
#else
        m_impl->session = std::make_unique<Ort::Session>(*m_impl->env, actualPath.c_str(), opts);
#endif

        Ort::AllocatorWithDefaultOptions allocator;
        size_t numInputs = m_impl->session->GetInputCount();
        m_impl->isV5 = false;
        m_impl->srIsScalar = false;
        m_impl->expectedInputSamples = -1;

        for (size_t i = 0; i < numInputs; ++i) {
            auto name = m_impl->session->GetInputNameAllocated(i, allocator);
            std::string nameStr = name.get();
            m_impl->inputNames.push_back(nameStr);

            auto typeInfo = m_impl->session->GetInputTypeInfo(i);
            auto shape = typeInfo.GetTensorTypeAndShapeInfo().GetShape();

            if (nameStr == "state") {
                m_impl->isV5 = true;
            } else if (nameStr == "sr") {
                m_impl->srIsScalar = shape.empty();
            } else if (nameStr == "input" && shape.size() >= 2 && shape[1] > 0) {
                m_impl->expectedInputSamples = shape[1];
            }
        }

        size_t numOutputs = m_impl->session->GetOutputCount();
        for (size_t i = 0; i < numOutputs; ++i) {
            auto name = m_impl->session->GetOutputNameAllocated(i, allocator);
            m_impl->outputNames.emplace_back(name.get());
        }

        m_impl->ResetStatesLocked();
        m_modelPath = actualPath;
        m_isLoaded = true;
        LOG_INFO("SileroVadEngine", "Loaded Silero VAD (" + std::string(m_impl->isV5 ? "v5" : "v4") + "): " + actualPath);
        return true;
    } catch (const Ort::Exception& e) {
        m_lastError = std::string("ONNX Runtime error: ") + e.what();
        LOG_ERROR("SileroVadEngine", m_lastError);
        return false;
    } catch (const std::exception& e) {
        m_lastError = std::string("Failed to load Silero VAD: ") + e.what();
        LOG_ERROR("SileroVadEngine", m_lastError);
        return false;
    }
}

bool SileroVadEngine::IsLoaded() const {
    return m_isLoaded && m_impl && m_impl->session != nullptr;
}

void SileroVadEngine::Unload() {
    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    m_impl->session.reset();
    m_impl->inputNames.clear();
    m_impl->outputNames.clear();
    m_impl->ResetStatesLocked();
    m_isLoaded = false;
}

void SileroVadEngine::ResetState() {
    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    m_impl->ResetStatesLocked();
}

float SileroVadEngine::ComputeRms(const float* samples, size_t numSamples) {
    if (!samples || numSamples == 0) return 0.0f;
    double sumSq = 0.0;
    for (size_t i = 0; i < numSamples; ++i) {
        double v = static_cast<double>(samples[i]);
        sumSq += v * v;
    }
    return static_cast<float>(std::sqrt(sumSq / static_cast<double>(numSamples)));
}

float SileroVadEngine::EstimateEnergySpeechProb(const float* samples, size_t numSamples) {
    float rms = ComputeRms(samples, numSamples);
    // 将典型语音 RMS (0.008 ~ 0.05) 映射至平滑概率 [0.0, 1.0]
    if (rms < 0.004f) return 0.0f;
    float norm = (rms - 0.004f) / 0.025f;
    return std::clamp(norm, 0.0f, 1.0f);
}

float SileroVadEngine::ProcessChunk(const float* samples512, size_t numSamples, int sampleRate) {
    if (!samples512 || numSamples == 0) return 0.0f;

    std::lock_guard<std::mutex> lock(m_impl->sessionMutex);
    if (!m_isLoaded || !m_impl->session) {
        return EstimateEnergySpeechProb(samples512, numSamples);
    }

    try {
        Ort::MemoryInfo memInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

        // 准备 512 采样点帧（不足补零）
        std::vector<float> frame(kWindowSamples16k, 0.0f);
        size_t copyCount = (std::min)(numSamples, kWindowSamples16k);
        std::copy(samples512, samples512 + copyCount, frame.begin());

        // Silero v5 在 16kHz 下将上一帧末尾 64 采样作为上下文拼接 (576 采样)；若模型显式固定为 512 则不拼接
        std::vector<float> inputBuf;
        if (m_impl->isV5 && m_impl->expectedInputSamples != static_cast<int64_t>(kWindowSamples16k)) {
            inputBuf.resize(kContextSamples16k + kWindowSamples16k);
            std::copy(m_impl->contextV5.begin(), m_impl->contextV5.end(), inputBuf.begin());
            std::copy(frame.begin(), frame.end(), inputBuf.begin() + kContextSamples16k);
            std::copy(frame.end() - kContextSamples16k, frame.end(), m_impl->contextV5.begin());
        } else {
            inputBuf = std::move(frame);
        }

        std::array<int64_t, 2> inputShape{1, static_cast<int64_t>(inputBuf.size())};
        int64_t srVal = static_cast<int64_t>(sampleRate > 0 ? sampleRate : 16000);
        std::array<int64_t, 1> srShape1{1};

        std::vector<const char*> inNames;
        std::vector<Ort::Value> inTensors;
        inNames.reserve(m_impl->inputNames.size());
        inTensors.reserve(m_impl->inputNames.size());

        std::array<int64_t, 3> stateV5Shape{2, 1, 128};
        std::array<int64_t, 3> hcV4Shape{2, 1, 64};

        for (const auto& name : m_impl->inputNames) {
            inNames.push_back(name.c_str());
            if (name == "input") {
                inTensors.push_back(Ort::Value::CreateTensor<float>(
                    memInfo, inputBuf.data(), inputBuf.size(), inputShape.data(), inputShape.size()));
            } else if (name == "state") {
                inTensors.push_back(Ort::Value::CreateTensor<float>(
                    memInfo, m_impl->stateV5.data(), m_impl->stateV5.size(), stateV5Shape.data(), stateV5Shape.size()));
            } else if (name == "h") {
                inTensors.push_back(Ort::Value::CreateTensor<float>(
                    memInfo, m_impl->hV4.data(), m_impl->hV4.size(), hcV4Shape.data(), hcV4Shape.size()));
            } else if (name == "c") {
                inTensors.push_back(Ort::Value::CreateTensor<float>(
                    memInfo, m_impl->cV4.data(), m_impl->cV4.size(), hcV4Shape.data(), hcV4Shape.size()));
            } else if (name == "sr") {
                if (m_impl->srIsScalar) {
                    inTensors.push_back(Ort::Value::CreateTensor<int64_t>(memInfo, &srVal, 1, nullptr, 0));
                } else {
                    inTensors.push_back(Ort::Value::CreateTensor<int64_t>(memInfo, &srVal, 1, srShape1.data(), 1));
                }
            }
        }

        std::vector<const char*> outNames;
        outNames.reserve(m_impl->outputNames.size());
        for (const auto& name : m_impl->outputNames) {
            outNames.push_back(name.c_str());
        }

        auto outputs = m_impl->session->Run(
            Ort::RunOptions{nullptr},
            inNames.data(),
            inTensors.data(),
            inTensors.size(),
            outNames.data(),
            outNames.size());

        if (outputs.empty()) {
            return EstimateEnergySpeechProb(samples512, numSamples);
        }

        float prob = outputs[0].GetTensorData<float>()[0];
        if (m_impl->isV5 && outputs.size() >= 2) {
            const float* nextState = outputs[1].GetTensorData<float>();
            size_t count = outputs[1].GetTensorTypeAndShapeInfo().GetElementCount();
            if (count == m_impl->stateV5.size()) {
                std::copy(nextState, nextState + count, m_impl->stateV5.begin());
            }
        } else if (!m_impl->isV5 && outputs.size() >= 3) {
            const float* nextH = outputs[1].GetTensorData<float>();
            const float* nextC = outputs[2].GetTensorData<float>();
            size_t hCount = outputs[1].GetTensorTypeAndShapeInfo().GetElementCount();
            size_t cCount = outputs[2].GetTensorTypeAndShapeInfo().GetElementCount();
            if (hCount == m_impl->hV4.size()) std::copy(nextH, nextH + hCount, m_impl->hV4.begin());
            if (cCount == m_impl->cV4.size()) std::copy(nextC, nextC + cCount, m_impl->cV4.begin());
        }

        return std::clamp(prob, 0.0f, 1.0f);
    } catch (const std::exception& e) {
        LOG_ERROR("SileroVadEngine", std::string("VAD inference error: ") + e.what());
        return EstimateEnergySpeechProb(samples512, numSamples);
    }
}

} // namespace LinguaAlpaca
