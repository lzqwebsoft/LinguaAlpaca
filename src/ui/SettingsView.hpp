#pragma once
#include <wx/wx.h>
#include <wx/scrolwin.h>
#include <wx/timer.h>
#include <wx/hyperlink.h>
#include <memory>
#include "core/ModelManager.hpp"
#include "core/Config.hpp"
#include "AsyncTrackable.hpp"
#include "theme/ThemeBinder.hpp"
#include "i18n/I18nBinder.hpp"
#include "widgets/CustomButton.hpp"
#include "widgets/CustomChoice.hpp"
#include "widgets/CustomInputBox.hpp"
#include "widgets/LeftAlignedRadioBox.hpp"
#include "widgets/ScrollBar.hpp"
#include "widgets/SegmentedBar.hpp"
#include "widgets/StatusBadge.hpp"
#include "widgets/TextCtrl.hpp"

namespace LinguaAlpaca::UI {

class SettingsView : public wxPanel, public AsyncTrackable, public IThemeable, public ILocalizable {
public:
    SettingsView(wxWindow* parent,
                 std::shared_ptr<ModelManager> modelManager,
                 wxWindowID id = wxID_ANY);
    ~SettingsView();

    void UpdateTheme() override;
    void ApplyLanguage() override;
    void SetModelPath(const wxString& path);
    void SetOcrModelPath(const wxString& mainPath, const wxString& mmprojPath);
    bool Show(bool show = true) override;

private:
    void InitUI();
    void ScrollTo(int targetY);
    void UpdateLayoutAndScroll();
    void OnSize(wxSizeEvent& event);
    void OnMouseWheel(wxMouseEvent& event);
    void BindMouseWheelRecursively(wxWindow* win);
    void OnSegmentChanged(int index);
    void UpdateSegmentFromScroll();
    void SetupCardStyle(wxPanel* card);
    void SetupInnerConsoleStyle(wxPanel* panel);
    void SetupRoundedPanelStyle(wxPanel* panel, float radiusDip, bool isInner = false);
    void CopyApiUrl(TargetModelType type, const wxString& modelTypeName);
    static wxString FormatNumberWithCommas(uint32_t num);

    // 翻译模型事件
    void OnBrowseModel(wxCommandEvent& event);
    void OnOpenModelDir(wxCommandEvent& event);
    void OnSaveConfig(wxCommandEvent& event);
    void OnStartModel(wxCommandEvent& event);
    void OnStopModel(wxCommandEvent& event);
    void OnTestModel(wxCommandEvent& event);
    void OnCopyModelApiUrl(wxCommandEvent& event);
    void OnModelGpuModeChanged(wxCommandEvent& event);
    void UpdateTranslationStatus();

    // OCR 模型事件
    void OnBrowseOcrModel(wxCommandEvent& event);
    void OnBrowseOcrMmproj(wxCommandEvent& event);
    void OnSaveOcrConfig(wxCommandEvent& event);
    void OnStartOcrModel(wxCommandEvent& event);
    void OnStopOcrModel(wxCommandEvent& event);
    void OnTestOcrModel(wxCommandEvent& event);
    void OnCopyOcrApiUrl(wxCommandEvent& event);
    void OnOcrGpuModeChanged(wxCommandEvent& event);
    void UpdateOcrStatus();

    // 版面分析模型事件
    void OnBrowseLayoutModel(wxCommandEvent& event);
    void OnSaveLayoutConfig(wxCommandEvent& event);
    void OnTestLayoutModel(wxCommandEvent& event);
    void UpdateLayoutStatus();

    // 语音识别 (ASR) 与 VAD 模型事件
    void OnAsrEngineChanged(wxCommandEvent& event);
    void OnBrowseAsrModel(wxCommandEvent& event);
    void OnBrowseVadModel(wxCommandEvent& event);
    void OnSaveAsrConfig(wxCommandEvent& event);
    void OnTestAsrModel(wxCommandEvent& event);
    void SyncAsrEngineUi();
    void UpdateAsrStatus();

    std::shared_ptr<ModelManager> m_modelManager;
    std::shared_ptr<ConfigManager> m_configManager;
    wxTimer m_statusTimer;

    // 视口容器、内容画板与自定义滚动条
    wxPanel* m_topStickyPanel{nullptr};
    wxStaticText* m_subTitleText{nullptr};
    SegmentedBar* m_segmentedBar{nullptr};
    bool m_isProgrammaticScrolling{false};

