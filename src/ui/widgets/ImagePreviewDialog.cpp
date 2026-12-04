#include "ImagePreviewDialog.hpp"
#include "core/I18n.hpp"
#include <wx/display.h>

#if defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#endif

namespace LinguaAlpaca::UI {

ImagePreviewDialog::ImagePreviewDialog(wxWindow* parent, const wxImage& image, const wxString& titleName)
    : wxDialog(parent, wxID_ANY, titleName, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE),
      m_originalImage(image) {

    if (m_originalImage.IsOk()) {
        m_cachedBitmap = wxBitmap(m_originalImage);
    }

    wxSize parentSize = parent ? parent->GetSize() : dip(1024, 720);
    wxSize dialogSize(std::min(1280_dip, std::max(700_dip, static_cast<int>(parentSize.x * 0.85))),
                      std::min(900_dip, std::max(500_dip, static_cast<int>(parentSize.y * 0.85))));
    SetClientSize(dialogSize);
    CentreOnParent();

#if defined(__APPLE__)
    NSView* nsview = (NSView*)GetHandle();
    if (nsview) {
        NSWindow* nswin = [nsview window];
        if (nswin) {
            // 启用原生 Miniaturizable 掩码，允许无边框弹窗在 Mac 上最小化进 Dock
            [nswin setStyleMask:[nswin styleMask] | NSWindowStyleMaskMiniaturizable];
        }
    }
#endif

    InitUI();
}

void ImagePreviewDialog::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.cardBorder);

    wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

    // Custom Top Bar (Supports Window Dragging & Maximize/Minimize)
    m_topBar = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(-1, 44_dip), wxBORDER_NONE | wxFULL_REPAINT_ON_RESIZE);
    m_topBar->SetBackgroundColour(palette.sidebarBg);
    m_topBar->SetBackgroundStyle(wxBG_STYLE_PAINT);

    wxBoxSizer* topSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle eyeBundle = IconManager::GetIconBundle(SVG::EYE, wxSize(16, 16), palette.accentPrimary);
    wxStaticBitmap* titleIcon = new wxStaticBitmap(m_topBar, wxID_ANY, eyeBundle);

    wxStaticText* titleText = new wxStaticText(m_topBar, wxID_ANY, TR("image_preview.title"));
    titleText->SetFont(ThemeFont::GetFont(FontRole::WindowTitle));
    titleText->SetForegroundColour(palette.textPrimary);
    titleText->SetBackgroundColour(palette.sidebarBg);

    m_infoText = new wxStaticText(m_topBar, wxID_ANY, L"100%");
    m_infoText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_infoText->SetForegroundColour(palette.textSecondary);
    m_infoText->SetBackgroundColour(palette.sidebarBg);

    m_resetBtn = new CustomButton(m_topBar, wxID_ANY, TR("image_preview.reset_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(88, 28));
    m_resetBtn->SetMinSize(dip(88, 28));
    m_resetBtn->SetMaxSize(dip(88, 28));
    m_resetBtn->SetToolTip(TR("image_preview.reset_tip"));

    // 优雅小巧的窗口控制按钮: 最小化, 最大化/还原, 关闭
    m_minBtn = new CustomButton(m_topBar, wxID_ANY, L"", ButtonStyle::Secondary, wxDefaultPosition, dip(30, 28));
    m_minBtn->SetIcon(SVG::MINIMIZE, dip(13, 13), palette.textSecondary);
    m_minBtn->SetToolTip(TR("image_preview.minimize_tip"));

    m_maxBtn = new CustomButton(m_topBar, wxID_ANY, L"", ButtonStyle::Secondary, wxDefaultPosition, dip(30, 28));
    m_maxBtn->SetIcon(SVG::MAXIMIZE, dip(13, 13), palette.textSecondary);
    m_maxBtn->SetToolTip(TR("main.tooltip.maximize"));

    m_closeBtn = new CustomButton(m_topBar, wxID_ANY, L"", ButtonStyle::Close, wxDefaultPosition, dip(32, 28));
    m_closeBtn->SetIcon(SVG::CLOSE, dip(13, 13), palette.textSecondary);
    m_closeBtn->SetToolTip(TR("image_preview.close_tip"));

    topSizer->Add(titleIcon, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    topSizer->Add(titleText, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 8_dip);
    topSizer->Add(m_infoText, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 12_dip);
    topSizer->AddStretchSpacer(1);
    topSizer->Add(m_resetBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    topSizer->Add(m_minBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);
    topSizer->Add(m_maxBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);
    topSizer->Add(m_closeBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);

    m_topBar->SetSizer(topSizer);
    mainSizer->Add(m_topBar, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 1);

    // Canvas Panel
    m_canvasPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxFULL_REPAINT_ON_RESIZE);
    m_canvasPanel->SetBackgroundColour(palette.windowBg);
    m_canvasPanel->SetBackgroundStyle(wxBG_STYLE_PAINT);
    mainSizer->Add(m_canvasPanel, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 1);

    SetSizer(mainSizer);

    // 绘制 TopBar 底部的精细分隔线
    m_topBar->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_topBar);
        wxSize size = m_topBar->GetClientSize();
        auto p = ThemeColors::GetCurrentPalette();

        dc.SetBackground(wxBrush(p.sidebarBg));
        dc.Clear();

        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (gc) {
            gc->SetPen(gc->CreatePen(wxPen(p.cardBorder, 1)));
            gc->StrokeLine(0, size.y - 1, size.x, size.y - 1);
        }
    });

    // TopBar Window Dragging Events
    m_topBar->Bind(wxEVT_LEFT_DOWN, &ImagePreviewDialog::OnTopBarMouseDown, this);
    m_topBar->Bind(wxEVT_MOTION, &ImagePreviewDialog::OnTopBarMouseMotion, this);
    m_topBar->Bind(wxEVT_LEFT_UP, &ImagePreviewDialog::OnTopBarMouseUp, this);
    titleIcon->Bind(wxEVT_LEFT_DOWN, &ImagePreviewDialog::OnTopBarMouseDown, this);
    titleIcon->Bind(wxEVT_MOTION, &ImagePreviewDialog::OnTopBarMouseMotion, this);
    titleIcon->Bind(wxEVT_LEFT_UP, &ImagePreviewDialog::OnTopBarMouseUp, this);
    titleText->Bind(wxEVT_LEFT_DOWN, &ImagePreviewDialog::OnTopBarMouseDown, this);
    titleText->Bind(wxEVT_MOTION, &ImagePreviewDialog::OnTopBarMouseMotion, this);
    titleText->Bind(wxEVT_LEFT_UP, &ImagePreviewDialog::OnTopBarMouseUp, this);
    m_infoText->Bind(wxEVT_LEFT_DOWN, &ImagePreviewDialog::OnTopBarMouseDown, this);
    m_infoText->Bind(wxEVT_MOTION, &ImagePreviewDialog::OnTopBarMouseMotion, this);
    m_infoText->Bind(wxEVT_LEFT_UP, &ImagePreviewDialog::OnTopBarMouseUp, this);

    // Canvas Events
    m_canvasPanel->Bind(wxEVT_PAINT, &ImagePreviewDialog::OnPaint, this);
    m_canvasPanel->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        ResetZoom();
        event.Skip();
    });
    m_canvasPanel->Bind(wxEVT_MOUSEWHEEL, &ImagePreviewDialog::OnMouseWheel, this);
    m_canvasPanel->Bind(wxEVT_LEFT_DOWN, &ImagePreviewDialog::OnMouseDown, this);
    m_canvasPanel->Bind(wxEVT_MOTION, &ImagePreviewDialog::OnMouseMotion, this);
    m_canvasPanel->Bind(wxEVT_LEFT_UP, &ImagePreviewDialog::OnMouseUp, this);
    m_canvasPanel->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
        m_isDragging = false;
    });
    m_topBar->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
        m_isDraggingWindow = false;
    });
    m_canvasPanel->Bind(wxEVT_CHAR_HOOK, &ImagePreviewDialog::OnKeyDown, this);
    Bind(wxEVT_CHAR_HOOK, &ImagePreviewDialog::OnKeyDown, this);

    // Button Events
    m_resetBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ResetZoom(); });
    m_minBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
