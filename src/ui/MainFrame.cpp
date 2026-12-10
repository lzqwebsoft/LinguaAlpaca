#include "MainFrame.hpp"
#include "theme/Theme.hpp"
#include "theme/IconManager.hpp"
#include "theme/PlatformThemeHelper.hpp"
#include "widgets/WelcomeModelDialog.hpp"
#include "widgets/AppTaskBarIcon.hpp"
#include "core/PlatformHelper.hpp"
#include "core/I18n.hpp"
#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/display.h>
#include <wx/wupdlock.h>

#ifdef __WXMSW__
#include <windows.h>
#elif defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#endif

namespace LinguaAlpaca::UI {

    MainFrame::MainFrame(std::shared_ptr<ModelManager> modelManager)
        : wxFrame(nullptr, wxID_ANY, TR("app.title"), wxDefaultPosition,
            wxDefaultSize, wxBORDER_NONE),
        m_modelManager(std::move(modelManager)) {
        SetIcons(IconManager::GetAppIconBundle());
#ifdef __APPLE__
        IconManager::SetupApplicationIcon();
        SetupPlatformWindowMac();
#elif defined(__WXMSW__)
        HWND hwnd = (HWND)GetHWND();
        if (hwnd) {
            // 允许跨权限级别的单例唤醒消息穿透 Windows UIPI 隔离
            ::ChangeWindowMessageFilterEx(hwnd, PlatformHelper::GetSingleInstanceActivateMsg(), MSGFLT_ALLOW, nullptr);

            // 1. 设置 WS_EX_APPWINDOW 样式，确保无边框窗体在 Windows 任务栏正常常驻与显示
            LONG_PTR exStyle = ::GetWindowLongPtr(hwnd, GWL_EXSTYLE);
            ::SetWindowLongPtr(hwnd, GWL_EXSTYLE, (exStyle | WS_EX_APPWINDOW) & ~WS_EX_TOOLWINDOW);

            // 2. 显式发送 Win32 原生 WM_SETICON 消息 (ICON_BIG / ICON_SMALL)
            HICON hIconBig = (HICON)::LoadImageW(
                ::GetModuleHandleW(NULL),
                MAKEINTRESOURCEW(1),
                IMAGE_ICON,
                ::GetSystemMetrics(SM_CXICON),
                ::GetSystemMetrics(SM_CYICON),
                LR_DEFAULTCOLOR
            );
            HICON hIconSmall = (HICON)::LoadImageW(
                ::GetModuleHandleW(NULL),
                MAKEINTRESOURCEW(1),
                IMAGE_ICON,
                ::GetSystemMetrics(SM_CXSMICON),
                ::GetSystemMetrics(SM_CYSMICON),
                LR_DEFAULTCOLOR
            );
            if (!hIconBig) {
                wxIcon wxIco = IconManager::GetAppIcon(wxSize(::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON)));
                if (wxIco.IsOk()) hIconBig = (HICON)wxIco.GetHICON();
            }
            if (!hIconSmall) {
                wxIcon wxIco = IconManager::GetAppIcon(wxSize(::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON)));
                if (wxIco.IsOk()) hIconSmall = (HICON)wxIco.GetHICON();
            }
            if (hIconBig) {
                ::SetClassLongPtrW(hwnd, GCLP_HICON, (LONG_PTR)hIconBig);
                ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig);
            }
            if (hIconSmall) {
                ::SetClassLongPtrW(hwnd, GCLP_HICONSM, (LONG_PTR)hIconSmall);
                ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall);
            }
        }
