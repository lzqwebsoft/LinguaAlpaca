#pragma once
#pragma execution_character_set("utf-8")

#include <string>
#include <mutex>
#include <memory>
#include <future>
#include "ModelPresets.hpp"

namespace LinguaAlpaca {

struct AppConfig {
    std::string modelPath;
    std::string ocrModelPath{ModelPresets::Ocr::kDefaultModelPath};
    std::string ocrMmprojPath{ModelPresets::Ocr::kDefaultMmprojPath};
    std::string translationModelName{ModelPresets::Translation::kDefaultName};
    std::string ocrModelName{ModelPresets::Ocr::kDefaultModelName};
    std::string layoutModelPath{ModelPresets::DocLayout::kDefaultModelPath};
    std::string layoutModelName{ModelPresets::DocLayout::kDefaultModelName};
    std::string themeMode{"Light"}; // "Light" or "Dark"
    std::string uiLanguage{"auto"}; // "auto", "zh_CN", "en_US", ...
    bool autoRead{false};
    bool selectionAutoTranslate{true};
    std::string sourceLang{"auto"};
    std::string targetLang{"zh"};
    int gpuLayers{99};
    int ocrGpuLayers{0}; // 默认 OCR 使用 0 层（CPU模式），避免 Vulkan 显存分配超限
    bool ocrMmprojOffload{false}; // 默认关闭 mmproj 视觉投影器 GPU 加速（使用 CPU 编码），避免显存崩溃
    int layoutExecutionProvider{0}; // 0: CPU 模式, 1: 硬件加速 (DirectML / CoreML)
    int translationPort{0}; // 翻译服务端口 (0 为自动分配)
    int ocrPort{0}; // OCR 服务端口 (0 为自动分配)
    int translationCtxSize{4096}; // 翻译上下文大小
    int ocrCtxSize{4096}; // OCR 视觉上下文大小
    int translationThreads{0}; // 翻译计算线程数 (0 为默认)
    int ocrThreads{0}; // OCR 计算线程数 (0 为默认)
    int ocrParallel{2}; // 默认 OCR 并发槽位数 (1~4，支持多切片并发识别)
    int transParallel{1}; // 翻译并发槽位数 (1~4；>1 时文档翻译逐元素并行，同时提升翻译服务槽位数；默认 1 保持串行以最大化单槽上下文)
    int layoutThreads{0}; // 版面分析计算线程数 (0 为默认)

    // 划词翻译相关配置
    bool selectionTranslateEnabled{true};
    int selectionTriggerMode{0}; // 0: 鼠标直接划词, 1: 划词+辅助按键, 2: 双击/三击划词
    int selectionModifierKey{0}; // 0: Ctrl, 1: Alt, 2: Shift
    bool preserveClipboard{true}; // 保护剪贴板 (复制提取后恢复原剪贴板内容)
    std::string selectionTargetLang{"zh"};
#ifdef __APPLE__
    int bubbleFontSize{14}; // 划词翻译悬浮窗字体大小 (macOS 默认 14pt)
#else
    int bubbleFontSize{10}; // 划词翻译悬浮窗字体大小 (Windows 默认 10pt)
#endif

    // 日志配置
    bool saveLogToFile{false};

    // 词典配置
    std::string dictDirPath;

    // 语音识别 (ASR) 与 VAD 模型配置
    int asrEngineType{0}; // 0: SenseVoiceSmall (ONNX), 1: Cohere Transcribe 2.0 Nano (ONNX)
    std::string asrModelPath{ModelPresets::Asr::kDefaultModelPath};
    std::string cohereAsrModelPath{ModelPresets::CohereAsr::kDefaultModelPath};
    std::string vadModelPath{ModelPresets::Vad::kDefaultModelPath};
    int asrExecutionProvider{0}; // 0: CPU 模式, 1: 硬件加速 (DirectML / CoreML)
    int asrThreads{0};           // ASR 计算线程数 (0 为自动)

    // 实时字幕偏好配置
    int subtitleAudioSource{0};          // 0: 系统外放音频, 1: 麦克风
    std::string subtitleSourceLang{"auto"};
    std::string subtitleTargetLang{"zh"};
    bool subtitleBilingual{true};
    int subtitleFontSize{18};
    int subtitleOpacity{85};             // 悬浮字幕背景不透明度 (40~100)
    bool subtitleClickThrough{false};    // 悬浮字幕鼠标穿透锁定模式
};

class ConfigManager {
public:
    explicit ConfigManager(std::string customConfigPath = "");
    ~ConfigManager() {
        if (m_asyncSaveFuture.valid()) {
            m_asyncSaveFuture.wait();
        }
    }

    static std::string GetConfigFilePath();
    static std::string GetDefaultModelDir();
    static std::string GetDefaultLogDir();
    static std::string GetDefaultLogFilePath();
    static std::string GetDefaultDictDir();

    AppConfig GetConfig() const;
    void UpdateConfig(const AppConfig& newConfig);

    void SaveModelPath(const std::string& path);
    void SaveModelConfig(const std::string& path, int gpuLayers, int port = 0, int ctxSize = 4096, int threads = 0, int parallel = 1);
    void SaveOcrConfig(const std::string& ocrModelPath, const std::string& ocrMmprojPath, int ocrGpuLayers = 0, int port = 0, int ctxSize = 4096, int threads = 0, bool ocrMmprojOffload = false, int parallel = 2);
    void SaveLayoutConfig(const std::string& layoutModelPath, int executionProvider = 0, int threads = 0);
    void SaveAsrConfig(const std::string& asrModelPath, const std::string& vadModelPath,
                       int executionProvider = 0, int threads = 0,
                       int engineType = -1, const std::string* cohereModelPath = nullptr);
    void SaveSubtitlePrefs(int audioSource, const std::string& srcLang, const std::string& tgtLang,
                           bool bilingual, int fontSize, int opacity, bool clickThrough);
    void SaveThemeMode(const std::string& themeMode);
    void SaveThemeModeAsync(const std::string& themeMode);
    void SaveUiLanguage(const std::string& uiLanguage);
    void SaveUiLanguageAsync(const std::string& uiLanguage);
    void SaveSelectionConfig(bool enabled, int mode, int modifierKey, bool preserveClip);
    void SaveBubbleFontSize(int fontSize);
    void SaveLogConfig(bool saveLogToFile);
    void SaveDictDir(const std::string& path);

    bool Load();
    bool Save();

private:
    std::string ResolveConfigFilePath() const;
    mutable std::mutex m_mutex;
    std::string m_customConfigPath;
    AppConfig m_config;
    std::future<void> m_asyncSaveFuture;
};

} // namespace LinguaAlpaca
