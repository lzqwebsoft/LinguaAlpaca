#pragma execution_character_set("utf-8")
#include "AppTaskBarIcon.hpp"
#include "core/I18n.hpp"
#include "../MainFrame.hpp"
#include "../theme/IconManager.hpp"

#ifdef __WXMSW__
#include <windows.h>
#endif

namespace LinguaAlpaca::UI {

AppTaskBarIcon::AppTaskBarIcon(MainFrame* mainFrame)
    : m_mainFrame(mainFrame) {
    UpdateLanguage();

    Bind(wxEVT_TASKBAR_LEFT_UP, &AppTaskBarIcon::OnLeftClick, this);
    Bind(wxEVT_TASKBAR_LEFT_DCLICK, &AppTaskBarIcon::OnLeftClick, this);
    Bind(wxEVT_MENU, &AppTaskBarIcon::OnShowMain, this, ID_TRAY_SHOW);
    Bind(wxEVT_MENU, &AppTaskBarIcon::OnToggleSubtitle, this, ID_TRAY_TOGGLE_SUBTITLE);
    Bind(wxEVT_MENU, &AppTaskBarIcon::OnToggleOverlay, this, ID_TRAY_TOGGLE_OVERLAY);
    Bind(wxEVT_MENU, &AppTaskBarIcon::OnUnlockOverlay, this, ID_TRAY_UNLOCK_OVERLAY);
    Bind(wxEVT_MENU, &AppTaskBarIcon::OnExit, this, ID_TRAY_EXIT);
}

void AppTaskBarIcon::UpdateLanguage() {
    wxBitmapBundle bundle = IconManager::GetAppStatusBarBundle();
    if (bundle.IsOk()) {
        SetIcon(bundle, TR("app.title"));
    } else {
        wxIcon icon = IconManager::GetAppIcon(wxSize(32, 32));
        if (icon.IsOk()) {
            SetIcon(icon, TR("app.title"));
        }
    }
}

wxMenu* AppTaskBarIcon::CreatePopupMenu() {
    wxMenu* menu = new wxMenu();
    menu->Append(ID_TRAY_SHOW, TR("tray.show"));
    menu->AppendSeparator();
    bool running = m_mainFrame && m_mainFrame->IsSubtitleRunning();
    bool overlayShown = m_mainFrame && m_mainFrame->IsSubtitleOverlayShown();
    bool overlayLocked = m_mainFrame && m_mainFrame->IsSubtitleOverlayLocked();
    menu->Append(ID_TRAY_TOGGLE_SUBTITLE, running ? TR("tray.subtitle_stop") : TR("tray.subtitle_start"));
    menu->Append(ID_TRAY_TOGGLE_OVERLAY, overlayShown ? TR("tray.overlay_hide") : TR("tray.overlay_show"));
    if (overlayLocked) {
        menu->Append(ID_TRAY_UNLOCK_OVERLAY, TR("tray.overlay_unlock"));
    }
    menu->AppendSeparator();
    menu->Append(ID_TRAY_EXIT, TR("tray.exit"));
    return menu;
}

void AppTaskBarIcon::OnLeftClick(wxTaskBarIconEvent& WXUNUSED(event)) {
    if (m_mainFrame && wxTheApp) {
        wxTheApp->CallAfter([this]() {
            if (m_mainFrame) {
                m_mainFrame->RestoreAndFocus();
            }
        });
    }
}

void AppTaskBarIcon::OnShowMain(wxCommandEvent& WXUNUSED(event)) {
    if (m_mainFrame && wxTheApp) {
        // 使用 CallAfter 确保在状态栏菜单完全关闭退出跟踪之后再执行置顶激活，
        // 彻底消除 macOS 菜单关闭与主窗口前台抢占的时序冲突
        wxTheApp->CallAfter([this]() {
            if (m_mainFrame) {
                m_mainFrame->RestoreAndFocus();
            }
        });
    }
}

void AppTaskBarIcon::OnToggleSubtitle(wxCommandEvent& WXUNUSED(event)) {
    if (m_mainFrame && wxTheApp) {
        wxTheApp->CallAfter([this]() {
            if (m_mainFrame) {
                m_mainFrame->ToggleLiveSubtitle();
            }
        });
    }
}

void AppTaskBarIcon::OnToggleOverlay(wxCommandEvent& WXUNUSED(event)) {
    if (m_mainFrame && wxTheApp) {
        wxTheApp->CallAfter([this]() {
            if (m_mainFrame) {
                m_mainFrame->ToggleSubtitleOverlay();
            }
        });
    }
}

void AppTaskBarIcon::OnUnlockOverlay(wxCommandEvent& WXUNUSED(event)) {
    if (m_mainFrame && wxTheApp) {
        wxTheApp->CallAfter([this]() {
            if (m_mainFrame) {
                m_mainFrame->UnlockSubtitleOverlay();
            }
        });
    }
}

void AppTaskBarIcon::OnExit(wxCommandEvent& WXUNUSED(event)) {
    if (m_mainFrame) {
        m_mainFrame->QuitApplication();
    }
}

} // namespace LinguaAlpaca::UI