#endif
        SetClientSize(dip(1080, 780));
        SetMinClientSize(dip(960, 680));
        InitUI();
        Centre();
        m_savedRestoreRect = GetRect();

        // 创建系统托盘图标
        m_taskBarIcon = std::make_unique<AppTaskBarIcon>(this);

        // 注册全局主题变更回调
        ThemeManager::GetInstance().RegisterCallback([this](ThemeMode) {
            ApplyTheme();
        });

        // 注册全局多语言热切换回调
        m_langCallbackId = I18nManager::GetInstance().AddLanguageChangedCallback([this](const std::string&) {
            ApplyLanguage();
        });

        // 根据已保存配置初始化主题偏好
        if (m_modelManager && m_modelManager->GetConfigManager()) {
            auto cfg = m_modelManager->GetConfigManager()->GetConfig();
            ThemeManager::GetInstance().SetPreferenceByString(cfg.themeMode);
        }
        ApplyTheme();

        // 启动完全后，如果没有配置翻译模型则弹出欢迎引导
        CallAfter([this]() {
            CheckAndShowWelcomeDialog();
        });
    }

    MainFrame::~MainFrame() {
        if (m_langCallbackId != 0) {
            I18nManager::GetInstance().RemoveLanguageChangedCallback(m_langCallbackId);
            m_langCallbackId = 0;
        }
        if (m_taskBarIcon) {
            m_taskBarIcon->RemoveIcon();
            m_taskBarIcon.reset();
        }
    }

    void MainFrame::ApplyLanguage() {
        wxWindowUpdateLocker lock(this);
        SetTitle(TR("app.title"));
        m_i18n.Apply();
        for (ILocalizable* target : std::initializer_list<ILocalizable*>{
                 m_sidebar, m_textView, m_ocrView, m_subtitleView,
                 m_dictView, m_logView, m_settingsView}) {
            if (target) {
                target->ApplyLanguage();
            }
        }
        UpdateMaxButtonState();
        if (m_taskBarIcon) {
            m_taskBarIcon->UpdateLanguage();
        }
        if (m_topHeaderPanel) {
            m_topHeaderPanel->Layout();
            m_topHeaderPanel->Refresh();
        }
        Layout();
        Refresh();
    }

    void MainFrame::InitUI() {
        auto palette = ThemeColors::GetCurrentPalette();
        SetBackgroundColour(palette.cardBorder);

        wxBoxSizer* rootSizer = new wxBoxSizer(wxVERTICAL);

        // 1. 顶部自定义 Titlebar Header Panel
        m_topHeaderPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition,
            wxSize(-1, 52_dip), wxBORDER_NONE | wxFULL_REPAINT_ON_RESIZE);
        m_topHeaderPanel->SetBackgroundColour(palette.sidebarBg);
        m_topHeaderPanel->SetBackgroundStyle(wxBG_STYLE_PAINT);

        wxBoxSizer* headerSizer = new wxBoxSizer(wxHORIZONTAL);

        // Logo & App Name (以标准逻辑 DIP 尺寸传入 Bundle，避免多重 DPI 缩放溢出裁剪)
        wxBitmapBundle logoBundle = IconManager::GetAppLogoBundle(wxSize(30, 30));
        m_logoIcon = new wxStaticBitmap(m_topHeaderPanel, wxID_ANY, logoBundle);

        m_appNameText = new wxStaticText(m_topHeaderPanel, wxID_ANY, TR("app.title"));
        m_appNameText->SetFont(ThemeFont::GetFont(FontRole::SectionTitle));
        m_appNameText->SetForegroundColour(palette.textPrimary);
        m_appNameText->SetBackgroundColour(palette.sidebarBg);

        // 模式切换按钮 (SVG Moon/Sun)
        bool isLight = ThemeManager::GetInstance().GetCurrentTheme() == ThemeMode::Light;
        m_themeBtn = new CustomButton(m_topHeaderPanel, wxID_ANY, L"", ButtonStyle::Secondary, wxDefaultPosition, dip(30, 28));
        m_themeBtn->SetIcon(isLight ? SVG::MOON : SVG::SUN, dip(14, 14), palette.textSecondary);
        m_themeBtn->SetToolTip(TR("main.tooltip.theme"));

        // 自定义窗口控制按钮 (SVG 最小化, 放大/还原, 关闭)
        m_minBtn = new CustomButton(m_topHeaderPanel, wxID_ANY, L"", ButtonStyle::Secondary, wxDefaultPosition, dip(30, 28));
        m_minBtn->SetIcon(SVG::MINIMIZE, dip(13, 13), palette.textSecondary);
        m_minBtn->SetToolTip(TR("main.tooltip.minimize"));

        m_maxBtn = new CustomButton(m_topHeaderPanel, wxID_ANY, L"", ButtonStyle::Secondary, wxDefaultPosition, dip(30, 28));
        m_maxBtn->SetIcon(SVG::MAXIMIZE, dip(13, 13), palette.textSecondary);
        m_maxBtn->SetToolTip(TR("main.tooltip.maximize"));

        m_closeBtn = new CustomButton(m_topHeaderPanel, wxID_ANY, L"", ButtonStyle::Close, wxDefaultPosition, dip(32, 28));
        m_closeBtn->SetIcon(SVG::CLOSE, dip(13, 13), palette.textSecondary);
        m_closeBtn->SetToolTip(TR("main.tooltip.close"));

        m_i18n.BindLabel(m_appNameText, "app.title");
        m_i18n.BindTooltip(m_themeBtn, "main.tooltip.theme");
        m_i18n.BindTooltip(m_minBtn, "main.tooltip.minimize");
        m_i18n.BindTooltip(m_closeBtn, "main.tooltip.close");

        headerSizer->Add(m_logoIcon, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
        headerSizer->Add(m_appNameText, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 10_dip);
        headerSizer->AddStretchSpacer(1);
        headerSizer->Add(m_themeBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);
        headerSizer->Add(m_minBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);
        headerSizer->Add(m_maxBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);
        headerSizer->Add(m_closeBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);

        m_topHeaderPanel->SetSizer(headerSizer);
        rootSizer->Add(m_topHeaderPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 1);

        // 2. 主区 (侧边栏 + 视图容器)
        wxBoxSizer* bodySizer = new wxBoxSizer(wxHORIZONTAL);
        m_sidebar = new SidebarNav(this);

        m_contentContainer = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
        m_contentContainer->SetBackgroundColour(palette.windowBg);

        m_contentSizer = new wxBoxSizer(wxVERTICAL);
        m_contentContainer->SetSizer(m_contentSizer);

        // 实例化各子视图并注入 ModelManager
        m_textView = new TextView(m_contentContainer, m_modelManager);
        m_ocrView = new OcrView(m_contentContainer, m_modelManager);
        m_ocrView->SetTranslateCallback([this](const wxString& text) {
            NavigateToTextView(text, true);
        });
        m_subtitleView = new SubtitleView(m_contentContainer, m_modelManager);
        m_subtitleView->SetToggleOverlayCallback([this]() {
            ToggleSubtitleOverlay();
        });
        m_subtitleView->SetEnsureOverlayVisibleCallback([this]() {
            if (m_subtitleOverlay && !m_subtitleOverlay->IsShown()) {
                m_subtitleOverlay->Show(true);
            }
        });
        m_subtitleView->SetSyncOverlayConfigCallback([this](bool bilingual, int fontSize, int opacity, bool clickThrough) {
            if (m_subtitleOverlay) {
                m_subtitleOverlay->ApplyDisplayConfig(bilingual, fontSize, opacity, clickThrough);
            }
        });
        m_subtitleView->SetOpenSettingsCallback([this]() {
            NavigateToSettings();
        });
        m_dictView = new DictView(m_contentContainer, m_modelManager);
        m_logView = new LogView(m_contentContainer, m_modelManager ? m_modelManager->GetConfigManager() : nullptr);
        m_settingsView = new SettingsView(m_contentContainer, m_modelManager);

        m_contentSizer->Add(m_textView, 1, wxEXPAND);
        m_contentSizer->Add(m_ocrView, 1, wxEXPAND);
        m_contentSizer->Add(m_subtitleView, 1, wxEXPAND);
        m_contentSizer->Add(m_dictView, 1, wxEXPAND);
        m_contentSizer->Add(m_logView, 1, wxEXPAND);
        m_contentSizer->Add(m_settingsView, 1, wxEXPAND);

        // 默认显示文本翻译 (Tab 0)
        m_ocrView->Hide();
        m_subtitleView->Hide();
        m_dictView->Hide();
        m_logView->Hide();
        m_settingsView->Hide();

        bodySizer->Add(m_sidebar, 0, wxEXPAND);
        bodySizer->Add(m_contentContainer, 1, wxEXPAND);
        rootSizer->Add(bodySizer, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 1);

        SetSizer(rootSizer);
        Layout();

        // 绘制 Header Panel 底部的精细分隔线
        m_topHeaderPanel->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            wxAutoBufferedPaintDC dc(m_topHeaderPanel);
            wxSize size = m_topHeaderPanel->GetClientSize();
            auto p = ThemeColors::GetCurrentPalette();

            dc.SetBackground(wxBrush(p.sidebarBg));
            dc.Clear();

            std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
            if (gc) {
                gc->SetPen(gc->CreatePen(wxPen(p.cardBorder, 1)));
                gc->StrokeLine(0, size.y - 1, size.x, size.y - 1);
            }
            });

        // 绑定主题与侧边栏事件
        m_themeBtn->Bind(wxEVT_BUTTON, &MainFrame::OnThemeToggle, this);
        m_sidebar->Bind(EVT_SIDEBAR_NAV_CHANGED, &MainFrame::OnNavChanged, this);
        m_sidebar->SetDragCallbacks(
            [this](wxWindow* win) { StartWindowDrag(win); },
            [this](wxMouseEvent& evt) { ProcessWindowDrag(evt); },
            [this]() { EndWindowDrag(); },
            [this]() { ToggleMaximize(); }
        );

        // 绑定窗口控制按钮事件
        m_minBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Hide(); });
        m_maxBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
            ToggleMaximize();
        });
        m_closeBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
