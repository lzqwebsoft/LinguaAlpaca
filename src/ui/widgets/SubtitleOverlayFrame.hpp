#pragma once
#pragma execution_character_set("utf-8")

#include <wx/wx.h>
#include <wx/timer.h>
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

#include "../AsyncTrackable.hpp"
#include "core/ModelManager.hpp"
#include "core/subtitle/LiveSubtitleService.hpp"

namespace LinguaAlpaca::UI {

/**
 * @brief 独立无边框置顶透明悬浮字幕窗 (SubtitleOverlayFrame)
 *
 * 特性：
 * - 独立于主窗口常驻屏幕顶层，主窗口隐藏到托盘后依然持续显示实时双语字幕
 * - macOS 支持 NSFloatingWindowLevel + 全桌面空间穿透 + 真圆角透明背景 + ignoresMouseEvents 穿透锁
 * - Windows 支持 WS_EX_LAYERED 半透明 + WS_EX_TRANSPARENT 鼠标穿透锁
 * - 鼠标悬停时浮现精巧快捷工具栏（启停/双语/字号/穿透锁/隐藏），拖拽任意空白区可移动位置
 */
class SubtitleOverlayFrame : public wxFrame, public AsyncTrackable {
public:
    explicit SubtitleOverlayFrame(std::shared_ptr<ModelManager> modelManager, wxWindow* parent = nullptr);
    ~SubtitleOverlayFrame() override;

    void ToggleVisibility();
    void ApplyDisplayConfig(bool bilingual, int fontSize, int opacityPercent, bool clickThrough);
    void SetClickThrough(bool locked);
    bool IsClickThrough() const { return m_clickThrough; }

    void SetToggleListeningCallback(std::function<void()> cb) { m_onToggleListening = std::move(cb); }
    void SetConfigChangedCallback(std::function<void(bool bilingual, int fontSize, bool clickThrough)> cb) {
        m_onConfigChanged = std::move(cb);
    }
    void SetVisibilityChangedCallback(std::function<void(bool visible)> cb) {
        m_onVisibilityChanged = std::move(cb);
    }

    bool Show(bool show = true) override;

private:
    enum class ToolbarAction {
        None,
        ToggleRun,
        ToggleBilingual,
        FontDecrease,
        FontIncrease,
        LockClickThrough,
        HideOverlay
    };

    struct ToolbarButtonRect {
        ToolbarAction action{ToolbarAction::None};
        wxRect rect;
    };

    void SetupPlatformWindow();
    void ApplyPlatformClickThrough(bool locked);
    void ApplyPlatformOpacity(int opacityPercent);
    void PositionAtBottomCenter();
    void LoadInitialPrefs();
    void UpdateToolbarLayout();
    ToolbarAction HitTestToolbar(const wxPoint& pt) const;

    void RenderContent(wxGraphicsContext& gc, const wxSize& sz);
    void RequestRedraw();
#ifdef __WXMSW__
    void RenderLayeredWindow();
#endif

    void OnPaint(wxPaintEvent& event);
    void OnLeftDown(wxMouseEvent& event);
    void OnLeftUp(wxMouseEvent& event);
    void OnMouseMove(wxMouseEvent& event);
    void OnMouseEnter(wxMouseEvent& event);
    void OnMouseLeave(wxMouseEvent& event);
    void OnMouseCaptureLost(wxMouseCaptureLostEvent& event);
    void OnSize(wxSizeEvent& event);

    void HandleSegment(const SubtitleSegment& seg);
    void PromotePendingToActive();
    void ClearPendingSlot();
    int64_t ComputeAdaptiveDwellMs() const;
    void UpdateDynamicHeight(bool allowShrink = true);
    void EnsureTextLayoutCache(wxGraphicsContext& gc, double maxTextW);
    void ResolveDisplayLines(wxString& outTopText, wxString& outBottomText, bool& outHasSpeech) const;
    static std::vector<wxString> WrapTextToLines(wxGraphicsContext& gc,
                                                 const wxString& text,
                                                 double maxWidth,
                                                 size_t maxLines);

    std::shared_ptr<ModelManager> m_modelManager;
    std::shared_ptr<LiveSubtitleService> m_subtitleService;
    size_t m_subListenerId{0};
    size_t m_stateListenerId{0};
    size_t m_langCallbackId{0};

    std::function<void()> m_onToggleListening;
    std::function<void(bool, int, bool)> m_onConfigChanged;
    std::function<void(bool)> m_onVisibilityChanged;

    struct PendingSlot {
        bool hasData{false};
        uint64_t segId{0};
        wxString sourceText;
        wxString translatedText;
        bool isFinal{false};
        bool translationSkipped{false};
        std::chrono::steady_clock::time_point firstSeenTime{};
    };

    wxTimer m_silenceTimer;
    wxTimer m_dwellTimer;

    uint64_t m_activeSegmentId{0};
    wxString m_sourceText;
    wxString m_translatedText;
    bool m_isDraft{false};
    bool m_activeTranslationSkipped{false};
    std::chrono::steady_clock::time_point m_activeFinalTime{};
    std::chrono::steady_clock::time_point m_activeFinalReadyTime{};
    PendingSlot m_pending;
    bool m_isRunning{false};

    bool m_bilingual{true};
    int m_fontSize{18};
    int m_opacityPercent{85};
    bool m_clickThrough{false};

    bool m_isHovered{false};
    ToolbarAction m_hoveredAction{ToolbarAction::None};
    std::vector<ToolbarButtonRect> m_toolbarButtons;

    bool m_hasCustomPos{false};
    bool m_isDragging{false};
    wxPoint m_dragOffset;

    // 文本自动换行排版缓存：避免 UpdateDynamicHeight 与 OnPaint 重复测量 CoreGraphics 文本宽度
    wxString m_cachedTopText;
    wxString m_cachedBotText;
    bool m_cachedHasSpeech{false};
    int m_cachedFontSize{0};
    double m_cachedMaxTextW{-1.0};
    std::vector<wxString> m_cachedTopLines;
    std::vector<double> m_cachedTopWidths;
    double m_cachedTopLineH{0.0};
    std::vector<wxString> m_cachedBotLines;
    std::vector<double> m_cachedBotWidths;
    double m_cachedBotLineH{0.0};
};

} // namespace LinguaAlpaca::UI
