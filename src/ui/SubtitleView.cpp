#pragma execution_character_set("utf-8")
#include "SubtitleView.hpp"

#include "core/ClipboardHelper.hpp"
#include "core/I18n.hpp"
#include "core/audio/AudioCaptureService.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"
#include "engine/SileroVadEngine.hpp"
#include "theme/AppIcons.hpp"
#include "theme/IconManager.hpp"
#include "theme/Layout.hpp"
#include "theme/Theme.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <wx/dcbuffer.h>
#include <wx/dnd.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/graphics.h>

namespace LinguaAlpaca::UI {

namespace {

std::string FormatSrtTimeMs(int64_t totalMs) {
    if (totalMs < 0) totalMs = 0;
    int64_t ms = totalMs % 1000;
    int64_t totalSeconds = totalMs / 1000;
    int h = static_cast<int>(totalSeconds / 3600);
    int m = static_cast<int>((totalSeconds % 3600) / 60);
    int s = static_cast<int>(totalSeconds % 60);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d,%03d", h, m, s, static_cast<int>(ms));
    return buf;
}

class SubtitleFileDropTarget : public wxFileDropTarget {
public:
    explicit SubtitleFileDropTarget(SubtitleView* owner) : m_owner(owner) {}
    bool OnDropFiles(wxCoord, wxCoord, const wxArrayString& filenames) override {
        if (m_owner && !filenames.IsEmpty()) {
            m_owner->LoadDroppedAudioFile(filenames[0]);
            return true;
        }
        return false;
    }
private:
    SubtitleView* m_owner{nullptr};
};

} // namespace

SubtitleView::SubtitleView(wxWindow* parent,
                           std::shared_ptr<ModelManager> modelManager,
                           wxWindowID id)
    : wxPanel(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_modelManager(std::move(modelManager)) {
    if (m_modelManager) {
        m_subtitleService = m_modelManager->GetLiveSubtitleService();
    }
    m_audioPlayer = std::make_unique<AudioPlayerService>();

    InitUI();
    LoadSavedPrefs();
    UpdateBadges();

    if (m_subtitleService) {
        m_subListenerId = m_subtitleService->AddSubtitleListener(
            BindUi([this](const SubtitleSegment& seg) {
                HandleSubtitleSegment(seg);
            }));
        m_levelListenerId = m_subtitleService->AddLevelListener(
            BindUi([this](float level) {
                m_currentRmsLevel = level;
                if (m_levelMeterPanel && IsShown()) {
                    m_levelMeterPanel->Refresh(false);
                }
            }));
        m_stateListenerId = m_subtitleService->AddStateListener(
            BindUi([this](bool running, const std::string& statusMsg) {
                m_isRunning = running;
                UpdateRunButtonState(running);
                if (m_statusText && !statusMsg.empty()) {
                    m_statusText->SetLabel(wxString::FromUTF8(statusMsg));
                }
                if (!running) {
                    m_currentRmsLevel = 0.0f;
                    if (m_levelMeterPanel) m_levelMeterPanel->Refresh(false);
                    if (m_liveDraftLabel) m_liveDraftLabel->SetLabel(TR("subtitle.draft.idle"));
                }
            }));
    }

    m_healthTimer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        UpdateBadges();
    });

    m_playerTimer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        UpdateAudioPlayerUI();
        if (!m_audioPlayer || !m_audioPlayer->IsPlaying()) {
            m_playerTimer.Stop();
        }
    });
}

SubtitleView::~SubtitleView() {
    if (m_healthTimer.IsRunning()) {
        m_healthTimer.Stop();
    }
    if (m_playerTimer.IsRunning()) {
        m_playerTimer.Stop();
    }
    if (m_audioPlayer) {
        m_audioPlayer->Unload();
    }
    if (m_subtitleService) {
        if (m_subListenerId != 0) m_subtitleService->RemoveSubtitleListener(m_subListenerId);
        if (m_levelListenerId != 0) m_subtitleService->RemoveLevelListener(m_levelListenerId);
        if (m_stateListenerId != 0) m_subtitleService->RemoveStateListener(m_stateListenerId);
    }
}

bool SubtitleView::Show(bool show) {
    bool res = wxPanel::Show(show);
    if (show) {
        if (m_historyDirty) {
            m_historyDirty = false;
            RebuildHistoryText();
        }
        UpdateBadges();
        if (!m_healthTimer.IsRunning()) {
            m_healthTimer.Start(1500);
        }
        if (m_audioPlayer && m_audioPlayer->IsPlaying() && !m_playerTimer.IsRunning()) {
            m_playerTimer.Start(100);
        }
    } else {
        if (m_healthTimer.IsRunning()) {
            m_healthTimer.Stop();
        }
        if (m_playerTimer.IsRunning()) {
            m_playerTimer.Stop();
        }
    }
    return res;
}