#ifdef __APPLE__
            Hide();
#else
            Close(true);
#endif
        });

        // 绑定自定义 Titlebar 的拖动与双击最大化事件
        m_topHeaderPanel->Bind(wxEVT_LEFT_DOWN, &MainFrame::OnHeaderLeftDown, this);
        m_topHeaderPanel->Bind(wxEVT_LEFT_UP, &MainFrame::OnHeaderLeftUp, this);
        m_topHeaderPanel->Bind(wxEVT_MOTION, &MainFrame::OnHeaderMouseMove, this);
        m_topHeaderPanel->Bind(wxEVT_LEFT_DCLICK, &MainFrame::OnHeaderDoubleClick, this);

        m_logoIcon->Bind(wxEVT_LEFT_DOWN, &MainFrame::OnHeaderLeftDown, this);
        m_logoIcon->Bind(wxEVT_LEFT_UP, &MainFrame::OnHeaderLeftUp, this);
        m_logoIcon->Bind(wxEVT_MOTION, &MainFrame::OnHeaderMouseMove, this);
        m_logoIcon->Bind(wxEVT_LEFT_DCLICK, &MainFrame::OnHeaderDoubleClick, this);

        m_appNameText->Bind(wxEVT_LEFT_DOWN, &MainFrame::OnHeaderLeftDown, this);
        m_appNameText->Bind(wxEVT_LEFT_UP, &MainFrame::OnHeaderLeftUp, this);
        m_appNameText->Bind(wxEVT_MOTION, &MainFrame::OnHeaderMouseMove, this);
        m_appNameText->Bind(wxEVT_LEFT_DCLICK, &MainFrame::OnHeaderDoubleClick, this);

        Bind(wxEVT_CLOSE_WINDOW, &MainFrame::OnClose, this);
        Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
            EndWindowDrag();
        });
        Bind(wxEVT_ICONIZE, [this](wxIconizeEvent& event) {
            if (event.IsIconized()) {
                Hide();
            }
            event.Skip();
        });
        Bind(wxEVT_MAXIMIZE, [this](wxMaximizeEvent& event) {
            UpdateMaxButtonState();
            event.Skip();
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
            UpdateMaxButtonState();
            event.Skip();
        });

        // 初始启动时触发当前选中的默认 Tab 0 (文本翻译) 按需加载
        if (m_modelManager) {
            m_modelManager->EnsureModelAsync(TargetModelType::Translation);
        }
    }

    void MainFrame::OnClose(wxCloseEvent& WXUNUSED(event)) {
        if (m_taskBarIcon) {
            m_taskBarIcon->RemoveIcon();
        }
        if (m_modelManager) {
            m_modelManager->StopModel();
        }
        if (wxTheApp) {
            wxTheApp->ExitMainLoop();
        }
        Destroy();
    }

    void MainFrame::RestoreAndFocus() {
        if (!IsShown()) {
            Show(true);
        }
        if (IsIconized()) {
            Iconize(false);
        }
        Raise();
#ifdef __WXMSW__
        HWND hwnd = (HWND)GetHWND();
        if (hwnd) {
            ::SetForegroundWindow(hwnd);
        }
#elif defined(__APPLE__)
        ActivateAndBringToFrontMac();
#endif
        SetFocus();
    }

