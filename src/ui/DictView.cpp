#pragma execution_character_set("utf-8")
#include "DictView.hpp"
#include "core/I18n.hpp"
#include "MainFrame.hpp"
#include "theme/IconManager.hpp"
#include "theme/Theme.hpp"
#include "core/WinTtsHelper.hpp"
#include "core/ClipboardHelper.hpp"
#include "core/dict/DictFormatter.hpp"
#include "core/SelectionService.hpp"

#include <wx/clipbrd.h>

namespace LinguaAlpaca::UI {

DictView::DictView(wxWindow* parent, std::shared_ptr<ModelManager> modelManager, wxWindowID id)
    : wxPanel(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_modelManager(std::move(modelManager)) {

    if (m_modelManager) {
        m_dictEngine = m_modelManager->GetDictEngine();
    }

    m_suggestTimer.SetOwner(this);
    Bind(wxEVT_TIMER, &DictView::OnSuggestTimer, this, m_suggestTimer.GetId());

    InitUI();
    RefreshDictList();
}

DictView::~DictView() {
    if (auto* svc = SelectionService::GetActiveService()) {
        if (m_rightResultCard) {
            svc->UnregisterAllowedWindow(m_rightResultCard);
        }
        if (m_definitionCtrl) {
            if (m_definitionCtrl->GetInnerCtrl()) {
                svc->UnregisterAllowedWindow(m_definitionCtrl->GetInnerCtrl());
            }
            svc->UnregisterAllowedWindow(m_definitionCtrl);
        }
    }
}

void DictView::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    m_mainSizer = new wxBoxSizer(wxVERTICAL);

    // ==========================================
    // 1. 顶部 Header 与 检索控制栏
    // ==========================================
    m_headerPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_headerPanel->SetBackgroundColour(palette.windowBg);

    wxBoxSizer* headerTopSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle titleBundle = IconManager::GetIconBundle(SVG::DICTIONARY, wxSize(24, 24), palette.accentPrimary);
    wxStaticBitmap* titleIcon = new wxStaticBitmap(m_headerPanel, wxID_ANY, titleBundle);

    m_titleText = new wxStaticText(m_headerPanel, wxID_ANY, TR("dict.title"));
    m_titleText->SetFont(ThemeFont::GetFont(FontRole::DisplayTitle));
    m_titleText->SetForegroundColour(palette.textPrimary);

    m_dictCountBadge = new StatusBadge(m_headerPanel);

    headerTopSizer->Add(titleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, Layout::TitleIconGap());
    headerTopSizer->Add(m_titleText, 0, wxALIGN_CENTER_VERTICAL);
    headerTopSizer->AddStretchSpacer(1);
    headerTopSizer->Add(m_dictCountBadge, 0, wxALIGN_CENTER_VERTICAL);

    // 搜索输入行
    wxBoxSizer* searchRowSizer = new wxBoxSizer(wxHORIZONTAL);

    // 词典切换下拉框 (30% 弹性权重，与下方 m_leftSuggestCard 同宽对齐)
    m_dictChoice = new CustomChoice(m_headerPanel, wxID_ANY, wxDefaultPosition, dip(120, 38));
    m_dictChoice->SetMinSize(dip(120, 38));
    m_dictChoice->Append(TR("dict.all_dicts"));
    m_dictChoice->SetSelection(0);
    m_dictChoice->Bind(wxEVT_CHOICE, &DictView::OnDictChoiceSelected, this);

    // 现代圆角搜索输入框（内嵌搜索图标与实时清除 x 按钮）
    m_searchBox = new CustomInputBox(m_headerPanel, wxID_ANY, L"", TR("dict.search_placeholder"), wxDefaultPosition, wxSize(-1, 38_dip));
    m_searchBox->SetPrefixIcon(SVG::BROWSE, dip(16, 16));
    m_searchBox->Bind(wxEVT_TEXT, &DictView::OnSearchTextChanged, this);
    m_searchBox->Bind(wxEVT_TEXT_ENTER, &DictView::OnSearchTextEnter, this);
    m_searchBox->SetOnClearCallback([this]() {
        wxCommandEvent dummy;
        OnClearClicked(dummy);
    });

    // 检索按钮
    m_searchBtn = new CustomButton(m_headerPanel, wxID_ANY, TR("dict.search_btn"), ButtonStyle::Primary, wxDefaultPosition, dip(96, 38));
    m_searchBtn->SetIcon(SVG::BROWSE, dip(16, 16), *wxWHITE);
    m_searchBtn->Bind(wxEVT_BUTTON, &DictView::OnSearchClicked, this);

    // 右侧搜索框与查询按钮编组 (70% 弹性权重，与下方 m_rightResultCard 对齐)
    wxBoxSizer* rightSearchSizer = new wxBoxSizer(wxHORIZONTAL);
    rightSearchSizer->Add(m_searchBox, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    rightSearchSizer->Add(m_searchBtn, 0, wxALIGN_CENTER_VERTICAL);

    searchRowSizer->Add(m_dictChoice, 30, wxEXPAND | wxRIGHT, Layout::CardGap());
    searchRowSizer->Add(rightSearchSizer, 70, wxEXPAND);

    // 标题行保持 PagePadding 水平内边距，搜索行与下方主内容区保持 ContentPadding 水平对齐
    wxBoxSizer* headerPanelSizer = new wxBoxSizer(wxVERTICAL);
    int titleInset = Layout::PagePadding() - Layout::ContentPadding();
    wxBoxSizer* headerTopWrapper = new wxBoxSizer(wxHORIZONTAL);
    headerTopWrapper->Add(headerTopSizer, 1, wxEXPAND | wxLEFT | wxRIGHT, titleInset);

    headerPanelSizer->AddSpacer(Layout::PagePadding());
    headerPanelSizer->Add(headerTopWrapper, 0, wxEXPAND | wxBOTTOM, 14_dip);
    headerPanelSizer->Add(searchRowSizer, 0, wxEXPAND | wxBOTTOM, Layout::PagePadding());
    m_headerPanel->SetSizer(headerPanelSizer);

    m_mainSizer->Add(m_headerPanel, 0, wxEXPAND | wxLEFT | wxRIGHT, Layout::ContentPadding());

    // ==========================================
    // 2. 主内容区 (分栏容器)
    // ==========================================
    m_mainContentPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_mainContentPanel->SetBackgroundColour(palette.windowBg);

    wxBoxSizer* contentRowSizer = new wxBoxSizer(wxHORIZONTAL);

    // 2.1 左侧候选联想词栏 (30% 弹性权重) - 圆角边框与定制滑动条
    m_leftSuggestCard = new wxPanel(m_mainContentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxFULL_REPAINT_ON_RESIZE);
    m_leftSuggestCard->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_leftSuggestCard->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        m_leftSuggestCard->Refresh();
        event.Skip();
    });
    m_leftSuggestCard->Bind(wxEVT_PAINT, [this](wxPaintEvent& WXUNUSED(event)) {
        wxAutoBufferedPaintDC dc(m_leftSuggestCard);
        wxSize size = m_leftSuggestCard->GetClientSize();
        if (size.x <= 0 || size.y <= 0)
            return;
        auto palette = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(palette.windowBg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (gc) {
            gc->SetBrush(gc->CreateBrush(wxBrush(palette.cardBg)));
            gc->SetPen(gc->CreatePen(wxPen(palette.cardBorder, 1.0)));
            gc->DrawRoundedRectangle(1, 1, size.x - 2, size.y - 2, 12.0_dip);
        }
    });

    wxBoxSizer* leftCardSizer = new wxBoxSizer(wxVERTICAL);

    // 建议栏顶部标题栏
    m_suggestHeaderBar = new wxPanel(m_leftSuggestCard, wxID_ANY, wxDefaultPosition, wxSize(-1, 32_dip), wxBORDER_NONE);
    m_suggestHeaderBar->SetBackgroundColour(palette.cardBg);

    wxBoxSizer* suggestHeaderSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle suggestIconBundle = IconManager::GetIconBundle(SVG::BROWSE, wxSize(16, 16), palette.accentPrimary);
    m_suggestIcon = new wxStaticBitmap(m_suggestHeaderBar, wxID_ANY, suggestIconBundle);

    m_suggestTitle = new wxStaticText(m_suggestHeaderBar, wxID_ANY, TR("dict.suggest_title"));
    m_suggestTitle->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_suggestTitle->SetForegroundColour(palette.textPrimary);
    m_suggestTitle->SetBackgroundColour(palette.cardBg);

    suggestHeaderSizer->Add(m_suggestIcon, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 4_dip);
    suggestHeaderSizer->Add(m_suggestTitle, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 8_dip);
    m_suggestHeaderBar->SetSizer(suggestHeaderSizer);

    m_suggestListBox = new SuggestListBox(m_leftSuggestCard, wxID_ANY);
    m_suggestListBox->Bind(wxEVT_LISTBOX, &DictView::OnSuggestSelected, this);

    wxBoxSizer* leftListHBox = new wxBoxSizer(wxHORIZONTAL);
    leftListHBox->AddSpacer(16_dip);
    leftListHBox->Add(m_suggestListBox, 1, wxEXPAND | wxRIGHT, 4_dip);

    leftCardSizer->Add(m_suggestHeaderBar, 0, wxEXPAND | wxALL, 16_dip);
    leftCardSizer->Add(leftListHBox, 1, wxEXPAND | wxBOTTOM, 12_dip);
    m_leftSuggestCard->SetSizer(leftCardSizer);

    // 2.2 右侧释义卡片 (70% 弹性权重) - 圆角边框卡片
    m_rightResultCard = new wxPanel(m_mainContentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxFULL_REPAINT_ON_RESIZE);
    m_rightResultCard->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_rightResultCard->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        m_rightResultCard->Refresh();
        event.Skip();
    });
    m_rightResultCard->Bind(wxEVT_PAINT, [this](wxPaintEvent& WXUNUSED(event)) {
        wxAutoBufferedPaintDC dc(m_rightResultCard);
        wxSize size = m_rightResultCard->GetClientSize();
        if (size.x <= 0 || size.y <= 0)
            return;
        auto palette = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(palette.windowBg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (gc) {
            gc->SetBrush(gc->CreateBrush(wxBrush(palette.cardBg)));
            gc->SetPen(gc->CreatePen(wxPen(palette.cardBorder, 1.0)));
            gc->DrawRoundedRectangle(1, 1, size.x - 2, size.y - 2, 12.0_dip);
        }
    });

    wxBoxSizer* rightCardSizer = new wxBoxSizer(wxVERTICAL);

    // 单词标题与操作栏
    m_wordHeaderBar = new wxPanel(m_rightResultCard, wxID_ANY, wxDefaultPosition, wxSize(-1, 38_dip), wxBORDER_NONE);
    m_wordHeaderBar->SetBackgroundColour(palette.cardBg);

    wxBoxSizer* wordHeaderSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle resultIconBundle = IconManager::GetIconBundle(SVG::TEXT, wxSize(16, 16), palette.accentPrimary);
    m_resultIcon = new wxStaticBitmap(m_wordHeaderBar, wxID_ANY, resultIconBundle);

    m_headwordText = new wxStaticText(m_wordHeaderBar, wxID_ANY, TR("dict.headword_placeholder"));
    m_headwordText->SetFont(ThemeFont::MakeFont(16, wxFONTWEIGHT_BOLD));
    m_headwordText->SetForegroundColour(palette.textPrimary);
    m_headwordText->SetBackgroundColour(palette.cardBg);

    m_phoneticText = new wxStaticText(m_wordHeaderBar, wxID_ANY, L"");
    m_phoneticText->SetFont(ThemeFont::MakeFont(13, wxFONTWEIGHT_NORMAL, true, "Lucida Sans Unicode"));
    m_phoneticText->SetForegroundColour(palette.accentPrimary);
    m_phoneticText->SetBackgroundColour(palette.cardBg);

    m_speakBtn = new CustomButton(m_wordHeaderBar, wxID_ANY, TR("dict.speak_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(82, 30));
    m_speakBtn->SetIcon(SVG::SPEAKER, dip(14, 14));
    m_speakBtn->Bind(wxEVT_BUTTON, &DictView::OnSpeakClicked, this);
    m_speakBtn->Hide();

    m_copyBtn = new CustomButton(m_wordHeaderBar, wxID_ANY, TR("dict.copy_def_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(112, 30));
    m_copyBtn->SetIcon(SVG::COPY, dip(14, 14));
    m_copyBtn->Bind(wxEVT_BUTTON, &DictView::OnCopyClicked, this);
    m_copyBtn->Hide();

    wordHeaderSizer->Add(m_resultIcon, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 4_dip);
    wordHeaderSizer->Add(m_headwordText, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 8_dip);
    wordHeaderSizer->Add(m_phoneticText, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 10_dip);
    wordHeaderSizer->Add(m_speakBtn, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 10_dip);
    wordHeaderSizer->AddStretchSpacer(1);
    wordHeaderSizer->Add(m_copyBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);
    m_wordHeaderBar->SetSizer(wordHeaderSizer);

    // 释义内容文本展示框 (启用 wxTE_RICH2 支持富文本样式)
    m_definitionCtrl = new TextCtrl(m_rightResultCard, wxID_ANY, L"", wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE | wxTE_READONLY | wxBORDER_NONE | wxTE_RICH2);
    m_definitionCtrl->SetFont(ThemeFont::MakeFont(11));
    m_definitionCtrl->SetBackgroundColour(palette.cardBg);
    m_definitionCtrl->SetForegroundColour(palette.textPrimary);

    if (auto* svc = SelectionService::GetActiveService()) {
        svc->RegisterAllowedWindow(m_rightResultCard);
        svc->RegisterAllowedWindow(m_definitionCtrl);
        if (m_definitionCtrl->GetInnerCtrl()) {
            svc->RegisterAllowedWindow(m_definitionCtrl->GetInnerCtrl());
        }
    }

    wxBoxSizer* rightDefHBox = new wxBoxSizer(wxHORIZONTAL);
    rightDefHBox->AddSpacer(16_dip);
    rightDefHBox->Add(m_definitionCtrl, 1, wxEXPAND | wxRIGHT, 4_dip);

    rightCardSizer->Add(m_wordHeaderBar, 0, wxEXPAND | wxALL, 16_dip);
    rightCardSizer->Add(rightDefHBox, 1, wxEXPAND | wxBOTTOM, 12_dip);
    m_rightResultCard->SetSizer(rightCardSizer);

    // 2.3 空状态/引导面板
    m_emptyStateCard = new wxPanel(m_mainContentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_emptyStateCard->SetBackgroundColour(palette.cardBg);

    wxBoxSizer* emptySizer = new wxBoxSizer(wxVERTICAL);
    wxBitmapBundle emptyBundle = IconManager::GetIconBundle(SVG::DICTIONARY, wxSize(48, 48), palette.textSecondary);
    m_emptyIcon = new wxStaticBitmap(m_emptyStateCard, wxID_ANY, emptyBundle);

    m_emptyTitle = new wxStaticText(m_emptyStateCard, wxID_ANY, TR("dict.welcome_title"));
    m_emptyTitle->SetFont(ThemeFont::GetFont(FontRole::SectionTitle));
    m_emptyTitle->SetForegroundColour(palette.textPrimary);

    m_emptyDesc = new wxStaticText(m_emptyStateCard, wxID_ANY, TR("dict.welcome_desc"));
    m_emptyDesc->SetFont(ThemeFont::GetFont(FontRole::Body));
    m_emptyDesc->SetForegroundColour(palette.textSecondary);

    m_goToSettingsBtn = new CustomButton(m_emptyStateCard, wxID_ANY, TR("dict.go_settings_btn"), ButtonStyle::Primary, wxDefaultPosition, dip(176, 38));
    m_goToSettingsBtn->SetIcon(SVG::SETTINGS, dip(16, 16), *wxWHITE);
    m_goToSettingsBtn->Bind(wxEVT_BUTTON, &DictView::OnGoToSettingsClicked, this);

    emptySizer->AddStretchSpacer(1);
    emptySizer->Add(m_emptyIcon, 0, wxALIGN_CENTER | wxBOTTOM, 16_dip);
    emptySizer->Add(m_emptyTitle, 0, wxALIGN_CENTER | wxBOTTOM, 10_dip);
    emptySizer->Add(m_emptyDesc, 0, wxALIGN_CENTER | wxBOTTOM, 20_dip);
    emptySizer->Add(m_goToSettingsBtn, 0, wxALIGN_CENTER);
    emptySizer->AddStretchSpacer(1);
    m_emptyStateCard->SetSizer(emptySizer);

    contentRowSizer->Add(m_leftSuggestCard, 30, wxEXPAND | wxRIGHT, Layout::CardGap());
    contentRowSizer->Add(m_rightResultCard, 70, wxEXPAND);
    contentRowSizer->Add(m_emptyStateCard, 100, wxEXPAND);
    m_emptyStateCard->Hide();

    m_mainContentPanel->SetSizer(contentRowSizer);
    m_mainSizer->Add(m_mainContentPanel, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    m_theme.BindBg(BgRole::Window, false, m_headerPanel, m_mainContentPanel);
    m_theme.BindBg(BgRole::Card, true, m_leftSuggestCard, m_suggestHeaderBar, m_rightResultCard, m_wordHeaderBar);
    m_theme.BindBg(BgRole::Card, false, m_emptyStateCard);
    m_theme.BindText(TextRole::Primary, m_titleText, m_emptyTitle);
    m_theme.BindText(TextRole::Secondary, m_emptyDesc);
    m_theme.BindTextBg(TextRole::Primary, BgRole::Card, true, m_suggestTitle, m_headwordText);
    m_theme.BindTextBg(TextRole::Accent, BgRole::Card, true, m_phoneticText);
    m_theme.BindTextBg(TextRole::Primary, BgRole::Card, false, m_definitionCtrl);
    m_theme.BindIcon(m_suggestIcon, SVG::BROWSE, wxSize(16, 16));
    m_theme.BindIcon(m_resultIcon, SVG::TEXT, wxSize(16, 16));

    m_i18n.BindLabel(m_titleText, "dict.title");
    m_i18n.BindHint(m_searchBox, "dict.search_placeholder");
    m_i18n.BindLabel(m_searchBtn, "dict.search_btn");
    m_i18n.BindLabel(m_suggestTitle, "dict.suggest_title");
    m_i18n.BindLabel(m_speakBtn, "dict.speak_btn");
    m_i18n.BindLabel(m_copyBtn, "dict.copy_def_btn");
    m_i18n.BindLabel(m_goToSettingsBtn, "dict.go_settings_btn");
    m_i18n.BindAction([this]() {
        RefreshDictList();
        if (!m_currentWord.empty() && m_lastSearchResults.empty() && m_definitionCtrl) {
            m_definitionCtrl->SetValue(TR("dict.not_found"));
        }
    });

    SetSizer(m_mainSizer);
    Layout();
}

void DictView::RefreshDictList() {
    if (!m_dictEngine)
        return;

    m_cachedDictInfos = m_dictEngine->GetLoadedDictionaries();
    size_t count = m_cachedDictInfos.size();
    size_t totalWords = m_dictEngine->GetTotalWordCount();

    if (count == 0) {
        m_dictCountBadge->SetStatus(ServerHealthState::Unconfigured, TR("dict.badge.none"));
    } else {
        m_dictCountBadge->SetStatus(ServerHealthState::Ready, TR_FMT("dict.badge.loaded", count, totalWords));
    }

    // 刷新下拉框选项
    int prevSel = m_dictChoice->GetSelection();
    m_dictChoice->Clear();
    m_dictChoice->Append(TR("dict.all_dicts"));
    for (const auto& dict : m_cachedDictInfos) {
        wxString name = wxString::FromUTF8(dict.bookName);
        if (dict.wordCount > 0) {
            name += TR_FMT("dict.word_count_suffix", dict.wordCount);
        }
        m_dictChoice->Append(name);
    }
    if (prevSel >= 0 && prevSel < static_cast<int>(m_dictChoice->GetCount())) {
        m_dictChoice->SetSelection(prevSel);
    } else {
        m_dictChoice->SetSelection(0);
        m_currentSelectedDictId.clear();
    }

    UpdateEmptyStateView(count > 0, !m_currentWord.empty(), m_definitionCtrl && !m_definitionCtrl->GetValue().empty());
}

void DictView::SearchWord(const wxString& word) {
    if (m_searchBox) {
        m_searchBox->SetValue(word);
    }
    DoSearch(word.ToUTF8().data());
}

void DictView::OnSearchClicked(wxCommandEvent& WXUNUSED(event)) {
    if (!m_searchBox)
        return;
    wxString word = m_searchBox->GetValue().Trim(true).Trim(false);
    if (!word.IsEmpty()) {
        DoSearch(word.ToUTF8().data());
    }
}

void DictView::OnSearchTextEnter(wxCommandEvent& WXUNUSED(event)) {
    if (!m_searchBox)
        return;
    wxString word = m_searchBox->GetValue().Trim(true).Trim(false);
    if (!word.IsEmpty()) {
        DoSearch(word.ToUTF8().data());
    }
}

void DictView::OnSearchTextChanged(wxCommandEvent& WXUNUSED(event)) {
    if (!m_searchBox)
        return;
    // 延迟 200ms 触发联想词检索，避免按键频繁二分
    m_suggestTimer.StartOnce(200);
}

void DictView::OnSuggestTimer(wxTimerEvent& WXUNUSED(event)) {
    if (!m_searchBox || !m_dictEngine || !m_suggestListBox)
        return;

    std::string prefix = m_searchBox->GetValue().Trim(true).Trim(false).ToUTF8().data();
    if (prefix.empty()) {
        m_suggestListBox->Clear();
        return;
    }

    auto suggestions = m_dictEngine->GetSuggestions(prefix, 40, m_currentSelectedDictId);
    m_suggestListBox->SetItems(suggestions);
}

void DictView::OnSuggestSelected(wxCommandEvent& event) {
    int sel = event.GetSelection();
    if (sel != wxNOT_FOUND && m_suggestListBox) {
        wxString word = m_suggestListBox->GetString(sel);
        if (m_searchBox) {
            m_searchBox->ChangeValue(word);
        }
        DoSearch(word.ToUTF8().data());
    }
}

void DictView::OnDictChoiceSelected(wxCommandEvent& event) {
    int sel = event.GetSelection();
    if (sel <= 0) {
        m_currentSelectedDictId.clear();
    } else {
        size_t idx = static_cast<size_t>(sel - 1);
        if (idx < m_cachedDictInfos.size()) {
            m_currentSelectedDictId = m_cachedDictInfos[idx].id;
        }
    }

    if (!m_currentWord.empty()) {
        DoSearch(m_currentWord);
    }
}

void DictView::OnClearClicked(wxCommandEvent& WXUNUSED(event)) {
    if (m_searchBox)
        m_searchBox->Clear();
    if (m_suggestListBox)
        m_suggestListBox->Clear();
    if (m_definitionCtrl)
        m_definitionCtrl->Clear();
    if (m_headwordText)
        m_headwordText->SetLabel(L"");
    if (m_phoneticText)
        m_phoneticText->SetLabel(L"");
    if (m_speakBtn)
        m_speakBtn->Hide();
    if (m_copyBtn)
        m_copyBtn->Hide();
    m_currentWord.clear();
    m_lastSearchResults.clear();

    UpdateEmptyStateView(m_dictEngine && m_dictEngine->HasDictionaries(), false, false);
}

void DictView::OnSpeakClicked(wxCommandEvent& WXUNUSED(event)) {
    if (!m_currentWord.empty()) {
        WinTtsHelper::GetInstance().Speak(m_currentWord);
    }
}

void DictView::OnCopyClicked(wxCommandEvent& WXUNUSED(event)) {
    if (m_definitionCtrl) {
        wxString content = m_headwordText->GetLabel();
        if (!m_phoneticText->GetLabel().IsEmpty()) {
            content += " " + m_phoneticText->GetLabel();
        }
        content += "\n\n" + m_definitionCtrl->GetValue();
        ClipboardHelper::SetClipboardText(content.ToUTF8().data());
    }
}

void DictView::OnGoToSettingsClicked(wxCommandEvent& WXUNUSED(event)) {
    wxWindow* p = GetParent();
    while (p) {
        MainFrame* frame = dynamic_cast<MainFrame*>(p);
        if (frame) {
            frame->NavigateToSettings();
            break;
        }
        p = p->GetParent();
    }
}

void DictView::DoSearch(const std::string& word) {
    if (!m_dictEngine || word.empty())
        return;
    m_currentWord = word;

    auto results = m_dictEngine->Lookup(word, m_currentSelectedDictId);
    m_lastSearchResults = results;

    if (results.empty()) {
        m_headwordText->SetLabel(wxString::FromUTF8(word));
        m_phoneticText->SetLabel(L"");
        m_speakBtn->Hide();
        m_copyBtn->Hide();
        m_definitionCtrl->SetValue(TR("dict.not_found"));
        UpdateEmptyStateView(m_dictEngine->HasDictionaries(), true, false);
        return;
    }

    // 提取第一个有效的音标
    std::string phonetic;
    for (const auto& r : results) {
        if (!r.phonetic.empty()) {
            phonetic = r.phonetic;
            break;
        }
    }

    m_headwordText->SetLabel(wxString::FromUTF8(results.front().word));
    if (!phonetic.empty()) {
        m_phoneticText->SetLabel(wxString::FromUTF8(phonetic));
    } else {
        m_phoneticText->SetLabel(L"");
    }

    m_speakBtn->Show();
    m_copyBtn->Show();

    // 结构化富文本分词典释义渲染
    RenderRichDictionaryResults(results);

    m_wordHeaderBar->Layout();
    m_rightResultCard->Layout();

    UpdateEmptyStateView(true, true, true);
}

void DictView::RenderRichDictionaryResults(const std::vector<DictSearchResult>& results) {
    if (!m_definitionCtrl)
        return;
    wxTextCtrl* inner = m_definitionCtrl->GetInnerCtrl();
    if (!inner)
        return;

    inner->Freeze();
    inner->Clear();
    m_definitionCtrl->SanitizeNativeTextAttributes();

    auto palette = ThemeColors::GetCurrentPalette();

    // 字体规范定义 (高DPI适配，层级清晰，字号适度加大提升阅读舒适度)
    wxFont defaultFont = ThemeFont::MakeFont(11, wxFONTWEIGHT_NORMAL);
    wxFont dictHeaderFont = ThemeFont::MakeFont(12, wxFONTWEIGHT_BOLD);
    wxFont posFont = ThemeFont::MakeFont(10, wxFONTWEIGHT_BOLD);
    wxFont numFont = ThemeFont::MakeFont(11, wxFONTWEIGHT_BOLD);
    wxFont phoneticFont = ThemeFont::MakeFont(11, wxFONTWEIGHT_NORMAL, true, "Lucida Sans Unicode");
    wxFont exampleFont = ThemeFont::MakeFont(11, wxFONTWEIGHT_NORMAL);
    wxFont tagFont = ThemeFont::MakeFont(10, wxFONTWEIGHT_BOLD);
    wxFont dividerFont = ThemeFont::GetFont(FontRole::Caption);

    // 样式属性定义：针对各类语义元素应用专属的前景色与字重 (无背景色，保持干净通透的纯文本底色)
    // 1. 普通释义正文
    wxTextAttr defaultAttr(palette.textPrimary, wxNullColour, defaultFont);

    // 2. 词典来源标头 (主强调色大字加粗)
    wxTextAttr dictHeaderAttr(palette.accentPrimary, wxNullColour, dictHeaderFont);

    // 3. 词性 (高亮色加粗)
    wxTextAttr posAttr(palette.accentHover, wxNullColour, posFont);

    // 4. 编号列表项 (强调色加粗)
    wxTextAttr numAttr(palette.accentPrimary, wxNullColour, numFont);

    // 5. 词典音标 (雅致翡翠绿倾斜)
    wxTextAttr phoneticAttr(palette.accentGreen, wxNullColour, phoneticFont);

    // 6. 例句与双语注释 (次级文字色)
    wxTextAttr exampleAttr(palette.textSecondary, wxNullColour, exampleFont);

    // 7. 版块标签 (如【例】【用法】【短语】)
    wxTextAttr tagAttr(palette.accentPrimary, wxNullColour, tagFont);

    // 8. 词典间高雅分割线
    wxTextAttr dividerAttr(palette.cardBorderActive, wxNullColour, dividerFont);

    auto getStyleAttr = [&](DictTextStyle style) -> const wxTextAttr& {
        switch (style) {
        case DictTextStyle::DictHeader:
            return dictHeaderAttr;
        case DictTextStyle::Phonetic:
            return phoneticAttr;
        case DictTextStyle::PartOfSpeech:
            return posAttr;
        case DictTextStyle::Tag:
            return tagAttr;
        case DictTextStyle::Example:
            return exampleAttr;
        case DictTextStyle::NumberedItem:
            return numAttr;
        case DictTextStyle::Divider:
            return dividerAttr;
        case DictTextStyle::Default:
        default:
            return defaultAttr;
        }
    };

    auto segments = DictFormatter::BuildRichTextSegments(results);
    for (const auto& seg : segments) {
        inner->SetDefaultStyle(getStyleAttr(seg.style));
        inner->AppendText(wxString::FromUTF8(seg.text));
    }

    inner->Thaw();
    m_definitionCtrl->SanitizeNativeTextAttributes();
    m_definitionCtrl->ScrollToLine(0);
}

void DictView::UpdateEmptyStateView(bool hasDictionaries, bool hasSearched, bool hasResults) {
    if (!hasDictionaries) {
        m_leftSuggestCard->Hide();
        m_rightResultCard->Hide();
        m_emptyStateCard->Show();
        m_emptyTitle->SetLabel(TR("dict.empty_title"));
        m_emptyDesc->SetLabel(TR("dict.empty_desc"));
        m_goToSettingsBtn->Show();
    } else if (!hasSearched) {
        m_leftSuggestCard->Show();
        m_rightResultCard->Show();
        m_emptyStateCard->Hide();
        m_headwordText->SetLabel(TR("dict.headword_placeholder"));
        m_phoneticText->SetLabel(L"");
        m_speakBtn->Hide();
        m_copyBtn->Hide();
        m_definitionCtrl->SetValue(TR("dict.idle_hint"));
    } else {
        m_leftSuggestCard->Show();
        m_rightResultCard->Show();
        m_emptyStateCard->Hide();
    }
    m_mainContentPanel->Layout();
}

void DictView::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    m_theme.Apply(this, palette);

    if (m_definitionCtrl && !m_lastSearchResults.empty()) {
        RenderRichDictionaryResults(m_lastSearchResults);
    }

    Refresh();
}

void DictView::ApplyLanguage() {
    m_i18n.Apply(this);
    if (m_headerPanel) {
        m_headerPanel->Layout();
        m_headerPanel->Refresh();
    }
    if (m_wordHeaderBar) {
        m_wordHeaderBar->Layout();
    }
}

} // namespace LinguaAlpaca::UI