void SubtitleView::SetupCardPaint(wxPanel* card) {
    if (!card) return;
    card->SetBackgroundStyle(wxBG_STYLE_PAINT);
    card->Bind(wxEVT_PAINT, [card](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(card);
        wxSize sz = card->GetClientSize();
        if (sz.x <= 0 || sz.y <= 0) return;
        auto p = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(p.windowBg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (gc) {
            gc->SetBrush(gc->CreateBrush(wxBrush(p.cardBg)));
            gc->SetPen(gc->CreatePen(wxPen(p.cardBorder, 1.0)));
            gc->DrawRoundedRectangle(1, 1, sz.x - 2, sz.y - 2, 12.0_dip);
        }
    });
}

void SubtitleView::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    wxBoxSizer* rootSizer = new wxBoxSizer(wxVERTICAL);

    // =========================================================================
    // 1. 顶部标题与状态徽章栏 (与 TextView / OcrView 统一使用 Layout::PagePadding)
    // =========================================================================
    wxBoxSizer* headerSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle titleBundle = IconManager::GetIconBundle(SVG::SUBTITLE, wxSize(24, 24), palette.accentPrimary);
    m_titleIcon = new wxStaticBitmap(this, wxID_ANY, titleBundle);

    m_titleText = new wxStaticText(this, wxID_ANY, TR("subtitle.title"));
    m_titleText->SetFont(ThemeFont::GetFont(FontRole::DisplayTitle));
    m_titleText->SetForegroundColour(palette.textPrimary);

    m_permBadge = new StatusBadge(this);
    m_permBtn = new CustomButton(this, wxID_ANY, TR("subtitle.perm.open_settings"),
                                 ButtonStyle::Secondary, wxDefaultPosition, dip(112, 28));
    m_permBtn->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_permBadge->Show(false);
    m_permBtn->Show(false);

    m_asrBadge = new StatusBadge(this);
    m_transBadge = new StatusBadge(this);

    headerSizer->Add(m_titleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, Layout::TitleIconGap());
    headerSizer->Add(m_titleText, 0, wxALIGN_CENTER_VERTICAL);
    headerSizer->AddStretchSpacer(1);
    headerSizer->Add(m_permBadge, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_permBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_asrBadge, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    headerSizer->Add(m_transBadge, 0, wxALIGN_CENTER_VERTICAL);

    rootSizer->Add(headerSizer, 0, wxEXPAND | wxALL, Layout::PagePadding());

    // =========================================================================
    // 2. 控制卡片（音频源 / 显示选项 / 主操作按钮 / 实时音频电平）
    // =========================================================================
    m_controlCard = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_controlCard->SetBackgroundColour(palette.cardBg);
    SetupCardPaint(m_controlCard);

    wxBoxSizer* ctrlSizer = new wxBoxSizer(wxVERTICAL);

    // Row 1: 左侧（音频源 + 显示选项） | 右侧（悬浮字幕 + 启停主按钮）
    wxBoxSizer* row1 = new wxBoxSizer(wxHORIZONTAL);

    m_audioSourceLabel = new wxStaticText(m_controlCard, wxID_ANY, TR("subtitle.audio_source"), wxDefaultPosition, dip(88, -1));
    m_audioSourceLabel->SetMinSize(dip(88, -1));
    m_audioSourceLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_audioSourceLabel->SetForegroundColour(palette.textSecondary);

    wxArrayString sources;
    sources.Add(TR("subtitle.source.system"));
    sources.Add(TR("subtitle.source.mic"));
    sources.Add(TR("subtitle.source.file"));
    m_audioSourceChoice = new CustomChoice(m_controlCard, wxID_ANY, wxDefaultPosition, dip(156, 36), sources);
    m_audioSourceChoice->SetSelection(0);

    m_bilingualCheck = new CustomButton(m_controlCard, wxID_ANY, TR("subtitle.opt.bilingual"), ButtonStyle::CheckBox);
    m_bilingualCheck->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_bilingualCheck->SetValue(true);

    m_clickThroughCheck = new CustomButton(m_controlCard, wxID_ANY, TR("subtitle.opt.click_through"), ButtonStyle::CheckBox);
    m_clickThroughCheck->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_clickThroughCheck->SetValue(false);

    m_overlayBtn = new CustomButton(m_controlCard, wxID_ANY, TR("subtitle.btn.show_overlay"),
                                    ButtonStyle::Secondary, wxDefaultPosition, dip(142, 36));
    m_overlayBtn->SetIcon(SVG::SUBTITLE, dip(15, 15));

    m_startStopBtn = new CustomButton(m_controlCard, wxID_ANY, TR("subtitle.btn.start"),
                                      ButtonStyle::Primary, wxDefaultPosition, dip(146, 36));
    m_startStopBtn->SetIcon(SVG::PLAY, dip(15, 15), *wxWHITE);

    row1->Add(m_audioSourceLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    row1->Add(m_audioSourceChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 18_dip);
    row1->Add(m_bilingualCheck, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    row1->Add(m_clickThroughCheck, 0, wxALIGN_CENTER_VERTICAL);
    row1->AddStretchSpacer(1);
    row1->Add(m_overlayBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    row1->Add(m_startStopBtn, 0, wxALIGN_CENTER_VERTICAL);

    ctrlSizer->Add(row1, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 16_dip);

    // Row 1.5 (仅在「音频文件转写」模式展开): 音频文件选择行
    m_filePickerPanel = new wxPanel(m_controlCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_filePickerPanel->SetBackgroundColour(palette.cardBg);
    wxBoxSizer* fileRow = new wxBoxSizer(wxHORIZONTAL);

    m_audioFileLabel = new wxStaticText(m_filePickerPanel, wxID_ANY, TR("subtitle.file.label"), wxDefaultPosition, dip(88, -1));
    m_audioFileLabel->SetMinSize(dip(88, -1));
    m_audioFileLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_audioFileLabel->SetForegroundColour(palette.textSecondary);

    m_audioFilePathCtrl = new CustomInputBox(m_filePickerPanel, wxID_ANY, L"",
                                             TR("subtitle.file.placeholder"),
                                             wxDefaultPosition, dip(-1, 36));
    m_audioFilePathCtrl->SetPrefixIcon(SVG::AUDIO_WAVE, dip(16, 16));

    m_audioFileBrowseBtn = new CustomButton(m_filePickerPanel, wxID_ANY, TR("common.browse"),
                                            ButtonStyle::Secondary, wxDefaultPosition, dip(96, 36));
    m_audioFileBrowseBtn->SetIcon(SVG::BROWSE, dip(15, 15));

    fileRow->Add(m_audioFileLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    fileRow->Add(m_audioFilePathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    fileRow->Add(m_audioFileBrowseBtn, 0, wxALIGN_CENTER_VERTICAL);
    m_filePickerPanel->SetSizer(fileRow);
    m_filePickerPanel->Show(false);
    ctrlSizer->Add(m_filePickerPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 16_dip);

    // Row 1.8 (仅在「音频文件转写」模式展开): 音频试听与核对条
    m_audioPlayerPanel = new wxPanel(m_controlCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_audioPlayerPanel->SetBackgroundColour(palette.cardBg);
    wxBoxSizer* playerRow = new wxBoxSizer(wxHORIZONTAL);

    m_audioPlayerLabel = new wxStaticText(m_audioPlayerPanel, wxID_ANY, TR("subtitle.player.label"), wxDefaultPosition, dip(88, -1));
    m_audioPlayerLabel->SetMinSize(dip(88, -1));
    m_audioPlayerLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_audioPlayerLabel->SetForegroundColour(palette.textSecondary);

    m_playPauseBtn = new CustomButton(m_audioPlayerPanel, wxID_ANY, L"", ButtonStyle::Secondary, wxDefaultPosition, dip(34, 34));
    m_playPauseBtn->SetIcon(SVG::PLAY, dip(14, 14));
    m_playPauseBtn->SetToolTip(TR("subtitle.player.play_tip"));
    m_playPauseBtn->Enable(false);

    m_playerCurTimeLabel = new wxStaticText(m_audioPlayerPanel, wxID_ANY, L"00:00");
    m_playerCurTimeLabel->SetFont(ThemeFont::GetMonoFont(FontRole::Caption));
    m_playerCurTimeLabel->SetForegroundColour(palette.textSecondary);

    m_playerSeekBar = new wxPanel(m_audioPlayerPanel, wxID_ANY, wxDefaultPosition, dip(-1, 24), wxBORDER_NONE);
    m_playerSeekBar->SetMinSize(dip(120, 24));
    m_playerSeekBar->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_playerSeekBar->SetCursor(wxCursor(wxCURSOR_HAND));
    m_playerSeekBar->Bind(wxEVT_PAINT, &SubtitleView::OnPaintSeekBar, this);
    m_playerSeekBar->Bind(wxEVT_LEFT_DOWN, &SubtitleView::OnSeekBarMouseDown, this);
    m_playerSeekBar->Bind(wxEVT_MOTION, &SubtitleView::OnSeekBarMouseMove, this);
    m_playerSeekBar->Bind(wxEVT_LEFT_UP, &SubtitleView::OnSeekBarMouseUp, this);
    m_playerSeekBar->Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent&) {
        m_isSeekHovering = true;
        if (m_playerSeekBar) m_playerSeekBar->Refresh(false);
    });
    m_playerSeekBar->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) {
        m_isSeekHovering = false;
        if (m_playerSeekBar) m_playerSeekBar->Refresh(false);
    });
    m_playerSeekBar->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
        m_isSeekDragging = false;
        if (m_playerSeekBar) m_playerSeekBar->Refresh(false);
    });

    m_playerTotalTimeLabel = new wxStaticText(m_audioPlayerPanel, wxID_ANY, L"00:00");
    m_playerTotalTimeLabel->SetFont(ThemeFont::GetMonoFont(FontRole::Caption));
    m_playerTotalTimeLabel->SetForegroundColour(palette.textSecondary);

    m_seekBackBtn = new CustomButton(m_audioPlayerPanel, wxID_ANY, L"-5s", ButtonStyle::Secondary, wxDefaultPosition, dip(44, 30));
    m_seekBackBtn->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_seekBackBtn->SetToolTip(TR("subtitle.player.back_tip"));
    m_seekBackBtn->Enable(false);

    m_seekFwdBtn = new CustomButton(m_audioPlayerPanel, wxID_ANY, L"+5s", ButtonStyle::Secondary, wxDefaultPosition, dip(44, 30));
    m_seekFwdBtn->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_seekFwdBtn->SetToolTip(TR("subtitle.player.fwd_tip"));
    m_seekFwdBtn->Enable(false);

    playerRow->Add(m_audioPlayerLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    playerRow->Add(m_playPauseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    playerRow->Add(m_playerCurTimeLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    playerRow->Add(m_playerSeekBar, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    playerRow->Add(m_playerTotalTimeLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);
    playerRow->Add(m_seekBackBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    playerRow->Add(m_seekFwdBtn, 0, wxALIGN_CENTER_VERTICAL);
    m_audioPlayerPanel->SetSizer(playerRow);
    m_audioPlayerPanel->Show(false);
    ctrlSizer->Add(m_audioPlayerPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12_dip);

    // 卡片内部分隔线
    m_controlDivider = new wxPanel(m_controlCard, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxBORDER_NONE);
    m_controlDivider->SetMinSize(wxSize(-1, 1));
    m_controlDivider->SetMaxSize(wxSize(-1, 1));
    m_controlDivider->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_controlDivider->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_controlDivider);
        auto p = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(p.cardBorder));
        dc.Clear();
    });
    ctrlSizer->Add(m_controlDivider, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, 14_dip);

    // Row 2: 实时音量电平条 + 运行状态提示
    wxBoxSizer* row2 = new wxBoxSizer(wxHORIZONTAL);

    m_levelMeterPanel = new wxPanel(m_controlCard, wxID_ANY, wxDefaultPosition, dip(200, 12), wxBORDER_NONE);
    m_levelMeterPanel->SetMinSize(dip(200, 12));
    m_levelMeterPanel->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_levelMeterPanel->Bind(wxEVT_PAINT, &SubtitleView::OnPaintLevelMeter, this);

    m_statusText = new wxStaticText(m_controlCard, wxID_ANY, TR("subtitle.status.ready"));
    m_statusText->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_statusText->SetForegroundColour(palette.textSecondary);

    row2->Add(m_levelMeterPanel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    row2->Add(m_statusText, 1, wxALIGN_CENTER_VERTICAL);

    ctrlSizer->Add(row2, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 14_dip);

    m_controlCard->SetSizer(ctrlSizer);
    rootSizer->Add(m_controlCard, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    // =========================================================================
    // 3. 实时字幕历史记录卡片
    // =========================================================================
    m_historyCard = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_historyCard->SetBackgroundColour(palette.cardBg);
    SetupCardPaint(m_historyCard);

    wxBoxSizer* histSizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* histHeader = new wxBoxSizer(wxHORIZONTAL);
    m_historyTitle = new wxStaticText(m_historyCard, wxID_ANY, TR("subtitle.history.title"));
    m_historyTitle->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_historyTitle->SetForegroundColour(palette.textPrimary);

    m_copyBtn = new CustomButton(m_historyCard, wxID_ANY, TR("subtitle.btn.copy_all"),
                                 ButtonStyle::Secondary, wxDefaultPosition, dip(98, 30));
    m_copyBtn->SetIcon(SVG::COPY, dip(14, 14));

    m_exportSrtBtn = new CustomButton(m_historyCard, wxID_ANY, TR("subtitle.btn.export_srt"),
                                      ButtonStyle::Secondary, wxDefaultPosition, dip(114, 30));
    m_exportSrtBtn->SetIcon(SVG::EXPORT, dip(14, 14));

    m_clearBtn = new CustomButton(m_historyCard, wxID_ANY, TR("common.clear"),
                                  ButtonStyle::Secondary, wxDefaultPosition, dip(84, 30));
    m_clearBtn->SetIcon(SVG::CLEAR, dip(14, 14));

    histHeader->Add(m_historyTitle, 0, wxALIGN_CENTER_VERTICAL);
    histHeader->AddStretchSpacer(1);
    histHeader->Add(m_copyBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    histHeader->Add(m_exportSrtBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    histHeader->Add(m_clearBtn, 0, wxALIGN_CENTER_VERTICAL);

    histSizer->Add(histHeader, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12_dip);
    histSizer->AddSpacer(8_dip);

    // 实时识别草稿预览条（圆角细边框胶囊条，避免高频刷新历史文本框引发 CoreText 重排）
    m_liveDraftBar = new wxPanel(m_historyCard, wxID_ANY, wxDefaultPosition, dip(-1, 32), wxBORDER_NONE);
    m_liveDraftBar->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_liveDraftBar->SetBackgroundColour(palette.windowBg);
    m_liveDraftBar->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_liveDraftBar);
        wxSize sz = m_liveDraftBar->GetClientSize();
        if (sz.x <= 0 || sz.y <= 0) return;
        auto p = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(p.cardBg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (gc) {
            gc->SetBrush(gc->CreateBrush(wxBrush(p.windowBg)));
            gc->SetPen(gc->CreatePen(wxPen(p.cardBorder, 1.0)));
            gc->DrawRoundedRectangle(0.5, 0.5, sz.x - 1.0, sz.y - 1.0, 8.0_dip);
        }
    });
    wxBoxSizer* draftSizer = new wxBoxSizer(wxHORIZONTAL);
    m_liveDraftLabel = new wxStaticText(m_liveDraftBar, wxID_ANY, TR("subtitle.draft.idle"),
                                        wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
    m_liveDraftLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_liveDraftLabel->SetForegroundColour(palette.accentPrimary);
    draftSizer->Add(m_liveDraftLabel, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 12_dip);
    m_liveDraftBar->SetSizer(draftSizer);
    histSizer->Add(m_liveDraftBar, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10_dip);

    // 空态占位提示标签（macOS 下多行 NSTextView 不支持原生 SetHint，采用纯 wxWidgets 空态标签切换）
    m_historyEmptyLabel = new wxStaticText(m_historyCard, wxID_ANY, TR("subtitle.history.placeholder"));
    m_historyEmptyLabel->SetFont(ThemeFont::GetFont(FontRole::Body));
    m_historyEmptyLabel->SetForegroundColour(palette.textSecondary);

    // 历史字幕文本框（缩小卡片外边距，将留白交给 TextCtrl 内部 inset，让圆角高亮卡片拥有舒适内边距与边框）
    m_historyCtrl = new TextCtrl(m_historyCard, wxID_ANY, L"",
                                 wxDefaultPosition, wxDefaultSize,
                                 wxTE_MULTILINE | wxTE_READONLY | wxTE_WORDWRAP | wxTE_RICH2 | wxBORDER_NONE);
    m_historyCtrl->SetFont(ThemeFont::GetFont(FontRole::Body));
    m_historyCtrl->SetBackgroundColour(palette.cardBg);
    m_historyCtrl->SetForegroundColour(palette.textPrimary);
    m_historyCtrl->SetUserScrollCallback([this]() {
        m_lastUserScrollTime = std::chrono::steady_clock::now();
    });
    if (auto* inner = m_historyCtrl->GetInnerCtrl()) {
        inner->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& evt) {
            evt.Skip();
            CallAfter([this]() { OnHistoryTextClicked(); });
        });
    }

    wxBoxSizer* historyBodyRow = new wxBoxSizer(wxHORIZONTAL);
    historyBodyRow->AddSpacer(4_dip);
    historyBodyRow->Add(m_historyEmptyLabel, 1, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 10_dip);
    historyBodyRow->Add(m_historyCtrl, 1, wxEXPAND | wxRIGHT, 4_dip);
    histSizer->Add(historyBodyRow, 1, wxEXPAND | wxBOTTOM, 6_dip);
    UpdateHistoryEmptyState();

    m_historyCard->SetSizer(histSizer);
    rootSizer->Add(m_historyCard, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    SetSizer(rootSizer);
    SetDropTarget(new SubtitleFileDropTarget(this));

    // 主题绑定
    m_theme.BindIcon(m_titleIcon, SVG::SUBTITLE, wxSize(24, 24));
    m_theme.BindBg(BgRole::Window, false, this, m_liveDraftBar);
    m_theme.BindBg(BgRole::Card, true, m_controlCard, m_historyCard, m_controlDivider);
    m_theme.BindBg(BgRole::Card, false, m_filePickerPanel, m_audioPlayerPanel);
    m_theme.BindText(TextRole::Primary, m_titleText, m_historyTitle);
    m_theme.BindText(TextRole::Secondary, m_audioSourceLabel, m_audioFileLabel, m_audioPlayerLabel,
                     m_playerCurTimeLabel, m_playerTotalTimeLabel, m_statusText, m_historyEmptyLabel);

    // 多语言绑定
    m_i18n.BindLabel(m_titleText, "subtitle.title");
    m_i18n.BindLabel(m_permBtn, "subtitle.perm.open_settings");
    m_i18n.BindLabel(m_audioSourceLabel, "subtitle.audio_source");
    m_i18n.BindCustom(m_audioSourceChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("subtitle.source.system"));
        c->Append(TR("subtitle.source.mic"));
        c->Append(TR("subtitle.source.file"));
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindLabel(m_audioFileLabel, "subtitle.file.label");
    m_i18n.BindHint(m_audioFilePathCtrl, "subtitle.file.placeholder");
    m_i18n.BindLabel(m_audioFileBrowseBtn, "common.browse");
    m_i18n.BindLabel(m_audioPlayerLabel, "subtitle.player.label");
    m_i18n.BindTooltip(m_playPauseBtn, "subtitle.player.play_tip");
    m_i18n.BindTooltip(m_seekBackBtn, "subtitle.player.back_tip");
    m_i18n.BindTooltip(m_seekFwdBtn, "subtitle.player.fwd_tip");
    m_i18n.BindLabel(m_bilingualCheck, "subtitle.opt.bilingual");
    m_i18n.BindLabel(m_clickThroughCheck, "subtitle.opt.click_through");
    m_i18n.BindCustom(m_overlayBtn, [this](CustomButton*) {
        SyncOverlayVisibility(m_overlayVisible);
    });
    m_i18n.BindLabel(m_historyTitle, "subtitle.history.title");
    m_i18n.BindLabel(m_copyBtn, "subtitle.btn.copy_all");
    m_i18n.BindLabel(m_exportSrtBtn, "subtitle.btn.export_srt");
    m_i18n.BindLabel(m_clearBtn, "common.clear");
    m_i18n.BindLabel(m_historyEmptyLabel, "subtitle.history.placeholder");

    // 事件绑定
    m_permBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnRequestAudioPermission, this);
    m_audioSourceChoice->Bind(wxEVT_CHOICE, &SubtitleView::OnAudioSourceChanged, this);
    m_audioFileBrowseBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnBrowseAudioFile, this);
    m_playPauseBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnPlayPauseClicked, this);
    m_seekBackBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnSeekRelative(-5000); });
    m_seekFwdBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnSeekRelative(5000); });
    m_audioFilePathCtrl->Bind(wxEVT_TEXT, [this](wxCommandEvent& evt) {
        SyncPreviewAudioFile(m_audioFilePathCtrl->GetValue().Trim(true).Trim(false));
        evt.Skip();
    });
    m_bilingualCheck->Bind(wxEVT_CHECKBOX, &SubtitleView::OnOptionCheckChanged, this);
    m_clickThroughCheck->Bind(wxEVT_CHECKBOX, &SubtitleView::OnOptionCheckChanged, this);
    m_overlayBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnToggleOverlayClicked, this);
    m_startStopBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnStartStopClicked, this);
    m_copyBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnCopyAll, this);
    m_exportSrtBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnExportSrt, this);
    m_clearBtn->Bind(wxEVT_BUTTON, &SubtitleView::OnClearHistory, this);
}

