#pragma once
#include <wx/wx.h>
#include <wx/timer.h>
#include <memory>
#include "core/ModelManager.hpp"
#include "widgets/LanguageBar.hpp"
#include "widgets/CustomButton.hpp"
#include "widgets/CardPanel.hpp"
#include "widgets/StatusBadge.hpp"

#include "AsyncTrackable.hpp"
#include "theme/ThemeBinder.hpp"
#include "i18n/I18nBinder.hpp"

namespace LinguaAlpaca::UI {

class TextView : public wxPanel, public AsyncTrackable, public IThemeable, public ILocalizable {
public:
    TextView(wxWindow* parent, std::shared_ptr<ModelManager> modelManager, wxWindowID id = wxID_ANY);
    ~TextView() override;

    void UpdateTheme() override;
    void ApplyLanguage() override;
    void UpdateStatusBadge();
    void SetSourceText(const wxString& text);
    void SetSourceTextAndTranslate(const wxString& text);
    bool Show(bool show = true) override;

private:
    void InitUI();
    void OnTranslateClicked(wxCommandEvent& event);
    void OnStopClicked(wxCommandEvent& event);
    void OnClearClicked(wxCommandEvent& event);
    void OnCopyTargetClicked(wxCommandEvent& event);
    void OnSwapClicked(wxCommandEvent& event);
    void OnSourceTextChanged(wxCommandEvent& event);
    void DoExecuteTranslation(const std::string& text, LanguageCode srcLang, LanguageCode tgtLang);

    std::shared_ptr<ModelManager> m_modelManager;
    wxTimer m_healthTimer;

    // Controls
    LanguageBar* m_langSelector{nullptr};
    CardPanel* m_sourceCard{nullptr};
    CardPanel* m_targetCard{nullptr};

    wxStaticText* m_titleText{nullptr};
    StatusBadge* m_permBadge{nullptr};
    CustomButton* m_permSettingsBtn{nullptr};
    CustomButton* m_permRestartBtn{nullptr};
    StatusBadge* m_statusBadge{nullptr};

    wxPanel* m_langPanel{nullptr};

    CustomButton* m_translateBtn{nullptr};
    CustomButton* m_stopBtn{nullptr};
    CustomButton* m_clearBtn{nullptr};
    CustomButton* m_swapBtn{nullptr};
    CustomButton* m_copyBtn{nullptr};
    ThemeBinder m_theme;
    I18nBinder m_i18n;
};

} // namespace LinguaAlpaca::UI