#if defined(__APPLE__)
    void MainFrame::SetupPlatformWindowMac() {
        // 保证 macOS 作为 Accessory 应用运行（不在 Dock 栏显示图标，仅保留托盘图标与窗口）
        if ([NSApp activationPolicy] != NSApplicationActivationPolicyAccessory) {
            [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        }

        NSView* view = (NSView*)GetHandle();
        if (view) {
            NSWindow* win = [view window];
            if (win) {
                // 确保无边框主窗体在应用失去前台焦点时不会被系统自动隐式隐藏
                [win setHidesOnDeactivate:NO];
                // 允许窗口正常参与桌面空间分配与快捷键循环
                [win setCollectionBehavior:[win collectionBehavior] |
                                           NSWindowCollectionBehaviorManaged |
                                           NSWindowCollectionBehaviorParticipatesInCycle];
            }
        }
    }

    void MainFrame::ActivateAndBringToFrontMac() {
        // 1. 强制激活当前应用进程为前台活跃应用（忽略其他第三方应用抢占）
        [NSApp activateIgnoringOtherApps:YES];

        // 2. 底层 Cocoa 窗口反最小化、提升至最前台并取得键盘焦点
        NSView* view = (NSView*)GetHandle();
        if (view) {
            NSWindow* win = [view window];
            if (win) {
                if ([win isMiniaturized]) {
                    [win deminiaturize:nil];
                }
                [win orderFrontRegardless];
                [win makeKeyAndOrderFront:nil];
            }
        }
    }
#endif

    void MainFrame::QuitApplication() {
        if (wxTheApp) {
            wxTheApp->CallAfter([this]() {
                Close(true);
            });
        } else {
            Close(true);
        }
    }

    bool MainFrame::Show(bool show) {
        bool res = wxFrame::Show(show);
        if (!show) {
            if (m_textView) m_textView->Show(false);
            if (m_ocrView) m_ocrView->Show(false);
            if (m_subtitleView) m_subtitleView->Show(false);
            if (m_dictView) m_dictView->Show(false);
            if (m_logView) m_logView->Show(false);
            if (m_settingsView) m_settingsView->Show(false);
        } else {
            int currentNav = m_sidebar ? m_sidebar->GetActiveItem() : 0;
            switch (currentNav) {
            case 0: if (m_textView) m_textView->Show(true); break;
            case 1: if (m_ocrView) m_ocrView->Show(true); break;
            case 2: if (m_subtitleView) m_subtitleView->Show(true); break;
            case 3: if (m_dictView) m_dictView->Show(true); break;
            case 4: if (m_logView) m_logView->Show(true); break;
            case 5: if (m_settingsView) m_settingsView->Show(true); break;
            default: if (m_textView) m_textView->Show(true); break;
            }
            UpdateActiveViewTheme();
        }
        return res;
    }

    void MainFrame::SetSubtitleOverlay(SubtitleOverlayFrame* overlay) {
        m_subtitleOverlay = overlay;
        if (m_subtitleOverlay) {
            m_subtitleOverlay->SetToggleListeningCallback([this]() {
                ToggleLiveSubtitle();
            });
            m_subtitleOverlay->SetConfigChangedCallback([this](bool bilingual, int fontSize, bool clickThrough) {
                if (m_subtitleView) {
                    m_subtitleView->SyncBilingualState(bilingual);
                    m_subtitleView->SyncFontSizeState(fontSize);
                    m_subtitleView->SyncClickThroughState(clickThrough);
                }
            });
            m_subtitleOverlay->SetVisibilityChangedCallback([this](bool visible) {
                if (m_subtitleView) {
                    m_subtitleView->SyncOverlayVisibility(visible);
                }
            });
            if (m_subtitleView) {
                m_subtitleView->SyncOverlayVisibility(m_subtitleOverlay->IsShown());
            }
        }
    }

    void MainFrame::ToggleLiveSubtitle() {
        if (m_subtitleView) {
            m_subtitleView->ToggleListening();
        }
    }

    void MainFrame::ToggleSubtitleOverlay() {
        if (m_subtitleOverlay) {
            m_subtitleOverlay->ToggleVisibility();
        }
    }

    void MainFrame::UnlockSubtitleOverlay() {
        if (m_subtitleOverlay) {
            m_subtitleOverlay->SetClickThrough(false);
        }
        if (m_subtitleView) {
            m_subtitleView->SyncClickThroughState(false);
        }
    }

    bool MainFrame::IsSubtitleRunning() const {
        if (m_modelManager) {
            auto svc = m_modelManager->GetLiveSubtitleService();
            return svc && svc->IsRunning();
        }
        return false;
    }

    bool MainFrame::IsSubtitleOverlayShown() const {
        return m_subtitleOverlay && m_subtitleOverlay->IsShown();
    }

    bool MainFrame::IsSubtitleOverlayLocked() const {
        return m_subtitleOverlay && m_subtitleOverlay->IsClickThrough();
    }

    void MainFrame::NavigateToSettings() {
        if (m_sidebar) {
            m_sidebar->SetActiveItem(5);
            wxCommandEvent evt(EVT_SIDEBAR_NAV_CHANGED, m_sidebar->GetId());
            evt.SetInt(5);
            m_sidebar->ProcessWindowEvent(evt);
        }
    }

    void MainFrame::NavigateToTextView(const wxString& text, bool autoTranslate) {
        if (m_sidebar) {
            m_sidebar->SetActiveItem(0);
            wxCommandEvent evt(EVT_SIDEBAR_NAV_CHANGED, m_sidebar->GetId());
            evt.SetInt(0);
            m_sidebar->ProcessWindowEvent(evt);
        }
        if (m_textView && !text.IsEmpty()) {
            if (autoTranslate) {
                m_textView->SetSourceTextAndTranslate(text);
            } else {
                m_textView->SetSourceText(text);
            }
        }
    }

    void MainFrame::CheckAndShowWelcomeDialog() {
        if (!m_modelManager || !m_modelManager->GetConfigManager()) return;

        auto config = m_modelManager->GetConfigManager()->GetConfig();
        bool hasModel = !config.modelPath.empty() && wxFileExists(wxString::FromUTF8(config.modelPath));

        if (!hasModel) {
            WelcomeModelDialog dlg(this);
            if (dlg.ShowModal() == wxID_OK && dlg.ShouldNavigateToSettings()) {
                NavigateToSettings();
            }
        }
    }

    void MainFrame::StartWindowDrag(wxWindow* sourceWin) {
#ifdef __WXMSW__
        ReleaseCapture();
        ::SendMessage((HWND)GetHWND(), WM_NCLBUTTONDOWN, HTCAPTION, 0);
#else
        m_isDragging = true;
        m_dragStartPos = wxGetMousePosition() - GetPosition();
        m_dragSourceWin = sourceWin ? sourceWin : m_topHeaderPanel;
        if (m_dragSourceWin && !m_dragSourceWin->HasCapture()) {
            m_dragSourceWin->CaptureMouse();
        }
#endif
    }

    void MainFrame::EndWindowDrag() {
        if (m_isDragging) {
            m_isDragging = false;
            if (m_dragSourceWin && m_dragSourceWin->HasCapture()) {
                m_dragSourceWin->ReleaseMouse();
            }
            m_dragSourceWin = nullptr;
        }
    }

    void MainFrame::ProcessWindowDrag(wxMouseEvent& event) {
        if (m_isDragging && event.Dragging() && event.LeftIsDown()) {
#ifndef __WXMSW__
            if (m_isMaximizedMac) {
                // 最大化状态下拖拽：平滑恢复窗口大小并跟随鼠标相对位置
                wxPoint mouseScreen = wxGetMousePosition();
                m_isMaximizedMac = false;
                int restoreW = (m_savedRestoreRect.width > 0) ? m_savedRestoreRect.width : dip(1080, 780).x;
                int restoreH = (m_savedRestoreRect.height > 0) ? m_savedRestoreRect.height : dip(1080, 780).y;

                int currentW = GetSize().x;
                int mouseOffsetInWinX = mouseScreen.x - GetPosition().x;
                int newX;
                if (mouseOffsetInWinX <= 80_dip) {
                    // 位于侧边栏区域：窗口左侧紧随鼠标相对位置
                    newX = mouseScreen.x - mouseOffsetInWinX;
                } else if (currentW > 0) {
                    newX = mouseScreen.x - (int)((double)mouseOffsetInWinX / currentW * restoreW);
                } else {
                    newX = mouseScreen.x - restoreW / 2;
                }
                int newY = mouseScreen.y - 20_dip;
                if (newY < 0) newY = 0;

                m_savedRestoreRect = wxRect(newX, newY, restoreW, restoreH);
                SetSize(m_savedRestoreRect);
                m_dragStartPos = mouseScreen - GetPosition();
                Layout();
                UpdateMaxButtonState();
                return;
            }
#endif
            wxPoint currentMouseScreen = wxGetMousePosition();
            SetPosition(currentMouseScreen - m_dragStartPos);
        }
    }

    void MainFrame::OnHeaderLeftDown(wxMouseEvent& event) {
        wxWindow* win = wxDynamicCast(event.GetEventObject(), wxWindow);
        StartWindowDrag(win ? win : m_topHeaderPanel);
        event.Skip();
    }

    void MainFrame::OnHeaderLeftUp(wxMouseEvent& event) {
        EndWindowDrag();
        event.Skip();
    }

    void MainFrame::OnHeaderMouseMove(wxMouseEvent& event) {
        ProcessWindowDrag(event);
        event.Skip();
    }

    void MainFrame::OnHeaderDoubleClick(wxMouseEvent& WXUNUSED(event)) {
        ToggleMaximize();
    }

    bool MainFrame::IsCustomMaximized() const {
#ifdef __WXMSW__
        return IsMaximized();
#else
        return m_isMaximizedMac;
#endif
    }

    void MainFrame::ToggleMaximize() {
#ifdef __WXMSW__
        Maximize(!IsMaximized());
        UpdateMaxButtonState();
#else
        if (m_isMaximizedMac) {
            // 还原窗口到上一次的正常尺寸与位置
            if (m_savedRestoreRect.IsEmpty() || m_savedRestoreRect.width <= 0) {
                m_savedRestoreRect = wxRect(100_dip, 100_dip, 1080_dip, 780_dip);
            }
            SetSize(m_savedRestoreRect);
            m_isMaximizedMac = false;
        } else {
            // 最大化窗口至当前显示器的可用工作区（避开顶部菜单栏与 Dock）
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
#endif
    }

    void MainFrame::UpdateMaxButtonState() {
        if (!m_maxBtn) return;
        auto palette = ThemeColors::GetCurrentPalette();
        bool max = IsCustomMaximized();
        m_maxBtn->SetIcon(max ? SVG::RESTORE : SVG::MAXIMIZE, dip(13, 13), palette.textSecondary);
        m_maxBtn->SetToolTip(max ? TR("main.tooltip.restore") : TR("main.tooltip.maximize"));
        m_maxBtn->Refresh();
    }

    void MainFrame::EnsureViewTheme(wxWindow* view, std::optional<ThemeMode>& appliedTheme, ThemeMode currentTheme, const std::function<void()>& updateFn) {
        if (view && (!appliedTheme.has_value() || *appliedTheme != currentTheme)) {
            updateFn();
            appliedTheme = currentTheme;
        }
    }

    void MainFrame::UpdateActiveViewTheme() {
        ThemeMode currentTheme = ThemeManager::GetInstance().GetCurrentTheme();
        if (m_textView && m_textView->IsShown()) {
            EnsureViewTheme(m_textView, m_textViewTheme, currentTheme, [this]() { m_textView->UpdateTheme(); });
        } else if (m_ocrView && m_ocrView->IsShown()) {
            EnsureViewTheme(m_ocrView, m_ocrViewTheme, currentTheme, [this]() { m_ocrView->UpdateTheme(); });
        } else if (m_subtitleView && m_subtitleView->IsShown()) {
            EnsureViewTheme(m_subtitleView, m_subtitleViewTheme, currentTheme, [this]() { m_subtitleView->UpdateTheme(); });
        } else if (m_dictView && m_dictView->IsShown()) {
            EnsureViewTheme(m_dictView, m_dictViewTheme, currentTheme, [this]() { m_dictView->UpdateTheme(); });
        } else if (m_logView && m_logView->IsShown()) {
            EnsureViewTheme(m_logView, m_logViewTheme, currentTheme, [this]() { m_logView->UpdateTheme(); });
        } else if (m_settingsView && m_settingsView->IsShown()) {
            EnsureViewTheme(m_settingsView, m_settingsViewTheme, currentTheme, [this]() { m_settingsView->UpdateTheme(); });
        }
    }

    void MainFrame::ApplyTheme() {
        wxWindowUpdateLocker locker(this);

        ThemeMode currentTheme = ThemeManager::GetInstance().GetCurrentTheme();
        PlatformThemeHelper::ApplyAppAppearance(currentTheme);
        PlatformThemeHelper::ApplyWindowAppearance(this, currentTheme);

        auto palette = ThemeColors::GetCurrentPalette();

        SetBackgroundColour(palette.cardBorder);
        m_topHeaderPanel->SetBackgroundColour(palette.sidebarBg);

        if (m_appNameText) {
            m_appNameText->SetForegroundColour(palette.textPrimary);
            m_appNameText->SetBackgroundColour(palette.sidebarBg);
        }

        bool isLight = currentTheme == ThemeMode::Light;
        if (m_themeBtn) {
            m_themeBtn->SetIcon(isLight ? SVG::MOON : SVG::SUN, dip(14, 14), palette.textSecondary);
            m_themeBtn->Refresh();
        }

        if (m_minBtn) {
            m_minBtn->SetIcon(SVG::MINIMIZE, dip(13, 13), palette.textSecondary);
            m_minBtn->Refresh();
        }

        if (m_maxBtn) {
            bool max = IsCustomMaximized();
            m_maxBtn->SetIcon(max ? SVG::RESTORE : SVG::MAXIMIZE, dip(13, 13), palette.textSecondary);
            m_maxBtn->Refresh();
        }

        if (m_closeBtn) {
            m_closeBtn->SetIcon(SVG::CLOSE, dip(13, 13), palette.textSecondary);
            m_closeBtn->Refresh();
        }

        m_contentContainer->SetBackgroundColour(palette.windowBg);
        m_sidebar->Refresh();

        // 仅即时刷新当前活跃（可见）的视图，未激活的隐藏视图实施懒加载，切换 Tab 时再按需更新
        UpdateActiveViewTheme();

        Refresh();
    }

    void MainFrame::OnThemeToggle(wxCommandEvent& WXUNUSED(event)) {
        ThemeManager::GetInstance().ToggleTheme();
        if (m_modelManager && m_modelManager->GetConfigManager()) {
            m_modelManager->GetConfigManager()->SaveThemeModeAsync(ThemeManager::GetInstance().GetPreferenceString());
        }
    }

    void MainFrame::OnNavChanged(wxCommandEvent& event) {
        int index = event.GetInt();

        m_textView->Hide();
        m_ocrView->Hide();
        m_subtitleView->Hide();
        m_dictView->Hide();
        m_logView->Hide();
        m_settingsView->Hide();

        ThemeMode currentTheme = ThemeManager::GetInstance().GetCurrentTheme();

        switch (index) {
        case 0:
            EnsureViewTheme(m_textView, m_textViewTheme, currentTheme, [this]() { m_textView->UpdateTheme(); });
            m_textView->Show();
            if (m_modelManager) {
                m_modelManager->EnsureModelAsync(TargetModelType::Translation);
            }
            break;
        case 1:
            EnsureViewTheme(m_ocrView, m_ocrViewTheme, currentTheme, [this]() { m_ocrView->UpdateTheme(); });
            m_ocrView->Show();
            if (m_modelManager) {
                m_modelManager->EnsureModelAsync(TargetModelType::Ocr);
            }
            break;
        case 2:
            EnsureViewTheme(m_subtitleView, m_subtitleViewTheme, currentTheme, [this]() { m_subtitleView->UpdateTheme(); });
            m_subtitleView->Show();
            break;
        case 3:
            EnsureViewTheme(m_dictView, m_dictViewTheme, currentTheme, [this]() { m_dictView->UpdateTheme(); });
            m_dictView->Show();
            m_dictView->RefreshDictList();
            break;
        case 4:
            EnsureViewTheme(m_logView, m_logViewTheme, currentTheme, [this]() { m_logView->UpdateTheme(); });
            m_logView->Show();
            break;
        case 5:
            EnsureViewTheme(m_settingsView, m_settingsViewTheme, currentTheme, [this]() { m_settingsView->UpdateTheme(); });
            m_settingsView->Show();
            break;
        default:
            EnsureViewTheme(m_textView, m_textViewTheme, currentTheme, [this]() { m_textView->UpdateTheme(); });
            m_textView->Show();
            if (m_modelManager) {
                m_modelManager->EnsureModelAsync(TargetModelType::Translation);
            }
            break;
        }

        m_contentContainer->Layout();
    }

#ifdef __WXMSW__
    WXLRESULT MainFrame::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) {
        if (nMsg == PlatformHelper::GetSingleInstanceActivateMsg()) {
            CallAfter([this]() {
                RestoreAndFocus();
            });
            return 0;
        }

        // 监听 Windows 系统浅色/深色主题切换广播 (WM_SETTINGCHANGE / "ImmersiveColorSet")
        if (nMsg == WM_SETTINGCHANGE && lParam != 0) {
            const wchar_t* area = reinterpret_cast<const wchar_t*>(lParam);
            if (wcscmp(area, L"ImmersiveColorSet") == 0) {
                CallAfter([]() {
                    ThemeManager::GetInstance().RefreshSystemTheme();
                });
            }
        }

        WXLRESULT rc = wxFrame::MSWWindowProc(nMsg, wParam, lParam);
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
