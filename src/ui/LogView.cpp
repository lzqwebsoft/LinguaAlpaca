#include "LogView.hpp"
#include "core/I18n.hpp"
#include "core/ClipboardHelper.hpp"
#include "theme/Theme.hpp"
#include "theme/IconManager.hpp"
#include "theme/PlatformThemeHelper.hpp"
#include <wx/clipbrd.h>
#include <wx/dcbuffer.h>
#include <wx/filename.h>
#include <wx/graphics.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>

namespace LinguaAlpaca::UI {

LogView::LogView(wxWindow* parent, std::shared_ptr<ConfigManager> configManager, wxWindowID id)
    : wxPanel(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_configManager(std::move(configManager)) {
    InitUI();

    // 订阅 Logger 的实时日志通知 (使用 BindUi 自动跨线程安全调度)
    m_listenerId = Logger::GetInstance().AddListener(BindUi([this](const LogMessage& msg) {
        if (!m_logTextCtrl)
            return;
        AppendLogMessage(msg);
    }));

    // 初始状态标记为脏，延迟到首次切换到该面板 Show() 时才拉取日志，杜绝启动和后台高开销排版
    m_isDirty = true;
}

LogView::~LogView() {
    if (m_listenerId != 0) {
        Logger::GetInstance().RemoveListener(m_listenerId);
        m_listenerId = 0;
    }
}

bool LogView::Show(bool show) {
    bool result = wxPanel::Show(show);
    if (show && m_isDirty) {
        ReloadLogs();
    }
    return result;
}

void LogView::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

    // 1. 顶部操作工具栏 Panel
    m_headerPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_headerPanel->SetBackgroundColour(palette.windowBg);
    wxBoxSizer* headerSizer = new wxBoxSizer(wxHORIZONTAL);

    // 标题与图标
    wxBitmapBundle logIconBundle = IconManager::GetIconBundle(SVG::LOG, wxSize(20, 20), palette.accentPrimary);
    m_titleIcon = new wxStaticBitmap(m_headerPanel, wxID_ANY, logIconBundle);

    m_titleText = new wxStaticText(m_headerPanel, wxID_ANY, TR("log.title"));
    m_titleText->SetFont(ThemeFont::GetFont(FontRole::SectionTitle));
    m_titleText->SetForegroundColour(palette.textPrimary);

    headerSizer->Add(m_titleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, Layout::TitleIconGap());
    headerSizer->Add(m_titleText, 0, wxALIGN_CENTER_VERTICAL);
    headerSizer->AddStretchSpacer(1);

    // 过滤等级 Choice
    wxArrayString levels;
    levels.Add(TR("log.filter.all"));
    levels.Add(L"DEBUG");
    levels.Add(L"INFO");
    levels.Add(L"WARN");
    levels.Add(L"ERROR");

    wxStaticText* filterLabel = new wxStaticText(m_headerPanel, wxID_ANY, TR("log.filter.label"));
    filterLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    filterLabel->SetForegroundColour(palette.textSecondary);

    m_filterChoice = new CustomChoice(m_headerPanel, wxID_ANY, wxDefaultPosition, dip(110, 28), levels);
    m_filterChoice->SetSelection(0);

    wxBoxSizer* filterSizer = new wxBoxSizer(wxHORIZONTAL);
    filterSizer->Add(filterLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);
    filterSizer->Add(m_filterChoice, 0, wxALIGN_CENTER_VERTICAL);

    // 自动滚动 Checkbox
    m_autoScrollCheck = new CustomButton(m_headerPanel, wxID_ANY, TR("log.auto_scroll"), ButtonStyle::CheckBox);
    m_autoScrollCheck->SetValue(true);
    m_autoScrollCheck->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_autoScrollCheck->SetForegroundColour(palette.textPrimary);

    // 功能按钮
    m_clearBtn = new CustomButton(m_headerPanel, wxID_ANY, TR("common.clear"), ButtonStyle::Secondary, wxDefaultPosition, dip(72, 28));
    m_copyBtn = new CustomButton(m_headerPanel, wxID_ANY, TR("log.copy_all"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 28));
    m_openDirBtn = new CustomButton(m_headerPanel, wxID_ANY, TR("log.open_dir"), ButtonStyle::Secondary, wxDefaultPosition, dip(120, 28));

    m_i18n.BindLabel(m_titleText, "log.title");
    m_i18n.BindLabel(filterLabel, "log.filter.label");
    m_i18n.BindCustom(m_filterChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("log.filter.all"));
        c->Append(L"DEBUG");
        c->Append(L"INFO");
        c->Append(L"WARN");
        c->Append(L"ERROR");
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindLabel(m_autoScrollCheck, "log.auto_scroll");
    m_i18n.BindLabel(m_clearBtn, "common.clear");
    m_i18n.BindLabel(m_copyBtn, "log.copy_all");
    m_i18n.BindLabel(m_openDirBtn, "log.open_dir");

    headerSizer->Add(filterSizer, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);
    headerSizer->Add(m_autoScrollCheck, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);
    headerSizer->Add(m_clearBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_copyBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_openDirBtn, 0, wxALIGN_CENTER_VERTICAL);

    m_headerPanel->SetSizer(headerSizer);
    mainSizer->Add(m_headerPanel, 0, wxEXPAND | wxALL, Layout::PagePadding());

    // 2. 日志内容卡片 Panel (参考 CardPanel 绘制圆角与边框)
    m_cardContainer = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxFULL_REPAINT_ON_RESIZE);
    m_cardContainer->SetBackgroundStyle(wxBG_STYLE_PAINT);