    wxPanel* m_viewport{nullptr};
    wxPanel* m_contentPanel{nullptr};
    wxBoxSizer* m_mainSizer{nullptr};
    ScrollBar* m_scrollBar{nullptr};
    int m_scrollOffsetY{0};

    // 布局与滚动几何缓存 (消除滚轮滚动时的 Win32 IPC 开销)
    int m_cachedSelY{0};
    int m_cachedDictY{0};
    int m_cachedLogY{0};
    int m_cachedMaxScroll{0};

    // 状态更新缓存 (消除定时器重复磁盘 I/O 与 Label 重设)
    ServerHealthState m_lastTransState{ServerHealthState::Unconfigured};
    int m_lastTransPort{-1};
    wxString m_lastTransPath;
    bool m_lastTransFileExists{false};

    ServerHealthState m_lastOcrState{ServerHealthState::Unconfigured};
    int m_lastOcrPort{-1};
    wxString m_lastOcrMainPath;
    wxString m_lastOcrMmprojPath;
    bool m_lastOcrFileExists{false};

    wxString m_lastLayoutPath;
    bool m_lastLayoutFileExists{false};

    wxString m_lastAsrPath;
    wxString m_lastVadPath;
    ServerHealthState m_lastAsrState{ServerHealthState::Unconfigured};
    bool m_lastAsrFileExists{false};
    bool m_lastVadFileExists{false};

    // 词典渲染缓存 (避免无变化的重复销毁重建)
    struct RenderedDictKey {
        std::string bookName;
        std::string ifoPath;
        uint32_t wordCount{0};
    };
    std::vector<RenderedDictKey> m_renderedDictKeys;
    ThemeMode m_renderedTheme{ThemeMode::Light};

    // 顶部标题图标与各 Group 卡片标题图标 (支持统一 accentPrimary 配色与动态主题切换)
    wxStaticBitmap* m_headerTitleIcon{nullptr};
    wxStaticBitmap* m_modelCardIcon{nullptr};
    wxStaticBitmap* m_modelInfoIcon{nullptr};
    wxStaticBitmap* m_ocrTitleIcon{nullptr};
    wxStaticBitmap* m_ocrInfoIcon{nullptr};
    wxStaticBitmap* m_layoutTitleIcon{nullptr};
    wxStaticBitmap* m_layoutInfoIcon{nullptr};
    wxStaticBitmap* m_asrTitleIcon{nullptr};
    wxStaticBitmap* m_asrInfoIcon{nullptr};
    wxStaticBitmap* m_selectionTitleIcon{nullptr};
    wxStaticBitmap* m_dictTitleIcon{nullptr};
    wxStaticBitmap* m_dictInfoIcon{nullptr};
    wxStaticBitmap* m_logTitleIcon{nullptr};
    wxStaticBitmap* m_prefTitleIcon{nullptr};

    // UI Elements - 1. 翻译模型 Group
    wxStaticText* m_titleText{nullptr};
    wxPanel* m_modelCard{nullptr};
    wxStaticText* m_modelCardTitle{nullptr};
    StatusBadge* m_statusBadge{nullptr};

    wxStaticText* m_modelPathLabel{nullptr};
    CustomInputBox* m_modelPathCtrl{nullptr};
    CustomButton* m_browseBtn{nullptr};
    CustomButton* m_openDirBtn{nullptr};

    // 运行参数
    wxStaticText* m_modelGpuLabel{nullptr};
    CustomChoice* m_modelGpuModeChoice{nullptr};
    wxStaticText* m_modelNglLabel{nullptr};
    CustomInputBox* m_modelNglCtrl{nullptr};
    wxStaticText* m_modelPortLabel{nullptr};
    CustomInputBox* m_modelPortCtrl{nullptr};
    wxStaticText* m_modelCtxLabel{nullptr};
    CustomInputBox* m_modelCtxCtrl{nullptr};
    wxStaticText* m_modelParallelLabel{nullptr};
    CustomChoice* m_modelParallelChoice{nullptr};
    wxStaticText* m_modelParallelHint{nullptr};

    // 本地 API 访问端点展示面板
    wxPanel* m_modelApiPanel{nullptr};
    wxStaticText* m_modelApiStatusText{nullptr};
    wxStaticText* m_modelApiUrlText{nullptr};
    CustomButton* m_modelCopyApiBtn{nullptr};