void SubtitleView::LoadSavedPrefs() {
    if (!m_modelManager || !m_modelManager->GetConfigManager()) return;
    auto cfg = m_modelManager->GetConfigManager()->GetConfig();

    if (m_audioSourceChoice) {
        int sel = (cfg.subtitleAudioSource >= 0 && cfg.subtitleAudioSource <= 2) ? cfg.subtitleAudioSource : 0;
        m_audioSourceChoice->SetSelection(sel);
    }

    m_bilingual = cfg.subtitleBilingual;
    m_fontSize = std::clamp(cfg.subtitleFontSize, 12, 36);
    m_opacity = std::clamp(cfg.subtitleOpacity, 40, 100);
    m_clickThrough = cfg.subtitleClickThrough;

    if (m_bilingualCheck) m_bilingualCheck->SetValue(m_bilingual);
    if (m_clickThroughCheck) m_clickThroughCheck->SetValue(m_clickThrough);
    UpdateAudioSourceModeUI();
}

void SubtitleView::SaveCurrentPrefs() {
    if (!m_modelManager || !m_modelManager->GetConfigManager()) return;
    int audioSrc = m_audioSourceChoice ? m_audioSourceChoice->GetSelection() : 0;
    auto cfg = m_modelManager->GetConfigManager()->GetConfig();

    m_modelManager->GetConfigManager()->SaveSubtitlePrefs(
        audioSrc, "auto", cfg.targetLang.empty() ? "zh" : cfg.targetLang,
        m_bilingual, m_fontSize, m_opacity, m_clickThrough);

    if (m_onSyncOverlayConfig) {
        m_onSyncOverlayConfig(m_bilingual, m_fontSize, m_opacity, m_clickThrough);
    }
}

