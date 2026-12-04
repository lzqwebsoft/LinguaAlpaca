#pragma once
#include <memory>
#include <vector>
#include "AsyncTrackable.hpp"
#include "theme/ThemeBinder.hpp"
#include "i18n/I18nBinder.hpp"
#include "core/Logger.hpp"
#include "core/Config.hpp"
#include "widgets/CustomButton.hpp"
#include "widgets/CustomChoice.hpp"
#include "widgets/TextCtrl.hpp"

namespace LinguaAlpaca::UI {

class LogView : public wxPanel, public AsyncTrackable, public IThemeable, public ILocalizable {
public:
    LogView(wxWindow* parent,
            std::shared_ptr<ConfigManager> configManager,
            wxWindowID id = wxID_ANY);
    ~LogView() override;

    void UpdateTheme() override;
    void ApplyLanguage() override;
    void AppendLogMessage(const LogMessage& msg, bool scrollToBottom = true);
    void ReloadLogs();
    bool Show(bool show = true) override;

private:
    void InitUI();
    void OnClear(wxCommandEvent& event);
    void OnCopyAll(wxCommandEvent& event);
    void OnOpenLogDir(wxCommandEvent& event);
    void OnFilterChanged(wxCommandEvent& event);
    void OnAutoScrollToggled(wxCommandEvent& event);

    std::shared_ptr<ConfigManager> m_configManager;
    size_t m_listenerId{0};
    int m_filterLevel{-1}; // -1: 全部, 0: Debug, 1: Info, 2: Warning, 3: Error
    bool m_autoScroll{true};
    bool m_isDirty{true};
    ThemeBinder m_theme;
    I18nBinder m_i18n;

    // UI Elements
    wxPanel* m_headerPanel{nullptr};
    wxStaticBitmap* m_titleIcon{nullptr};
    wxStaticText* m_titleText{nullptr};
    CustomChoice* m_filterChoice{nullptr};
    CustomButton* m_autoScrollCheck{nullptr};
    CustomButton* m_clearBtn{nullptr};
    CustomButton* m_copyBtn{nullptr};
    CustomButton* m_openDirBtn{nullptr};

    wxPanel* m_cardContainer{nullptr};
    TextCtrl* m_logTextCtrl{nullptr};
    wxFont m_monoNormalFont;
    wxFont m_monoBoldFont;
};

} // namespace LinguaAlpaca::UI