    CustomButton* m_saveBtn{nullptr};
    CustomButton* m_startBtn{nullptr};
    CustomButton* m_stopBtn{nullptr};
    CustomButton* m_testBtn{nullptr};
    wxHyperlinkCtrl* m_transModelLink{nullptr};

    // UI Elements - 2. OCR 模型 Group
    wxPanel* m_ocrCard{nullptr};
    wxStaticText* m_ocrTitleText{nullptr};
    StatusBadge* m_ocrStatusBadge{nullptr};

    wxStaticText* m_ocrMainLabel{nullptr};
    CustomInputBox* m_ocrModelPathCtrl{nullptr};
    CustomButton* m_ocrBrowseBtn{nullptr};

    wxStaticText* m_ocrMmprojLabel{nullptr};
    CustomInputBox* m_ocrMmprojPathCtrl{nullptr};
    CustomButton* m_ocrMmprojBrowseBtn{nullptr};

    // OCR 运行参数
    wxStaticText* m_ocrGpuLabel{nullptr};
    CustomChoice* m_ocrGpuModeChoice{nullptr};
    wxStaticText* m_ocrNglLabel{nullptr};
    CustomInputBox* m_ocrNglCtrl{nullptr};
    wxStaticText* m_ocrPortLabel{nullptr};
    CustomInputBox* m_ocrPortCtrl{nullptr};
    wxStaticText* m_ocrCtxLabel{nullptr};
    CustomInputBox* m_ocrCtxCtrl{nullptr};
    CustomButton* m_ocrMmprojOffloadCheck{nullptr};

    // OCR 本地 API 访问端点展示面板
    wxPanel* m_ocrApiPanel{nullptr};
    wxStaticText* m_ocrApiStatusText{nullptr};
    wxStaticText* m_ocrApiUrlText{nullptr};
    CustomButton* m_ocrCopyApiBtn{nullptr};

    CustomButton* m_ocrSaveBtn{nullptr};
    CustomButton* m_ocrStartBtn{nullptr};
    CustomButton* m_ocrStopBtn{nullptr};
    CustomButton* m_ocrTestBtn{nullptr};

    wxPanel* m_ocrFooterPanel{nullptr};
    wxStaticText* m_ocrFooterText{nullptr};
    wxHyperlinkCtrl* m_ocrModelLink{nullptr};

    // UI Elements - 2.5 文档版面分析模型 Group
    wxPanel* m_layoutCard{nullptr};
    wxStaticText* m_layoutTitleText{nullptr};
    StatusBadge* m_layoutStatusBadge{nullptr};

    wxStaticText* m_layoutPathLabel{nullptr};
    CustomInputBox* m_layoutPathCtrl{nullptr};
    CustomButton* m_layoutBrowseBtn{nullptr};
    CustomButton* m_layoutOpenDirBtn{nullptr};

    wxStaticText* m_layoutProviderLabel{nullptr};
    CustomChoice* m_layoutProviderChoice{nullptr};

    CustomButton* m_layoutSaveBtn{nullptr};
    CustomButton* m_layoutTestBtn{nullptr};

    wxPanel* m_layoutFooterPanel{nullptr};
    wxStaticText* m_layoutFooterText{nullptr};
    wxHyperlinkCtrl* m_layoutModelLink{nullptr};

    // UI Elements - 2.8 语音识别 (ASR) 与 Silero VAD 模型 Group
    wxPanel* m_asrCard{nullptr};
    wxStaticText* m_asrTitleText{nullptr};
    StatusBadge* m_asrStatusBadge{nullptr};

    wxStaticText* m_asrEngineLabel{nullptr};
    CustomChoice* m_asrEngineChoice{nullptr};

    wxStaticText* m_asrPathLabel{nullptr};
    CustomInputBox* m_asrPathCtrl{nullptr};
    CustomButton* m_asrBrowseBtn{nullptr};
    wxStaticText* m_asrFilesHintText{nullptr};
    int m_selectedAsrEngine{0};
    wxString m_cachedSenseVoicePath;
    wxString m_cachedCoherePath;

    wxStaticText* m_vadPathLabel{nullptr};
    CustomInputBox* m_vadPathCtrl{nullptr};
    CustomButton* m_vadBrowseBtn{nullptr};
    wxStaticText* m_vadStatusHintText{nullptr};

    wxStaticText* m_asrProviderLabel{nullptr};
    CustomChoice* m_asrProviderChoice{nullptr};