#if defined(__APPLE__)
        NSView* nsview = (NSView*)GetHandle();
        if (nsview) {
            NSWindow* nswin = [nsview window];
            if (nswin) {
                [nswin miniaturize:nil];
                return;
            }
        }
#endif
        Iconize(true);
    });
    m_maxBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        ToggleMaximize();
    });
    m_closeBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });

    Bind(wxEVT_MAXIMIZE, [this](wxMaximizeEvent& event) {
        UpdateMaxButtonState();
        event.Skip();
    });
    Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        UpdateMaxButtonState();
        event.Skip();
    });

    wxTheApp->CallAfter([this]() { ResetZoom(); });
}

bool ImagePreviewDialog::IsCustomMaximized() const {
#ifdef __WXMSW__
    return IsMaximized();
#else
    return m_isMaximizedMac;
#endif
}

void ImagePreviewDialog::ToggleMaximize() {
#ifdef __WXMSW__
    Maximize(!IsMaximized());
    UpdateMaxButtonState();
    ResetZoom();
#else
    if (m_isMaximizedMac) {
        // 还原窗口到上一次正常尺寸与居中位置
        if (!m_savedRestoreRect.IsEmpty() && m_savedRestoreRect.width > 0) {
            SetSize(m_savedRestoreRect);
        } else {
            wxSize parentSize = GetParent() ? GetParent()->GetSize() : dip(1024, 720);
            wxSize dialogSize(std::min(1280_dip, std::max(700_dip, static_cast<int>(parentSize.x * 0.85))),
                              std::min(900_dip, std::max(500_dip, static_cast<int>(parentSize.y * 0.85))));
            SetClientSize(dialogSize);
            CentreOnParent();
        }
        m_isMaximizedMac = false;
    } else {
        // 最大化窗口至当前显示器的可用工作区（避开顶部 macOS 菜单栏与 Dock）
        m_savedRestoreRect = GetRect();
        int displayIdx = wxDisplay::GetFromWindow(this);
        if (displayIdx == wxNOT_FOUND) {
            displayIdx = 0;
        }
        wxDisplay display(displayIdx);
        wxRect clientArea = display.GetClientArea();
        SetSize(clientArea);
        m_isMaximizedMac = true;
    }
    Layout();
    UpdateMaxButtonState();
    ResetZoom();
#endif
}

