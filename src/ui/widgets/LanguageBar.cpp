#include "LanguageBar.hpp"
#include "core/I18n.hpp"
#include "../theme/Theme.hpp"
#include "../theme/IconManager.hpp"

namespace LinguaAlpaca::UI {

wxDEFINE_EVENT(EVT_LANGUAGE_CHANGED, wxCommandEvent);

LanguageBar::LanguageBar(wxWindow* parent, wxWindowID id)
    : wxPanel(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE) {
    InitUI();
}

void LanguageBar::InitUI() {
    wxBoxSizer* mainSizer = new wxBoxSizer(wxHORIZONTAL);
    auto palette = ThemeColors::GetCurrentPalette();

    SetBackgroundColour(palette.cardBg);

    // 源语言标签与下拉框
    m_srcLabel = new wxStaticText(this, wxID_ANY, TR("langbar.source"));
    m_srcLabel->SetFont(ThemeFont::GetFont(FontRole::Control, true));
    m_srcLabel->SetForegroundColour(palette.textSecondary);

    m_sourceChoice = new CustomChoice(this, wxID_ANY, wxDefaultPosition, dip(120, 32));
    
    // 目标语言标签与下拉框
    m_targetLabel = new wxStaticText(this, wxID_ANY, TR("langbar.target"));
    m_targetLabel->SetFont(ThemeFont::GetFont(FontRole::Control, true));
    m_targetLabel->SetForegroundColour(palette.textSecondary);

    m_targetChoice = new CustomChoice(this, wxID_ANY, wxDefaultPosition, dip(120, 32));

    // 填充语言列表
    PopulateLanguageChoices();
    SetSourceLanguage(LanguageCode::AutoDetect);
    SetTargetLanguage(LanguageCode::Chinese);

    // 交换按钮 (SVG Swap)
    m_swapBtn = new CustomButton(this, wxID_ANY, L"", ButtonStyle::Secondary, wxDefaultPosition, dip(36, 30));
    m_swapBtn->SetForceBorder(true);
    m_swapBtn->SetIcon(SVG::SWAP, dip(16, 16));
    m_swapBtn->SetToolTip(TR("langbar.swap_tip"));

    mainSizer->Add(m_srcLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 10_dip);
    mainSizer->Add(m_sourceChoice, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    mainSizer->Add(m_swapBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    mainSizer->Add(m_targetLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    mainSizer->Add(m_targetChoice, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);

    SetSizer(mainSizer);

    m_swapBtn->Bind(wxEVT_BUTTON, &LanguageBar::OnSwapClicked, this);

    m_sourceChoice->Bind(wxEVT_CHOICE, &LanguageBar::OnChoiceSelected, this);
    m_targetChoice->Bind(wxEVT_CHOICE, &LanguageBar::OnChoiceSelected, this);
}

void LanguageBar::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.cardBg);

    if (m_srcLabel) m_srcLabel->SetForegroundColour(palette.textSecondary);
    if (m_targetLabel) m_targetLabel->SetForegroundColour(palette.textSecondary);

    if (m_sourceChoice) {
        m_sourceChoice->UpdateTheme();
    }

    if (m_targetChoice) {
        m_targetChoice->UpdateTheme();
    }

    if (m_swapBtn) {
        m_swapBtn->Refresh();
    }

    Refresh();
}

void LanguageBar::PopulateLanguageChoices() {
    m_sourceCodes.clear();
    m_targetCodes.clear();
    m_sourceChoice->Clear();
    m_targetChoice->Clear();

    const auto& languages = LanguageHelper::GetSupportedLanguages();
    for (const auto& lang : languages) {
        wxString name = TR_LANG(lang.code);
        m_sourceChoice->Append(name);
        m_sourceCodes.push_back(lang.code);
        if (lang.code != LanguageCode::AutoDetect) {
            m_targetChoice->Append(name);
            m_targetCodes.push_back(lang.code);
        }
    }
}

void LanguageBar::ApplyLanguage() {
    LanguageCode prevSrc = GetSourceLanguage();
    LanguageCode prevTgt = GetTargetLanguage();

    if (m_srcLabel) m_srcLabel->SetLabel(TR("langbar.source"));
    if (m_targetLabel) m_targetLabel->SetLabel(TR("langbar.target"));
    if (m_swapBtn) m_swapBtn->SetToolTip(TR("langbar.swap_tip"));

    PopulateLanguageChoices();
    SetSourceLanguage(prevSrc);
    SetTargetLanguage(prevTgt);
    Layout();
    Refresh();
}

LanguageCode LanguageBar::GetSourceLanguage() const {
    int sel = m_sourceChoice ? m_sourceChoice->GetSelection() : wxNOT_FOUND;
    if (sel >= 0 && static_cast<size_t>(sel) < m_sourceCodes.size()) {
        return m_sourceCodes[static_cast<size_t>(sel)];
    }
    return LanguageCode::AutoDetect;
}

LanguageCode LanguageBar::GetTargetLanguage() const {
    int sel = m_targetChoice ? m_targetChoice->GetSelection() : wxNOT_FOUND;
    if (sel >= 0 && static_cast<size_t>(sel) < m_targetCodes.size()) {
        return m_targetCodes[static_cast<size_t>(sel)];
    }
    return LanguageCode::Chinese;
}

void LanguageBar::SetSourceLanguage(LanguageCode code) {
    for (size_t i = 0; i < m_sourceCodes.size(); ++i) {
        if (m_sourceCodes[i] == code) {
            m_sourceChoice->SetSelection(static_cast<int>(i));
            return;
        }
    }
}

void LanguageBar::SetTargetLanguage(LanguageCode code) {
    for (size_t i = 0; i < m_targetCodes.size(); ++i) {
        if (m_targetCodes[i] == code) {
            m_targetChoice->SetSelection(static_cast<int>(i));
            return;
        }
    }
}

void LanguageBar::SwapLanguages() {
    auto srcCode = GetSourceLanguage();
    auto targetCode = GetTargetLanguage();

    if (srcCode != LanguageCode::AutoDetect) {
        SetSourceLanguage(targetCode);
        SetTargetLanguage(srcCode);

        wxCommandEvent evt(EVT_LANGUAGE_CHANGED, GetId());
        evt.SetEventObject(this);
        ProcessWindowEvent(evt);
    }
}

void LanguageBar::OnSwapClicked(wxCommandEvent& WXUNUSED(event)) {
    SwapLanguages();
}

void LanguageBar::OnChoiceSelected(wxCommandEvent& WXUNUSED(event)) {
    wxCommandEvent evt(EVT_LANGUAGE_CHANGED, GetId());
    evt.SetEventObject(this);
    ProcessWindowEvent(evt);
}

} // namespace LinguaAlpaca::UI
