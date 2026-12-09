#include "TextView.hpp"
#include "core/I18n.hpp"
#include "core/ClipboardHelper.hpp"
#include "core/SelectionService.hpp"
#include "core/subtitle/LiveSubtitleService.hpp"
#include "core/WinTtsHelper.hpp"
#include "theme/IconManager.hpp"
#include "theme/Theme.hpp"
#include <wx/clipbrd.h>

namespace LinguaAlpaca::UI {

TextView::TextView(wxWindow* parent, std::shared_ptr<ModelManager> modelManager, wxWindowID id)
    : wxPanel(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_modelManager(std::move(modelManager)) {
    InitUI();

    m_healthTimer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { UpdateStatusBadge(); });
    // 初始启动时进行一次探针并启动定时器
    UpdateStatusBadge();
    m_healthTimer.Start(1500);
}

TextView::~TextView() {
    if (m_healthTimer.IsRunning()) {
        m_healthTimer.Stop();
    }
    WinTtsHelper::GetInstance().Stop();
}

bool TextView::Show(bool show) {
    bool res = wxPanel::Show(show);
    if (show) {
        UpdateStatusBadge();
        if (!m_healthTimer.IsRunning()) {
            m_healthTimer.Start(1500);
        }
    } else {
        if (m_healthTimer.IsRunning()) {
            m_healthTimer.Stop();
        }
    }
    return res;
}

void TextView::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

    // 1. 顶栏：SVG 图标 + 标题 (文本翻译) + 状态标签 (● 监听中)
    wxBoxSizer* headerSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle titleBundle = IconManager::GetIconBundle(SVG::TEXT, wxSize(22, 22), palette.accentPrimary);
    wxStaticBitmap* titleIcon = new wxStaticBitmap(this, wxID_ANY, titleBundle);

    m_titleText = new wxStaticText(this, wxID_ANY, TR("text.title"));
    m_titleText->SetFont(ThemeFont::GetFont(FontRole::DisplayTitle));
    m_titleText->SetForegroundColour(palette.textPrimary);

    // 权限状态监控区 (针对 macOS 辅助功能与 Ad-hoc 签名动态提示)
    m_permBadge = new StatusBadge(this);
    m_permBadge->SetCursor(wxCursor(wxCURSOR_HAND));
    m_permBadge->Hide();

    m_permBadge->Bind(wxEVT_LEFT_UP, [](wxMouseEvent&) {
        if (!SelectionService::IsAccessibilityGranted()) {
            SelectionService::OpenAccessibilitySettings();
        } else if (auto* svc = SelectionService::GetActiveService(); svc && svc->NeedsRestartForAccessibility()) {
            SelectionService::RestartApplication();
        }
    });