    m_cardContainer->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        m_cardContainer->Refresh();
        event.Skip();
    });
    m_cardContainer->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_cardContainer);
        wxSize size = m_cardContainer->GetClientSize();
        if (size.x <= 0 || size.y <= 0)
            return;

        auto palette = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(palette.windowBg));
        dc.Clear();

        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc)
            return;

        // 绘制圆角卡片背景与边框
        double radius = 12.0_dip;
        gc->SetBrush(gc->CreateBrush(wxBrush(palette.cardBg)));
        gc->SetPen(gc->CreatePen(wxPen(palette.cardBorder, 1.0)));
        gc->DrawRoundedRectangle(1, 1, size.x - 2, size.y - 2, radius);
    });

    wxBoxSizer* cardSizer = new wxBoxSizer(wxVERTICAL);

    long textStyle = wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2 | wxBORDER_NONE;
    m_logTextCtrl = new TextCtrl(m_cardContainer, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, textStyle);

    m_monoNormalFont = ThemeFont::GetFont(FontRole::Code);
    m_monoBoldFont = ThemeFont::GetFont(FontRole::Code, true);
    m_logTextCtrl->SetFont(m_monoNormalFont);
    m_logTextCtrl->SetBackgroundColour(palette.cardBg);
    m_logTextCtrl->SetForegroundColour(palette.textPrimary);

    wxBoxSizer* textHBox = new wxBoxSizer(wxHORIZONTAL);
    textHBox->AddSpacer(8_dip);
    textHBox->Add(m_logTextCtrl, 1, wxEXPAND | wxRIGHT, 4_dip);

    cardSizer->Add(textHBox, 1, wxEXPAND | wxTOP | wxBOTTOM, 8_dip);
    m_cardContainer->SetSizer(cardSizer);

    mainSizer->Add(m_cardContainer, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    m_theme.BindBg(BgRole::Window, false, m_headerPanel);
    m_theme.BindBg(BgRole::Window, true, m_cardContainer);
    m_theme.BindIcon(m_titleIcon, SVG::LOG, wxSize(20, 20));
    m_theme.BindText(TextRole::Primary, m_titleText);
    m_theme.BindTextBg(TextRole::Primary, BgRole::Card, false, m_logTextCtrl);

    SetSizer(mainSizer);
    Layout();

    // 事件绑定
    m_clearBtn->Bind(wxEVT_BUTTON, &LogView::OnClear, this);
    m_copyBtn->Bind(wxEVT_BUTTON, &LogView::OnCopyAll, this);
    m_openDirBtn->Bind(wxEVT_BUTTON, &LogView::OnOpenLogDir, this);
    m_filterChoice->Bind(wxEVT_CHOICE, &LogView::OnFilterChanged, this);
    m_autoScrollCheck->Bind(wxEVT_CHECKBOX, &LogView::OnAutoScrollToggled, this);
}

