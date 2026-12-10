#pragma once
#pragma execution_character_set("utf-8")

#include <wx/wx.h>
#include <wx/timer.h>
#include <functional>
#include <memory>
#include <vector>

#include "AsyncTrackable.hpp"
#include "core/ModelManager.hpp"
#include "core/audio/AudioPlayerService.hpp"
#include "core/subtitle/LiveSubtitleService.hpp"
#include "i18n/I18nBinder.hpp"
#include "theme/ThemeBinder.hpp"
#include "widgets/CustomButton.hpp"
#include "widgets/CustomChoice.hpp"
#include "widgets/CustomInputBox.hpp"
#include "widgets/StatusBadge.hpp"
#include "widgets/TextCtrl.hpp"

namespace LinguaAlpaca::UI {

/**
 * @brief 实时字幕控制台视图 (SubtitleView)
 *
 * 提供音频源选择（系统外放/麦克风）、源/目标语言切换、双语/穿透锁定/字号调节、
 * 实时音频电平可视化、一键启动/停止实时字幕与悬浮字幕窗、以及双语字幕历史记录导出（复制/SRT）。
 */
class SubtitleView : public wxPanel, public AsyncTrackable, public IThemeable, public ILocalizable {
public:
    SubtitleView(wxWindow* parent,
                 std::shared_ptr<ModelManager> modelManager,
                 wxWindowID id = wxID_ANY);
    ~SubtitleView() override;

    void UpdateTheme() override;
    void ApplyLanguage() override;
    bool Show(bool show = true) override;

    void SetToggleOverlayCallback(std::function<void()> cb) { m_onToggleOverlay = std::move(cb); }
    void SetEnsureOverlayVisibleCallback(std::function<void()> cb) { m_onEnsureOverlayVisible = std::move(cb); }
    void SetSyncOverlayConfigCallback(std::function<void(bool, int, int, bool)> cb) { m_onSyncOverlayConfig = std::move(cb); }
    void SetOpenSettingsCallback(std::function<void()> cb) { m_onOpenSettings = std::move(cb); }

    /// 供外部（如托盘菜单或悬浮字幕条）触发启停，并同步 UI 状态
    void ToggleListening();
    void LoadDroppedAudioFile(const wxString& filePath);
    void SyncClickThroughState(bool locked);
    void SyncBilingualState(bool bilingual);
    void SyncFontSizeState(int fontSize);
    void SyncOverlayVisibility(bool visible);

private:
    void InitUI();
    void LoadSavedPrefs();
    void SaveCurrentPrefs();
    void UpdateBadges();
    void UpdateAudioSourceModeUI();
    void UpdateRunButtonState(bool running);
    void HandleSubtitleSegment(const SubtitleSegment& seg);
    void RebuildHistoryText();
    void UpdateHistoryEmptyState();

    void OnStartStopClicked(wxCommandEvent& event);
    void OnToggleOverlayClicked(wxCommandEvent& event);
    void OnRequestAudioPermission(wxCommandEvent& event);
    void OnAudioSourceChanged(wxCommandEvent& event);
    void OnBrowseAudioFile(wxCommandEvent& event);
    void OnPlayPauseClicked(wxCommandEvent& event);
    void OnSeekRelative(int64_t deltaMs);
    void OnOptionCheckChanged(wxCommandEvent& event);
    void OnCopyAll(wxCommandEvent& event);
    void OnExportSrt(wxCommandEvent& event);
    void OnClearHistory(wxCommandEvent& event);
    void OnPaintLevelMeter(wxPaintEvent& event);
    void OnPaintSeekBar(wxPaintEvent& event);
    void OnSeekBarMouseDown(wxMouseEvent& event);
    void OnSeekBarMouseMove(wxMouseEvent& event);
    void OnSeekBarMouseUp(wxMouseEvent& event);
    void SyncPreviewAudioFile(const wxString& filePath);
    void UpdateAudioPlayerUI();
    void SyncTranscriptHighlight(bool forceScroll = false);
    void SetHighlightedSegment(int newIdx, bool allowAutoScroll, bool forceRedraw = false);
    void ApplySegmentStyle(int spanIdx, bool highlighted);
    int FindSegmentIndexForTime(int64_t posMs) const;
    bool IsUserScrollingActive() const;
    void ClearUserScrollCooldown();
    void OnHistoryTextClicked();
    static wxString FormatShortTime(int64_t ms);
    void SetupCardPaint(wxPanel* card);

