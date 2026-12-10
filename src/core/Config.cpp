#pragma execution_character_set("utf-8")
#include "Config.hpp"
#include "Logger.hpp"

#include <wx/config.h>
#include <wx/fileconf.h>
#include <wx/filename.h>
#include <wx/stdpaths.h>

namespace LinguaAlpaca {

    ConfigManager::ConfigManager(std::string customConfigPath)
        : m_customConfigPath(std::move(customConfigPath)) {
        Load();
    }

    std::string ConfigManager::ResolveConfigFilePath() const {
        return m_customConfigPath.empty() ? GetConfigFilePath() : m_customConfigPath;
    }

    std::string ConfigManager::GetConfigFilePath() {
        wxString userDir = wxStandardPaths::Get().GetUserDataDir();
        if (!wxDirExists(userDir)) {
            wxFileName::Mkdir(userDir, 0777, wxPATH_MKDIR_FULL);
        }
        wxString configPath = userDir + wxFileName::GetPathSeparator() + "config.ini";
        return configPath.ToUTF8().data();
    }

    std::string ConfigManager::GetDefaultModelDir() {
        wxString userDir = wxStandardPaths::Get().GetUserDataDir();
        wxString modelDir = userDir + wxFileName::GetPathSeparator() + "models";
        if (!wxDirExists(modelDir)) {
            wxFileName::Mkdir(modelDir, 0777, wxPATH_MKDIR_FULL);
        }
        return modelDir.ToUTF8().data();
    }

    std::string ConfigManager::GetDefaultLogDir() {
        wxString userDir = wxStandardPaths::Get().GetUserDataDir();
        wxString logDir = userDir + wxFileName::GetPathSeparator() + "logs";
        if (!wxDirExists(logDir)) {
            wxFileName::Mkdir(logDir, 0777, wxPATH_MKDIR_FULL);
        }
        return logDir.ToUTF8().data();
    }

    std::string ConfigManager::GetDefaultLogFilePath() {
        wxString logDir = wxString::FromUTF8(GetDefaultLogDir());
        wxString logPath = logDir + wxFileName::GetPathSeparator() + "LinguaAlpaca.log";
        return logPath.ToUTF8().data();
    }

    std::string ConfigManager::GetDefaultDictDir() {
        wxString userDir = wxStandardPaths::Get().GetUserDataDir();
        wxString dictDir = userDir + wxFileName::GetPathSeparator() + "dicts";
        if (!wxDirExists(dictDir)) {
            wxFileName::Mkdir(dictDir, 0777, wxPATH_MKDIR_FULL);
        }
        return dictDir.ToUTF8().data();
    }