void ImagePreviewDialog::UpdateMaxButtonState() {
    if (!m_maxBtn) return;
    auto palette = ThemeColors::GetCurrentPalette();
    bool max = IsCustomMaximized();
    m_maxBtn->SetIcon(max ? SVG::RESTORE : SVG::MAXIMIZE, dip(13, 13), palette.textSecondary);
    m_maxBtn->SetToolTip(max ? TR("main.tooltip.restore") : TR("main.tooltip.maximize"));
    m_maxBtn->Refresh();
}

void ImagePreviewDialog::OnTopBarMouseDown(wxMouseEvent& event) {
    if (event.LeftDClick()) {
        ToggleMaximize();
        return;
    }
#ifdef __WXMSW__
    ReleaseCapture();
    ::SendMessage((HWND)GetHWND(), WM_NCLBUTTONDOWN, HTCAPTION, 0);
#else
    m_isDraggingWindow = true;
    m_windowDragStartPos = event.GetPosition();
    if (!m_topBar->HasCapture()) {
        m_topBar->CaptureMouse();
    }
#endif
    event.Skip();
}

void ImagePreviewDialog::OnTopBarMouseMotion(wxMouseEvent& event) {
    if (m_isDraggingWindow && event.Dragging() && event.LeftIsDown()) {
#ifndef __WXMSW__
        if (m_isMaximizedMac) {
            // 从最大化状态拖拽时，退出最大化状态并按比例恢复大小与位置
            wxPoint mouseScreen = wxGetMousePosition();
            m_isMaximizedMac = false;
            UpdateMaxButtonState();
            int restoreW = m_savedRestoreRect.width > 0 ? m_savedRestoreRect.width : 900_dip;
            int restoreH = m_savedRestoreRect.height > 0 ? m_savedRestoreRect.height : 600_dip;
            SetSize(mouseScreen.x - restoreW / 2, mouseScreen.y - 20_dip, restoreW, restoreH);
            m_windowDragStartPos = wxPoint(restoreW / 2, 20_dip);
            ResetZoom();
            return;
        }
#endif
        wxPoint currentScreenPos = wxGetMousePosition();
        SetPosition(currentScreenPos - m_windowDragStartPos);
    }
    event.Skip();
}