    static constexpr size_t kMaxHistorySegments = 400;

    std::shared_ptr<ModelManager> m_modelManager;
    std::shared_ptr<LiveSubtitleService> m_subtitleService;
    std::unique_ptr<AudioPlayerService> m_audioPlayer;
    wxTimer m_healthTimer;
    wxTimer m_playerTimer;

    size_t m_subListenerId{0};
    size_t m_levelListenerId{0};
    size_t m_stateListenerId{0};

    std::function<void()> m_onToggleOverlay;
    std::function<void()> m_onEnsureOverlayVisible;
    std::function<void(bool, int, int, bool)> m_onSyncOverlayConfig;
    std::function<void()> m_onOpenSettings;

    // Header
    wxStaticBitmap* m_titleIcon{nullptr};
    wxStaticText* m_titleText{nullptr};
    StatusBadge* m_permBadge{nullptr};
    CustomButton* m_permBtn{nullptr};
    StatusBadge* m_asrBadge{nullptr};
    StatusBadge* m_transBadge{nullptr};

    // Control Card
    wxPanel* m_controlCard{nullptr};
    wxStaticText* m_audioSourceLabel{nullptr};
    CustomChoice* m_audioSourceChoice{nullptr};
    CustomButton* m_bilingualCheck{nullptr};
    CustomButton* m_clickThroughCheck{nullptr};
    CustomButton* m_overlayBtn{nullptr};
    CustomButton* m_startStopBtn{nullptr};
    wxPanel* m_filePickerPanel{nullptr};
    wxStaticText* m_audioFileLabel{nullptr};
    CustomInputBox* m_audioFilePathCtrl{nullptr};
    CustomButton* m_audioFileBrowseBtn{nullptr};

    wxPanel* m_audioPlayerPanel{nullptr};
    wxStaticText* m_audioPlayerLabel{nullptr};
    CustomButton* m_playPauseBtn{nullptr};
    wxStaticText* m_playerCurTimeLabel{nullptr};
    wxPanel* m_playerSeekBar{nullptr};
    wxStaticText* m_playerTotalTimeLabel{nullptr};
    CustomButton* m_seekBackBtn{nullptr};
    CustomButton* m_seekFwdBtn{nullptr};
    bool m_isSeekHovering{false};
    bool m_isSeekDragging{false};
    double m_seekDragRatio{0.0};

    wxPanel* m_controlDivider{nullptr};

    wxPanel* m_levelMeterPanel{nullptr};
    wxStaticText* m_statusText{nullptr};
    float m_currentRmsLevel{0.0f};
    float m_fileProgress{0.0f};

    // History Card
    wxPanel* m_historyCard{nullptr};
    wxStaticText* m_historyTitle{nullptr};
    CustomButton* m_copyBtn{nullptr};
    CustomButton* m_exportSrtBtn{nullptr};
    CustomButton* m_clearBtn{nullptr};
    wxPanel* m_liveDraftBar{nullptr};
    wxStaticText* m_liveDraftLabel{nullptr};
    wxStaticText* m_historyEmptyLabel{nullptr};
    TextCtrl* m_historyCtrl{nullptr};

    struct SegmentTextSpan {
        size_t segmentIndex{0};
        int64_t startMs{-1};
        int64_t endMs{-1};
        long charStart{0};
        long charEnd{0};
    };

    std::vector<SubtitleSegment> m_finalSegments;
    std::vector<SegmentTextSpan> m_segmentSpans;
    int m_highlightedSegIdx{-1};
    std::chrono::steady_clock::time_point m_lastUserScrollTime{};

    int m_fontSize{18};
    int m_opacity{85};
    bool m_bilingual{true};
    bool m_clickThrough{false};
    bool m_isRunning{false};
    bool m_overlayVisible{false};
    bool m_historyDirty{false};

    ThemeBinder m_theme;
    I18nBinder m_i18n;
};

} // namespace LinguaAlpaca::UI
