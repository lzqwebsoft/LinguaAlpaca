#include "AboutDialog.hpp"
#include "core/I18n.hpp"
#include "../../core/ModelPresets.hpp"
#include "CustomButton.hpp"
#include "core/AppVersion.hpp"
#include "../theme/IconManager.hpp"
#include "../theme/AppIcons.hpp"

namespace LinguaAlpaca::UI {

    AboutDialog::AboutDialog(wxWindow* parent, const wxString& version)
        : wxDialog(parent, wxID_ANY, TR("about.title"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE),
          m_version(version.IsEmpty() ? wxString::FromUTF8(GetAppVersion()) : version) {
        InitUI();
        Fit();
        CentreOnParent();
        StartVersionCheck();
    }

    void AboutDialog::InitUI() {
        auto palette = ThemeColors::GetCurrentPalette();
        SetBackgroundColour(palette.windowBg);

        wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

        mainSizer->AddSpacer(16_dip);

        // 1. App Logo 与主标题 Header
        wxBoxSizer* headerSizer = new wxBoxSizer(wxHORIZONTAL);

        wxBitmapBundle logoBundle = IconManager::GetAppLogoBundle(wxSize(44, 44));
        wxStaticBitmap* logoBitmap = new wxStaticBitmap(this, wxID_ANY, logoBundle);

        wxBoxSizer* titleCol = new wxBoxSizer(wxVERTICAL);

        // 第一行：应用名称与版本徽标
        wxBoxSizer* nameRow = new wxBoxSizer(wxHORIZONTAL);
        wxStaticText* nameText = new wxStaticText(this, wxID_ANY, TR("about.app_name"));
        nameText->SetFont(ThemeFont::GetFont(FontRole::SectionTitle));
        nameText->SetForegroundColour(palette.textPrimary);

        wxStaticText* versionBadge = new wxStaticText(this, wxID_ANY, L"v" + m_version);
        versionBadge->SetFont(ThemeFont::GetFont(FontRole::Badge));
        versionBadge->SetForegroundColour(palette.accentPrimary);

        nameRow->Add(nameText, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
        nameRow->Add(versionBadge, 0, wxALIGN_CENTER_VERTICAL);

        // 第二行：口号
        wxStaticText* sloganText = new wxStaticText(this, wxID_ANY, TR("about.slogan"));
        sloganText->SetFont(ThemeFont::GetFont(FontRole::Control));
        sloganText->SetForegroundColour(palette.accentPrimary);

        titleCol->Add(nameRow, 0, wxBOTTOM, 3_dip);
        titleCol->Add(sloganText, 0);

        // 右侧：版本更新状态与手动检查按钮 (与左侧标题口号平齐，节省垂直高度)
        wxBoxSizer* updateRow = new wxBoxSizer(wxHORIZONTAL);
        m_updateStatusText = new wxStaticText(this, wxID_ANY, TR("about.checking_update"));
        m_updateStatusText->SetFont(ThemeFont::GetFont(FontRole::Caption));
        m_updateStatusText->SetForegroundColour(palette.textSecondary);

        m_checkBtn = new CustomButton(this, wxID_ANY, TR("about.check_update_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(90, 24));
        m_checkBtn->SetFont(ThemeFont::GetFont(FontRole::Caption));

        updateRow->Add(m_updateStatusText, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
        updateRow->Add(m_checkBtn, 0, wxALIGN_CENTER_VERTICAL);

        headerSizer->Add(logoBitmap, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
        headerSizer->Add(titleCol, 0, wxALIGN_CENTER_VERTICAL);
        headerSizer->AddStretchSpacer(1);
        headerSizer->Add(updateRow, 0, wxALIGN_CENTER_VERTICAL);

        mainSizer->Add(headerSizer, 0, wxEXPAND | wxLEFT | wxRIGHT, 20_dip);
        mainSizer->AddSpacer(12_dip);

        // 1.5 新版本提示 Card (发现新版本时展示)
        m_updateCard = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
        m_updateCard->SetBackgroundColour(palette.bannerBg);

        wxBoxSizer* updateCardSizer = new wxBoxSizer(wxVERTICAL);

        wxBoxSizer* updateCardTopRow = new wxBoxSizer(wxHORIZONTAL);
        m_updateCardTitle = new wxStaticText(m_updateCard, wxID_ANY, TR("about.new_version_found"));
        m_updateCardTitle->SetFont(ThemeFont::GetFont(FontRole::Control, true));
        m_updateCardTitle->SetForegroundColour(palette.bannerText);

        m_updateActionBtn = new CustomButton(m_updateCard, wxID_ANY, TR("about.download_update_btn"), ButtonStyle::Green, wxDefaultPosition, dip(136, 26));
        m_updateActionBtn->SetFont(ThemeFont::GetFont(FontRole::Caption));
        m_updateActionBtn->SetIcon(SVG::DOWNLOAD, dip(14, 14), *wxWHITE);

        updateCardTopRow->Add(m_updateCardTitle, 1, wxALIGN_CENTER_VERTICAL);
        updateCardTopRow->Add(m_updateActionBtn, 0, wxALIGN_CENTER_VERTICAL);

        updateCardSizer->Add(updateCardTopRow, 0, wxEXPAND | wxALL, 10_dip);

        m_updateCardNotes = new wxStaticText(m_updateCard, wxID_ANY, wxEmptyString);
        m_updateCardNotes->SetFont(ThemeFont::GetFont(FontRole::Caption));
        m_updateCardNotes->SetForegroundColour(palette.bannerText);
        updateCardSizer->Add(m_updateCardNotes, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10_dip);

        m_updateCard->SetSizer(updateCardSizer);

        wxBoxSizer* updateWrapper = new wxBoxSizer(wxVERTICAL);
        updateWrapper->Add(m_updateCard, 0, wxEXPAND | wxBOTTOM, 12_dip);
        mainSizer->Add(updateWrapper, 0, wxEXPAND | wxLEFT | wxRIGHT, 20_dip);
        m_updateCard->Hide();

        // 2. 核心特性与目标初衷 Card
        wxPanel* infoCard = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
        infoCard->SetBackgroundColour(palette.cardBg);

        wxBoxSizer* infoCardSizer = new wxBoxSizer(wxVERTICAL);

        wxStaticText* introTitle = new wxStaticText(infoCard, wxID_ANY, TR("about.core_features"));
        introTitle->SetFont(ThemeFont::GetFont(FontRole::Control, true));
        introTitle->SetForegroundColour(palette.textPrimary);
        infoCardSizer->Add(introTitle, 0, wxALL, 12_dip);

        const wxString features[] = {
            TR("about.feature.1"),
            TR("about.feature.2"),
            TR_FMT("about.feature.3", ModelPresets::Translation::kFamilyName, ModelPresets::Ocr::kShortName),
            TR("about.feature.4"),
            TR("about.feature.5")
        };

        for (const auto& feat : features) {
            wxStaticText* featText = new wxStaticText(infoCard, wxID_ANY, feat);
            featText->SetFont(ThemeFont::GetFont(FontRole::Control));
            featText->SetForegroundColour(palette.textSecondary);
            infoCardSizer->Add(featText, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6_dip);
        }

        infoCard->SetSizer(infoCardSizer);
        mainSizer->Add(infoCard, 0, wxEXPAND | wxLEFT | wxRIGHT, 20_dip);

        mainSizer->AddSpacer(14_dip);

        // 3. 访问 GitHub 项目主页按钮 (居中)
        CustomButton* githubBtn = new CustomButton(this, wxID_ANY, TR("about.visit_github"), ButtonStyle::Primary, wxDefaultPosition, dip(200, 36));
        githubBtn->SetIcon(SVG::BROWSE, dip(14, 14), *wxWHITE);

        mainSizer->Add(githubBtn, 0, wxALIGN_CENTER);

        mainSizer->AddSpacer(10_dip);

        // 4. 底部版权信息
        wxStaticText* copyrightText = new wxStaticText(this, wxID_ANY, TR("about.open_source"));
        copyrightText->SetFont(ThemeFont::GetFont(FontRole::Caption));
        copyrightText->SetForegroundColour(palette.textSecondary);
        mainSizer->Add(copyrightText, 0, wxALIGN_CENTER | wxBOTTOM, 14_dip);

        SetSizer(mainSizer);

        m_checkBtn->Bind(wxEVT_BUTTON, &AboutDialog::OnCheckUpdate, this);
        m_updateActionBtn->Bind(wxEVT_BUTTON, &AboutDialog::OnOpenReleases, this);
        githubBtn->Bind(wxEVT_BUTTON, &AboutDialog::OnVisitGithub, this);
    }

    void AboutDialog::StartVersionCheck() {
        if (!m_checkBtn || !m_updateStatusText) return;

        auto palette = ThemeColors::GetCurrentPalette();
        m_updateStatusText->SetLabel(TR("about.checking_update"));
        m_updateStatusText->SetForegroundColour(palette.textSecondary);
        m_checkBtn->SetLabel(TR("about.checking_btn"));
        m_checkBtn->Enable(false);
        Layout();

        VersionChecker::CheckLatestVersionAsync(
            m_version.ToStdString(),
            BindUi([this](const VersionCheckResult& result) {
                auto pal = ThemeColors::GetCurrentPalette();
                m_checkBtn->Enable(true);

                if (!result.success) {
                    m_updateStatusText->SetLabel(TR("about.check_failed"));
                    m_updateStatusText->SetForegroundColour(pal.textSecondary);
                    m_checkBtn->SetLabel(TR("common.retry"));
                    m_updateCard->Hide();
                    Fit();
                    Layout();
                    return;
                }

                if (!result.hasUpdate) {
                    m_updateStatusText->SetLabel(TR("about.up_to_date"));
                    m_updateStatusText->SetForegroundColour(pal.accentGreen);
                    m_checkBtn->SetLabel(TR("about.recheck_btn"));
                    m_updateCard->Hide();
                    Fit();
                    Layout();
                    return;
                }

                // 发现新版本
                m_latestVersion = wxString::FromUTF8(result.latestVersion);
                if (!result.releaseUrl.empty()) {
                    m_releaseUrl = wxString::FromUTF8(result.releaseUrl);
                } else {
                    m_releaseUrl = "https://github.com/lzqwebsoft/LinguaAlpaca/releases";
                }

                m_updateStatusText->SetLabel(TR_FMT("about.new_version_status", m_latestVersion));
                m_updateStatusText->SetForegroundColour(pal.accentPrimary);
                m_checkBtn->SetLabel(TR("about.recheck_btn"));

                // 更新 Banner 卡片内容
                m_updateCardTitle->SetLabel(TR_FMT("about.new_version_banner", m_latestVersion));

                wxString notes = wxString::FromUTF8(result.releaseNotes);
                notes.Trim(true).Trim(false);
                if (notes.IsEmpty()) {
                    notes = TR("about.default_release_notes");
                } else if (notes.Length() > 240) {
                    notes = notes.Left(237) + L"...";
                }
                m_updateCardNotes->SetLabel(notes);

                m_updateCard->Show();
                Fit();
                Layout();
            })
        );
    }

    void AboutDialog::OnCheckUpdate(wxCommandEvent& WXUNUSED(event)) {
        StartVersionCheck();
    }

    void AboutDialog::OnVisitGithub(wxCommandEvent& WXUNUSED(event)) {
        wxLaunchDefaultBrowser("https://github.com/lzqwebsoft/LinguaAlpaca");
    }

    void AboutDialog::OnOpenReleases(wxCommandEvent& WXUNUSED(event)) {
        wxString url = m_releaseUrl.IsEmpty() ? wxString("https://github.com/lzqwebsoft/LinguaAlpaca/releases") : m_releaseUrl;
        wxLaunchDefaultBrowser(url);
    }

} // namespace LinguaAlpaca::UI