void ImagePreviewDialog::OnTopBarMouseUp(wxMouseEvent& event) {
    if (m_isDraggingWindow) {
        m_isDraggingWindow = false;
        if (m_topBar->HasCapture()) {
            m_topBar->ReleaseMouse();
        }
    }
    event.Skip();
}

void ImagePreviewDialog::ResetZoom() {
    if (!m_originalImage.IsOk()) return;

    wxSize clientSize = m_canvasPanel->GetClientSize();
    if (clientSize.x <= 0 || clientSize.y <= 0) return;

    int imgW = m_originalImage.GetWidth();
    int imgH = m_originalImage.GetHeight();
    if (imgW <= 0 || imgH <= 0) return;

    double fitW = static_cast<double>(clientSize.x - 40) / imgW;
    double fitH = static_cast<double>(clientSize.y - 40) / imgH;
    m_fitScale = std::min(fitW, fitH);
    if (m_fitScale <= 0) m_fitScale = 1.0;

    m_scale = m_fitScale;
    m_panOffset = wxPoint2DDouble(0.0, 0.0);

    if (m_infoText) {
        int percent = static_cast<int>(std::round((m_scale / m_fitScale) * 100.0));
        m_infoText->SetLabel(wxString::Format(L"%d%%", percent));
    }

    m_canvasPanel->Refresh();
}

void ImagePreviewDialog::ZoomByFactor(double factor) {
    if (!m_originalImage.IsOk()) return;

    double newScale = std::min(m_fitScale * 10.0, std::max(m_fitScale * 0.1, m_scale * factor));
    if (std::abs(newScale - m_scale) > 1e-4) {
        m_scale = newScale;
        if (m_infoText) {
            int percent = static_cast<int>(std::round((m_scale / m_fitScale) * 100.0));
            m_infoText->SetLabel(wxString::Format(L"%d%%", percent));
        }
        m_canvasPanel->Refresh();
    }
}

wxRect ImagePreviewDialog::GetRenderedImageRect() const {
    if (!m_originalImage.IsOk() || !m_canvasPanel) return wxRect(0, 0, 0, 0);

    wxSize clientSize = m_canvasPanel->GetClientSize();
    int imgW = static_cast<int>(m_originalImage.GetWidth() * m_scale);
    int imgH = static_cast<int>(m_originalImage.GetHeight() * m_scale);

    int drawX = static_cast<int>((clientSize.x - imgW) / 2.0 + m_panOffset.m_x);
    int drawY = static_cast<int>((clientSize.y - imgH) / 2.0 + m_panOffset.m_y);

    return wxRect(drawX, drawY, imgW, imgH);
}

void ImagePreviewDialog::OnPaint(wxPaintEvent& WXUNUSED(event)) {
    wxAutoBufferedPaintDC dc(m_canvasPanel);
    wxSize clientSize = m_canvasPanel->GetClientSize();
    if (clientSize.x <= 0 || clientSize.y <= 0) return;

    auto palette = ThemeColors::GetCurrentPalette();
    dc.SetBackground(wxBrush(palette.windowBg));
    dc.Clear();

    if (!m_cachedBitmap.IsOk()) {
        if (m_originalImage.IsOk()) {
            m_cachedBitmap = wxBitmap(m_originalImage);
        } else {
            return;
        }
    }

    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) return;

    wxRect imgRect = GetRenderedImageRect();
    if (imgRect.width <= 0 || imgRect.height <= 0) return;

    // Render bitmap via native hardware/sub-pixel scaling (0 RAM allocation, 60fps performance)
    gc->DrawBitmap(m_cachedBitmap, imgRect.x, imgRect.y, imgRect.width, imgRect.height);
}

