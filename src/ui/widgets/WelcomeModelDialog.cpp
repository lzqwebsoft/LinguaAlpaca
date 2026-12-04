#include "WelcomeModelDialog.hpp"
#include "core/I18n.hpp"
#include "CustomButton.hpp"
#include "../../core/ModelPresets.hpp"
#include "../theme/IconManager.hpp"
#include "../theme/AppIcons.hpp"
#include "../theme/PlatformThemeHelper.hpp"

namespace LinguaAlpaca::UI {

    WelcomeModelDialog::WelcomeModelDialog(wxWindow* parent)
        : wxDialog(parent, wxID_ANY, TR("welcome.title"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE) {
        InitUI();
        Fit();
        CentreOnParent();

        PlatformThemeHelper::ApplyWindowAppearance(this, ThemeManager::GetInstance().GetCurrentTheme());
        m_themeCallbackId = ThemeManager::GetInstance().RegisterCallback([this](ThemeMode) {
            UpdateTheme();
        });
    }

    WelcomeModelDialog::~WelcomeModelDialog() {
        ThemeManager::GetInstance().UnregisterCallback(m_themeCallbackId);
        m_themeCallbackId = 0;
    }

    void WelcomeModelDialog::UpdateTheme() {
        auto palette = ThemeColors::GetCurrentPalette();
        SetBackgroundColour(palette.windowBg);
        PlatformThemeHelper::ApplyWindowAppearance(this, ThemeManager::GetInstance().GetCurrentTheme());
        m_theme.Apply(this, palette);
        Refresh();
    }

    void WelcomeModelDialog::InitUI() {
        auto palette = ThemeColors::GetCurrentPalette();
        SetBackgroundColour(palette.windowBg);

        wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

        mainSizer->AddSpacer(18_dip);

        // 1. App Logo (48x48)
        wxBitmapBundle logoBundle = IconManager::GetAppLogoBundle(wxSize(48, 48));
        wxStaticBitmap* logoBitmap = new wxStaticBitmap(this, wxID_ANY, logoBundle);
        mainSizer->Add(logoBitmap, 0, wxALIGN_CENTER);

        mainSizer->AddSpacer(10_dip);

        // 2. 主标题 `欢迎使用 LinguaAlpaca 灵驼译`
        wxStaticText* titleText = new wxStaticText(this, wxID_ANY, TR("welcome.heading"));
        titleText->SetFont(ThemeFont::GetFont(FontRole::SectionTitle));
        titleText->SetForegroundColour(palette.textPrimary);
        mainSizer->Add(titleText, 0, wxALIGN_CENTER);

        mainSizer->AddSpacer(6_dip);

        // 3. 副标题口号说明
        wxStaticText* subtitleText = new wxStaticText(this, wxID_ANY, TR("welcome.subtitle"));
        subtitleText->SetFont(ThemeFont::GetFont(FontRole::Control));
        subtitleText->SetForegroundColour(palette.accentPrimary);
        mainSizer->Add(subtitleText, 0, wxALIGN_CENTER);

        mainSizer->AddSpacer(16_dip);

        // 4. 提示 Banner 卡片
        wxPanel* bannerPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
        bannerPanel->SetBackgroundColour(palette.cardBg);

        wxBoxSizer* bannerSizer = new wxBoxSizer(wxVERTICAL);

        wxStaticText* infoTitle = new wxStaticText(bannerPanel, wxID_ANY, TR("welcome.guide_title"));
        infoTitle->SetFont(ThemeFont::GetFont(FontRole::Control, true));
        infoTitle->SetForegroundColour(palette.textPrimary);
        bannerSizer->Add(infoTitle, 0, wxALL, 12_dip);

        const wxString guideItems[] = {
            TR_FMT("welcome.guide.translation", ModelPresets::Translation::kFamilyName),
            TR_FMT("welcome.guide.ocr", ModelPresets::Ocr::kShortName),
            TR("welcome.guide.dict")
        };

        for (const auto& item : guideItems) {
            wxStaticText* itemText = new wxStaticText(bannerPanel, wxID_ANY, item);
            itemText->SetFont(ThemeFont::GetFont(FontRole::Control));
            itemText->SetForegroundColour(palette.textSecondary);
            bannerSizer->Add(itemText, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6_dip);
            m_theme.BindTextBg(TextRole::Secondary, BgRole::Card, true, itemText);
        }

        bannerPanel->SetSizer(bannerSizer);
        mainSizer->Add(bannerPanel, 0, wxEXPAND | wxLEFT | wxRIGHT, 20_dip);

        mainSizer->AddSpacer(18_dip);

        // 5. 按钮操作栏 (`前往设置配置模型` & `稍后再说`)
        wxBoxSizer* btnSizer = new wxBoxSizer(wxHORIZONTAL);
        CustomButton* goToSettingsBtn = new CustomButton(this, wxID_ANY, TR("welcome.go_settings"), ButtonStyle::Primary, wxDefaultPosition, dip(185, 38));
        goToSettingsBtn->SetIcon(SVG::SETTINGS, dip(15, 15), *wxWHITE);

        CustomButton* laterBtn = new CustomButton(this, wxID_ANY, TR("welcome.later"), ButtonStyle::Secondary, wxDefaultPosition, dip(105, 38));

        btnSizer->Add(goToSettingsBtn, 0, wxRIGHT, 10_dip);
        btnSizer->Add(laterBtn, 0);
        mainSizer->Add(btnSizer, 0, wxALIGN_CENTER);

        mainSizer->AddSpacer(12_dip);

        // 6. 底部 Footer 说明
        wxStaticText* footerText = new wxStaticText(this, wxID_ANY, TR("welcome.footer"));
        footerText->SetFont(ThemeFont::GetFont(FontRole::Caption));
        footerText->SetForegroundColour(palette.textSecondary);
        mainSizer->Add(footerText, 0, wxALIGN_CENTER | wxBOTTOM, 14_dip);

        m_theme.BindBg(BgRole::Card, true, bannerPanel);
        m_theme.BindText(TextRole::Primary, titleText);
        m_theme.BindText(TextRole::Accent, subtitleText);
        m_theme.BindText(TextRole::Secondary, footerText);
        m_theme.BindTextBg(TextRole::Primary, BgRole::Card, true, infoTitle);

        SetSizer(mainSizer);

        goToSettingsBtn->Bind(wxEVT_BUTTON, &WelcomeModelDialog::OnGoToSettings, this);
        laterBtn->Bind(wxEVT_BUTTON, &WelcomeModelDialog::OnLater, this);
    }

    void WelcomeModelDialog::OnGoToSettings(wxCommandEvent& WXUNUSED(event)) {
        m_goToSettings = true;
        EndModal(wxID_OK);
    }

    void WelcomeModelDialog::OnLater(wxCommandEvent& WXUNUSED(event)) {
        m_goToSettings = false;
        EndModal(wxID_CANCEL);
    }

} // namespace LinguaAlpaca::UI