void LogView::AppendLogMessage(const LogMessage& msg, bool scrollToBottom) {
    // 隐藏状态下不碰 UI 控件，避免后台无意义的排版与事件循环阻塞
    if (!IsShown()) {
        m_isDirty = true;
        return;
    }

    if (!m_logTextCtrl)
        return;

    // 过滤逻辑
    if (m_filterLevel >= 0) {
        if (static_cast<int>(msg.level) != m_filterLevel) {
            return;
        }
    }

    // 限制最大行数（防止 CoreText 无界增长造成排版卡顿，限制为 800 行）
    if (m_logTextCtrl->GetNumberOfLines() > 800) {
        ReloadLogs();
        return;
    }

    auto palette = ThemeColors::GetCurrentPalette();
    wxColour levelCol = palette.GetLogLevelColour(msg.level);

    wxTextAttr attr(levelCol, wxNullColour);
    bool isBold = (msg.level == LogLevel::Error || msg.level == LogLevel::Warning);
    attr.SetFont(isBold ? m_monoBoldFont : m_monoNormalFont);
    m_logTextCtrl->SetDefaultStyle(attr);

    wxString line = wxString::FromUTF8(msg.FormattedString() + "\n");
    m_logTextCtrl->AppendText(line);

    if (scrollToBottom && m_autoScroll) {
        m_logTextCtrl->ShowPosition(m_logTextCtrl->GetLastPosition());
    }
}

void LogView::ReloadLogs() {
    if (!m_logTextCtrl)
        return;

    m_isDirty = false;

    // 锁定控件重绘，批量处理完后一次性刷新
    m_logTextCtrl->Freeze();
    m_logTextCtrl->Clear();

    auto palette = ThemeColors::GetCurrentPalette();
    auto history = Logger::GetInstance().GetRecentLogs(250);

    // 将连续相同等级的日志合并为批次追加，将数百次 Cocoa 文本排版调用降低为极少数批次
    struct LogBatch {
        LogLevel level;
        wxString text;
    };
    std::vector<LogBatch> batches;
    batches.reserve(32);

    for (const auto& msg : history) {
        if (m_filterLevel >= 0 && static_cast<int>(msg.level) != m_filterLevel) {
            continue;
        }

        wxString line = wxString::FromUTF8(msg.FormattedString() + "\n");
        if (!batches.empty() && batches.back().level == msg.level) {
            batches.back().text.Append(line);
        } else {
            batches.push_back({msg.level, std::move(line)});
        }
    }

    for (const auto& b : batches) {
        wxColour levelCol = palette.GetLogLevelColour(b.level);
        wxTextAttr attr(levelCol, wxNullColour);
        bool isBold = (b.level == LogLevel::Error || b.level == LogLevel::Warning);
        attr.SetFont(isBold ? m_monoBoldFont : m_monoNormalFont);
        m_logTextCtrl->SetDefaultStyle(attr);
        m_logTextCtrl->AppendText(b.text);
    }

    m_logTextCtrl->Thaw();

    if (m_autoScroll) {
        m_logTextCtrl->ShowPosition(m_logTextCtrl->GetLastPosition());
    }
}

void LogView::OnClear(wxCommandEvent& WXUNUSED(event)) {
    Logger::GetInstance().ClearLogs();
    if (m_logTextCtrl) {
        m_logTextCtrl->Clear();
    }
}

void LogView::OnCopyAll(wxCommandEvent& WXUNUSED(event)) {
    if (!m_logTextCtrl)
        return;
    wxString text = m_logTextCtrl->GetValue();
    if (text.IsEmpty())
        return;

    ClipboardHelper::SetClipboardText(text.ToUTF8().data());
}

void LogView::OnOpenLogDir(wxCommandEvent& WXUNUSED(event)) {
    std::string logDir = ConfigManager::GetDefaultLogDir();
    wxString dirPath = wxString::FromUTF8(logDir);
    if (!wxDirExists(dirPath)) {
        wxFileName::Mkdir(dirPath, 0777, wxPATH_MKDIR_FULL);
    }
    wxLaunchDefaultApplication(dirPath);
}

void LogView::OnFilterChanged(wxCommandEvent& event) {
    int sel = event.GetSelection();
    if (sel == 0) {
        m_filterLevel = -1; // 全部
    } else {
        m_filterLevel = sel - 1; // 0: Debug, 1: Info, 2: Warning, 3: Error
    }
    ReloadLogs();
}

void LogView::OnAutoScrollToggled(wxCommandEvent& event) {
    m_autoScroll = event.IsChecked();
    if (m_autoScroll && m_logTextCtrl) {
        m_logTextCtrl->ShowPosition(m_logTextCtrl->GetLastPosition());
    }
}

void LogView::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    m_theme.Apply(this, palette);

    if (IsShown()) {
        ReloadLogs();
    } else {
        m_isDirty = true;
    }
    Refresh();
}

void LogView::ApplyLanguage() {
    m_i18n.Apply(this);
    if (m_headerPanel) {
        m_headerPanel->Layout();
        m_headerPanel->Refresh();
    }
}

} // namespace LinguaAlpaca::UI