void ImagePreviewDialog::OnMouseWheel(wxMouseEvent& event) {
    if (!m_originalImage.IsOk()) return;

    int rotation = event.GetWheelRotation();
    if (rotation == 0) return;

    double factor = (rotation > 0) ? 1.15 : (1.0 / 1.15);
    double newScale = std::min(m_fitScale * 10.0, std::max(m_fitScale * 0.1, m_scale * factor));

    if (std::abs(newScale - m_scale) > 1e-4) {
        wxPoint mousePos = event.GetPosition();
        wxSize clientSize = m_canvasPanel->GetClientSize();
        wxPoint2DDouble center(clientSize.x / 2.0, clientSize.y / 2.0);

        double scaleRatio = newScale / m_scale;
        m_panOffset.m_x = (m_panOffset.m_x + center.m_x - mousePos.x) * scaleRatio + mousePos.x - center.m_x;
        m_panOffset.m_y = (m_panOffset.m_y + center.m_y - mousePos.y) * scaleRatio + mousePos.y - center.m_y;

        m_scale = newScale;

        if (m_infoText) {
            int percent = static_cast<int>(std::round((m_scale / m_fitScale) * 100.0));
            m_infoText->SetLabel(wxString::Format(L"%d%%", percent));
        }

        m_canvasPanel->Refresh();
    }
}

void ImagePreviewDialog::OnMouseDown(wxMouseEvent& event) {
    m_isDragging = true;
    m_lastMousePos = event.GetPosition();
    if (!m_canvasPanel->HasCapture()) {
        m_canvasPanel->CaptureMouse();
    }
}

void ImagePreviewDialog::OnMouseMotion(wxMouseEvent& event) {
    if (m_isDragging && event.Dragging() && event.LeftIsDown()) {
        wxPoint currentPos = event.GetPosition();
        wxPoint delta = currentPos - m_lastMousePos;
        m_panOffset.m_x += delta.x;
        m_panOffset.m_y += delta.y;
        m_lastMousePos = currentPos;
        m_canvasPanel->Refresh();
    }
}

void ImagePreviewDialog::OnMouseUp(wxMouseEvent& WXUNUSED(event)) {
    m_isDragging = false;
    if (m_canvasPanel->HasCapture()) {
        m_canvasPanel->ReleaseMouse();
    }
}

void ImagePreviewDialog::OnKeyDown(wxKeyEvent& event) {
    if (event.GetKeyCode() == WXK_ESCAPE) {
        EndModal(wxID_CANCEL);
    } else {
        event.Skip();
    }
}

#ifdef __WXMSW__
WXLRESULT ImagePreviewDialog::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) {
    WXLRESULT rc = wxDialog::MSWWindowProc(nMsg, wParam, lParam);
    if (nMsg == WM_GETMINMAXINFO) {
        MINMAXINFO* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        HWND hwnd = (HWND)GetHWND();
        if (hwnd && mmi) {
            HMONITOR hMonitor = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            if (hMonitor) {
                MONITORINFO mi;
                mi.cbSize = sizeof(MONITORINFO);
                if (::GetMonitorInfoW(hMonitor, &mi)) {
                    mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                    mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                    mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                    mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
                    if (mmi->ptMaxTrackSize.x < mmi->ptMaxSize.x) {
                        mmi->ptMaxTrackSize.x = mmi->ptMaxSize.x;
                    }
                    if (mmi->ptMaxTrackSize.y < mmi->ptMaxSize.y) {
                        mmi->ptMaxTrackSize.y = mmi->ptMaxSize.y;
                    }
                }
            }
        }
        return 0;
    }
    return rc;
}
#endif

} // namespace LinguaAlpaca::UI