    CustomButton* m_asrSaveBtn{nullptr};
    CustomButton* m_asrTestBtn{nullptr};

    wxPanel* m_asrFooterPanel{nullptr};
    wxStaticText* m_asrFooterText{nullptr};
    wxHyperlinkCtrl* m_asrModelLink{nullptr};
    wxHyperlinkCtrl* m_cohereModelLink{nullptr};
    wxHyperlinkCtrl* m_vadModelLink{nullptr};

    // UI Elements - 3. 划词翻译 Group
    wxPanel* m_selectionCard{nullptr};
    wxStaticText* m_selectionTitleText{nullptr};
    CustomButton* m_selectionEnableCheck{nullptr};
    LeftAlignedRadioBox* m_selectionModeRadio{nullptr};
    wxStaticText* m_modifierKeyLabel{nullptr};
    CustomChoice* m_modifierKeyChoice{nullptr};
    CustomButton* m_preserveClipCheck{nullptr};
    CustomButton* m_selectionSaveBtn{nullptr};
    wxStaticText* m_selectionStatusText{nullptr};

    void OnSaveSelectionConfig(wxCommandEvent& event);
    void OnSelectionModeChanged(wxCommandEvent& event);
    void SetSelectionConfig(const AppConfig& cfg);

    // UI Elements - 4. 词典设置 Group
    wxPanel* m_dictCard{nullptr};
    wxStaticText* m_dictTitleText{nullptr};
    StatusBadge* m_dictStatusBadge{nullptr};
    wxStaticText* m_dictDirLabel{nullptr};
    CustomInputBox* m_dictDirPathCtrl{nullptr};
    CustomButton* m_dictBrowseBtn{nullptr};
    CustomButton* m_dictOpenDirBtn{nullptr};
    CustomButton* m_dictSaveBtn{nullptr};
    CustomButton* m_dictReloadBtn{nullptr};
    wxStaticText* m_dictStatusText{nullptr};
    wxStaticText* m_dictListTitleText{nullptr};
    wxPanel* m_dictListContainer{nullptr};
    wxBoxSizer* m_dictListSizer{nullptr};
    wxHyperlinkCtrl* m_dictDownloadLink{nullptr};

    void OnBrowseDictDir(wxCommandEvent& event);
    void OnOpenDictDir(wxCommandEvent& event);
    void OnSaveDictConfig(wxCommandEvent& event);
    void OnReloadDicts(wxCommandEvent& event);
    void UpdateDictListSummary();
    void SetDictConfig(const AppConfig& cfg);

    // UI Elements - 5. 日志与诊断设置 Group
    wxPanel* m_logCard{nullptr};
    wxStaticText* m_logTitleText{nullptr};
    CustomButton* m_saveLogToFileCheck{nullptr};
    wxStaticText* m_logPathInfoText{nullptr};
    CustomButton* m_openLogDirBtn{nullptr};
    CustomButton* m_logSaveBtn{nullptr};
    wxStaticText* m_logStatusText{nullptr};

    void OnSaveLogConfig(wxCommandEvent& event);
    void OnOpenLogDirFromSettings(wxCommandEvent& event);
    void SetLogConfig(const AppConfig& cfg);

    // UI Elements - 6. 偏好设置 Group
    wxPanel* m_prefCard{nullptr};
    wxStaticText* m_prefTitle{nullptr};
    wxStaticText* m_uiLangLabel{nullptr};
    wxStaticText* m_uiLangDescText{nullptr};
    CustomChoice* m_uiLangChoice{nullptr};
    std::vector<std::string> m_uiLangCodes;
    LeftAlignedRadioBox* m_themeRadioBox{nullptr};
    wxStaticText* m_aboutTitleText{nullptr};
    CustomButton* m_aboutBtn{nullptr};
    wxStaticText* m_aboutDescText{nullptr};
    wxPanel* m_prefDivider1{nullptr};
    wxPanel* m_prefDivider2{nullptr};

    void PopulateUiLanguageChoice();
    void OnUiLanguageChanged(wxCommandEvent& event);
    void SetUiLanguageConfig(const AppConfig& cfg);
    void OnThemeRadioChanged(wxCommandEvent& event);
    void OnShowAboutDialog(wxCommandEvent& event);
    void SetThemeConfig(const AppConfig& cfg);

    wxString m_configuredPath;
    ThemeBinder m_theme;
    I18nBinder m_i18n;
};

} // namespace LinguaAlpaca::UI