void SubtitleView::UpdateBadges() {
    if (!m_modelManager) return;

    // macOS 系统音频权限检测
    bool hasSysAudioPerm = AudioCaptureService::HasSystemAudioPermission();
    bool needPermWarning = !hasSysAudioPerm && (m_audioSourceChoice && m_audioSourceChoice->GetSelection() == 0);
    if (m_permBadge && m_permBtn) {
        if (needPermWarning) {
            m_permBadge->SetStatus(ServerHealthState::Error, TR("subtitle.perm.missing"));
            m_permBadge->Show(true);
            m_permBtn->Show(true);
        } else {
            m_permBadge->Show(false);
            m_permBtn->Show(false);
        }
    }

    if (m_asrBadge) {
        auto asrInfo = m_modelManager->GetHealthStatus(TargetModelType::Asr);
        if (asrInfo.state == ServerHealthState::Ready) {
            m_asrBadge->SetStatus(ServerHealthState::Ready, TR("subtitle.badge.asr_ready"));
        } else if (asrInfo.state == ServerHealthState::Loading) {
            m_asrBadge->SetStatus(ServerHealthState::Loading, TR("subtitle.badge.asr_loading"));
        } else if (asrInfo.state == ServerHealthState::Offline) {
            m_asrBadge->SetStatus(ServerHealthState::Offline, TR("subtitle.badge.asr_standby"));
        } else {
            m_asrBadge->SetStatus(ServerHealthState::Unconfigured, TR("subtitle.badge.asr_missing"));
        }
    }

    if (m_transBadge) {
        auto transInfo = m_modelManager->GetHealthStatus(TargetModelType::Translation);
        if (transInfo.state == ServerHealthState::Ready) {
            m_transBadge->SetStatus(ServerHealthState::Ready, TR("subtitle.badge.trans_ready"));
        } else if (transInfo.state == ServerHealthState::Loading) {
            m_transBadge->SetStatus(ServerHealthState::Loading, TR("subtitle.badge.trans_loading"));
        } else if (transInfo.state == ServerHealthState::Offline) {
            m_transBadge->SetStatus(ServerHealthState::Offline, TR("subtitle.badge.trans_standby"));
        } else {
            m_transBadge->SetStatus(ServerHealthState::Unconfigured, TR("subtitle.badge.trans_missing"));
        }
    }

    Layout();
}

void SubtitleView::UpdateAudioSourceModeUI() {
    bool isFileMode = (m_audioSourceChoice && m_audioSourceChoice->GetSelection() == 2);
    if (m_filePickerPanel) {
        m_filePickerPanel->Show(isFileMode);
    }
    if (m_audioPlayerPanel) {
        m_audioPlayerPanel->Show(isFileMode);
    }
    if (!isFileMode && m_audioPlayer && m_audioPlayer->IsPlaying()) {
        m_audioPlayer->Pause();
        m_playerTimer.Stop();
        UpdateAudioPlayerUI();
    }
    if (!isFileMode) {
        SetHighlightedSegment(-1, false);
    }
    if (m_clickThroughCheck) {
        m_clickThroughCheck->Show(!isFileMode);
    }
    if (m_overlayBtn) {
        m_overlayBtn->Show(!isFileMode);
    }
    UpdateRunButtonState(m_isRunning);
    if (!m_isRunning && m_statusText) {
        m_statusText->SetLabel(isFileMode ? TR("subtitle.file.status_ready") : TR("subtitle.status.ready"));
    }
    if (m_levelMeterPanel) {
        m_levelMeterPanel->Refresh(false);
    }
    if (m_controlCard) {
        m_controlCard->Layout();
    }
    Layout();
}

void SubtitleView::LoadDroppedAudioFile(const wxString& filePath) {
    if (filePath.IsEmpty() || m_isRunning) return;
    if (m_audioSourceChoice) {
        m_audioSourceChoice->SetSelection(2);
    }
    if (m_audioFilePathCtrl) {
        m_audioFilePathCtrl->SetValue(filePath);
    }
    SyncPreviewAudioFile(filePath);
    m_fileProgress = 0.0f;
    SaveCurrentPrefs();
    UpdateAudioSourceModeUI();
    UpdateBadges();
}

void SubtitleView::UpdateRunButtonState(bool running) {
    if (!m_startStopBtn) return;
    bool isFileMode = (m_audioSourceChoice && m_audioSourceChoice->GetSelection() == 2);
    if (running) {
        m_startStopBtn->SetLabel(isFileMode ? TR("subtitle.file.btn_stop") : TR("subtitle.btn.stop"));
        m_startStopBtn->SetButtonStyle(ButtonStyle::Danger);
        m_startStopBtn->SetIcon(SVG::STOP, dip(15, 15), *wxWHITE);
    } else {
        m_startStopBtn->SetLabel(isFileMode ? TR("subtitle.file.btn_start") : TR("subtitle.btn.start"));
        m_startStopBtn->SetButtonStyle(ButtonStyle::Primary);
        m_startStopBtn->SetIcon(SVG::PLAY, dip(15, 15), *wxWHITE);
    }
    if (m_audioSourceChoice) {
        m_audioSourceChoice->Enable(!running);
    }
    if (m_audioFileBrowseBtn) {
        m_audioFileBrowseBtn->Enable(!running);
    }
    m_startStopBtn->Refresh();
}

