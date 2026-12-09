#pragma once
#pragma execution_character_set("utf-8")

#include <wx/wx.h>
#include <functional>
#include <string>
#include "ScrollBar.hpp"

namespace LinguaAlpaca::UI {

/**
 * @brief 自定义现代化文本框组件 (TextCtrl)
 *
 * 特性：
 * - 嵌入定制的极简圆角高亮滑动条 (ScrollBar)，完全替代系统陈旧原生滚动条
 * - 支持可编辑模式 (Editable) 与只读模式 (Read-Only)
 * - 深度集成 ThemePalette 主题色，支持背景色、前景色、字体自定义与实时主题刷新
 * - 提供完整的 Markdown 富文本格式渲染支持 (SetMarkdown)
 * - 完整支持鼠标划词选区、双击选词、右键上下文快捷菜单 (复制/全选等)
 * - 提供完整的文本处理接口 (SetValue, GetValue, AppendText, Clear, WriteText 等)
 */
class TextCtrl : public wxPanel {
public:
    TextCtrl(wxWindow* parent, wxWindowID id = wxID_ANY, const wxString& value = wxEmptyString, const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize, long style = 0);
    ~TextCtrl() override;

    // 核心文本内容接口
    void SetValue(const wxString& value, bool preserveScroll = false);
    wxString GetValue() const;
    void AppendText(const wxString& text, bool preserveScroll = false);
    void Clear();
    void WriteText(const wxString& text);
    void SetHint(const wxString& hint);
    bool SetDefaultStyle(const wxTextAttr& style);
    bool SetRangeStyle(long from, long to, const wxTextAttr& style);
    /// 设置文本框内部文字四周留白 (macOS textContainerInset / Windows EM_SETMARGINS)
    void SetTextPadding(int padX, int padY);
    /// 为指定字符区间绘制带内边距、边框与圆角的现代化高亮背景卡片 (macOS CALayer / Windows RichEdit 降级)
    void SetHighlightBlock(long from, long to,
                           const wxColour& bgColour,
                           const wxColour& borderColour,
                           double cornerRadiusDip = 8.0,
                           int padXDip = 10,
                           int padYDip = 5);
    void ClearHighlightBlock();
    void ShowPosition(long pos);
    long GetLastPosition() const;
    int GetNumberOfLines() const { return m_textCtrl ? m_textCtrl->GetNumberOfLines() : 0; }
    void Freeze();
    void Thaw();
    bool IsFrozen() const;

    // Markdown 富文本渲染
    void SetMarkdown(const std::string& markdownText, bool preserveScroll = false);
    void SetMarkdown(const wxString& markdownText, bool preserveScroll = false);
    bool IsMarkdownMode() const { return m_isMarkdownMode; }
    const std::string& GetRawMarkdown() const { return m_rawMarkdown; }

    // 编辑状态控制 (可编辑与不可编辑)
    void SetEditable(bool editable);
    bool IsEditable() const;
    void SetReadOnly(bool readOnly) { SetEditable(!readOnly); }

    // 光标与选区
    void SetInsertionPoint(long pos);
    void SetInsertionPointEnd();
    long GetInsertionPoint() const;
    void SelectAll();
    wxString GetStringSelection() const;
    void GetSelection(long* from, long* to) const;
    void SetSelection(long from, long to);
    void Copy();
    void Cut();
    void Paste();
    bool CanCopy() const;
    bool CanCut() const;
    bool CanPaste() const;

    // 样式与主题
    bool SetFont(const wxFont& font) override;
    bool SetBackgroundColour(const wxColour& colour) override;
    bool SetForegroundColour(const wxColour& colour) override;

    // 获取内部原生 wxTextCtrl 实例
    wxTextCtrl* GetInnerCtrl() const { return m_textCtrl; }

    // 滚动同步
    void ScrollToLine(int targetLine);
    void UpdateScrollInfo();
    void SetUserScrollCallback(std::function<void()> cb) { m_onUserScroll = std::move(cb); }

    // 净化原生 Cocoa/RichEdit 文本与视图属性，杜绝底色残留
    void SanitizeNativeTextAttributes(bool stripStorageBg = true);

private:
    void InitUI(const wxString& value, long style);
    void SetupNativeScrollHandling();
    void CleanupNativeScrollHandling();
    void OnMouseWheel(wxMouseEvent& event);
    void OnMiddleDown(wxMouseEvent& event);
    void OnMiddleUp(wxMouseEvent& event);
    void OnMouseMove(wxMouseEvent& event);
    void OnContextMenu(wxContextMenuEvent& event);

    int GetFirstVisibleLine() const;
    int GetSafeLineHeight() const;

    wxTextCtrl* m_textCtrl{nullptr};
    ScrollBar* m_scrollBar{nullptr};
    bool m_isEditable{true};
    bool m_isMiddleDragging{false};
    int m_middleDragStartY{0};
    int m_middleDragStartFirstLine{0};

    // Markdown 模式与缓存
    bool m_isMarkdownMode{false};
    std::string m_rawMarkdown;

    // macOS 专用滚动通知观察者与圆角高亮层
    void* m_macScrollObserver{nullptr};
    void* m_macHighlightLayer{nullptr};
    long m_hlFrom{-1};
    long m_hlTo{-1};
    wxColour m_hlBg;
    wxColour m_hlBorder;
    double m_hlRadius{8.0};
    int m_hlPadX{10};
    int m_hlPadY{5};
    void UpdateHighlightBlockGeometry();

    bool m_suppressTextEvent{false};
    std::function<void()> m_onUserScroll;
};

} // namespace LinguaAlpaca::UI
