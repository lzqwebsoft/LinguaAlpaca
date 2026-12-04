#pragma once
#include <wx/wx.h>
#include "CustomButton.hpp"
#include "CustomChoice.hpp"
#include "core/Types.hpp"
#include "../i18n/ILocalizable.hpp"
#include <vector>

namespace LinguaAlpaca::UI {

wxDECLARE_EVENT(EVT_LANGUAGE_CHANGED, wxCommandEvent);

class LanguageBar : public wxPanel, public IThemeable, public ILocalizable {
public:
    LanguageBar(wxWindow* parent, wxWindowID id = wxID_ANY);

    LanguageCode GetSourceLanguage() const;
    LanguageCode GetTargetLanguage() const;

    void SetSourceLanguage(LanguageCode code);
    void SetTargetLanguage(LanguageCode code);
    void SwapLanguages();
    void UpdateTheme() override;
    void ApplyLanguage() override;

private:
    void InitUI();
    void PopulateLanguageChoices();
    void OnSwapClicked(wxCommandEvent& event);
    void OnChoiceSelected(wxCommandEvent& event);

    CustomChoice* m_sourceChoice{nullptr};
    CustomChoice* m_targetChoice{nullptr};
    CustomButton* m_swapBtn{nullptr};

    wxStaticText* m_srcLabel{nullptr};
    wxStaticText* m_targetLabel{nullptr};
    std::vector<LanguageCode> m_sourceCodes;
    std::vector<LanguageCode> m_targetCodes;
};

} // namespace LinguaAlpaca::UI