void SubtitleView::ToggleListening() {
    if (!m_subtitleService || !m_modelManager) return;

    if (m_subtitleService->IsRunning()) {
        m_subtitleService->Stop();
        return;
    }

    // 检查 ASR 模型是否配置
    auto asrInfo = m_modelManager->GetHealthStatus(TargetModelType::Asr);
    int asrEngineType = (m_modelManager->GetConfigManager())
        ? m_modelManager->GetConfigManager()->GetConfig().asrEngineType : 0;
    const char* asrName = ModelPresets::ActiveAsrShortName(asrEngineType);

    if (asrInfo.state == ServerHealthState::Unconfigured) {
        int ret = wxMessageBox(TR_FMT("subtitle.msg.asr_missing", asrName),
                               TR("subtitle.msg.title"),
                               wxYES_NO | wxICON_INFORMATION, this);
        if (ret == wxYES && m_onOpenSettings) {
            m_onOpenSettings();
        }
        return;
    }

    int audioSrcIdx = m_audioSourceChoice ? m_audioSourceChoice->GetSelection() : 0;
    bool isFileMode = (audioSrcIdx == 2);

    // 音频文件转写模式：校验文件路径（为空时直接弹出文件选择框）
    wxString selectedFilePath;
    if (isFileMode) {
        selectedFilePath = m_audioFilePathCtrl ? m_audioFilePathCtrl->GetValue().Trim(true).Trim(false) : L"";
        if (selectedFilePath.IsEmpty()) {
            wxCommandEvent dummy;
            OnBrowseAudioFile(dummy);
            selectedFilePath = m_audioFilePathCtrl ? m_audioFilePathCtrl->GetValue().Trim(true).Trim(false) : L"";
            if (selectedFilePath.IsEmpty()) {
                return;
            }
        }
        if (!wxFileExists(selectedFilePath)) {
            wxMessageBox(TR("subtitle.file.msg_not_found"), TR("subtitle.msg.title"), wxOK | wxICON_WARNING, this);
            return;
        }
    } else if (audioSrcIdx == 0 && !AudioCaptureService::HasSystemAudioPermission()) {
        // macOS 系统外放采集前检查录屏/音频权限
        AudioCaptureService::RequestOrOpenSystemAudioPermission();
        UpdateBadges();
        if (m_statusText) {
            m_statusText->SetLabel(TR("subtitle.msg.perm_prompt"));
        }
        return;
    }

    SaveCurrentPrefs();

    SubtitleSessionOptions opts;
    opts.audioSource = (audioSrcIdx == 1) ? AudioCaptureSource::Microphone : AudioCaptureSource::SystemOutput;
    // 统一使用 TextView 中选择的目标翻译语言；源语种固定 AutoDetect，由 ASR 实时检出语种与目标语种比对决定是否跳过翻译
    opts.sourceLang = LanguageCode::AutoDetect;
    std::string cfgTgt = (m_modelManager->GetConfigManager())
        ? m_modelManager->GetConfigManager()->GetConfig().targetLang : "zh";
    LanguageCode tgtCode = LanguageHelper::FromCodeName(cfgTgt);
    opts.targetLang = (tgtCode == LanguageCode::AutoDetect) ? LanguageCode::Chinese : tgtCode;
    opts.enableTranslation = m_bilingual;

    if (m_statusText) {
        m_statusText->SetLabel(TR_FMT("subtitle.status.loading_asr", asrName));
    }

    std::string filePathUtf8 = selectedFilePath.ToUTF8().data();

    // 异步按需加载 SenseVoice + Silero VAD，再启动监听或文件转写
    m_modelManager->EnsureModelAsync(
        TargetModelType::Asr,
        BindUi([this](const std::string& msg) {
            if (m_statusText) m_statusText->SetLabel(wxString::FromUTF8(msg));
        }),
        BindUi([this, opts, isFileMode, filePathUtf8](bool ok, const ServerStatusInfo& info) {
            UpdateBadges();
            if (!ok) {
                if (m_statusText) {
                    m_statusText->SetLabel(wxString::FromUTF8(info.message));
                }
                wxMessageBox(wxString::FromUTF8(info.message),
                             TR("subtitle.msg.title"), wxOK | wxICON_ERROR, this);
                return;
            }

            if (isFileMode) {
                // 清空上次结果，使当前转写与 SRT 导出严格对应本音频文件
                m_finalSegments.clear();
                if (m_historyCtrl) m_historyCtrl->Clear();
                UpdateHistoryEmptyState();
                m_fileProgress = 0.02f;
                if (m_levelMeterPanel) m_levelMeterPanel->Refresh(false);

                m_subtitleService->StartFileTranscription(
                    filePathUtf8,
                    opts,
                    BindUi([this](float progress, int64_t procMs, int64_t totalMs,
                                  size_t doneSegs, size_t totalSegs, const std::string& stageMsg) {
                        m_fileProgress = std::clamp(progress, 0.0f, 1.0f);
                        if (m_levelMeterPanel && IsShown()) {
                            m_levelMeterPanel->Refresh(false);
                        }
                        if (m_liveDraftLabel && !stageMsg.empty()) {
                            m_liveDraftLabel->SetLabel(wxString::FromUTF8(stageMsg));
                        }
                        if (m_statusText) {
                            if (totalMs > 0 && totalSegs > 0) {
                                int pct = static_cast<int>(m_fileProgress * 100.0f);
                                m_statusText->SetLabel(TR_FMT("subtitle.file.progress_bar_status",
                                                              pct,
                                                              LiveSubtitleService::FormatMsClock(procMs),
                                                              LiveSubtitleService::FormatMsClock(totalMs),
                                                              doneSegs,
                                                              totalSegs));
                            } else if (!stageMsg.empty()) {
                                m_statusText->SetLabel(wxString::FromUTF8(stageMsg));
                            }
                        }
                    }));
                return;
            }

            if (!m_subtitleService->Start(opts)) {
                if (m_statusText) {
                    m_statusText->SetLabel(TR("subtitle.status.start_failed"));
                }
            } else {
                bool hasVad = m_modelManager->GetVadEngine() && m_modelManager->GetVadEngine()->IsLoaded();
                int activeType = (m_modelManager->GetConfigManager())
                    ? m_modelManager->GetConfigManager()->GetConfig().asrEngineType : 0;
                const char* activeAsrName = ModelPresets::ActiveAsrShortName(activeType);
                if (m_statusText) {
                    m_statusText->SetLabel(hasVad ? TR_FMT("subtitle.status.running_vad", activeAsrName)
                                                  : TR_FMT("subtitle.status.running_energy", activeAsrName));
                }
                if (m_onEnsureOverlayVisible) {
                    m_onEnsureOverlayVisible();
                }
            }
        }));
}

void SubtitleView::OnStartStopClicked(wxCommandEvent& WXUNUSED(event)) {
    ToggleListening();
}

void SubtitleView::OnToggleOverlayClicked(wxCommandEvent& WXUNUSED(event)) {
    if (m_onToggleOverlay) {
        m_onToggleOverlay();
    }
}

void SubtitleView::OnRequestAudioPermission(wxCommandEvent& WXUNUSED(event)) {
    AudioCaptureService::RequestOrOpenSystemAudioPermission();
    UpdateBadges();
}

void SubtitleView::OnAudioSourceChanged(wxCommandEvent& WXUNUSED(event)) {
    m_fileProgress = 0.0f;
    SaveCurrentPrefs();
    UpdateAudioSourceModeUI();
    UpdateBadges();
}

void SubtitleView::OnBrowseAudioFile(wxCommandEvent& WXUNUSED(event)) {
    wxFileDialog openDlg(
        this,
        TR("subtitle.file.dlg_title"),
        "",
        "",
        "Audio & Video Files (*.wav;*.mp3;*.m4a;*.aac;*.flac;*.ogg;*.caf;*.aiff;*.mp4;*.mov;*.m4v)|"
        "*.wav;*.mp3;*.m4a;*.aac;*.flac;*.ogg;*.caf;*.aiff;*.mp4;*.mov;*.m4v|All Files (*.*)|*.*",
        wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openDlg.ShowModal() == wxID_OK) {
        wxString path = openDlg.GetPath();
        if (m_audioFilePathCtrl) {
            m_audioFilePathCtrl->SetValue(path);
        }
        SyncPreviewAudioFile(path);
        m_fileProgress = 0.0f;
        if (m_levelMeterPanel) m_levelMeterPanel->Refresh(false);
    }
}

wxString SubtitleView::FormatShortTime(int64_t ms) {
    if (ms < 0) ms = 0;
    int64_t totalSec = ms / 1000;
    int h = static_cast<int>(totalSec / 3600);
    int m = static_cast<int>((totalSec % 3600) / 60);
    int s = static_cast<int>(totalSec % 60);
    if (h > 0) {
        return wxString::Format("%02d:%02d:%02d", h, m, s);
    }
    return wxString::Format("%02d:%02d", m, s);
}

void SubtitleView::SyncPreviewAudioFile(const wxString& filePath) {
    if (!m_audioPlayer) return;
    std::string utf8Path = filePath.ToUTF8().data();
    if (utf8Path == m_audioPlayer->GetFilePath() && m_audioPlayer->IsLoaded()) {
        return;
    }

    if (m_playerTimer.IsRunning()) {
        m_playerTimer.Stop();
    }

    bool loaded = false;
    if (!utf8Path.empty() && wxFileExists(filePath)) {
        loaded = m_audioPlayer->LoadFile(utf8Path);
    } else {
        m_audioPlayer->Unload();
    }

    if (m_playPauseBtn) m_playPauseBtn->Enable(loaded);
    if (m_seekBackBtn) m_seekBackBtn->Enable(loaded);
    if (m_seekFwdBtn) m_seekFwdBtn->Enable(loaded);
    SetHighlightedSegment(-1, false);
    UpdateAudioPlayerUI();
}