    AppConfig ConfigManager::GetConfig() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_config;
    }

    void ConfigManager::UpdateConfig(const AppConfig& newConfig) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config = newConfig;
        }
        Logger::GetInstance().SetFileLogging(newConfig.saveLogToFile, GetDefaultLogFilePath());
        Save();
    }

    void ConfigManager::SaveModelPath(const std::string& path) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.modelPath = path;
        }
        Save();
    }

    void ConfigManager::SaveModelConfig(const std::string& path, int gpuLayers, int port, int ctxSize, int threads, int parallel) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.modelPath = path;
            m_config.gpuLayers = gpuLayers;
            m_config.translationPort = port;
            m_config.translationCtxSize = ctxSize;
            m_config.translationThreads = threads;
            if (parallel < 1) parallel = 1;
            if (parallel > 4) parallel = 4;
            m_config.transParallel = parallel;
        }
        Save();
    }

    void ConfigManager::SaveOcrConfig(const std::string& ocrModelPath, const std::string& ocrMmprojPath, int ocrGpuLayers, int port, int ctxSize, int threads, bool ocrMmprojOffload, int parallel) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.ocrModelPath = ocrModelPath;
            m_config.ocrMmprojPath = ocrMmprojPath;
            m_config.ocrGpuLayers = ocrGpuLayers;
            m_config.ocrPort = port;
            m_config.ocrCtxSize = ctxSize;
            m_config.ocrThreads = threads;
            m_config.ocrMmprojOffload = ocrMmprojOffload;
            m_config.ocrParallel = parallel;
        }
        Save();
    }

    void ConfigManager::SaveLayoutConfig(const std::string& layoutModelPath, int executionProvider, int threads) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.layoutModelPath = layoutModelPath;
            m_config.layoutExecutionProvider = executionProvider;
            m_config.layoutThreads = threads;
        }
        Save();
    }

    void ConfigManager::SaveAsrConfig(const std::string& asrModelPath, const std::string& vadModelPath,
                                      int executionProvider, int threads,
                                      int engineType, const std::string* cohereModelPath) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (engineType >= 0) {
                m_config.asrEngineType = (engineType == 1) ? 1 : 0;
            }
            if (cohereModelPath != nullptr) {
                m_config.cohereAsrModelPath = *cohereModelPath;
            }
            m_config.asrModelPath = asrModelPath;
            m_config.vadModelPath = vadModelPath;
            m_config.asrExecutionProvider = executionProvider;
            m_config.asrThreads = threads;
        }
        Save();
    }

    void ConfigManager::SaveSubtitlePrefs(int audioSource, const std::string& srcLang, const std::string& tgtLang,
                                          bool bilingual, int fontSize, int opacity, bool clickThrough) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.subtitleAudioSource = (audioSource >= 0 && audioSource <= 2) ? audioSource : 0;
            m_config.subtitleSourceLang = srcLang.empty() ? "auto" : srcLang;
            m_config.subtitleTargetLang = tgtLang.empty() ? "zh" : tgtLang;
            m_config.subtitleBilingual = bilingual;
            if (fontSize < 12) fontSize = 12;
            if (fontSize > 36) fontSize = 36;
            m_config.subtitleFontSize = fontSize;
            if (opacity < 40) opacity = 40;
            if (opacity > 100) opacity = 100;
            m_config.subtitleOpacity = opacity;
            m_config.subtitleClickThrough = clickThrough;
        }
        Save();
    }

    void ConfigManager::SaveThemeMode(const std::string& themeMode) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.themeMode = themeMode;
        }
        Save();
    }

    void ConfigManager::SaveThemeModeAsync(const std::string& themeMode) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.themeMode = themeMode;
        }
        if (m_asyncSaveFuture.valid()) {
            m_asyncSaveFuture.wait();
        }
        m_asyncSaveFuture = std::async(std::launch::async, [this]() {
            Save();
        });
    }

    void ConfigManager::SaveUiLanguage(const std::string& uiLanguage) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.uiLanguage = uiLanguage;
        }
        Save();
    }

    void ConfigManager::SaveUiLanguageAsync(const std::string& uiLanguage) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.uiLanguage = uiLanguage;
        }
        if (m_asyncSaveFuture.valid()) {
            m_asyncSaveFuture.wait();
        }
        m_asyncSaveFuture = std::async(std::launch::async, [this]() {
            Save();
        });
    }

    void ConfigManager::SaveSelectionConfig(bool enabled, int mode, int modifierKey, bool preserveClip) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.selectionTranslateEnabled = enabled;
            m_config.selectionTriggerMode = mode;
            m_config.selectionModifierKey = modifierKey;
            m_config.preserveClipboard = preserveClip;
        }
        Save();
    }

    void ConfigManager::SaveBubbleFontSize(int fontSize) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.bubbleFontSize = fontSize;
        }
        Save();
    }

    void ConfigManager::SaveLogConfig(bool saveLogToFile) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.saveLogToFile = saveLogToFile;
        }
        Logger::GetInstance().SetFileLogging(saveLogToFile, GetDefaultLogFilePath());
        Save();
    }

    void ConfigManager::SaveDictDir(const std::string& path) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_config.dictDirPath = path;
        }
        Save();
    }

    bool ConfigManager::Load() {
        std::lock_guard<std::mutex> lock(m_mutex);
        wxString path = wxString::FromUTF8(ResolveConfigFilePath());
        wxFileConfig fileConfig("LinguaAlpaca", "", path);

        m_config.modelPath = fileConfig.Read("/Model/Path", "").ToUTF8().data();
        m_config.ocrModelPath = fileConfig.Read("/OCRModel/Path", ModelPresets::Ocr::kDefaultModelPath).ToUTF8().data();
        m_config.ocrMmprojPath = fileConfig.Read("/OCRModel/MmprojPath", ModelPresets::Ocr::kDefaultMmprojPath).ToUTF8().data();
        m_config.layoutModelPath = fileConfig.Read("/LayoutModel/Path", ModelPresets::DocLayout::kDefaultModelPath).ToUTF8().data();
        m_config.layoutExecutionProvider = fileConfig.ReadLong("/LayoutModel/ExecutionProvider", 0);
        m_config.layoutThreads = fileConfig.ReadLong("/LayoutModel/Threads", 0);
        m_config.themeMode = fileConfig.Read("/UI/Theme", "Light").ToUTF8().data();
        m_config.uiLanguage = fileConfig.Read("/UI/Language", "auto").ToUTF8().data();
        m_config.autoRead = fileConfig.ReadBool("/UI/AutoRead", false);
        m_config.selectionAutoTranslate = fileConfig.ReadBool("/UI/SelectionAutoTranslate", true);
        m_config.bubbleFontSize = fileConfig.ReadLong("/UI/BubbleFontSize", m_config.bubbleFontSize);
        if (m_config.bubbleFontSize < 8) m_config.bubbleFontSize = 8;
        if (m_config.bubbleFontSize > 24) m_config.bubbleFontSize = 24;
        m_config.sourceLang = fileConfig.Read("/Language/SourceLang", "auto").ToUTF8().data();
        m_config.targetLang = fileConfig.Read("/Language/TargetLang", "zh").ToUTF8().data();
        m_config.gpuLayers = fileConfig.ReadLong("/Model/GpuLayers", 99);       // 99 表示全部是GPU
        m_config.translationPort = fileConfig.ReadLong("/Model/Port", 0);
        m_config.translationCtxSize = fileConfig.ReadLong("/Model/CtxSize", 4096);
        m_config.translationThreads = fileConfig.ReadLong("/Model/Threads", 0);
        m_config.ocrGpuLayers = fileConfig.ReadLong("/OCRModel/GpuLayers", 0);  // 默认 0 (CPU 模式)，避免多模态 Vulkan 显存/TDR 崩溃
        m_config.ocrMmprojOffload = fileConfig.ReadBool("/OCRModel/MmprojOffload", false); // 默认 false (CPU 编码)
        m_config.ocrPort = fileConfig.ReadLong("/OCRModel/Port", 0);
        m_config.ocrCtxSize = fileConfig.ReadLong("/OCRModel/CtxSize", 4096);
        m_config.ocrThreads = fileConfig.ReadLong("/OCRModel/Threads", 0);
        m_config.ocrParallel = fileConfig.ReadLong("/OCRModel/Parallel", 2);
        m_config.transParallel = fileConfig.ReadLong("/TranslationModel/Parallel", 1);
        if (m_config.transParallel < 1) m_config.transParallel = 1;
        if (m_config.transParallel > 4) m_config.transParallel = 4;

        // 划词翻译配置
        m_config.selectionTranslateEnabled = fileConfig.ReadBool("/Selection/Enabled", true);
        m_config.selectionTriggerMode = fileConfig.ReadLong("/Selection/TriggerMode", 0);
        m_config.selectionModifierKey = fileConfig.ReadLong("/Selection/ModifierKey", 0);
        m_config.preserveClipboard = fileConfig.ReadBool("/Selection/PreserveClipboard", true);
        m_config.selectionTargetLang = fileConfig.Read("/Selection/TargetLang", "zh").ToUTF8().data();

        // 日志配置
        m_config.saveLogToFile = fileConfig.ReadBool("/Log/SaveToFile", false);
        Logger::GetInstance().SetFileLogging(m_config.saveLogToFile, GetDefaultLogFilePath());

        // 词典配置
        std::string defaultDictDir = GetDefaultDictDir();
        m_config.dictDirPath = fileConfig.Read("/Dictionary/Path", wxString::FromUTF8(defaultDictDir)).ToUTF8().data();
        if (m_config.dictDirPath.empty()) {
            m_config.dictDirPath = defaultDictDir;
        }

        // 语音识别 (ASR) 与 VAD 模型配置
        m_config.asrEngineType = fileConfig.ReadLong("/AsrModel/EngineType", 0) == 1 ? 1 : 0;
        m_config.asrModelPath = fileConfig.Read("/AsrModel/Path", ModelPresets::Asr::kDefaultModelPath).ToUTF8().data();
        m_config.cohereAsrModelPath = fileConfig.Read("/AsrModel/CoherePath", ModelPresets::CohereAsr::kDefaultModelPath).ToUTF8().data();
        m_config.vadModelPath = fileConfig.Read("/AsrModel/VadPath", ModelPresets::Vad::kDefaultModelPath).ToUTF8().data();
        m_config.asrExecutionProvider = fileConfig.ReadLong("/AsrModel/ExecutionProvider", 0);
        m_config.asrThreads = fileConfig.ReadLong("/AsrModel/Threads", 0);

        // 实时字幕偏好配置
        m_config.subtitleAudioSource = fileConfig.ReadLong("/Subtitle/AudioSource", 0);
        m_config.subtitleSourceLang = fileConfig.Read("/Subtitle/SourceLang", "auto").ToUTF8().data();
        m_config.subtitleTargetLang = fileConfig.Read("/Subtitle/TargetLang", "zh").ToUTF8().data();
        m_config.subtitleBilingual = fileConfig.ReadBool("/Subtitle/Bilingual", true);
        m_config.subtitleFontSize = fileConfig.ReadLong("/Subtitle/FontSize", 18);
        if (m_config.subtitleFontSize < 12) m_config.subtitleFontSize = 12;
        if (m_config.subtitleFontSize > 36) m_config.subtitleFontSize = 36;
        m_config.subtitleOpacity = fileConfig.ReadLong("/Subtitle/Opacity", 85);
        if (m_config.subtitleOpacity < 40) m_config.subtitleOpacity = 40;
        if (m_config.subtitleOpacity > 100) m_config.subtitleOpacity = 100;
        m_config.subtitleClickThrough = fileConfig.ReadBool("/Subtitle/ClickThrough", false);

        return true;
    }

    bool ConfigManager::Save() {
        std::lock_guard<std::mutex> lock(m_mutex);
        wxString path = wxString::FromUTF8(ResolveConfigFilePath());
        wxFileConfig fileConfig("LinguaAlpaca", "", path);

        fileConfig.Write("/Model/Path", wxString::FromUTF8(m_config.modelPath));
        fileConfig.Write("/OCRModel/Path", wxString::FromUTF8(m_config.ocrModelPath));
        fileConfig.Write("/OCRModel/MmprojPath", wxString::FromUTF8(m_config.ocrMmprojPath));
        fileConfig.Write("/UI/Theme", wxString::FromUTF8(m_config.themeMode));
        fileConfig.Write("/UI/Language", wxString::FromUTF8(m_config.uiLanguage));
        fileConfig.Write("/UI/AutoRead", m_config.autoRead);
        fileConfig.Write("/UI/SelectionAutoTranslate", m_config.selectionAutoTranslate);
        fileConfig.Write("/UI/BubbleFontSize", (long)m_config.bubbleFontSize);
        fileConfig.Write("/Language/SourceLang", wxString::FromUTF8(m_config.sourceLang));
        fileConfig.Write("/Language/TargetLang", wxString::FromUTF8(m_config.targetLang));
        fileConfig.Write("/Model/GpuLayers", (long)m_config.gpuLayers);
        fileConfig.Write("/Model/Port", (long)m_config.translationPort);
        fileConfig.Write("/Model/CtxSize", (long)m_config.translationCtxSize);
        fileConfig.Write("/Model/Threads", (long)m_config.translationThreads);
        fileConfig.Write("/OCRModel/GpuLayers", (long)m_config.ocrGpuLayers);
        fileConfig.Write("/OCRModel/MmprojOffload", m_config.ocrMmprojOffload);
        fileConfig.Write("/OCRModel/Port", (long)m_config.ocrPort);
        fileConfig.Write("/OCRModel/CtxSize", (long)m_config.ocrCtxSize);
        fileConfig.Write("/OCRModel/Threads", (long)m_config.ocrThreads);
        fileConfig.Write("/OCRModel/Parallel", (long)m_config.ocrParallel);
        fileConfig.Write("/TranslationModel/Parallel", (long)m_config.transParallel);
        fileConfig.Write("/LayoutModel/Path", wxString::FromUTF8(m_config.layoutModelPath));
        fileConfig.Write("/LayoutModel/ExecutionProvider", (long)m_config.layoutExecutionProvider);
        fileConfig.Write("/LayoutModel/Threads", (long)m_config.layoutThreads);

        // 划词翻译配置
        fileConfig.Write("/Selection/Enabled", m_config.selectionTranslateEnabled);
        fileConfig.Write("/Selection/TriggerMode", (long)m_config.selectionTriggerMode);
        fileConfig.Write("/Selection/ModifierKey", (long)m_config.selectionModifierKey);
        fileConfig.Write("/Selection/PreserveClipboard", m_config.preserveClipboard);
        fileConfig.Write("/Selection/TargetLang", wxString::FromUTF8(m_config.selectionTargetLang));

        // 日志配置
        fileConfig.Write("/Log/SaveToFile", m_config.saveLogToFile);

        // 词典配置
        fileConfig.Write("/Dictionary/Path", wxString::FromUTF8(m_config.dictDirPath));

        // 语音识别 (ASR) 与 VAD 模型配置
        fileConfig.Write("/AsrModel/EngineType", (long)m_config.asrEngineType);
        fileConfig.Write("/AsrModel/Path", wxString::FromUTF8(m_config.asrModelPath));
        fileConfig.Write("/AsrModel/CoherePath", wxString::FromUTF8(m_config.cohereAsrModelPath));
        fileConfig.Write("/AsrModel/VadPath", wxString::FromUTF8(m_config.vadModelPath));
        fileConfig.Write("/AsrModel/ExecutionProvider", (long)m_config.asrExecutionProvider);
        fileConfig.Write("/AsrModel/Threads", (long)m_config.asrThreads);

        // 实时字幕偏好配置
        fileConfig.Write("/Subtitle/AudioSource", (long)m_config.subtitleAudioSource);
        fileConfig.Write("/Subtitle/SourceLang", wxString::FromUTF8(m_config.subtitleSourceLang));
        fileConfig.Write("/Subtitle/TargetLang", wxString::FromUTF8(m_config.subtitleTargetLang));
        fileConfig.Write("/Subtitle/Bilingual", m_config.subtitleBilingual);
        fileConfig.Write("/Subtitle/FontSize", (long)m_config.subtitleFontSize);
        fileConfig.Write("/Subtitle/Opacity", (long)m_config.subtitleOpacity);
        fileConfig.Write("/Subtitle/ClickThrough", m_config.subtitleClickThrough);

        return fileConfig.Flush();
    }

} // namespace LinguaAlpaca