    m_permSettingsBtn = new CustomButton(this, wxID_ANY, TR("text.perm.grant_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(90, 28));
    m_permSettingsBtn->SetIcon(SVG::SETTINGS, dip(14, 14));
    m_permSettingsBtn->SetToolTip(TR("text.perm.grant_tip"));
    m_permSettingsBtn->Hide();

    m_permSettingsBtn->Bind(wxEVT_BUTTON, [](wxCommandEvent&) {
        SelectionService::OpenAccessibilitySettings();
    });

    m_permRestartBtn = new CustomButton(this, wxID_ANY, TR("text.perm.restart_btn"), ButtonStyle::Green, wxDefaultPosition, dip(105, 28));
    m_permRestartBtn->SetIcon(SVG::REPLACE, dip(14, 14), *wxWHITE);
    m_permRestartBtn->SetToolTip(TR("text.perm.restart_tip"));
    m_permRestartBtn->Hide();

    m_permRestartBtn->Bind(wxEVT_BUTTON, [](wxCommandEvent&) {
        SelectionService::RestartApplication();
    });

    m_statusBadge = new StatusBadge(this);

    headerSizer->Add(titleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, Layout::TitleIconGap());
    headerSizer->Add(m_titleText, 0, wxALIGN_CENTER_VERTICAL);
    headerSizer->AddStretchSpacer(1);
    headerSizer->Add(m_permBadge, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_permSettingsBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_permRestartBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_statusBadge, 0, wxALIGN_CENTER_VERTICAL);

    mainSizer->Add(headerSizer, 0, wxEXPAND | wxALL, Layout::PagePadding());

    // 2. 语言选择条
    m_langPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(-1, 52_dip), wxBORDER_NONE);
    m_langPanel->SetBackgroundColour(palette.cardBg);

    wxBoxSizer* langSizer = new wxBoxSizer(wxHORIZONTAL);
    m_langSelector = new LanguageBar(m_langPanel);

    if (m_modelManager && m_modelManager->GetConfigManager()) {
        auto cfg = m_modelManager->GetConfigManager()->GetConfig();
        m_langSelector->SetSourceLanguage(LanguageHelper::FromCodeName(cfg.sourceLang));
        m_langSelector->SetTargetLanguage(LanguageHelper::FromCodeName(cfg.targetLang));
    }

    m_langSelector->Bind(EVT_LANGUAGE_CHANGED, [this](wxCommandEvent& event) {
        event.Skip();
        if (m_modelManager && m_modelManager->GetConfigManager() && m_langSelector) {
            LanguageCode newTarget = m_langSelector->GetTargetLanguage();
            AppConfig cfg = m_modelManager->GetConfigManager()->GetConfig();
            cfg.sourceLang = LanguageHelper::GetCodeName(m_langSelector->GetSourceLanguage());
            cfg.targetLang = LanguageHelper::GetCodeName(newTarget);
            m_modelManager->GetConfigManager()->UpdateConfig(cfg);
            // 实时同步给正在运行的实时字幕服务，确保全局目标语言保持一致
            if (auto subSvc = m_modelManager->GetLiveSubtitleService()) {
                subSvc->SetTargetLanguage(newTarget);
            }
        }
    });

    langSizer->Add(m_langSelector, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, Layout::ContentPadding());
    m_langPanel->SetSizer(langSizer);

    mainSizer->Add(m_langPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    // 3. 原文与译文卡片区
    wxBoxSizer* cardsSizer = new wxBoxSizer(wxHORIZONTAL);
    m_sourceCard = new CardPanel(this, TR("text.source_card"), false);
    m_sourceCard->AddToolIcon(1, SVG::SPEAKER, TR("text.speak_source"), [this]() {
        if (!m_sourceCard || !m_sourceCard->GetTextCtrl())
            return;
        wxString text = m_sourceCard->GetTextCtrl()->GetValue();
        if (text.IsEmpty())
            return;
        LanguageCode srcLang = m_langSelector ? m_langSelector->GetSourceLanguage() : LanguageCode::AutoDetect;
        WinTtsHelper::GetInstance().Speak(text.ToStdWstring(), srcLang);
    });
    m_sourceCard->AddToolIcon(2, SVG::PASTE, TR("text.paste_source"), [this]() {
        std::string text = ClipboardHelper::GetClipboardText();
        if (!text.empty()) {
            m_sourceCard->GetTextCtrl()->SetValue(wxString::FromUTF8(text));
        }
    });
    m_sourceCard->AddToolIcon(3, SVG::CLEAR, TR("text.clear_source"), [this]() {
        WinTtsHelper::GetInstance().Stop();
        m_sourceCard->GetTextCtrl()->Clear();
        m_sourceCard->SetCharacterCount(0);
    });

    m_sourceCard->GetTextCtrl()->SetValue(L"Hello, welcome to LinguaAlpaca Translator!");
    m_sourceCard->SetCharacterCount(43);

    m_targetCard = new CardPanel(this, TR("text.target_card"), true);
    m_targetCard->AddToolIcon(1, SVG::SPEAKER, TR("text.speak_target"), [this]() {
        if (!m_targetCard || !m_targetCard->GetTextCtrl())
            return;
        wxString text = m_targetCard->GetTextCtrl()->GetValue();
        if (text.IsEmpty())
            return;
        LanguageCode tgtLang = m_langSelector ? m_langSelector->GetTargetLanguage() : LanguageCode::Chinese;
        WinTtsHelper::GetInstance().Speak(text.ToStdWstring(), tgtLang);
    });
    m_targetCard->AddToolIcon(2, SVG::COPY, TR("text.copy_target"), [this]() {
        wxString text = m_targetCard->GetTextCtrl()->GetValue();
        if (!text.IsEmpty()) {
            ClipboardHelper::SetClipboardText(text.ToUTF8().data());
        }
    });

    m_targetCard->GetTextCtrl()->SetValue(L"你好，欢迎使用译灵驼！");
    m_targetCard->SetCharacterCount(11);

    cardsSizer->Add(m_sourceCard, 1, wxEXPAND | wxRIGHT, Layout::CardGap());
    cardsSizer->Add(m_targetCard, 1, wxEXPAND);

    mainSizer->Add(cardsSizer, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    // 4. 底部操作按钮栏
    wxBoxSizer* bottomSizer = new wxBoxSizer(wxHORIZONTAL);

    m_translateBtn = new CustomButton(this, wxID_ANY, TR("text.btn.translate"), ButtonStyle::Primary, wxDefaultPosition, dip(120, 42));
    m_translateBtn->SetIcon(SVG::TRANSLATE, dip(16, 16), *wxWHITE);

    m_stopBtn = new CustomButton(this, wxID_ANY, TR("text.btn.stop"), ButtonStyle::Danger, wxDefaultPosition, dip(130, 42));
    m_stopBtn->SetIcon(SVG::STOP, dip(16, 16), *wxWHITE);

    m_clearBtn = new CustomButton(this, wxID_ANY, TR("common.clear"), ButtonStyle::Secondary, wxDefaultPosition, dip(100, 42));
    m_clearBtn->SetIcon(SVG::CLEAR, dip(16, 16));

    m_swapBtn = new CustomButton(this, wxID_ANY, TR("text.btn.swap"), ButtonStyle::Secondary, wxDefaultPosition, dip(100, 42));
    m_swapBtn->SetIcon(SVG::SWAP, dip(16, 16));

    m_copyBtn = new CustomButton(this, wxID_ANY, TR("text.btn.copy_target"), ButtonStyle::Green, wxDefaultPosition, dip(130, 42));
    m_copyBtn->SetIcon(SVG::COPY, dip(16, 16), *wxWHITE);

    m_stopBtn->Hide();

    bottomSizer->Add(m_translateBtn, 0, wxRIGHT, 12_dip);
    bottomSizer->Add(m_stopBtn, 0, wxRIGHT, 12_dip);
    bottomSizer->Add(m_clearBtn, 0);
    bottomSizer->AddStretchSpacer(1);
    bottomSizer->Add(m_swapBtn, 0, wxRIGHT, 12_dip);
    bottomSizer->Add(m_copyBtn, 0);

    mainSizer->Add(bottomSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::PagePadding());

    m_theme.BindText(TextRole::Primary, m_titleText);
    m_theme.BindBg(BgRole::Card, false, m_langPanel);

    m_i18n.BindLabel(m_titleText, "text.title");
    m_i18n.BindLabel(m_permSettingsBtn, "text.perm.grant_btn");
    m_i18n.BindTooltip(m_permSettingsBtn, "text.perm.grant_tip");
    m_i18n.BindLabel(m_permRestartBtn, "text.perm.restart_btn");
    m_i18n.BindTooltip(m_permRestartBtn, "text.perm.restart_tip");
    m_i18n.BindLabel(m_translateBtn, "text.btn.translate");
    m_i18n.BindLabel(m_stopBtn, "text.btn.stop");
    m_i18n.BindLabel(m_clearBtn, "common.clear");
    m_i18n.BindLabel(m_swapBtn, "text.btn.swap");
    m_i18n.BindLabel(m_copyBtn, "text.btn.copy_target");
    m_i18n.BindCustom(m_sourceCard, [](CardPanel* c) {
        c->SetTitle(TR("text.source_card"));
        c->SetToolIconTooltip(1, TR("text.speak_source"));
        c->SetToolIconTooltip(2, TR("text.paste_source"));
        c->SetToolIconTooltip(3, TR("text.clear_source"));
    });
    m_i18n.BindCustom(m_targetCard, [](CardPanel* c) {
        c->SetTitle(TR("text.target_card"));
        c->SetToolIconTooltip(1, TR("text.speak_target"));
        c->SetToolIconTooltip(2, TR("text.copy_target"));
    });
    m_i18n.BindAction([this]() { UpdateStatusBadge(); });

    SetSizer(mainSizer);
    Layout();

    // 事件绑定
    m_translateBtn->Bind(wxEVT_BUTTON, &TextView::OnTranslateClicked, this);
    m_stopBtn->Bind(wxEVT_BUTTON, &TextView::OnStopClicked, this);
    m_clearBtn->Bind(wxEVT_BUTTON, &TextView::OnClearClicked, this);
    m_swapBtn->Bind(wxEVT_BUTTON, &TextView::OnSwapClicked, this);
    m_copyBtn->Bind(wxEVT_BUTTON, &TextView::OnCopyTargetClicked, this);
    m_sourceCard->GetTextCtrl()->Bind(wxEVT_TEXT, &TextView::OnSourceTextChanged, this);

    UpdateStatusBadge();
}

void TextView::UpdateStatusBadge() {
    if (!m_statusBadge)
        return;

    ServerStatusInfo info;
    if (m_modelManager) {
        info = m_modelManager->GetHealthStatus(TargetModelType::Translation);
    }

    wxString label;
    switch (info.state) {
    case ServerHealthState::Ready:
        label = TR("status.listening");
        break;
    case ServerHealthState::Loading:
        label = TR("status.loading_model");
        break;
    case ServerHealthState::Unconfigured:
        label = TR("status.trans_unconfigured");
        break;
    case ServerHealthState::Offline:
        label = TR("status.offline");
        break;
    case ServerHealthState::Error:
    default:
        label = TR("status.error");
        break;
    }

    m_statusBadge->SetStatus(info.state, label);

    // 权限监听与 Ad-hoc 授权状态检测更新
    bool selectionEnabled = true;
    if (m_modelManager && m_modelManager->GetConfigManager()) {
        selectionEnabled = m_modelManager->GetConfigManager()->GetConfig().selectionTranslateEnabled;
    }

    bool layoutNeeded = false;
#if defined(__APPLE__)
    if (selectionEnabled) {
        bool isGranted = SelectionService::IsAccessibilityGranted();
        auto* selService = SelectionService::GetActiveService();
        bool needsRestart = selService ? selService->NeedsRestartForAccessibility() : false;

        auto palette = ThemeColors::GetCurrentPalette();
        bool isDark = (palette.windowBg.Red() < 100);

        if (!isGranted) {
            // 状态 1：尚未获得辅助功能权限
            wxColour fg = isDark ? wxColour(251, 146, 60) : wxColour(194, 65, 12);
            wxColour bg = isDark ? wxColour(124, 45, 18, 180) : wxColour(255, 247, 237);
            wxColour border = isDark ? wxColour(234, 88, 12, 140) : wxColour(254, 215, 170);

            if (m_permBadge) {
                m_permBadge->SetStatus(TR("text.perm.not_granted"), fg, bg, border);
                if (!m_permBadge->IsShown()) {
                    m_permBadge->Show(true);
                    layoutNeeded = true;
                }
            }
            if (m_permSettingsBtn && !m_permSettingsBtn->IsShown()) {
                m_permSettingsBtn->Show(true);
                layoutNeeded = true;
            }
            if (m_permRestartBtn && m_permRestartBtn->IsShown()) {
                m_permRestartBtn->Show(false);
                layoutNeeded = true;
            }
        } else if (needsRestart) {
            // 状态 2：用户已在系统设置中勾选允许，但在本次运行启动时未授权（或 Ad-hoc 签名需重载），需重启生效
            if (selService) {
                selService->TryRecoverEventTap();
            }

            wxColour fg = isDark ? wxColour(96, 165, 250) : wxColour(29, 78, 216);
            wxColour bg = isDark ? wxColour(30, 58, 138, 180) : wxColour(239, 246, 255);
            wxColour border = isDark ? wxColour(59, 130, 246, 140) : wxColour(191, 219, 254);

            if (m_permBadge) {
                m_permBadge->SetStatus(TR("text.perm.needs_restart"), fg, bg, border);
                if (!m_permBadge->IsShown()) {
                    m_permBadge->Show(true);
                    layoutNeeded = true;
                }
            }
            if (m_permSettingsBtn && m_permSettingsBtn->IsShown()) {
                m_permSettingsBtn->Show(false);
                layoutNeeded = true;
            }
            if (m_permRestartBtn && !m_permRestartBtn->IsShown()) {
                m_permRestartBtn->Show(true);
                layoutNeeded = true;
            }
        } else {
            // 状态 3：已授权且正常就绪，隐藏权限警示与引导按钮
            if (m_permBadge && m_permBadge->IsShown()) {
                m_permBadge->Show(false);
                layoutNeeded = true;
            }
            if (m_permSettingsBtn && m_permSettingsBtn->IsShown()) {
                m_permSettingsBtn->Show(false);
                layoutNeeded = true;
            }
            if (m_permRestartBtn && m_permRestartBtn->IsShown()) {
                m_permRestartBtn->Show(false);
                layoutNeeded = true;
            }
        }
    } else {
        if (m_permBadge && m_permBadge->IsShown()) {
            m_permBadge->Show(false);
            layoutNeeded = true;
        }
        if (m_permSettingsBtn && m_permSettingsBtn->IsShown()) {
            m_permSettingsBtn->Show(false);
            layoutNeeded = true;
        }
        if (m_permRestartBtn && m_permRestartBtn->IsShown()) {
            m_permRestartBtn->Show(false);
            layoutNeeded = true;
        }
    }
#else
    if (m_permBadge && m_permBadge->IsShown()) {
        m_permBadge->Show(false);
        layoutNeeded = true;
    }
    if (m_permSettingsBtn && m_permSettingsBtn->IsShown()) {
        m_permSettingsBtn->Show(false);
        layoutNeeded = true;
    }
    if (m_permRestartBtn && m_permRestartBtn->IsShown()) {
        m_permRestartBtn->Show(false);
        layoutNeeded = true;
    }
#endif

    if (layoutNeeded) {
        Layout();
    }
}

void TextView::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    m_theme.Apply(this, palette);

    UpdateStatusBadge();
    Refresh();
}

void TextView::ApplyLanguage() {
    m_i18n.Apply(this);
}

void TextView::SetSourceText(const wxString& text) {
    if (m_sourceCard && m_sourceCard->GetTextCtrl()) {
        m_sourceCard->GetTextCtrl()->SetValue(text);
        m_sourceCard->SetCharacterCount(text.Length());
    }
}

void TextView::SetSourceTextAndTranslate(const wxString& text) {
    SetSourceText(text);
    wxCommandEvent dummy;
    OnTranslateClicked(dummy);
}

void TextView::OnTranslateClicked(wxCommandEvent& WXUNUSED(event)) {
    std::string text = m_sourceCard->GetTextCtrl()->GetValue().ToUTF8().data();
    LanguageCode srcLang = m_langSelector ? m_langSelector->GetSourceLanguage() : LanguageCode::AutoDetect;
    LanguageCode tgtLang = m_langSelector ? m_langSelector->GetTargetLanguage() : LanguageCode::Chinese;

    if (text.empty()) {
        m_targetCard->GetTextCtrl()->Clear();
        m_targetCard->SetCharacterCount(0);
        return;
    }

    if (!m_modelManager) {
        m_targetCard->GetTextCtrl()->SetValue(TR("text.err.manager_uninit"));
        return;
    }

    WinTtsHelper::GetInstance().Stop();

    // 1. 清空译文框并显示准备启动中提示
    m_targetCard->GetTextCtrl()->Clear();
    m_targetCard->SetCharacterCount(0);
    m_targetCard->GetTextCtrl()->SetValue(TR("text.msg.starting_model"));

    // 2. 切换 UI 状态：显示红色的 [⏹ 中断翻译] 按钮，禁用 [▶ 翻译] 按钮
    m_stopBtn->Show();
    m_translateBtn->Disable();
    Layout();

    // 3. 异步确保翻译模型已装载就绪，再执行流式翻译
    m_modelManager->EnsureModelAsync(TargetModelType::Translation, BindUi([this](const std::string& statusMsg) {
                                         if (m_targetCard && m_targetCard->GetTextCtrl()) {
                                             m_targetCard->GetTextCtrl()->SetValue(TR_FMT("text.msg.loading_model", statusMsg));
                                         }
                                         UpdateStatusBadge();
                                     }),
                                     BindUi([this, text, srcLang, tgtLang](bool ok, const ServerStatusInfo& info) {
                                         if (!ok) {
                                             if (m_stopBtn)
                                                 m_stopBtn->Hide();
                                             if (m_translateBtn)
                                                 m_translateBtn->Enable();
                                             Layout();

                                             if (m_targetCard && m_targetCard->GetTextCtrl()) {
                                                 m_targetCard->GetTextCtrl()->SetValue(TR_FMT("text.err.model_not_ready", info.message));
                                             }
                                             UpdateStatusBadge();
                                         } else {
                                             DoExecuteTranslation(text, srcLang, tgtLang);
                                         }
                                     }));
}

void TextView::DoExecuteTranslation(const std::string& text, LanguageCode srcLang, LanguageCode tgtLang) {
    if (!m_modelManager) {
        if (m_stopBtn)
            m_stopBtn->Hide();
        if (m_translateBtn)
            m_translateBtn->Enable();
        Layout();
        if (m_targetCard && m_targetCard->GetTextCtrl()) {
            m_targetCard->GetTextCtrl()->SetValue(TR("text.err.manager_uninit"));
        }
        return;
    }

    if (m_targetCard && m_targetCard->GetTextCtrl()) {
        m_targetCard->GetTextCtrl()->Clear();
        m_targetCard->SetCharacterCount(0);
    }

    TranslationTask task(text, srcLang, tgtLang);

    m_modelManager->ExecuteTranslationStream(task,
                                             // Token 流式接收回调 (打字机效果)
                                             BindUi([this](const std::string& token) {
                                                 if (!m_targetCard || !m_targetCard->GetTextCtrl())
                                                     return;
                                                 m_targetCard->GetTextCtrl()->AppendText(wxString::FromUTF8(token));
                                                 wxString current = m_targetCard->GetTextCtrl()->GetValue();
                                                 m_targetCard->SetCharacterCount(current.Length());
                                             }),
                                             // 翻译完成/被中断回调
                                             BindUi([this](bool success, const std::string& fullText, const std::string& error) {
                                                 if (m_stopBtn)
                                                     m_stopBtn->Hide();
                                                 if (m_translateBtn)
                                                     m_translateBtn->Enable();
                                                 Layout();

                                                 if (!m_targetCard || !m_targetCard->GetTextCtrl())
                                                     return;

                                                 if (success) {
                                                     m_targetCard->GetTextCtrl()->SetMarkdown(fullText);
                                                     m_targetCard->SetCharacterCount(wxString::FromUTF8(fullText).Length());
                                                 } else if (!error.empty()) {
                                                     if (error == "已取消" || error == TR_STD("common.cancelled")) {
                                                         m_targetCard->GetTextCtrl()->AppendText(TR("text.msg.interrupted"));
                                                     } else {
                                                         m_targetCard->GetTextCtrl()->SetValue(TR_FMT("text.err.translate_failed", error));
                                                     }
                                                 }
                                             }));
}

void TextView::OnStopClicked(wxCommandEvent& WXUNUSED(event)) {
    if (m_modelManager) {
        m_modelManager->CancelInference();
    }
    WinTtsHelper::GetInstance().Stop();
    m_stopBtn->Hide();
    m_translateBtn->Enable();
    Layout();
}

void TextView::OnClearClicked(wxCommandEvent& WXUNUSED(event)) {
    if (m_modelManager) {
        m_modelManager->CancelInference();
    }
    WinTtsHelper::GetInstance().Stop();
    m_stopBtn->Hide();
    m_translateBtn->Enable();
    Layout();

    m_sourceCard->GetTextCtrl()->Clear();
    m_targetCard->GetTextCtrl()->Clear();
    m_sourceCard->SetCharacterCount(0);
    m_targetCard->SetCharacterCount(0);
}

void TextView::OnCopyTargetClicked(wxCommandEvent& WXUNUSED(event)) {
    wxString text = m_targetCard->GetTextCtrl()->GetValue();
    if (text.IsEmpty())
        return;

    if (ClipboardHelper::SetClipboardText(text.ToUTF8().data())) {
        wxMessageBox(TR("text.msg.copied"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
    }
}

void TextView::OnSwapClicked(wxCommandEvent& WXUNUSED(event)) {
    WinTtsHelper::GetInstance().Stop();
    if (m_langSelector) {
        m_langSelector->SwapLanguages();
    }

    wxString srcText = m_sourceCard->GetTextCtrl()->GetValue();
    wxString targetText = m_targetCard->GetTextCtrl()->GetValue();

    m_sourceCard->GetTextCtrl()->SetValue(targetText);
    m_targetCard->GetTextCtrl()->SetValue(srcText);

    m_sourceCard->SetCharacterCount(targetText.Length());
    m_targetCard->SetCharacterCount(srcText.Length());
}

void TextView::OnSourceTextChanged(wxCommandEvent& WXUNUSED(event)) {
    wxString text = m_sourceCard->GetTextCtrl()->GetValue();
    m_sourceCard->SetCharacterCount(text.Length());
}

} // namespace LinguaAlpaca::UI