bool SubtitleView::IsUserScrollingActive() const {
    if (m_lastUserScrollTime == std::chrono::steady_clock::time_point{}) {
        return false;
    }
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - m_lastUserScrollTime).count();
    return elapsedMs < 4000;
}

void SubtitleView::ClearUserScrollCooldown() {
    m_lastUserScrollTime = {};
}

int SubtitleView::FindSegmentIndexForTime(int64_t posMs) const {
    if (posMs < 0 || m_segmentSpans.empty()) return -1;
    int lastGraceIdx = -1;
    for (size_t i = 0; i < m_segmentSpans.size(); ++i) {
        const auto& sp = m_segmentSpans[i];
        if (sp.startMs < 0 || sp.endMs <= sp.startMs) continue;
        if (posMs >= sp.startMs && posMs <= sp.endMs) {
            return static_cast<int>(i);
        }
        // 两句之间的极短停顿间隙（<= 250ms）保持平滑衔接
        if (posMs > sp.endMs && posMs <= sp.endMs + 250) {
            lastGraceIdx = static_cast<int>(i);
        }
    }
    return lastGraceIdx;
}

void SubtitleView::ApplySegmentStyle(int spanIdx, bool highlighted) {
    if (!m_historyCtrl || spanIdx < 0 || static_cast<size_t>(spanIdx) >= m_segmentSpans.size()) {
        return;
    }
    const auto& sp = m_segmentSpans[static_cast<size_t>(spanIdx)];
    auto palette = ThemeColors::GetCurrentPalette();
    bool isDark = (palette.windowBg.Red() < 100);

    if (highlighted) {
        wxColour hlBg = isDark ? wxColour(59, 130, 246, 56) : wxColour(59, 130, 246, 26);
        wxColour hlBorder = isDark ? wxColour(96, 165, 250, 180) : wxColour(96, 165, 250, 150);
        wxColour hlFg = isDark ? wxColour(224, 242, 254) : palette.accentPrimary;
        wxFont boldFont = ThemeFont::GetFont(FontRole::Body, true);
#ifdef __APPLE__
        // macOS 使用顶层半透明 CALayer 渲染带圆角、内边距和边框的高亮卡片，绝不被瓦片截断
        wxTextAttr hlAttr(hlFg, wxNullColour, boldFont);
        m_historyCtrl->SetRangeStyle(sp.charStart, sp.charEnd, hlAttr);
        m_historyCtrl->SetHighlightBlock(sp.charStart, sp.charEnd, hlBg, hlBorder, 8.0, 12, 6);
#else
        wxColour winBg = isDark ? wxColour(30, 58, 108) : wxColour(239, 246, 255);
        wxTextAttr hlAttr(hlFg, winBg, boldFont);
        m_historyCtrl->SetRangeStyle(sp.charStart, sp.charEnd, hlAttr);
#endif
    } else {
        wxFont normalFont = ThemeFont::GetFont(FontRole::Body, false);
        wxTextAttr normalAttr(palette.textPrimary, wxNullColour, normalFont);
        m_historyCtrl->SetRangeStyle(sp.charStart, sp.charEnd, normalAttr);
    }
}

void SubtitleView::SetHighlightedSegment(int newIdx, bool allowAutoScroll, bool forceRedraw) {
    if (newIdx == m_highlightedSegIdx && !forceRedraw) {
        return;
    }

    if (m_highlightedSegIdx >= 0 && m_highlightedSegIdx != newIdx) {
        ApplySegmentStyle(m_highlightedSegIdx, false);
    }

    m_highlightedSegIdx = newIdx;
    if (m_highlightedSegIdx >= 0 && static_cast<size_t>(m_highlightedSegIdx) < m_segmentSpans.size()) {
        ApplySegmentStyle(m_highlightedSegIdx, true);
        if (allowAutoScroll && !IsUserScrollingActive() && m_historyCtrl) {
            m_historyCtrl->ShowPosition(m_segmentSpans[static_cast<size_t>(m_highlightedSegIdx)].charStart);
        }
    } else if (m_historyCtrl) {
        m_historyCtrl->ClearHighlightBlock();
    }
}

void SubtitleView::SyncTranscriptHighlight(bool forceScroll) {
    bool isFileMode = (m_audioSourceChoice && m_audioSourceChoice->GetSelection() == 2);
    if (!isFileMode || !m_audioPlayer || !m_audioPlayer->IsLoaded() || m_segmentSpans.empty()) {
        SetHighlightedSegment(-1, false);
        return;
    }

    int64_t durMs = m_audioPlayer->GetDurationMs();
    int64_t posMs = m_isSeekDragging
        ? static_cast<int64_t>(m_seekDragRatio * durMs)
        : m_audioPlayer->GetPositionMs();

    // 播放到末尾停止时清除高亮；暂停在中间时保留高亮便于核对
    if (!m_audioPlayer->IsPlaying() && !m_isSeekDragging && !forceScroll) {
        if (durMs > 0 && (posMs == 0 || posMs >= durMs - 100)) {
            SetHighlightedSegment(-1, false);
        }
        return;
    }

    int targetIdx = FindSegmentIndexForTime(posMs);
    SetHighlightedSegment(targetIdx, true, false);
    if (forceScroll && targetIdx >= 0 && m_historyCtrl) {
        m_historyCtrl->ShowPosition(m_segmentSpans[static_cast<size_t>(targetIdx)].charStart);
    }
}

void SubtitleView::OnHistoryTextClicked() {
    bool isFileMode = (m_audioSourceChoice && m_audioSourceChoice->GetSelection() == 2);
    if (!isFileMode || !m_historyCtrl || !m_audioPlayer || !m_audioPlayer->IsLoaded() || m_segmentSpans.empty()) {
        return;
    }

    // 若用户正在划词选中文本准备复制，不误触跳转音频进度
    long selFrom = 0, selTo = 0;
    m_historyCtrl->GetSelection(&selFrom, &selTo);
    if (selFrom != selTo) {
        return;
    }

    long clickPos = m_historyCtrl->GetInsertionPoint();
    for (size_t i = 0; i < m_segmentSpans.size(); ++i) {
        const auto& sp = m_segmentSpans[i];
        if (sp.startMs >= 0 && clickPos >= sp.charStart && clickPos <= sp.charEnd) {
            ClearUserScrollCooldown();
            m_audioPlayer->SeekMs(sp.startMs);
            SetHighlightedSegment(static_cast<int>(i), false, true);
            UpdateAudioPlayerUI();
            return;
        }
    }
}

void SubtitleView::UpdateAudioPlayerUI() {
    bool loaded = m_audioPlayer && m_audioPlayer->IsLoaded();
    bool playing = loaded && m_audioPlayer->IsPlaying();
    int64_t durMs = loaded ? m_audioPlayer->GetDurationMs() : 0;
    int64_t posMs = loaded ? (m_isSeekDragging ? static_cast<int64_t>(m_seekDragRatio * durMs) : m_audioPlayer->GetPositionMs()) : 0;

    if (m_playerCurTimeLabel) {
        m_playerCurTimeLabel->SetLabel(FormatShortTime(posMs));
    }
    if (m_playerTotalTimeLabel) {
        m_playerTotalTimeLabel->SetLabel(FormatShortTime(durMs));
    }
    if (m_playPauseBtn) {
        m_playPauseBtn->SetButtonStyle(playing ? ButtonStyle::Primary : ButtonStyle::Secondary);
        m_playPauseBtn->SetIcon(playing ? SVG::PAUSE : SVG::PLAY, dip(14, 14),
                                playing ? *wxWHITE : wxNullColour);
        m_playPauseBtn->SetToolTip(playing ? TR("subtitle.player.pause_tip") : TR("subtitle.player.play_tip"));
        m_playPauseBtn->Refresh();
    }
    if (m_playerSeekBar) {
        m_playerSeekBar->Refresh(false);
    }
    SyncTranscriptHighlight(false);
}

void SubtitleView::OnPlayPauseClicked(wxCommandEvent& WXUNUSED(event)) {
    if (!m_audioPlayer || !m_audioPlayer->IsLoaded()) return;

    if (m_audioPlayer->IsPlaying()) {
        m_audioPlayer->Pause();
        if (m_playerTimer.IsRunning()) {
            m_playerTimer.Stop();
        }
    } else {
        ClearUserScrollCooldown();
        if (m_audioPlayer->Play() && !m_playerTimer.IsRunning()) {
            m_playerTimer.Start(100);
        }
    }
    UpdateAudioPlayerUI();
}

void SubtitleView::OnSeekRelative(int64_t deltaMs) {
    if (!m_audioPlayer || !m_audioPlayer->IsLoaded()) return;
    ClearUserScrollCooldown();
    int64_t target = m_audioPlayer->GetPositionMs() + deltaMs;
    m_audioPlayer->SeekMs(target);
    UpdateAudioPlayerUI();
    SyncTranscriptHighlight(true);
}

void SubtitleView::OnPaintSeekBar(wxPaintEvent& WXUNUSED(event)) {
    wxAutoBufferedPaintDC dc(m_playerSeekBar);
    wxSize sz = m_playerSeekBar->GetClientSize();
    if (sz.x <= 0 || sz.y <= 0) return;

    auto p = ThemeColors::GetCurrentPalette();
    dc.SetBackground(wxBrush(p.cardBg));
    dc.Clear();

    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) return;

    double padX = 8.0_dip;
    double trackW = std::max(10.0, sz.x - padX * 2.0);
    double trackH = 6.0_dip;
    double trackY = (sz.y - trackH) / 2.0;

    // 轨道底色
    gc->SetBrush(gc->CreateBrush(wxBrush(p.windowBg)));
    gc->SetPen(gc->CreatePen(wxPen(p.cardBorder, 1.0)));
    gc->DrawRoundedRectangle(padX, trackY, trackW, trackH, trackH / 2.0);

    bool loaded = m_audioPlayer && m_audioPlayer->IsLoaded() && m_audioPlayer->GetDurationMs() > 0;
    double ratio = 0.0;
    if (loaded) {
        ratio = m_isSeekDragging
            ? m_seekDragRatio
            : std::clamp(static_cast<double>(m_audioPlayer->GetPositionMs()) /
                         static_cast<double>(m_audioPlayer->GetDurationMs()), 0.0, 1.0);
    }

    double fillW = trackW * ratio;
    if (loaded && fillW > 1.0) {
        gc->SetBrush(gc->CreateBrush(wxBrush(p.accentPrimary)));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRoundedRectangle(padX, trackY, fillW, trackH, trackH / 2.0);
    }

    if (loaded) {
        double thumbR = (m_isSeekHovering || m_isSeekDragging) ? 7.0_dip : 5.5_dip;
        double cx = padX + fillW;
        double cy = sz.y / 2.0;
        gc->SetBrush(gc->CreateBrush(wxBrush(p.accentPrimary)));
        gc->SetPen(gc->CreatePen(wxPen(*wxWHITE, 2)));
        gc->DrawEllipse(cx - thumbR, cy - thumbR, thumbR * 2.0, thumbR * 2.0);
    }
}

void SubtitleView::OnSeekBarMouseDown(wxMouseEvent& event) {
    if (!m_audioPlayer || !m_audioPlayer->IsLoaded() || m_audioPlayer->GetDurationMs() <= 0) return;
    ClearUserScrollCooldown();
    wxSize sz = m_playerSeekBar->GetClientSize();
    double padX = 8.0_dip;
    double trackW = std::max(10.0, sz.x - padX * 2.0);
    m_seekDragRatio = std::clamp((event.GetPosition().x - padX) / trackW, 0.0, 1.0);
    m_isSeekDragging = true;
    if (!m_playerSeekBar->HasCapture()) {
        m_playerSeekBar->CaptureMouse();
    }
    UpdateAudioPlayerUI();
}

void SubtitleView::OnSeekBarMouseMove(wxMouseEvent& event) {
    if (!m_isSeekDragging || !event.Dragging() || !event.LeftIsDown()) return;
    wxSize sz = m_playerSeekBar->GetClientSize();
    double padX = 8.0_dip;
    double trackW = std::max(10.0, sz.x - padX * 2.0);
    m_seekDragRatio = std::clamp((event.GetPosition().x - padX) / trackW, 0.0, 1.0);
    UpdateAudioPlayerUI();
}

void SubtitleView::OnSeekBarMouseUp(wxMouseEvent& WXUNUSED(event)) {
    if (!m_isSeekDragging) return;
    m_isSeekDragging = false;
    if (m_playerSeekBar && m_playerSeekBar->HasCapture()) {
        m_playerSeekBar->ReleaseMouse();
    }
    if (m_audioPlayer && m_audioPlayer->IsLoaded() && m_audioPlayer->GetDurationMs() > 0) {
        int64_t targetMs = static_cast<int64_t>(m_seekDragRatio * m_audioPlayer->GetDurationMs());
        m_audioPlayer->SeekMs(targetMs);
    }
    ClearUserScrollCooldown();
    UpdateAudioPlayerUI();
    SyncTranscriptHighlight(true);
}

void SubtitleView::OnOptionCheckChanged(wxCommandEvent& WXUNUSED(event)) {
    m_bilingual = m_bilingualCheck ? m_bilingualCheck->GetValue() : true;
    m_clickThrough = m_clickThroughCheck ? m_clickThroughCheck->GetValue() : false;
    if (m_subtitleService) {
        m_subtitleService->SetTranslationEnabled(m_bilingual);
    }
    SaveCurrentPrefs();
    RebuildHistoryText();
}

void SubtitleView::SyncClickThroughState(bool locked) {
    m_clickThrough = locked;
    if (m_clickThroughCheck) m_clickThroughCheck->SetValue(locked);
    SaveCurrentPrefs();
}

void SubtitleView::SyncBilingualState(bool bilingual) {
    m_bilingual = bilingual;
    if (m_bilingualCheck) m_bilingualCheck->SetValue(bilingual);
    if (m_subtitleService) {
        m_subtitleService->SetTranslationEnabled(m_bilingual);
    }
    SaveCurrentPrefs();
    RebuildHistoryText();
}

void SubtitleView::SyncFontSizeState(int fontSize) {
    m_fontSize = std::clamp(fontSize, 12, 36);
    SaveCurrentPrefs();
}

void SubtitleView::SyncOverlayVisibility(bool visible) {
    m_overlayVisible = visible;
    if (!m_overlayBtn) return;
    auto palette = ThemeColors::GetCurrentPalette();
    m_overlayBtn->SetLabel(visible ? TR("subtitle.btn.hide_overlay") : TR("subtitle.btn.show_overlay"));
    m_overlayBtn->SetIcon(SVG::SUBTITLE, dip(15, 15), visible ? palette.accentPrimary : wxNullColour);
    m_overlayBtn->Refresh();
}

void SubtitleView::HandleSubtitleSegment(const SubtitleSegment& seg) {
    // 1. 实时草稿或流式译文增量帧：仅在当前页面可见时刷新顶部胶囊条，绝不触发历史文本框全量 CoreText 重排
    if (!seg.isFinal || seg.isTranslationPartial) {
        if (IsShownOnScreen() && m_liveDraftLabel) {
            if (seg.isTranslationPartial && !seg.translatedText.empty()) {
                m_liveDraftLabel->SetLabel(wxString::FromUTF8(seg.translatedText));
            } else {
                wxString draft = TR_FMT("subtitle.draft.live", seg.sourceText);
                m_liveDraftLabel->SetLabel(draft);
            }
        }
        return;
    }

    // 2. 定稿片段：优先从队尾反向查找同 ID（均摊 O(1)）更新译文，或追加新句
    bool updated = false;
    for (auto it = m_finalSegments.rbegin(); it != m_finalSegments.rend(); ++it) {
        if (it->id == seg.id) {
            *it = seg;
            updated = true;
            break;
        }
    }
    if (!updated) {
        m_finalSegments.push_back(seg);
        if (m_finalSegments.size() > kMaxHistorySegments) {
            m_finalSegments.erase(m_finalSegments.begin());
        }
    }

    // 3. 隐藏态懒刷新（Dirty Flag）：用户仅看悬浮窗时跳过全部历史文本框重排，切回页面再一次性渲染
    if (!IsShownOnScreen()) {
        m_historyDirty = true;
        return;
    }

    if (m_liveDraftLabel) {
        if (!seg.translatedText.empty()) {
            m_liveDraftLabel->SetLabel(wxString::FromUTF8(seg.translatedText));
        } else {
            m_liveDraftLabel->SetLabel(wxString::FromUTF8(seg.sourceText));
        }
    }

    m_historyDirty = false;
    RebuildHistoryText();
}

void SubtitleView::RebuildHistoryText() {
    if (!m_historyCtrl) return;

    m_segmentSpans.clear();
    m_segmentSpans.reserve(m_finalSegments.size());

    wxString fullText;
    for (size_t i = 0; i < m_finalSegments.size(); ++i) {
        const auto& s = m_finalSegments[i];
        long charStart = static_cast<long>(fullText.length());

        fullText += wxString::FromUTF8("[" + s.timestamp + "]");
        if (!s.detectedLang.empty()) {
            fullText += wxString::FromUTF8(" [" + s.detectedLang + "]");
        }
        fullText += L" ";
        fullText += wxString::FromUTF8(s.sourceText);
        fullText += L"\n";

        if (m_bilingual && !s.translatedText.empty() && s.translatedText != s.sourceText) {
            fullText += L"    ";
            fullText += wxString::FromUTF8(s.translatedText);
            fullText += L"\n";
        }

        long charEnd = static_cast<long>(fullText.length());
        m_segmentSpans.push_back({ i, s.startMs, s.endMs, charStart, charEnd });

        fullText += L"\n";
    }

    bool preserveScroll = IsUserScrollingActive() || (m_audioPlayer && m_audioPlayer->IsPlaying());
    m_historyCtrl->SetValue(fullText, preserveScroll);
    if (!preserveScroll) {
        m_historyCtrl->SetInsertionPointEnd();
    }
    UpdateHistoryEmptyState();

    // 重建文本后恢复当前音频播放位置对应的高亮段落
    int prevHighlight = m_highlightedSegIdx;
    m_highlightedSegIdx = -1;
    if (prevHighlight >= 0 && static_cast<size_t>(prevHighlight) < m_segmentSpans.size()) {
        SetHighlightedSegment(prevHighlight, false, true);
    } else if (m_audioPlayer && m_audioPlayer->IsLoaded() && m_audioPlayer->IsPlaying()) {
        SyncTranscriptHighlight(false);
    }
}

void SubtitleView::OnCopyAll(wxCommandEvent& WXUNUSED(event)) {
    if (!m_historyCtrl) return;
    wxString text = m_historyCtrl->GetValue();
    if (text.IsEmpty()) return;
    ClipboardHelper::SetClipboardText(text.ToUTF8().data());
    if (m_statusText) {
        m_statusText->SetLabel(TR("subtitle.status.copied"));
    }
}

void SubtitleView::OnExportSrt(wxCommandEvent& WXUNUSED(event)) {
    if (m_finalSegments.empty()) {
        wxMessageBox(TR("subtitle.msg.export_empty"), TR("subtitle.msg.title"), wxOK | wxICON_INFORMATION, this);
        return;
    }

    wxFileDialog saveDlg(this, TR("subtitle.dlg.export_srt"), "", "LinguaAlpaca_Subtitles.srt",
                         "SubRip Subtitle (*.srt)|*.srt|Text Files (*.txt)|*.txt",
                         wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (saveDlg.ShowModal() != wxID_OK) return;

    std::string outPath = saveDlg.GetPath().ToUTF8().data();
    std::ofstream ofs(outPath, std::ios::binary);
    if (!ofs.is_open()) {
        wxMessageBox(TR("subtitle.msg.export_failed"), TR("subtitle.msg.title"), wxOK | wxICON_ERROR, this);
        return;
    }

    // UTF-8 BOM for Windows Notepad/media player compatibility
    ofs << "\xEF\xBB\xBF";
    for (size_t i = 0; i < m_finalSegments.size(); ++i) {
        const auto& s = m_finalSegments[i];
        int64_t startMs = (s.startMs >= 0) ? s.startMs : static_cast<int64_t>(i * 4000);
        int64_t endMs = (s.endMs > startMs) ? s.endMs : (startMs + 4000);
        ofs << (i + 1) << "\n";
        ofs << FormatSrtTimeMs(startMs) << " --> " << FormatSrtTimeMs(endMs) << "\n";
        ofs << s.sourceText << "\n";
        if (m_bilingual && !s.translatedText.empty() && s.translatedText != s.sourceText) {
            ofs << s.translatedText << "\n";
        }
        ofs << "\n";
    }

    if (m_statusText) {
        m_statusText->SetLabel(TR("subtitle.status.exported"));
    }
}

void SubtitleView::OnClearHistory(wxCommandEvent& WXUNUSED(event)) {
    m_finalSegments.clear();
    m_segmentSpans.clear();
    m_highlightedSegIdx = -1;
    if (m_historyCtrl) m_historyCtrl->Clear();
    if (m_liveDraftLabel) m_liveDraftLabel->SetLabel(TR("subtitle.draft.idle"));
    UpdateHistoryEmptyState();
}

void SubtitleView::UpdateHistoryEmptyState() {
    bool isEmpty = m_finalSegments.empty();
    bool changed = false;
    if (m_historyEmptyLabel && m_historyEmptyLabel->IsShown() != isEmpty) {
        m_historyEmptyLabel->Show(isEmpty);
        changed = true;
    }
    if (m_historyCtrl && m_historyCtrl->IsShown() != !isEmpty) {
        m_historyCtrl->Show(!isEmpty);
        changed = true;
    }
    if (changed && m_historyCard) {
        m_historyCard->Layout();
    }
}

void SubtitleView::OnPaintLevelMeter(wxPaintEvent& WXUNUSED(event)) {
    wxAutoBufferedPaintDC dc(m_levelMeterPanel);
    wxSize sz = m_levelMeterPanel->GetClientSize();
    if (sz.x <= 0 || sz.y <= 0) return;

    auto p = ThemeColors::GetCurrentPalette();
    dc.SetBackground(wxBrush(p.cardBg));
    dc.Clear();

    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) return;

    double radius = sz.y / 2.0;
    gc->SetBrush(gc->CreateBrush(wxBrush(p.windowBg)));
    gc->SetPen(gc->CreatePen(wxPen(p.cardBorder, 1.0)));
    gc->DrawRoundedRectangle(0.5, 0.5, sz.x - 1.0, sz.y - 1.0, radius);

    bool isFileMode = (m_audioSourceChoice && m_audioSourceChoice->GetSelection() == 2);
    if (isFileMode) {
        double fillW = (sz.x - 4.0) * std::clamp(m_fileProgress, 0.0f, 1.0f);
        if (fillW > 2.0) {
            wxColour barColor = (m_fileProgress >= 0.999f) ? p.accentGreen : p.accentPrimary;
            gc->SetBrush(gc->CreateBrush(wxBrush(barColor)));
            gc->SetPen(*wxTRANSPARENT_PEN);
            gc->DrawRoundedRectangle(2.0, 2.0, fillW, sz.y - 4.0, std::max(1.0, radius - 1.5));
        }
        return;
    }

    // 实时模式：映射 RMS (0.002 ~ 0.25) 到可视化比例 [0, 1]
    float normalized = std::clamp(std::sqrt(m_currentRmsLevel * 4.0f), 0.0f, 1.0f);
    double fillW = (sz.x - 4.0) * normalized;
    if (fillW > 2.0) {
        wxColour barColor = p.accentGreen;
        if (normalized > 0.85f) {
            barColor = wxColour(239, 68, 68);
        } else if (normalized > 0.6f) {
            barColor = wxColour(245, 158, 11);
        }
        gc->SetBrush(gc->CreateBrush(wxBrush(barColor)));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRoundedRectangle(2.0, 2.0, fillW, sz.y - 4.0, std::max(1.0, radius - 1.5));
    }
}

void SubtitleView::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);
    m_theme.Apply(this, palette);
    if (m_liveDraftLabel) {
        m_liveDraftLabel->SetForegroundColour(palette.accentPrimary);
    }
    if (m_historyCtrl) {
        m_historyCtrl->SetBackgroundColour(palette.cardBg);
        m_historyCtrl->SetForegroundColour(palette.textPrimary);
        if (m_highlightedSegIdx >= 0) {
            ApplySegmentStyle(m_highlightedSegIdx, true);
        }
        m_historyCtrl->Refresh();
    }
    UpdateBadges();
    Refresh();
}

void SubtitleView::ApplyLanguage() {
    m_i18n.Apply(this);
    LoadSavedPrefs();
    UpdateRunButtonState(m_isRunning);
    UpdateBadges();
    if (!m_isRunning && m_statusText) {
        bool isFileMode = (m_audioSourceChoice && m_audioSourceChoice->GetSelection() == 2);
        m_statusText->SetLabel(isFileMode ? TR("subtitle.file.status_ready") : TR("subtitle.status.ready"));
        m_statusText->Refresh();
    }
    if (!m_isRunning && m_liveDraftLabel) {
        m_liveDraftLabel->SetLabel(TR("subtitle.draft.idle"));
        m_liveDraftLabel->Refresh();
        if (m_liveDraftBar) {
            m_liveDraftBar->Layout();
            m_liveDraftBar->Refresh();
        }
    }
    Layout();
    Refresh();
}

} // namespace LinguaAlpaca::UI
