#include "SettingsView.hpp"
#include "core/I18n.hpp"
#include "widgets/AboutDialog.hpp"
#include "core/ClipboardHelper.hpp"
#include "core/Downloader.hpp"
#include "engine/DocLayoutEngine.hpp"
#include "engine/SenseVoiceAsrEngine.hpp"
#include "engine/CohereAsrEngine.hpp"
#include "engine/SileroVadEngine.hpp"
#include "theme/IconManager.hpp"
#include "theme/Theme.hpp"
#include "theme/PlatformThemeHelper.hpp"
#include <wx/clipbrd.h>
#include <wx/dcbuffer.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/graphics.h>
#include <wx/utils.h>

namespace LinguaAlpaca::UI {

SettingsView::SettingsView(wxWindow* parent, std::shared_ptr<ModelManager> modelManager, wxWindowID id)
    : wxPanel(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_modelManager(std::move(modelManager)) {
    if (m_modelManager) {
        m_configManager = m_modelManager->GetConfigManager();
    }
    InitUI();

    m_statusTimer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        UpdateTranslationStatus();
        UpdateOcrStatus();
        UpdateLayoutStatus();
        UpdateAsrStatus();
    });
}

SettingsView::~SettingsView() {
    if (m_statusTimer.IsRunning()) {
        m_statusTimer.Stop();
    }
}

bool SettingsView::Show(bool show) {
    bool res = wxPanel::Show(show);
    if (show) {
        UpdateTranslationStatus();
        UpdateOcrStatus();
        UpdateLayoutStatus();
        UpdateAsrStatus();
        if (!m_statusTimer.IsRunning()) {
            m_statusTimer.Start(1500);
        }
    } else {
        if (m_statusTimer.IsRunning()) {
            m_statusTimer.Stop();
        }
    }
    return res;
}

void SettingsView::SetupRoundedPanelStyle(wxPanel* panel, float radiusDip, bool isInner) {
    if (!panel)
        return;
    panel->SetBackgroundStyle(wxBG_STYLE_PAINT);
    panel->Bind(wxEVT_PAINT, [panel, radiusDip, isInner](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(panel);
        wxSize size = panel->GetClientSize();
        if (size.x <= 0 || size.y <= 0)
            return;
        auto palette = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(isInner ? palette.cardBg : palette.windowBg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (gc) {
            gc->SetBrush(gc->CreateBrush(wxBrush(isInner ? palette.windowBg : palette.cardBg)));
            gc->SetPen(gc->CreatePen(wxPen(palette.cardBorder, 1.0)));
            gc->DrawRoundedRectangle(1, 1, size.x - 2, size.y - 2, radiusDip);
        }
    });
}

void SettingsView::SetupCardStyle(wxPanel* card) {
    SetupRoundedPanelStyle(card, 12.0_dip, false);
}

void SettingsView::SetupInnerConsoleStyle(wxPanel* panel) {
    SetupRoundedPanelStyle(panel, 8.0_dip, true);
}

wxString SettingsView::FormatNumberWithCommas(uint32_t num) {
    wxString s = wxString::Format("%u", num);
    int insertPos = static_cast<int>(s.length()) - 3;
    while (insertPos > 0) {
        s.insert(insertPos, ",");
        insertPos -= 3;
    }
    return s;
}

void SettingsView::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    // 视口容器 (启用 wxCLIP_CHILDREN 防止向上平移时绘制溢出)
    m_viewport = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxCLIP_CHILDREN | wxBORDER_NONE);
    m_viewport->SetBackgroundColour(palette.windowBg);

    // 实际内容画板 (承载所有设置卡片控件)
    m_contentPanel = new wxPanel(m_viewport, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_contentPanel->SetBackgroundColour(palette.windowBg);

    // 现代化细条滑动条
    m_scrollBar = new ScrollBar(this, [this](int pixelY) { ScrollTo(pixelY); });

    // 吸顶固定顶部面板 (Sticky Header Bar + Segmented Capsule Tabs)
    m_topStickyPanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_topStickyPanel->SetBackgroundColour(palette.windowBg);
    m_topStickyPanel->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_topStickyPanel->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_topStickyPanel);
        wxSize size = m_topStickyPanel->GetClientSize();
        if (size.x <= 0 || size.y <= 0)
            return;
        auto palette = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(palette.windowBg));
        dc.Clear();
        dc.SetPen(wxPen(palette.cardBorder, 1));
        dc.DrawLine(0, size.y - 1, size.x, size.y - 1);
    });

    wxBoxSizer* topStickySizer = new wxBoxSizer(wxVERTICAL);

    // 顶部标题 + 副标题行
    wxBoxSizer* titleRowSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle titleBundle = IconManager::GetIconBundle(SVG::SETTINGS, wxSize(22, 22), palette.accentPrimary);
    m_headerTitleIcon = new wxStaticBitmap(m_topStickyPanel, wxID_ANY, titleBundle);

    wxBoxSizer* titleTextSizer = new wxBoxSizer(wxVERTICAL);
    m_titleText = new wxStaticText(m_topStickyPanel, wxID_ANY, TR("settings.title"));
    m_titleText->SetFont(ThemeFont::GetFont(FontRole::SectionTitle));
    m_titleText->SetForegroundColour(palette.textPrimary);

    m_subTitleText = new wxStaticText(m_topStickyPanel, wxID_ANY, TR("settings.subtitle"));
    m_subTitleText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_subTitleText->SetForegroundColour(palette.textSecondary);

    titleTextSizer->Add(m_titleText, 0, wxBOTTOM, 2_dip);
    titleTextSizer->Add(m_subTitleText, 0);

    titleRowSizer->Add(m_headerTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, Layout::TitleIconGap());
    titleRowSizer->Add(titleTextSizer, 1, wxALIGN_CENTER_VERTICAL);
    topStickySizer->Add(titleRowSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, Layout::PagePadding());

    // 吸顶 Segmented Bar 分段胶囊选项卡
    std::vector<SegmentItem> segmentItems = {
        {0, TR("settings.tab.models"), SVG::MODEL_LOAD},
        {1, TR("settings.tab.selection"), SVG::TRANSLATE},
        {2, TR("settings.tab.dict"), SVG::DICTIONARY},
        {3, TR("settings.tab.general"), SVG::SETTINGS}
    };
    m_segmentedBar = new SegmentedBar(m_topStickyPanel, segmentItems, [this](int index) { OnSegmentChanged(index); });
    topStickySizer->Add(m_segmentedBar, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, Layout::ContentPadding());
    m_topStickyPanel->SetSizer(topStickySizer);

    // 主布局：顶部固定 Header + 底部 (视口 + 滚动条)
    wxBoxSizer* rootSizer = new wxBoxSizer(wxVERTICAL);
    rootSizer->Add(m_topStickyPanel, 0, wxEXPAND);

    wxBoxSizer* bodySizer = new wxBoxSizer(wxHORIZONTAL);
    bodySizer->Add(m_viewport, 1, wxEXPAND);
    bodySizer->Add(m_scrollBar, 0, wxEXPAND | wxTOP | wxBOTTOM, 4_dip);
    rootSizer->Add(bodySizer, 1, wxEXPAND);

    SetSizer(rootSizer);

    m_mainSizer = new wxBoxSizer(wxVERTICAL);
    m_mainSizer->AddSpacer(Layout::ContentPadding());
    auto addCard = [this](wxPanel* card) {
        m_mainSizer->Add(card, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());
    };

    // ====================================================================
    // Group 1: 翻译大模型 (Translation Model Settings Card)
    // ====================================================================
    m_modelCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_modelCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_modelCard);

    wxBoxSizer* modelCardSizer = new wxBoxSizer(wxVERTICAL);

    // 卡片标题 + 状态指示
    wxBoxSizer* cardTitleSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle cardTitleBundle = IconManager::GetIconBundle(SVG::MODEL_LOAD, wxSize(18, 18), palette.accentPrimary);
    m_modelCardIcon = new wxStaticBitmap(m_modelCard, wxID_ANY, cardTitleBundle);

    m_modelCardTitle = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.trans.title"));
    m_modelCardTitle->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_modelCardTitle->SetForegroundColour(palette.textPrimary);

    m_statusBadge = new StatusBadge(m_modelCard);

    cardTitleSizer->Add(m_modelCardIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    cardTitleSizer->Add(m_modelCardTitle, 0, wxALIGN_CENTER_VERTICAL);
    cardTitleSizer->AddStretchSpacer(1);
    cardTitleSizer->Add(m_statusBadge, 0, wxALIGN_CENTER_VERTICAL);

    modelCardSizer->Add(cardTitleSizer, 0, wxEXPAND | wxALL, 16_dip);

    // 模型文件路径选择行 (统一 90_dip 标签对齐)
    wxBoxSizer* pathSizer = new wxBoxSizer(wxHORIZONTAL);
    m_modelPathLabel = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.trans.file_label"), wxDefaultPosition, dip(90, -1));
    m_modelPathLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_modelPathLabel->SetForegroundColour(palette.textPrimary);

    m_modelPathCtrl = new CustomInputBox(m_modelCard, wxID_ANY, L"", TR("settings.trans.file_placeholder"), wxDefaultPosition, wxSize(-1, 38_dip));
    m_modelPathCtrl->SetPrefixIcon(SVG::MODEL_LOAD, dip(16, 16));

    m_browseBtn = new CustomButton(m_modelCard, wxID_ANY, TR("common.browse"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 38));
    m_browseBtn->SetIcon(SVG::BROWSE, dip(16, 16));

    m_openDirBtn = new CustomButton(m_modelCard, wxID_ANY, TR("settings.open_model_dir"), ButtonStyle::Secondary, wxDefaultPosition, dip(145, 38));
    m_openDirBtn->SetIcon(SVG::FOLDER_OPEN, dip(16, 16));

    pathSizer->Add(m_modelPathLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    pathSizer->Add(m_modelPathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    pathSizer->Add(m_browseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    pathSizer->Add(m_openDirBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    modelCardSizer->Add(pathSizer, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // 运行参数设置行
    wxBoxSizer* modelParamSizer = new wxBoxSizer(wxHORIZONTAL);

    m_modelGpuLabel = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.compute_accel"), wxDefaultPosition, dip(90, -1));
    m_modelGpuLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_modelGpuLabel->SetForegroundColour(palette.textPrimary);

    wxArrayString gpuModes;
    gpuModes.Add(TR("settings.gpu.accel"));
    gpuModes.Add(TR("settings.gpu.cpu_only"));
    gpuModes.Add(TR("settings.gpu.custom"));
    m_modelGpuModeChoice = new CustomChoice(m_modelCard, wxID_ANY, wxDefaultPosition, dip(195, 34), gpuModes);
    m_modelGpuModeChoice->SetSelection(0);

    m_modelNglLabel = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.ngl_layers"));
    m_modelNglLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_modelNglLabel->SetForegroundColour(palette.textPrimary);
    m_modelNglLabel->Show(false);

    m_modelNglCtrl = new CustomInputBox(m_modelCard, wxID_ANY, L"99", L"99", wxDefaultPosition, dip(70, 34));
    m_modelNglCtrl->Show(false);

    m_modelPortLabel = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.port"));
    m_modelPortLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_modelPortLabel->SetForegroundColour(palette.textPrimary);

    m_modelPortCtrl = new CustomInputBox(m_modelCard, wxID_ANY, L"0", TR("settings.port_auto_hint"), wxDefaultPosition, dip(80, 34));

    m_modelCtxLabel = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.context"));
    m_modelCtxLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_modelCtxLabel->SetForegroundColour(palette.textPrimary);

    m_modelCtxCtrl = new CustomInputBox(m_modelCard, wxID_ANY, L"2048", L"2048", wxDefaultPosition, dip(80, 34));

    m_modelParallelLabel = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.trans.parallel_label"), wxDefaultPosition, dip(90, -1));
    m_modelParallelLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_modelParallelLabel->SetForegroundColour(palette.textPrimary);

    wxArrayString transParallelModes;
    transParallelModes.Add(TR("settings.trans.parallel.1"));
    transParallelModes.Add(TR("settings.trans.parallel.2"));
    transParallelModes.Add(TR("settings.trans.parallel.3"));
    transParallelModes.Add(TR("settings.trans.parallel.4"));
    m_modelParallelChoice = new CustomChoice(m_modelCard, wxID_ANY, wxDefaultPosition, dip(170, 34), transParallelModes);
    m_modelParallelChoice->SetSelection(0);
    m_modelParallelChoice->SetToolTip(TR("settings.trans.parallel_tip"));

    m_modelParallelHint = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.trans.parallel_hint"));
    m_modelParallelHint->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_modelParallelHint->SetForegroundColour(palette.textSecondary);

    modelParamSizer->Add(m_modelGpuLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    modelParamSizer->Add(m_modelGpuModeChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    modelParamSizer->Add(m_modelNglLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    modelParamSizer->Add(m_modelNglCtrl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    modelParamSizer->Add(m_modelPortLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    modelParamSizer->Add(m_modelPortCtrl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    modelParamSizer->Add(m_modelCtxLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    modelParamSizer->Add(m_modelCtxCtrl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);

    modelCardSizer->Add(modelParamSizer, 0, wxEXPAND | wxBOTTOM, 10_dip);

    // 并发参数设置行（翻译服务槽位 / 文档翻译并发度）
    wxBoxSizer* modelParallelSizer = new wxBoxSizer(wxHORIZONTAL);
    modelParallelSizer->Add(m_modelParallelLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    modelParallelSizer->Add(m_modelParallelChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    modelParallelSizer->Add(m_modelParallelHint, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    modelCardSizer->Add(modelParallelSizer, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // 本地 API 访问端点展示卡片
    m_modelApiPanel = new wxPanel(m_modelCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_modelApiPanel->SetBackgroundColour(palette.windowBg);
    SetupInnerConsoleStyle(m_modelApiPanel);

    wxBoxSizer* apiPanelSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer* apiTextSizer = new wxBoxSizer(wxVERTICAL);

    m_modelApiStatusText = new wxStaticText(m_modelApiPanel, wxID_ANY, TR("settings.api.offline"));
    m_modelApiStatusText->SetFont(ThemeFont::GetFont(FontRole::Control, true));
    m_modelApiStatusText->SetForegroundColour(palette.textSecondary);

    m_modelApiUrlText = new wxStaticText(m_modelApiPanel, wxID_ANY, TR("settings.api.url_pending"));
    m_modelApiUrlText->SetFont(ThemeFont::GetMonoFont(FontRole::Control));
    m_modelApiUrlText->SetForegroundColour(palette.textSecondary);

    apiTextSizer->Add(m_modelApiStatusText, 0, wxBOTTOM, 3_dip);
    apiTextSizer->Add(m_modelApiUrlText, 0);

    m_modelCopyApiBtn = new CustomButton(m_modelApiPanel, wxID_ANY, TR("settings.api.copy_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(132, 32));
    m_modelCopyApiBtn->SetIcon(SVG::COPY, dip(14, 14));

    apiPanelSizer->Add(apiTextSizer, 1, wxALIGN_CENTER_VERTICAL | wxALL, 10_dip);
    apiPanelSizer->Add(m_modelCopyApiBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    m_modelApiPanel->SetSizer(apiPanelSizer);

    modelCardSizer->Add(m_modelApiPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 14_dip);

    // 操作按钮 (`保存配置` / `启动/重启服务` / `停止服务` / `测试推理`)
    wxBoxSizer* actionSizer = new wxBoxSizer(wxHORIZONTAL);
    m_saveBtn = new CustomButton(m_modelCard, wxID_ANY, TR("settings.save_config"), ButtonStyle::Primary, wxDefaultPosition, dip(122, 38));
    m_saveBtn->SetIcon(SVG::SAVE, dip(15, 15), *wxWHITE);

    m_startBtn = new CustomButton(m_modelCard, wxID_ANY, TR("settings.start_restart"), ButtonStyle::Secondary, wxDefaultPosition, dip(152, 38));
    m_startBtn->SetIcon(SVG::START, dip(15, 15));

    m_stopBtn = new CustomButton(m_modelCard, wxID_ANY, TR("settings.stop_service"), ButtonStyle::Danger, wxDefaultPosition, dip(122, 38));
    m_stopBtn->SetIcon(SVG::STOP, dip(15, 15), *wxWHITE);

    m_testBtn = new CustomButton(m_modelCard, wxID_ANY, TR("settings.test_inference"), ButtonStyle::Secondary, wxDefaultPosition, dip(128, 38));
    m_testBtn->SetIcon(SVG::TEST, dip(15, 15));

    actionSizer->Add(m_saveBtn, 0, wxRIGHT, 10_dip);
    actionSizer->Add(m_startBtn, 0, wxRIGHT, 10_dip);
    actionSizer->Add(m_stopBtn, 0, wxRIGHT, 10_dip);
    actionSizer->Add(m_testBtn, 0);
    modelCardSizer->Add(actionSizer, 0, wxLEFT | wxBOTTOM, 14_dip);

    // 底部模型下载链接说明
    wxBoxSizer* modelFooterSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle modelInfoBundle = IconManager::GetIconBundle(SVG::INFO, wxSize(15, 15), palette.accentPrimary);
    m_modelInfoIcon = new wxStaticBitmap(m_modelCard, wxID_ANY, modelInfoBundle);

    wxStaticText* modelFooterLabel = new wxStaticText(m_modelCard, wxID_ANY, TR("settings.model_download_label"));
    modelFooterLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    modelFooterLabel->SetForegroundColour(palette.textSecondary);
    m_i18n.BindLabel(modelFooterLabel, "settings.model_download_label");

    m_transModelLink = new wxHyperlinkCtrl(m_modelCard, wxID_ANY,
                                           wxString::FromUTF8(ModelPresets::Translation::kLinkLabel),
                                           wxString::FromUTF8(ModelPresets::Translation::kDownloadUrl));
    m_transModelLink->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_transModelLink->SetNormalColour(palette.accentPrimary);
    m_transModelLink->SetHoverColour(palette.accentHover);

    modelFooterSizer->Add(m_modelInfoIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    modelFooterSizer->Add(modelFooterLabel, 0, wxALIGN_CENTER_VERTICAL);
    modelFooterSizer->Add(m_transModelLink, 0, wxALIGN_CENTER_VERTICAL);
    modelCardSizer->Add(modelFooterSizer, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_modelCard->SetSizer(modelCardSizer);
    addCard(m_modelCard);

    // ====================================================================
    // Group 2: OCR 视觉识别模型 (OCR Model Settings Card)
    // ====================================================================
    m_ocrCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_ocrCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_ocrCard);

    wxBoxSizer* ocrCardSizer = new wxBoxSizer(wxVERTICAL);

    // 卡片标题 + 状态指示
    wxBoxSizer* ocrTitleSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle ocrTitleBundle = IconManager::GetIconBundle(SVG::OCR, wxSize(18, 18), palette.accentPrimary);
    m_ocrTitleIcon = new wxStaticBitmap(m_ocrCard, wxID_ANY, ocrTitleBundle);

    m_ocrTitleText = new wxStaticText(m_ocrCard, wxID_ANY, TR("settings.ocr.title"));
    m_ocrTitleText->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_ocrTitleText->SetForegroundColour(palette.textPrimary);

    m_ocrStatusBadge = new StatusBadge(m_ocrCard);

    ocrTitleSizer->Add(m_ocrTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    ocrTitleSizer->Add(m_ocrTitleText, 0, wxALIGN_CENTER_VERTICAL);
    ocrTitleSizer->AddStretchSpacer(1);
    ocrTitleSizer->Add(m_ocrStatusBadge, 0, wxALIGN_CENTER_VERTICAL);

    ocrCardSizer->Add(ocrTitleSizer, 0, wxEXPAND | wxALL, 16_dip);

    // Row 1: 主模型文件路径选择
    wxBoxSizer* ocrMainRow = new wxBoxSizer(wxHORIZONTAL);
    m_ocrMainLabel = new wxStaticText(m_ocrCard, wxID_ANY, TR("settings.ocr.main_label"), wxDefaultPosition, dip(90, -1));
    m_ocrMainLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrMainLabel->SetForegroundColour(palette.textPrimary);

    m_ocrModelPathCtrl = new CustomInputBox(m_ocrCard, wxID_ANY, L"", TR("settings.ocr.main_placeholder"), wxDefaultPosition, wxSize(-1, 38_dip));
    m_ocrModelPathCtrl->SetPrefixIcon(SVG::OCR, dip(16, 16));

    m_ocrBrowseBtn = new CustomButton(m_ocrCard, wxID_ANY, TR("common.browse"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 38));
    m_ocrBrowseBtn->SetIcon(SVG::BROWSE, dip(16, 16));

    ocrMainRow->Add(m_ocrMainLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    ocrMainRow->Add(m_ocrModelPathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    ocrMainRow->Add(m_ocrBrowseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);

    ocrCardSizer->Add(ocrMainRow, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // Row 2: mmproj 视觉投影器文件路径选择
    wxBoxSizer* ocrMmprojRow = new wxBoxSizer(wxHORIZONTAL);
    m_ocrMmprojLabel = new wxStaticText(m_ocrCard, wxID_ANY, L"mmproj", wxDefaultPosition, dip(90, -1));
    m_ocrMmprojLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrMmprojLabel->SetForegroundColour(palette.textPrimary);

    m_ocrMmprojPathCtrl = new CustomInputBox(m_ocrCard, wxID_ANY, L"", TR("settings.ocr.mmproj_placeholder"), wxDefaultPosition, wxSize(-1, 38_dip));
    m_ocrMmprojPathCtrl->SetPrefixIcon(SVG::INFO, dip(16, 16));

    m_ocrMmprojBrowseBtn = new CustomButton(m_ocrCard, wxID_ANY, TR("common.browse"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 38));
    m_ocrMmprojBrowseBtn->SetIcon(SVG::BROWSE, dip(16, 16));

    ocrMmprojRow->Add(m_ocrMmprojLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    ocrMmprojRow->Add(m_ocrMmprojPathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    ocrMmprojRow->Add(m_ocrMmprojBrowseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);

    ocrCardSizer->Add(ocrMmprojRow, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // OCR 运行参数设置行
    wxBoxSizer* ocrParamSizer = new wxBoxSizer(wxHORIZONTAL);

    m_ocrGpuLabel = new wxStaticText(m_ocrCard, wxID_ANY, TR("settings.compute_accel"), wxDefaultPosition, dip(90, -1));
    m_ocrGpuLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrGpuLabel->SetForegroundColour(palette.textPrimary);

    wxArrayString ocrGpuModes;
    ocrGpuModes.Add(TR("settings.ocr.gpu.cpu_recommended"));
    ocrGpuModes.Add(TR("settings.gpu.accel"));
    ocrGpuModes.Add(TR("settings.gpu.custom"));
    m_ocrGpuModeChoice = new CustomChoice(m_ocrCard, wxID_ANY, wxDefaultPosition, dip(230, 34), ocrGpuModes);
    m_ocrGpuModeChoice->SetSelection(0);

    m_ocrNglLabel = new wxStaticText(m_ocrCard, wxID_ANY, TR("settings.ngl_layers"));
    m_ocrNglLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrNglLabel->SetForegroundColour(palette.textPrimary);
    m_ocrNglLabel->Show(false);

    m_ocrNglCtrl = new CustomInputBox(m_ocrCard, wxID_ANY, L"0", L"0", wxDefaultPosition, dip(70, 34));
    m_ocrNglCtrl->Show(false);

    m_ocrPortLabel = new wxStaticText(m_ocrCard, wxID_ANY, TR("settings.port"));
    m_ocrPortLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrPortLabel->SetForegroundColour(palette.textPrimary);

    m_ocrPortCtrl = new CustomInputBox(m_ocrCard, wxID_ANY, L"0", TR("settings.port_auto_hint"), wxDefaultPosition, dip(80, 34));

    m_ocrCtxLabel = new wxStaticText(m_ocrCard, wxID_ANY, TR("settings.context"));
    m_ocrCtxLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrCtxLabel->SetForegroundColour(palette.textPrimary);

    m_ocrCtxCtrl = new CustomInputBox(m_ocrCard, wxID_ANY, L"4096", L"4096", wxDefaultPosition, dip(80, 34));

    ocrParamSizer->Add(m_ocrGpuLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    ocrParamSizer->Add(m_ocrGpuModeChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    ocrParamSizer->Add(m_ocrNglLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    ocrParamSizer->Add(m_ocrNglCtrl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    ocrParamSizer->Add(m_ocrPortLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    ocrParamSizer->Add(m_ocrPortCtrl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    ocrParamSizer->Add(m_ocrCtxLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    ocrParamSizer->Add(m_ocrCtxCtrl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);

    ocrCardSizer->Add(ocrParamSizer, 0, wxEXPAND | wxBOTTOM, 10_dip);

    // mmproj GPU 加速开关
    m_ocrMmprojOffloadCheck = new CustomButton(m_ocrCard, wxID_ANY, TR("settings.ocr.mmproj_offload"), ButtonStyle::CheckBox);
    m_ocrMmprojOffloadCheck->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrMmprojOffloadCheck->SetForegroundColour(palette.textPrimary);
    ocrCardSizer->Add(m_ocrMmprojOffloadCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12_dip);

    // OCR 本地 API 访问端点展示卡片
    m_ocrApiPanel = new wxPanel(m_ocrCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_ocrApiPanel->SetBackgroundColour(palette.windowBg);
    SetupInnerConsoleStyle(m_ocrApiPanel);

    wxBoxSizer* ocrApiPanelSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer* ocrApiTextSizer = new wxBoxSizer(wxVERTICAL);

    m_ocrApiStatusText = new wxStaticText(m_ocrApiPanel, wxID_ANY, TR("settings.api.offline"));
    m_ocrApiStatusText->SetFont(ThemeFont::GetFont(FontRole::Control, true));
    m_ocrApiStatusText->SetForegroundColour(palette.textSecondary);

    m_ocrApiUrlText = new wxStaticText(m_ocrApiPanel, wxID_ANY, TR("settings.api.url_pending"));
    m_ocrApiUrlText->SetFont(ThemeFont::GetMonoFont(FontRole::Control));
    m_ocrApiUrlText->SetForegroundColour(palette.textSecondary);

    ocrApiTextSizer->Add(m_ocrApiStatusText, 0, wxBOTTOM, 3_dip);
    ocrApiTextSizer->Add(m_ocrApiUrlText, 0);

    m_ocrCopyApiBtn = new CustomButton(m_ocrApiPanel, wxID_ANY, TR("settings.api.copy_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(132, 32));
    m_ocrCopyApiBtn->SetIcon(SVG::COPY, dip(14, 14));

    ocrApiPanelSizer->Add(ocrApiTextSizer, 1, wxALIGN_CENTER_VERTICAL | wxALL, 10_dip);
    ocrApiPanelSizer->Add(m_ocrCopyApiBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    m_ocrApiPanel->SetSizer(ocrApiPanelSizer);

    ocrCardSizer->Add(m_ocrApiPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 14_dip);

    // OCR 操作按钮 (`保存配置` / `启动/重启服务` / `停止服务` / `测试模型`)
    wxBoxSizer* ocrActionSizer = new wxBoxSizer(wxHORIZONTAL);
    m_ocrSaveBtn = new CustomButton(m_ocrCard, wxID_ANY, TR("settings.save_config"), ButtonStyle::Primary, wxDefaultPosition, dip(122, 38));
    m_ocrSaveBtn->SetIcon(SVG::SAVE, dip(15, 15), *wxWHITE);

    m_ocrStartBtn = new CustomButton(m_ocrCard, wxID_ANY, TR("settings.start_restart"), ButtonStyle::Secondary, wxDefaultPosition, dip(152, 38));
    m_ocrStartBtn->SetIcon(SVG::START, dip(15, 15));

    m_ocrStopBtn = new CustomButton(m_ocrCard, wxID_ANY, TR("settings.stop_service"), ButtonStyle::Danger, wxDefaultPosition, dip(122, 38));
    m_ocrStopBtn->SetIcon(SVG::STOP, dip(15, 15), *wxWHITE);

    m_ocrTestBtn = new CustomButton(m_ocrCard, wxID_ANY, TR("settings.test_model"), ButtonStyle::Secondary, wxDefaultPosition, dip(122, 38));
    m_ocrTestBtn->SetIcon(SVG::TEST, dip(15, 15));

    ocrActionSizer->Add(m_ocrSaveBtn, 0, wxRIGHT, 10_dip);
    ocrActionSizer->Add(m_ocrStartBtn, 0, wxRIGHT, 10_dip);
    ocrActionSizer->Add(m_ocrStopBtn, 0, wxRIGHT, 10_dip);
    ocrActionSizer->Add(m_ocrTestBtn, 0);
    ocrCardSizer->Add(ocrActionSizer, 0, wxLEFT | wxBOTTOM, 14_dip);

    // 底部说明与模型下载链接
    m_ocrFooterPanel = new wxPanel(m_ocrCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_ocrFooterPanel->SetBackgroundColour(palette.cardBg);
    wxBoxSizer* ocrFooterSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle infoBundle = IconManager::GetIconBundle(SVG::INFO, wxSize(15, 15), palette.accentPrimary);
    m_ocrInfoIcon = new wxStaticBitmap(m_ocrFooterPanel, wxID_ANY, infoBundle);

    m_ocrFooterText = new wxStaticText(m_ocrFooterPanel, wxID_ANY, TR("settings.ocr.footer_tip"));
    m_ocrFooterText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrFooterText->SetForegroundColour(palette.textSecondary);

    wxStaticText* ocrLinkSep = new wxStaticText(m_ocrFooterPanel, wxID_ANY, TR("settings.model_download_sep"));
    ocrLinkSep->SetFont(ThemeFont::GetFont(FontRole::Control));
    ocrLinkSep->SetForegroundColour(palette.textSecondary);
    m_i18n.BindLabel(ocrLinkSep, "settings.model_download_sep");

    m_ocrModelLink = new wxHyperlinkCtrl(m_ocrFooterPanel, wxID_ANY,
                                         wxString::FromUTF8(ModelPresets::Ocr::kLinkLabel),
                                         wxString::FromUTF8(ModelPresets::Ocr::kDownloadUrl));
    m_ocrModelLink->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_ocrModelLink->SetNormalColour(palette.accentPrimary);
    m_ocrModelLink->SetHoverColour(palette.accentHover);

    ocrFooterSizer->Add(m_ocrInfoIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    ocrFooterSizer->Add(m_ocrFooterText, 0, wxALIGN_CENTER_VERTICAL);
    ocrFooterSizer->Add(ocrLinkSep, 0, wxALIGN_CENTER_VERTICAL);
    ocrFooterSizer->Add(m_ocrModelLink, 0, wxALIGN_CENTER_VERTICAL);
    m_ocrFooterPanel->SetSizer(ocrFooterSizer);

    ocrCardSizer->Add(m_ocrFooterPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_ocrCard->SetSizer(ocrCardSizer);
    addCard(m_ocrCard);

    // ====================================================================
    // Group 2.5: 文档版面分析模型 (Document Layout Analysis Model Settings Card)
    // ====================================================================
    m_layoutCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_layoutCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_layoutCard);

    wxBoxSizer* layoutCardSizer = new wxBoxSizer(wxVERTICAL);

    // 卡片标题 + 状态指示
    wxBoxSizer* layoutTitleSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle layoutTitleBundle = IconManager::GetIconBundle(SVG::LAYOUT, wxSize(18, 18), palette.accentPrimary);
    m_layoutTitleIcon = new wxStaticBitmap(m_layoutCard, wxID_ANY, layoutTitleBundle);

    m_layoutTitleText = new wxStaticText(m_layoutCard, wxID_ANY, TR("settings.layout.title"));
    m_layoutTitleText->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_layoutTitleText->SetForegroundColour(palette.textPrimary);

    m_layoutStatusBadge = new StatusBadge(m_layoutCard);

    layoutTitleSizer->Add(m_layoutTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    layoutTitleSizer->Add(m_layoutTitleText, 0, wxALIGN_CENTER_VERTICAL);
    layoutTitleSizer->AddStretchSpacer(1);
    layoutTitleSizer->Add(m_layoutStatusBadge, 0, wxALIGN_CENTER_VERTICAL);

    layoutCardSizer->Add(layoutTitleSizer, 0, wxEXPAND | wxALL, 16_dip);

    // 模型文件路径选择行 (统一 90_dip 标签对齐)
    wxBoxSizer* layoutPathSizer = new wxBoxSizer(wxHORIZONTAL);
    m_layoutPathLabel = new wxStaticText(m_layoutCard, wxID_ANY, TR("settings.layout.onnx_label"), wxDefaultPosition, dip(90, -1));
    m_layoutPathLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_layoutPathLabel->SetForegroundColour(palette.textPrimary);

    m_layoutPathCtrl = new CustomInputBox(m_layoutCard, wxID_ANY, L"",
                                          TR("settings.layout.path_placeholder"),
                                          wxDefaultPosition, dip(-1, 38));
    m_layoutPathCtrl->SetPrefixIcon(SVG::LAYOUT, dip(16, 16));

    m_layoutBrowseBtn = new CustomButton(m_layoutCard, wxID_ANY, TR("common.browse"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 38));
    m_layoutBrowseBtn->SetIcon(SVG::BROWSE, dip(16, 16));

    m_layoutOpenDirBtn = new CustomButton(m_layoutCard, wxID_ANY, TR("settings.open_model_dir"), ButtonStyle::Secondary, wxDefaultPosition, dip(145, 38));
    m_layoutOpenDirBtn->SetIcon(SVG::FOLDER_OPEN, dip(16, 16));

    layoutPathSizer->Add(m_layoutPathLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    layoutPathSizer->Add(m_layoutPathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    layoutPathSizer->Add(m_layoutBrowseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    layoutPathSizer->Add(m_layoutOpenDirBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    layoutCardSizer->Add(layoutPathSizer, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // 运行参数设置行
    wxBoxSizer* layoutParamSizer = new wxBoxSizer(wxHORIZONTAL);
    m_layoutProviderLabel = new wxStaticText(m_layoutCard, wxID_ANY, TR("settings.compute_accel"), wxDefaultPosition, dip(90, -1));
    m_layoutProviderLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_layoutProviderLabel->SetForegroundColour(palette.textPrimary);

    wxArrayString providerModes;
    providerModes.Add(TR("settings.layout.provider.cpu"));
#if defined(_WIN32)
    providerModes.Add(TR("settings.layout.provider.directml"));
#elif defined(__APPLE__)
    providerModes.Add(TR("settings.layout.provider.coreml"));
#else
    providerModes.Add(TR("settings.layout.provider.hw"));
#endif
    m_layoutProviderChoice = new CustomChoice(m_layoutCard, wxID_ANY, wxDefaultPosition, dip(270, 34), providerModes);
    m_layoutProviderChoice->SetSelection(0);

    layoutParamSizer->Add(m_layoutProviderLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    layoutParamSizer->Add(m_layoutProviderChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    layoutCardSizer->Add(layoutParamSizer, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // 操作按钮 (保存配置 / 测试加载)
    wxBoxSizer* layoutActionSizer = new wxBoxSizer(wxHORIZONTAL);
    m_layoutSaveBtn = new CustomButton(m_layoutCard, wxID_ANY, TR("settings.layout.save_btn"), ButtonStyle::Primary, wxDefaultPosition, dip(156, 38));
    m_layoutSaveBtn->SetIcon(SVG::SAVE, dip(15, 15), *wxWHITE);

    m_layoutTestBtn = new CustomButton(m_layoutCard, wxID_ANY, TR("settings.layout.test_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(156, 38));
    m_layoutTestBtn->SetIcon(SVG::TEST, dip(15, 15));

    layoutActionSizer->Add(m_layoutSaveBtn, 0, wxRIGHT, 10_dip);
    layoutActionSizer->Add(m_layoutTestBtn, 0);
    layoutCardSizer->Add(layoutActionSizer, 0, wxLEFT | wxBOTTOM, 14_dip);

    // 底部模型说明
    m_layoutFooterPanel = new wxPanel(m_layoutCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_layoutFooterPanel->SetBackgroundColour(palette.cardBg);
    wxBoxSizer* layoutFooterSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle layoutInfoBundle = IconManager::GetIconBundle(SVG::INFO, wxSize(15, 15), palette.accentPrimary);
    m_layoutInfoIcon = new wxStaticBitmap(m_layoutFooterPanel, wxID_ANY, layoutInfoBundle);

    m_layoutFooterText = new wxStaticText(m_layoutFooterPanel, wxID_ANY, TR("settings.layout.footer_tip"));
    m_layoutFooterText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_layoutFooterText->SetForegroundColour(palette.textSecondary);

    wxStaticText* layoutLinkSep = new wxStaticText(m_layoutFooterPanel, wxID_ANY, TR("settings.model_download_sep"));
    layoutLinkSep->SetFont(ThemeFont::GetFont(FontRole::Control));
    layoutLinkSep->SetForegroundColour(palette.textSecondary);
    m_i18n.BindLabel(layoutLinkSep, "settings.model_download_sep");

    m_layoutModelLink = new wxHyperlinkCtrl(m_layoutFooterPanel, wxID_ANY,
                                            wxString::FromUTF8(ModelPresets::DocLayout::kLinkLabel),
                                            wxString::FromUTF8(ModelPresets::DocLayout::kDownloadUrl));
    m_layoutModelLink->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_layoutModelLink->SetNormalColour(palette.accentPrimary);
    m_layoutModelLink->SetHoverColour(palette.accentHover);

    layoutFooterSizer->Add(m_layoutInfoIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    layoutFooterSizer->Add(m_layoutFooterText, 0, wxALIGN_CENTER_VERTICAL);
    layoutFooterSizer->Add(layoutLinkSep, 0, wxALIGN_CENTER_VERTICAL);
    layoutFooterSizer->Add(m_layoutModelLink, 0, wxALIGN_CENTER_VERTICAL);
    m_layoutFooterPanel->SetSizer(layoutFooterSizer);

    layoutCardSizer->Add(m_layoutFooterPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_layoutCard->SetSizer(layoutCardSizer);
    addCard(m_layoutCard);

    // ====================================================================
    // Group 2.8: 语音识别与 VAD 模型 (ASR & Silero VAD ONNX Settings Card)
    // ====================================================================
    m_asrCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_asrCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_asrCard);

    wxBoxSizer* asrCardSizer = new wxBoxSizer(wxVERTICAL);

    // 卡片标题 + 状态指示
    wxBoxSizer* asrTitleSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle asrTitleBundle = IconManager::GetIconBundle(SVG::MICROPHONE, wxSize(18, 18), palette.accentPrimary);
    m_asrTitleIcon = new wxStaticBitmap(m_asrCard, wxID_ANY, asrTitleBundle);

    m_asrTitleText = new wxStaticText(m_asrCard, wxID_ANY, TR("settings.asr.title"));
    m_asrTitleText->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_asrTitleText->SetForegroundColour(palette.textPrimary);

    m_asrStatusBadge = new StatusBadge(m_asrCard);

    asrTitleSizer->Add(m_asrTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    asrTitleSizer->Add(m_asrTitleText, 0, wxALIGN_CENTER_VERTICAL);
    asrTitleSizer->AddStretchSpacer(1);
    asrTitleSizer->Add(m_asrStatusBadge, 0, wxALIGN_CENTER_VERTICAL);
    asrCardSizer->Add(asrTitleSizer, 0, wxEXPAND | wxALL, 16_dip);

    // 行 0: 语音识别引擎显式下拉切换 (SenseVoiceSmall / Cohere Transcribe 2.0 Nano)
    wxBoxSizer* asrEngineSizer = new wxBoxSizer(wxHORIZONTAL);
    m_asrEngineLabel = new wxStaticText(m_asrCard, wxID_ANY, TR("settings.asr.engine_label"), wxDefaultPosition, dip(90, -1));
    m_asrEngineLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_asrEngineLabel->SetForegroundColour(palette.textPrimary);

    wxArrayString asrEngineChoices;
    asrEngineChoices.Add(TR("settings.asr.engine_sensevoice"));
    asrEngineChoices.Add(TR("settings.asr.engine_cohere"));
    m_asrEngineChoice = new CustomChoice(m_asrCard, wxID_ANY, wxDefaultPosition, dip(-1, 38), asrEngineChoices);
    m_asrEngineChoice->SetSelection(0);

    asrEngineSizer->Add(m_asrEngineLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    asrEngineSizer->Add(m_asrEngineChoice, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    asrEngineSizer->AddSpacer(96_dip + 16_dip);
    asrCardSizer->Add(asrEngineSizer, 0, wxEXPAND | wxBOTTOM, 10_dip);

    // 行 1: 语音模型文件/目录选择
    wxBoxSizer* asrPathSizer = new wxBoxSizer(wxHORIZONTAL);
    m_asrPathLabel = new wxStaticText(m_asrCard, wxID_ANY, TR("settings.asr.model_label"), wxDefaultPosition, dip(90, -1));
    m_asrPathLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_asrPathLabel->SetForegroundColour(palette.textPrimary);

    m_asrPathCtrl = new CustomInputBox(m_asrCard, wxID_ANY, L"",
                                       TR("settings.asr.path_placeholder"),
                                       wxDefaultPosition, dip(-1, 38));
    m_asrPathCtrl->SetPrefixIcon(SVG::MICROPHONE, dip(16, 16));

    m_asrBrowseBtn = new CustomButton(m_asrCard, wxID_ANY, TR("common.browse"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 38));
    m_asrBrowseBtn->SetIcon(SVG::BROWSE, dip(16, 16));

    asrPathSizer->Add(m_asrPathLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    asrPathSizer->Add(m_asrPathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    asrPathSizer->Add(m_asrBrowseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    asrCardSizer->Add(asrPathSizer, 0, wxEXPAND | wxBOTTOM, 6_dip);

    // 模型目录所需分词与配置文件提示行
    m_asrFilesHintText = new wxStaticText(m_asrCard, wxID_ANY, TR("settings.asr.sensevoice_files_hint"));
    m_asrFilesHintText->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_asrFilesHintText->SetForegroundColour(palette.textSecondary);
    asrCardSizer->Add(m_asrFilesHintText, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10_dip);

    // 行 2: Silero VAD ONNX 模型路径选择 (独立设置位置)
    wxBoxSizer* vadPathSizer = new wxBoxSizer(wxHORIZONTAL);
    m_vadPathLabel = new wxStaticText(m_asrCard, wxID_ANY, TR("settings.asr.vad_label"), wxDefaultPosition, dip(90, -1));
    m_vadPathLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_vadPathLabel->SetForegroundColour(palette.textPrimary);

    m_vadPathCtrl = new CustomInputBox(m_asrCard, wxID_ANY, L"",
                                       TR("settings.asr.vad_placeholder"),
                                       wxDefaultPosition, dip(-1, 38));
    m_vadPathCtrl->SetPrefixIcon(SVG::AUDIO_WAVE, dip(16, 16));

    m_vadBrowseBtn = new CustomButton(m_asrCard, wxID_ANY, TR("common.browse"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 38));
    m_vadBrowseBtn->SetIcon(SVG::BROWSE, dip(16, 16));

    vadPathSizer->Add(m_vadPathLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    vadPathSizer->Add(m_vadPathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    vadPathSizer->Add(m_vadBrowseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    asrCardSizer->Add(vadPathSizer, 0, wxEXPAND | wxBOTTOM, 6_dip);

    // Silero VAD 状态提示行
    m_vadStatusHintText = new wxStaticText(m_asrCard, wxID_ANY, TR("settings.asr.vad_fallback_hint"));
    m_vadStatusHintText->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_vadStatusHintText->SetForegroundColour(palette.textSecondary);
    asrCardSizer->Add(m_vadStatusHintText, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12_dip);

    // 行 3: 计算加速提供程序选择
    wxBoxSizer* asrParamSizer = new wxBoxSizer(wxHORIZONTAL);
    m_asrProviderLabel = new wxStaticText(m_asrCard, wxID_ANY, TR("settings.compute_accel"), wxDefaultPosition, dip(90, -1));
    m_asrProviderLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_asrProviderLabel->SetForegroundColour(palette.textPrimary);

    wxArrayString asrProviderModes;
    asrProviderModes.Add(TR("settings.layout.provider.cpu"));
#if defined(_WIN32)
    asrProviderModes.Add(TR("settings.layout.provider.directml"));
#elif defined(__APPLE__)
    asrProviderModes.Add(TR("settings.layout.provider.coreml"));
#else
    asrProviderModes.Add(TR("settings.layout.provider.hw"));
#endif
    m_asrProviderChoice = new CustomChoice(m_asrCard, wxID_ANY, wxDefaultPosition, dip(270, 34), asrProviderModes);
    m_asrProviderChoice->SetSelection(0);

    asrParamSizer->Add(m_asrProviderLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    asrParamSizer->Add(m_asrProviderChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 14_dip);
    asrCardSizer->Add(asrParamSizer, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // 行 4: 操作按钮 (保存配置 / 测试加载)
    wxBoxSizer* asrActionSizer = new wxBoxSizer(wxHORIZONTAL);
    m_asrSaveBtn = new CustomButton(m_asrCard, wxID_ANY, TR("settings.asr.save_btn"), ButtonStyle::Primary, wxDefaultPosition, dip(156, 38));
    m_asrSaveBtn->SetIcon(SVG::SAVE, dip(15, 15), *wxWHITE);

    m_asrTestBtn = new CustomButton(m_asrCard, wxID_ANY, TR("settings.asr.test_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(156, 38));
    m_asrTestBtn->SetIcon(SVG::TEST, dip(15, 15));

    asrActionSizer->Add(m_asrSaveBtn, 0, wxRIGHT, 10_dip);
    asrActionSizer->Add(m_asrTestBtn, 0);
    asrCardSizer->Add(asrActionSizer, 0, wxLEFT | wxBOTTOM, 14_dip);

    // 底部模型说明与双模型下载链接 (SenseVoiceSmall-ONNX + Silero VAD ONNX)
    m_asrFooterPanel = new wxPanel(m_asrCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_asrFooterPanel->SetBackgroundColour(palette.cardBg);
    wxBoxSizer* asrFooterMainSizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* asrFooterTipRow = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle asrInfoBundle = IconManager::GetIconBundle(SVG::INFO, wxSize(15, 15), palette.accentPrimary);
    m_asrInfoIcon = new wxStaticBitmap(m_asrFooterPanel, wxID_ANY, asrInfoBundle);

    m_asrFooterText = new wxStaticText(m_asrFooterPanel, wxID_ANY, TR("settings.asr.footer_tip"));
    m_asrFooterText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_asrFooterText->SetForegroundColour(palette.textSecondary);

    asrFooterTipRow->Add(m_asrInfoIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    asrFooterTipRow->Add(m_asrFooterText, 1, wxALIGN_CENTER_VERTICAL);

    wxBoxSizer* asrFooterLinksRow = new wxBoxSizer(wxHORIZONTAL);
    m_asrModelLink = new wxHyperlinkCtrl(m_asrFooterPanel, wxID_ANY,
                                         wxString::FromUTF8(ModelPresets::Asr::kLinkLabel),
                                         wxString::FromUTF8(ModelPresets::Asr::kDownloadUrl));
    m_asrModelLink->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_asrModelLink->SetNormalColour(palette.accentPrimary);
    m_asrModelLink->SetHoverColour(palette.accentHover);

    wxStaticText* asrLinkSep1 = new wxStaticText(m_asrFooterPanel, wxID_ANY, L"  |  ");
    asrLinkSep1->SetFont(ThemeFont::GetFont(FontRole::Control));
    asrLinkSep1->SetForegroundColour(palette.textSecondary);
    m_theme.BindText(TextRole::Secondary, asrLinkSep1);

    m_cohereModelLink = new wxHyperlinkCtrl(m_asrFooterPanel, wxID_ANY,
                                            wxString::FromUTF8(ModelPresets::CohereAsr::kLinkLabel),
                                            wxString::FromUTF8(ModelPresets::CohereAsr::kDownloadUrl));
    m_cohereModelLink->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_cohereModelLink->SetNormalColour(palette.accentPrimary);
    m_cohereModelLink->SetHoverColour(palette.accentHover);

    wxStaticText* asrLinkMidSep = new wxStaticText(m_asrFooterPanel, wxID_ANY, L"  |  ");
    asrLinkMidSep->SetFont(ThemeFont::GetFont(FontRole::Control));
    asrLinkMidSep->SetForegroundColour(palette.textSecondary);
    m_theme.BindText(TextRole::Secondary, asrLinkMidSep);

    m_vadModelLink = new wxHyperlinkCtrl(m_asrFooterPanel, wxID_ANY,
                                         wxString::FromUTF8(ModelPresets::Vad::kLinkLabel),
                                         wxString::FromUTF8(ModelPresets::Vad::kDownloadUrl));
    m_vadModelLink->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_vadModelLink->SetNormalColour(palette.accentPrimary);
    m_vadModelLink->SetHoverColour(palette.accentHover);

    asrFooterLinksRow->AddSpacer(21_dip);
    asrFooterLinksRow->Add(m_asrModelLink, 0, wxALIGN_CENTER_VERTICAL);
    asrFooterLinksRow->Add(asrLinkSep1, 0, wxALIGN_CENTER_VERTICAL);
    asrFooterLinksRow->Add(m_cohereModelLink, 0, wxALIGN_CENTER_VERTICAL);
    asrFooterLinksRow->Add(asrLinkMidSep, 0, wxALIGN_CENTER_VERTICAL);
    asrFooterLinksRow->Add(m_vadModelLink, 0, wxALIGN_CENTER_VERTICAL);

    asrFooterMainSizer->Add(asrFooterTipRow, 0, wxEXPAND | wxBOTTOM, 4_dip);
    asrFooterMainSizer->Add(asrFooterLinksRow, 0, wxEXPAND);
    m_asrFooterPanel->SetSizer(asrFooterMainSizer);

    asrCardSizer->Add(m_asrFooterPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_asrCard->SetSizer(asrCardSizer);
    addCard(m_asrCard);

    // ====================================================================
    // Group 3: 划词翻译设置卡片
    // ====================================================================
    m_selectionCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_selectionCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_selectionCard);

    wxBoxSizer* selSizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* selTitleSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle selBundle = IconManager::GetIconBundle(SVG::TRANSLATE, wxSize(18, 18), palette.accentPrimary);
    m_selectionTitleIcon = new wxStaticBitmap(m_selectionCard, wxID_ANY, selBundle);

    m_selectionTitleText = new wxStaticText(m_selectionCard, wxID_ANY, TR("settings.selection.title"));
    m_selectionTitleText->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_selectionTitleText->SetForegroundColour(palette.textPrimary);

    selTitleSizer->Add(m_selectionTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    selTitleSizer->Add(m_selectionTitleText, 0, wxALIGN_CENTER_VERTICAL);
    selSizer->Add(selTitleSizer, 0, wxALL, 16_dip);

    // 1. 启用开关
    m_selectionEnableCheck = new CustomButton(m_selectionCard, wxID_ANY, TR("settings.selection.enable"), ButtonStyle::CheckBox);
    m_selectionEnableCheck->SetFont(ThemeFont::GetFont(FontRole::Body, true));
    m_selectionEnableCheck->SetForegroundColour(palette.textPrimary);
    selSizer->Add(m_selectionEnableCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    // 2. 触发模式选择
    wxArrayString modes;
    modes.Add(TR("settings.selection.mode.direct"));
    modes.Add(TR("settings.selection.mode.modifier"));
    modes.Add(TR("settings.selection.mode.click"));
    m_selectionModeRadio = new LeftAlignedRadioBox(m_selectionCard, wxID_ANY, TR("settings.selection.mode_title"), wxDefaultPosition, wxDefaultSize, modes, 1, wxRA_SPECIFY_COLS);
    m_selectionModeRadio->SetFont(ThemeFont::GetFont(FontRole::Control));
    PlatformThemeHelper::ApplyControlTheme(m_selectionModeRadio, palette);
    selSizer->Add(m_selectionModeRadio, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    // 3. 辅助按键选择
    wxBoxSizer* modKeySizer = new wxBoxSizer(wxHORIZONTAL);
    m_modifierKeyLabel = new wxStaticText(m_selectionCard, wxID_ANY, TR("settings.selection.modifier_label"));
    m_modifierKeyLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_modifierKeyLabel->SetForegroundColour(palette.textPrimary);

    wxArrayString keys;
    keys.Add(TR("settings.selection.key.ctrl"));
    keys.Add(TR("settings.selection.key.alt"));
    keys.Add(TR("settings.selection.key.shift"));
    m_modifierKeyChoice = new CustomChoice(m_selectionCard, wxID_ANY, wxDefaultPosition, dip(170, 32), keys);
    m_modifierKeyChoice->SetSelection(0);

    modKeySizer->Add(m_modifierKeyLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    modKeySizer->Add(m_modifierKeyChoice, 0, wxALIGN_CENTER_VERTICAL);
    selSizer->Add(modKeySizer, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    // 4. 保护剪贴板复选框
    m_preserveClipCheck = new CustomButton(m_selectionCard, wxID_ANY, TR("settings.selection.preserve_clip"), ButtonStyle::CheckBox);
    m_preserveClipCheck->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_preserveClipCheck->SetForegroundColour(palette.textPrimary);
    selSizer->Add(m_preserveClipCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    // 5. 保存按钮与状态
    wxBoxSizer* btnSizer = new wxBoxSizer(wxHORIZONTAL);
    m_selectionSaveBtn = new CustomButton(m_selectionCard, wxID_ANY, TR("settings.selection.save_btn"), ButtonStyle::Primary, wxDefaultPosition, dip(160, 38));
    m_selectionSaveBtn->SetIcon(SVG::SAVE, dip(15, 15), *wxWHITE);
    m_selectionStatusText = new wxStaticText(m_selectionCard, wxID_ANY, "");
    m_selectionStatusText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_selectionStatusText->SetForegroundColour(palette.accentGreen);

    btnSizer->Add(m_selectionSaveBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);
    btnSizer->Add(m_selectionStatusText, 0, wxALIGN_CENTER_VERTICAL);
    selSizer->Add(btnSizer, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_selectionCard->SetSizer(selSizer);
    addCard(m_selectionCard);

    // ====================================================================
    // Group 4: StarDict 词典设置卡片
    // ====================================================================
    m_dictCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_dictCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_dictCard);

    wxBoxSizer* dictSizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* dictTitleSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle dictBundle = IconManager::GetIconBundle(SVG::DICTIONARY, wxSize(18, 18), palette.accentPrimary);
    m_dictTitleIcon = new wxStaticBitmap(m_dictCard, wxID_ANY, dictBundle);

    m_dictTitleText = new wxStaticText(m_dictCard, wxID_ANY, TR("settings.dict.title"));
    m_dictTitleText->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_dictTitleText->SetForegroundColour(palette.textPrimary);

    m_dictStatusBadge = new StatusBadge(m_dictCard);

    dictTitleSizer->Add(m_dictTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    dictTitleSizer->Add(m_dictTitleText, 0, wxALIGN_CENTER_VERTICAL);
    dictTitleSizer->AddStretchSpacer(1);
    dictTitleSizer->Add(m_dictStatusBadge, 0, wxALIGN_CENTER_VERTICAL);
    dictSizer->Add(dictTitleSizer, 0, wxEXPAND | wxALL, 16_dip);

    // 目录选择行
    wxBoxSizer* dictDirRow = new wxBoxSizer(wxHORIZONTAL);
    m_dictDirLabel = new wxStaticText(m_dictCard, wxID_ANY, TR("settings.dict.dir_label"), wxDefaultPosition, dip(90, -1));
    m_dictDirLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_dictDirLabel->SetForegroundColour(palette.textPrimary);

    m_dictDirPathCtrl = new CustomInputBox(m_dictCard, wxID_ANY, L"", TR("settings.dict.dir_placeholder"), wxDefaultPosition, wxSize(-1, 38_dip));
    m_dictDirPathCtrl->SetPrefixIcon(SVG::DICTIONARY, dip(16, 16));

    m_dictBrowseBtn = new CustomButton(m_dictCard, wxID_ANY, TR("common.browse"), ButtonStyle::Secondary, wxDefaultPosition, dip(96, 38));
    m_dictBrowseBtn->SetIcon(SVG::BROWSE, dip(16, 16));

    m_dictOpenDirBtn = new CustomButton(m_dictCard, wxID_ANY, TR("settings.open_dir"), ButtonStyle::Secondary, wxDefaultPosition, dip(120, 38));
    m_dictOpenDirBtn->SetIcon(SVG::FOLDER_OPEN, dip(16, 16));

    dictDirRow->Add(m_dictDirLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    dictDirRow->Add(m_dictDirPathCtrl, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    dictDirRow->Add(m_dictBrowseBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    dictDirRow->Add(m_dictOpenDirBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    dictSizer->Add(dictDirRow, 0, wxEXPAND | wxBOTTOM, 12_dip);

    // 操作按钮行
    wxBoxSizer* dictActionRow = new wxBoxSizer(wxHORIZONTAL);
    m_dictSaveBtn = new CustomButton(m_dictCard, wxID_ANY, TR("settings.dict.save_btn"), ButtonStyle::Primary, wxDefaultPosition, dip(156, 38));
    m_dictSaveBtn->SetIcon(SVG::SAVE, dip(15, 15), *wxWHITE);

    m_dictReloadBtn = new CustomButton(m_dictCard, wxID_ANY, TR("settings.dict.rescan_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(156, 38));
    m_dictReloadBtn->SetIcon(SVG::REPLACE, dip(15, 15));

    m_dictStatusText = new wxStaticText(m_dictCard, wxID_ANY, "");
    m_dictStatusText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_dictStatusText->SetForegroundColour(palette.accentGreen);

    dictActionRow->Add(m_dictSaveBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 10_dip);
    dictActionRow->Add(m_dictReloadBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);
    dictActionRow->Add(m_dictStatusText, 0, wxALIGN_CENTER_VERTICAL);
    dictSizer->Add(dictActionRow, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    // 已识别词典摘要展示
    m_dictListTitleText = new wxStaticText(m_dictCard, wxID_ANY, TR("settings.dict.loaded_title"));
    m_dictListTitleText->SetFont(ThemeFont::GetFont(FontRole::Control, true));
    m_dictListTitleText->SetForegroundColour(palette.textSecondary);
    dictSizer->Add(m_dictListTitleText, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6_dip);

    m_dictListContainer = new wxPanel(m_dictCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_dictListContainer->SetBackgroundColour(palette.cardBg);
    m_dictListSizer = new wxBoxSizer(wxVERTICAL);
    m_dictListContainer->SetSizer(m_dictListSizer);
    dictSizer->Add(m_dictListContainer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12_dip);

    // 底部词典下载链接说明
    wxBoxSizer* dictFooterSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle dictInfoBundle = IconManager::GetIconBundle(SVG::INFO, wxSize(15, 15), palette.accentPrimary);
    m_dictInfoIcon = new wxStaticBitmap(m_dictCard, wxID_ANY, dictInfoBundle);

    wxStaticText* dictFooterLabel = new wxStaticText(m_dictCard, wxID_ANY, TR("settings.dict.download_label"));
    dictFooterLabel->SetFont(ThemeFont::GetFont(FontRole::Control));
    dictFooterLabel->SetForegroundColour(palette.textSecondary);
    m_i18n.BindLabel(dictFooterLabel, "settings.dict.download_label");

    m_dictDownloadLink = new wxHyperlinkCtrl(m_dictCard, wxID_ANY, TR("settings.dict.download_link"), "https://stardict.uber.space/");
    m_dictDownloadLink->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_dictDownloadLink->SetNormalColour(palette.accentPrimary);
    m_dictDownloadLink->SetHoverColour(palette.accentHover);

    dictFooterSizer->Add(m_dictInfoIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);
    dictFooterSizer->Add(dictFooterLabel, 0, wxALIGN_CENTER_VERTICAL);
    dictFooterSizer->Add(m_dictDownloadLink, 0, wxALIGN_CENTER_VERTICAL);
    dictSizer->Add(dictFooterSizer, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_dictCard->SetSizer(dictSizer);
    addCard(m_dictCard);

    // ====================================================================
    // Group 5: 日志与诊断设置卡片
    // ====================================================================
    m_logCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_logCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_logCard);

    wxBoxSizer* logSizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* logTitleSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle logBundle = IconManager::GetIconBundle(SVG::LOG, wxSize(18, 18), palette.accentPrimary);
    m_logTitleIcon = new wxStaticBitmap(m_logCard, wxID_ANY, logBundle);

    m_logTitleText = new wxStaticText(m_logCard, wxID_ANY, TR("settings.log.title"));
    m_logTitleText->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_logTitleText->SetForegroundColour(palette.textPrimary);

    logTitleSizer->Add(m_logTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    logTitleSizer->Add(m_logTitleText, 0, wxALIGN_CENTER_VERTICAL);
    logSizer->Add(logTitleSizer, 0, wxALL, 16_dip);

    // 1. 保存日志到文件开关
    m_saveLogToFileCheck = new CustomButton(m_logCard, wxID_ANY, TR("settings.log.save_to_file"), ButtonStyle::CheckBox);
    m_saveLogToFileCheck->SetFont(ThemeFont::GetFont(FontRole::Body, true));
    m_saveLogToFileCheck->SetForegroundColour(palette.textPrimary);
    logSizer->Add(m_saveLogToFileCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12_dip);

    // 2. 日志文件保存路径说明
    wxString logPathStr = wxString::FromUTF8(ConfigManager::GetDefaultLogFilePath());
    m_logPathInfoText = new wxStaticText(m_logCard, wxID_ANY, TR_FMT("settings.log.file_location", logPathStr));
    m_logPathInfoText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_logPathInfoText->SetForegroundColour(palette.textSecondary);
    logSizer->Add(m_logPathInfoText, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    // 3. 按钮行
    wxBoxSizer* logBtnSizer = new wxBoxSizer(wxHORIZONTAL);
    m_logSaveBtn = new CustomButton(m_logCard, wxID_ANY, TR("settings.log.save_btn"), ButtonStyle::Primary, wxDefaultPosition, dip(156, 38));
    m_logSaveBtn->SetIcon(SVG::SAVE, dip(15, 15), *wxWHITE);
    m_openLogDirBtn = new CustomButton(m_logCard, wxID_ANY, TR("log.open_dir"), ButtonStyle::Secondary, wxDefaultPosition, dip(156, 38));
    m_openLogDirBtn->SetIcon(SVG::FOLDER_OPEN, dip(15, 15));
    m_logStatusText = new wxStaticText(m_logCard, wxID_ANY, "");
    m_logStatusText->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_logStatusText->SetForegroundColour(palette.accentGreen);

    logBtnSizer->Add(m_logSaveBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    logBtnSizer->Add(m_openLogDirBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12_dip);
    logBtnSizer->Add(m_logStatusText, 0, wxALIGN_CENTER_VERTICAL);
    logSizer->Add(logBtnSizer, 0, wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_logCard->SetSizer(logSizer);
    addCard(m_logCard);

    // ====================================================================
    // Group 6: 偏好设置与关于卡片
    // ====================================================================
    m_prefCard = new wxPanel(m_contentPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_prefCard->SetBackgroundColour(palette.cardBg);
    SetupCardStyle(m_prefCard);

    wxBoxSizer* prefSizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* prefTitleSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBitmapBundle moonBundle = IconManager::GetIconBundle(SVG::MOON, wxSize(18, 18), palette.accentPrimary);
    m_prefTitleIcon = new wxStaticBitmap(m_prefCard, wxID_ANY, moonBundle);

    m_prefTitle = new wxStaticText(m_prefCard, wxID_ANY, TR("settings.pref.title"));
    m_prefTitle->SetFont(ThemeFont::GetFont(FontRole::CardTitle));
    m_prefTitle->SetForegroundColour(palette.textPrimary);

    prefTitleSizer->Add(m_prefTitleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8_dip);
    prefTitleSizer->Add(m_prefTitle, 0, wxALIGN_CENTER_VERTICAL);
    prefSizer->Add(prefTitleSizer, 0, wxLEFT | wxRIGHT | wxTOP, 16_dip);
    prefSizer->AddSpacer(14_dip);

    // 辅助函数：创建自适应深浅色主题的 1px 卡片内部分隔线
    auto createCardDivider = [this](wxWindow* parent) -> wxPanel* {
        wxPanel* div = new wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxBORDER_NONE);
        div->SetMinSize(wxSize(-1, 1));
        div->SetMaxSize(wxSize(-1, 1));
        div->SetBackgroundStyle(wxBG_STYLE_PAINT);
        div->Bind(wxEVT_PAINT, [div](wxPaintEvent&) {
            wxAutoBufferedPaintDC dc(div);
            wxSize sz = div->GetClientSize();
            auto p = ThemeColors::GetCurrentPalette();
            dc.SetBackground(wxBrush(p.cardBorder));
            dc.Clear();
            (void)sz;
        });
        return div;
    };

    // 区块 1: 主题外观选择 (全宽三列视觉卡片组)
    wxArrayString themeOptions;
    themeOptions.Add(TR("settings.pref.theme.light"));
    themeOptions.Add(TR("settings.pref.theme.dark"));
    themeOptions.Add(TR("settings.pref.theme.system"));
    m_themeRadioBox = new LeftAlignedRadioBox(m_prefCard, wxID_ANY, TR("settings.pref.theme_title"), wxDefaultPosition, wxDefaultSize, themeOptions, 3, wxRA_SPECIFY_COLS);
    m_themeRadioBox->SetFont(ThemeFont::GetFont(FontRole::Control));
    PlatformThemeHelper::ApplyControlTheme(m_themeRadioBox, palette);
    prefSizer->Add(m_themeRadioBox, 0, wxEXPAND | wxLEFT | wxRIGHT, 16_dip);

    // 分隔线 1
    m_prefDivider1 = createCardDivider(m_prefCard);
    prefSizer->Add(m_prefDivider1, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, 16_dip);

    // 区块 2: 界面语言行 (左：加粗标题 + 次级说明 ｜ 右：语言下拉框，与上方卡片右边缘齐平)
    wxBoxSizer* uiLangRowSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer* uiLangTextSizer = new wxBoxSizer(wxVERTICAL);

    m_uiLangLabel = new wxStaticText(m_prefCard, wxID_ANY, TR("settings.pref.language_label"));
    m_uiLangLabel->SetFont(ThemeFont::GetFont(FontRole::Control, true));
    m_uiLangLabel->SetForegroundColour(palette.textPrimary);

    m_uiLangDescText = new wxStaticText(m_prefCard, wxID_ANY, TR("settings.pref.language_desc"));
    m_uiLangDescText->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_uiLangDescText->SetForegroundColour(palette.textSecondary);

    uiLangTextSizer->Add(m_uiLangLabel, 0, wxBOTTOM, 3_dip);
    uiLangTextSizer->Add(m_uiLangDescText, 0);

    m_uiLangChoice = new CustomChoice(m_prefCard, wxID_ANY, wxDefaultPosition, dip(200, 34));
    PopulateUiLanguageChoice();

    uiLangRowSizer->Add(uiLangTextSizer, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    uiLangRowSizer->Add(m_uiLangChoice, 0, wxALIGN_CENTER_VERTICAL);
    prefSizer->Add(uiLangRowSizer, 0, wxEXPAND | wxLEFT | wxRIGHT, 16_dip);

    // 分隔线 2
    m_prefDivider2 = createCardDivider(m_prefCard);
    prefSizer->Add(m_prefDivider2, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, 16_dip);

    // 区块 3: 关于行 (左：加粗标题 + 次级说明 ｜ 右：关于按钮，与上方下拉框右边缘齐平)
    wxBoxSizer* aboutRowSizer = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer* aboutTextSizer = new wxBoxSizer(wxVERTICAL);

    m_aboutTitleText = new wxStaticText(m_prefCard, wxID_ANY, TR("settings.pref.about_title"));
    m_aboutTitleText->SetFont(ThemeFont::GetFont(FontRole::Control, true));
    m_aboutTitleText->SetForegroundColour(palette.textPrimary);

    m_aboutDescText = new wxStaticText(m_prefCard, wxID_ANY, TR("settings.pref.about_desc"));
    m_aboutDescText->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_aboutDescText->SetForegroundColour(palette.textSecondary);

    aboutTextSizer->Add(m_aboutTitleText, 0, wxBOTTOM, 3_dip);
    aboutTextSizer->Add(m_aboutDescText, 0);

    m_aboutBtn = new CustomButton(m_prefCard, wxID_ANY, TR("settings.pref.about_btn"), ButtonStyle::Secondary, wxDefaultPosition, dip(176, 34));
    m_aboutBtn->SetIcon(SVG::INFO, dip(15, 15));

    aboutRowSizer->Add(aboutTextSizer, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16_dip);
    aboutRowSizer->Add(m_aboutBtn, 0, wxALIGN_CENTER_VERTICAL);
    prefSizer->Add(aboutRowSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 16_dip);

    m_prefCard->SetSizer(prefSizer);
    addCard(m_prefCard);

    // 声明式主题绑定 (自定义 IThemeable 组件与自绘按钮由 Apply 自动递归更新)
    m_theme.BindBg(BgRole::Window, true, m_topStickyPanel, m_modelApiPanel, m_ocrApiPanel, m_scrollBar);
    m_theme.BindBg(BgRole::Window, false, m_viewport, m_contentPanel);
    m_theme.BindBg(BgRole::Card, true, m_modelCard, m_ocrCard, m_layoutCard, m_asrCard, m_selectionCard, m_dictCard, m_logCard, m_prefCard, m_dictListContainer, m_prefDivider1, m_prefDivider2);
    m_theme.BindBg(BgRole::Card, false, m_ocrFooterPanel, m_layoutFooterPanel, m_asrFooterPanel);
    m_theme.BindTextBg(TextRole::Primary, BgRole::Window, false, m_dictDirPathCtrl);

    m_theme.BindIcon(m_headerTitleIcon, SVG::SETTINGS, wxSize(22, 22));
    m_theme.BindIcon(m_modelCardIcon, SVG::MODEL_LOAD, wxSize(18, 18));
    m_theme.BindIcon(m_modelInfoIcon, SVG::INFO, wxSize(15, 15));
    m_theme.BindIcon(m_ocrTitleIcon, SVG::OCR, wxSize(18, 18));
    m_theme.BindIcon(m_ocrInfoIcon, SVG::INFO, wxSize(15, 15));
    m_theme.BindIcon(m_layoutTitleIcon, SVG::LAYOUT, wxSize(18, 18));
    m_theme.BindIcon(m_layoutInfoIcon, SVG::INFO, wxSize(15, 15));
    m_theme.BindIcon(m_asrTitleIcon, SVG::MICROPHONE, wxSize(18, 18));
    m_theme.BindIcon(m_asrInfoIcon, SVG::INFO, wxSize(15, 15));
    m_theme.BindIcon(m_selectionTitleIcon, SVG::TRANSLATE, wxSize(18, 18));
    m_theme.BindIcon(m_dictTitleIcon, SVG::DICTIONARY, wxSize(18, 18));
    m_theme.BindIcon(m_dictInfoIcon, SVG::INFO, wxSize(15, 15));
    m_theme.BindIcon(m_logTitleIcon, SVG::LOG, wxSize(18, 18));
    m_theme.BindIcon(m_prefTitleIcon, SVG::MOON, wxSize(18, 18));

    m_theme.BindText(TextRole::Primary,
                     m_titleText, m_modelCardTitle, m_modelPathLabel,
                     m_modelGpuLabel, m_modelNglLabel, m_modelPortLabel, m_modelCtxLabel, m_modelParallelLabel,
                     m_ocrTitleText, m_ocrMainLabel, m_ocrMmprojLabel,
                     m_ocrGpuLabel, m_ocrNglLabel, m_ocrPortLabel, m_ocrCtxLabel,
                     m_layoutTitleText, m_layoutPathLabel, m_layoutProviderLabel,
                     m_asrTitleText, m_asrEngineLabel, m_asrPathLabel, m_vadPathLabel, m_asrProviderLabel,
                     m_selectionTitleText, m_modifierKeyLabel,
                     m_dictTitleText, m_dictDirLabel,
                     m_logTitleText, m_prefTitle, m_uiLangLabel, m_aboutTitleText);
    m_theme.BindText(TextRole::Secondary,
                     m_subTitleText, m_modelParallelHint, m_ocrFooterText, m_layoutFooterText,
                     m_asrFooterText, m_asrFilesHintText, m_vadStatusHintText,
                     m_dictListTitleText, m_logPathInfoText, m_uiLangDescText, m_aboutDescText);
    m_theme.BindLink(m_transModelLink, m_ocrModelLink, m_layoutModelLink, m_asrModelLink, m_cohereModelLink, m_vadModelLink, m_dictDownloadLink);
    m_theme.BindNative(m_selectionModeRadio, m_themeRadioBox);

    // 声明式多语言热切换绑定
    m_i18n.BindLabel(m_titleText, "settings.title");
    m_i18n.BindLabel(m_subTitleText, "settings.subtitle");
    m_i18n.BindCustom(m_segmentedBar, [](SegmentedBar* bar) {
        bar->SetItemLabels({TR("settings.tab.models"), TR("settings.tab.selection"), TR("settings.tab.dict"), TR("settings.tab.general")});
    });

    m_i18n.BindLabel(m_modelCardTitle, "settings.trans.title");
    m_i18n.BindLabel(m_modelPathLabel, "settings.trans.file_label");
    m_i18n.BindHint(m_modelPathCtrl, "settings.trans.file_placeholder");
    m_i18n.BindLabel(m_browseBtn, "common.browse");
    m_i18n.BindLabel(m_openDirBtn, "settings.open_model_dir");
    m_i18n.BindLabel(m_modelGpuLabel, "settings.compute_accel");
    m_i18n.BindCustom(m_modelGpuModeChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("settings.gpu.accel"));
        c->Append(TR("settings.gpu.cpu_only"));
        c->Append(TR("settings.gpu.custom"));
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindLabel(m_modelNglLabel, "settings.ngl_layers");
    m_i18n.BindLabel(m_modelPortLabel, "settings.port");
    m_i18n.BindHint(m_modelPortCtrl, "settings.port_auto_hint");
    m_i18n.BindLabel(m_modelCtxLabel, "settings.context");
    m_i18n.BindLabel(m_modelParallelLabel, "settings.trans.parallel_label");
    m_i18n.BindCustom(m_modelParallelChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("settings.trans.parallel.1"));
        c->Append(TR("settings.trans.parallel.2"));
        c->Append(TR("settings.trans.parallel.3"));
        c->Append(TR("settings.trans.parallel.4"));
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindTooltip(m_modelParallelChoice, "settings.trans.parallel_tip");
    m_i18n.BindLabel(m_modelParallelHint, "settings.trans.parallel_hint");
    m_i18n.BindLabel(m_modelCopyApiBtn, "settings.api.copy_btn");
    m_i18n.BindLabel(m_saveBtn, "settings.save_config");
    m_i18n.BindLabel(m_startBtn, "settings.start_restart");
    m_i18n.BindLabel(m_stopBtn, "settings.stop_service");
    m_i18n.BindLabel(m_testBtn, "settings.test_inference");

    m_i18n.BindLabel(m_ocrTitleText, "settings.ocr.title");
    m_i18n.BindLabel(m_ocrMainLabel, "settings.ocr.main_label");
    m_i18n.BindHint(m_ocrModelPathCtrl, "settings.ocr.main_placeholder");
    m_i18n.BindLabel(m_ocrBrowseBtn, "common.browse");
    m_i18n.BindHint(m_ocrMmprojPathCtrl, "settings.ocr.mmproj_placeholder");
    m_i18n.BindLabel(m_ocrMmprojBrowseBtn, "common.browse");
    m_i18n.BindLabel(m_ocrGpuLabel, "settings.compute_accel");
    m_i18n.BindCustom(m_ocrGpuModeChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("settings.ocr.gpu.cpu_recommended"));
        c->Append(TR("settings.gpu.accel"));
        c->Append(TR("settings.gpu.custom"));
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindLabel(m_ocrNglLabel, "settings.ngl_layers");
    m_i18n.BindLabel(m_ocrPortLabel, "settings.port");
    m_i18n.BindHint(m_ocrPortCtrl, "settings.port_auto_hint");
    m_i18n.BindLabel(m_ocrCtxLabel, "settings.context");
    m_i18n.BindLabel(m_ocrMmprojOffloadCheck, "settings.ocr.mmproj_offload");
    m_i18n.BindLabel(m_ocrCopyApiBtn, "settings.api.copy_btn");
    m_i18n.BindLabel(m_ocrSaveBtn, "settings.save_config");
    m_i18n.BindLabel(m_ocrStartBtn, "settings.start_restart");
    m_i18n.BindLabel(m_ocrStopBtn, "settings.stop_service");
    m_i18n.BindLabel(m_ocrTestBtn, "settings.test_model");
    m_i18n.BindLabel(m_ocrFooterText, "settings.ocr.footer_tip");

    m_i18n.BindLabel(m_layoutTitleText, "settings.layout.title");
    m_i18n.BindLabel(m_layoutPathLabel, "settings.layout.onnx_label");
    m_i18n.BindHint(m_layoutPathCtrl, "settings.layout.path_placeholder");
    m_i18n.BindLabel(m_layoutBrowseBtn, "common.browse");
    m_i18n.BindLabel(m_layoutOpenDirBtn, "settings.open_model_dir");
    m_i18n.BindLabel(m_layoutProviderLabel, "settings.compute_accel");
    m_i18n.BindCustom(m_layoutProviderChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("settings.layout.provider.cpu"));
#if defined(_WIN32)
        c->Append(TR("settings.layout.provider.directml"));
#elif defined(__APPLE__)
        c->Append(TR("settings.layout.provider.coreml"));
#else
        c->Append(TR("settings.layout.provider.hw"));
#endif
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindLabel(m_layoutSaveBtn, "settings.layout.save_btn");
    m_i18n.BindLabel(m_layoutTestBtn, "settings.layout.test_btn");
    m_i18n.BindLabel(m_layoutFooterText, "settings.layout.footer_tip");

    m_i18n.BindLabel(m_asrTitleText, "settings.asr.title");
    m_i18n.BindLabel(m_asrEngineLabel, "settings.asr.engine_label");
    m_i18n.BindCustom(m_asrEngineChoice, [this](CustomChoice* c) {
        int sel = c->GetSelection();
        wxArrayString items;
        items.Add(TR("settings.asr.engine_sensevoice"));
        items.Add(TR("settings.asr.engine_cohere"));
        c->SetItems(items);
        if (sel >= 0 && sel < static_cast<int>(items.GetCount())) {
            c->SetSelection(sel);
        }
        SyncAsrEngineUi();
    });
    m_i18n.BindLabel(m_asrPathLabel, "settings.asr.model_label");
    m_i18n.BindLabel(m_asrBrowseBtn, "common.browse");
    m_i18n.BindLabel(m_vadPathLabel, "settings.asr.vad_label");
    m_i18n.BindHint(m_vadPathCtrl, "settings.asr.vad_placeholder");
    m_i18n.BindLabel(m_vadBrowseBtn, "common.browse");
    m_i18n.BindLabel(m_asrProviderLabel, "settings.compute_accel");
    m_i18n.BindCustom(m_asrProviderChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("settings.layout.provider.cpu"));
#if defined(_WIN32)
        c->Append(TR("settings.layout.provider.directml"));
#elif defined(__APPLE__)
        c->Append(TR("settings.layout.provider.coreml"));
#else
        c->Append(TR("settings.layout.provider.hw"));
#endif
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindLabel(m_asrSaveBtn, "settings.asr.save_btn");
    m_i18n.BindLabel(m_asrTestBtn, "settings.asr.test_btn");
    m_i18n.BindLabel(m_asrFooterText, "settings.asr.footer_tip");

    m_i18n.BindLabel(m_selectionTitleText, "settings.selection.title");
    m_i18n.BindLabel(m_selectionEnableCheck, "settings.selection.enable");
    m_i18n.BindCustom(m_selectionModeRadio, [](LeftAlignedRadioBox* r) {
        r->SetLabel(TR("settings.selection.mode_title"));
        r->SetString(0, TR("settings.selection.mode.direct"));
        r->SetString(1, TR("settings.selection.mode.modifier"));
        r->SetString(2, TR("settings.selection.mode.click"));
    });
    m_i18n.BindLabel(m_modifierKeyLabel, "settings.selection.modifier_label");
    m_i18n.BindCustom(m_modifierKeyChoice, [](CustomChoice* c) {
        int sel = c->GetSelection();
        c->Clear();
        c->Append(TR("settings.selection.key.ctrl"));
        c->Append(TR("settings.selection.key.alt"));
        c->Append(TR("settings.selection.key.shift"));
        c->SetSelection(sel >= 0 ? sel : 0);
    });
    m_i18n.BindLabel(m_preserveClipCheck, "settings.selection.preserve_clip");
    m_i18n.BindLabel(m_selectionSaveBtn, "settings.selection.save_btn");

    m_i18n.BindLabel(m_dictTitleText, "settings.dict.title");
    m_i18n.BindLabel(m_dictDirLabel, "settings.dict.dir_label");
    m_i18n.BindHint(m_dictDirPathCtrl, "settings.dict.dir_placeholder");
    m_i18n.BindLabel(m_dictBrowseBtn, "common.browse");
    m_i18n.BindLabel(m_dictOpenDirBtn, "settings.open_dir");
    m_i18n.BindLabel(m_dictSaveBtn, "settings.dict.save_btn");
    m_i18n.BindLabel(m_dictReloadBtn, "settings.dict.rescan_btn");
    m_i18n.BindLabel(m_dictListTitleText, "settings.dict.loaded_title");
    m_i18n.BindLabel(m_dictDownloadLink, "settings.dict.download_link");

    m_i18n.BindLabel(m_logTitleText, "settings.log.title");
    m_i18n.BindLabel(m_saveLogToFileCheck, "settings.log.save_to_file");
    m_i18n.BindCustom(m_logPathInfoText, [](wxStaticText* t) {
        wxString logPathStr = wxString::FromUTF8(ConfigManager::GetDefaultLogFilePath());
        t->SetLabel(TR_FMT("settings.log.file_location", logPathStr));
    });
    m_i18n.BindLabel(m_logSaveBtn, "settings.log.save_btn");
    m_i18n.BindLabel(m_openLogDirBtn, "log.open_dir");

    m_i18n.BindLabel(m_prefTitle, "settings.pref.title");
    m_i18n.BindLabel(m_uiLangLabel, "settings.pref.language_label");
    m_i18n.BindLabel(m_uiLangDescText, "settings.pref.language_desc");
    m_i18n.BindAction([this]() { PopulateUiLanguageChoice(); });
    m_i18n.BindCustom(m_themeRadioBox, [](LeftAlignedRadioBox* r) {
        r->SetLabel(TR("settings.pref.theme_title"));
        r->SetString(0, TR("settings.pref.theme.light"));
        r->SetString(1, TR("settings.pref.theme.dark"));
        r->SetString(2, TR("settings.pref.theme.system"));
    });
    m_i18n.BindLabel(m_aboutTitleText, "settings.pref.about_title");
    m_i18n.BindLabel(m_aboutBtn, "settings.pref.about_btn");
    m_i18n.BindLabel(m_aboutDescText, "settings.pref.about_desc");

    m_contentPanel->SetSizer(m_mainSizer);
    Layout();
    UpdateLayoutAndScroll();

    // 绑定窗口尺寸调整事件
    Bind(wxEVT_SIZE, &SettingsView::OnSize, this);
    m_viewport->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        UpdateLayoutAndScroll();
        event.Skip();
    });

    // 递归绑定鼠标滚轮事件到所有子控件，确保在任意卡片或控件上滚动均可平滑翻页
    BindMouseWheelRecursively(m_viewport);
    BindMouseWheelRecursively(m_topStickyPanel);

    // 初始化已保存的配置数据
    if (m_configManager) {
        auto cfg = m_configManager->GetConfig();
        SetModelPath(wxString::FromUTF8(cfg.modelPath));
        SetOcrModelPath(wxString::FromUTF8(cfg.ocrModelPath), wxString::FromUTF8(cfg.ocrMmprojPath));

        // 翻译模型参数回显
        if (m_modelNglCtrl)
            m_modelNglCtrl->SetValue(wxString::Format("%d", cfg.gpuLayers));
        if (m_modelPortCtrl)
            m_modelPortCtrl->SetValue(wxString::Format("%d", cfg.translationPort));
        if (m_modelCtxCtrl)
            m_modelCtxCtrl->SetValue(wxString::Format("%d", cfg.translationCtxSize));
        if (m_modelParallelChoice) {
            int tp = cfg.transParallel;
            if (tp < 1)
                tp = 1;
            if (tp > 4)
                tp = 4;
            m_modelParallelChoice->SetSelection(tp - 1);
        }
        if (m_modelGpuModeChoice) {
            int sel = (cfg.gpuLayers >= 99) ? 0 : (cfg.gpuLayers == 0 ? 1 : 2);
            m_modelGpuModeChoice->SetSelection(sel);
            bool isCustom = (sel == 2);
            if (m_modelNglLabel)
                m_modelNglLabel->Show(isCustom);
            if (m_modelNglCtrl)
                m_modelNglCtrl->Show(isCustom);
        }

        // OCR 模型参数回显
        if (m_ocrNglCtrl)
            m_ocrNglCtrl->SetValue(wxString::Format("%d", cfg.ocrGpuLayers));
        if (m_ocrPortCtrl)
            m_ocrPortCtrl->SetValue(wxString::Format("%d", cfg.ocrPort));
        if (m_ocrCtxCtrl)
            m_ocrCtxCtrl->SetValue(wxString::Format("%d", cfg.ocrCtxSize));
        if (m_ocrMmprojOffloadCheck)
            m_ocrMmprojOffloadCheck->SetValue(cfg.ocrMmprojOffload);
        if (m_ocrGpuModeChoice) {
            int sel = (cfg.ocrGpuLayers == 0) ? 0 : (cfg.ocrGpuLayers >= 99 ? 1 : 2);
            m_ocrGpuModeChoice->SetSelection(sel);
            bool isCustom = (sel == 2);
            if (m_ocrNglLabel)
                m_ocrNglLabel->Show(isCustom);
            if (m_ocrNglCtrl)
                m_ocrNglCtrl->Show(isCustom);
        }

        // 版面分析模型参数回显
        if (m_layoutPathCtrl)
            m_layoutPathCtrl->SetValue(wxString::FromUTF8(cfg.layoutModelPath));
        if (m_layoutProviderChoice)
            m_layoutProviderChoice->SetSelection(cfg.layoutExecutionProvider);

        // 语音识别 (ASR) 与 Silero VAD 参数回显
        m_selectedAsrEngine = (cfg.asrEngineType == 1) ? 1 : 0;
        m_cachedSenseVoicePath = wxString::FromUTF8(cfg.asrModelPath);
        m_cachedCoherePath = wxString::FromUTF8(cfg.cohereAsrModelPath);
        if (m_asrEngineChoice)
            m_asrEngineChoice->SetSelection(m_selectedAsrEngine);
        if (m_asrPathCtrl)
            m_asrPathCtrl->SetValue(m_selectedAsrEngine == 1 ? m_cachedCoherePath : m_cachedSenseVoicePath);
        SyncAsrEngineUi();
        if (m_vadPathCtrl)
            m_vadPathCtrl->SetValue(wxString::FromUTF8(cfg.vadModelPath));
        if (m_asrProviderChoice)
            m_asrProviderChoice->SetSelection(cfg.asrExecutionProvider);

        SetSelectionConfig(cfg);
        SetDictConfig(cfg);
        SetLogConfig(cfg);
        SetUiLanguageConfig(cfg);
        SetThemeConfig(cfg);
    }

    // 事件绑定 - 翻译模型 Group
    m_browseBtn->Bind(wxEVT_BUTTON, &SettingsView::OnBrowseModel, this);
    m_openDirBtn->Bind(wxEVT_BUTTON, &SettingsView::OnOpenModelDir, this);
    m_modelGpuModeChoice->Bind(wxEVT_CHOICE, &SettingsView::OnModelGpuModeChanged, this);
    m_modelCopyApiBtn->Bind(wxEVT_BUTTON, &SettingsView::OnCopyModelApiUrl, this);
    m_saveBtn->Bind(wxEVT_BUTTON, &SettingsView::OnSaveConfig, this);
    m_startBtn->Bind(wxEVT_BUTTON, &SettingsView::OnStartModel, this);
    m_stopBtn->Bind(wxEVT_BUTTON, &SettingsView::OnStopModel, this);
    m_testBtn->Bind(wxEVT_BUTTON, &SettingsView::OnTestModel, this);

    // 事件绑定 - OCR 模型 Group
    m_ocrBrowseBtn->Bind(wxEVT_BUTTON, &SettingsView::OnBrowseOcrModel, this);
    m_ocrMmprojBrowseBtn->Bind(wxEVT_BUTTON, &SettingsView::OnBrowseOcrMmproj, this);
    m_ocrGpuModeChoice->Bind(wxEVT_CHOICE, &SettingsView::OnOcrGpuModeChanged, this);
    m_ocrCopyApiBtn->Bind(wxEVT_BUTTON, &SettingsView::OnCopyOcrApiUrl, this);
    m_ocrSaveBtn->Bind(wxEVT_BUTTON, &SettingsView::OnSaveOcrConfig, this);
    m_ocrStartBtn->Bind(wxEVT_BUTTON, &SettingsView::OnStartOcrModel, this);
    m_ocrStopBtn->Bind(wxEVT_BUTTON, &SettingsView::OnStopOcrModel, this);
    m_ocrTestBtn->Bind(wxEVT_BUTTON, &SettingsView::OnTestOcrModel, this);

    // 事件绑定 - 版面分析模型 Group
    m_layoutBrowseBtn->Bind(wxEVT_BUTTON, &SettingsView::OnBrowseLayoutModel, this);
    m_layoutOpenDirBtn->Bind(wxEVT_BUTTON, &SettingsView::OnOpenModelDir, this);
    m_layoutSaveBtn->Bind(wxEVT_BUTTON, &SettingsView::OnSaveLayoutConfig, this);
    m_layoutTestBtn->Bind(wxEVT_BUTTON, &SettingsView::OnTestLayoutModel, this);

    // 事件绑定 - 语音识别 (ASR) 与 VAD 模型 Group
    m_asrEngineChoice->Bind(wxEVT_CHOICE, &SettingsView::OnAsrEngineChanged, this);
    m_asrBrowseBtn->Bind(wxEVT_BUTTON, &SettingsView::OnBrowseAsrModel, this);
    m_vadBrowseBtn->Bind(wxEVT_BUTTON, &SettingsView::OnBrowseVadModel, this);
    m_asrSaveBtn->Bind(wxEVT_BUTTON, &SettingsView::OnSaveAsrConfig, this);
    m_asrTestBtn->Bind(wxEVT_BUTTON, &SettingsView::OnTestAsrModel, this);

    // 事件绑定 - 划词翻译 Group
    m_selectionModeRadio->Bind(wxEVT_RADIOBOX, &SettingsView::OnSelectionModeChanged, this);
    m_selectionSaveBtn->Bind(wxEVT_BUTTON, &SettingsView::OnSaveSelectionConfig, this);

    // 事件绑定 - 词典设置 Group
    m_dictBrowseBtn->Bind(wxEVT_BUTTON, &SettingsView::OnBrowseDictDir, this);
    m_dictOpenDirBtn->Bind(wxEVT_BUTTON, &SettingsView::OnOpenDictDir, this);
    m_dictSaveBtn->Bind(wxEVT_BUTTON, &SettingsView::OnSaveDictConfig, this);
    m_dictReloadBtn->Bind(wxEVT_BUTTON, &SettingsView::OnReloadDicts, this);

    // 事件绑定 - 日志与诊断 Group
    m_logSaveBtn->Bind(wxEVT_BUTTON, &SettingsView::OnSaveLogConfig, this);
    m_openLogDirBtn->Bind(wxEVT_BUTTON, &SettingsView::OnOpenLogDirFromSettings, this);

    // 事件绑定 - 偏好与关于 Group
    m_uiLangChoice->Bind(wxEVT_CHOICE, &SettingsView::OnUiLanguageChanged, this);
    m_themeRadioBox->Bind(wxEVT_RADIOBOX, &SettingsView::OnThemeRadioChanged, this);
    m_aboutBtn->Bind(wxEVT_BUTTON, &SettingsView::OnShowAboutDialog, this);

    UpdateTranslationStatus();
    UpdateOcrStatus();
    UpdateLayoutStatus();
    UpdateAsrStatus();
}

void SettingsView::SetModelPath(const wxString& path) {
    m_configuredPath = path;
    if (m_modelPathCtrl) {
        m_modelPathCtrl->SetValue(path);
    }
    m_lastTransPath.clear();
    UpdateTranslationStatus();
}

void SettingsView::SetOcrModelPath(const wxString& mainPath, const wxString& mmprojPath) {
    if (m_ocrModelPathCtrl)
        m_ocrModelPathCtrl->SetValue(mainPath);
    if (m_ocrMmprojPathCtrl)
        m_ocrMmprojPathCtrl->SetValue(mmprojPath);

    m_lastOcrMainPath.clear();
    UpdateOcrStatus();
}

void SettingsView::UpdateTranslationStatus() {
    if (!m_statusBadge || !m_modelManager)
        return;

    auto info = m_modelManager->GetHealthStatus(TargetModelType::Translation);
    wxString curPath = m_modelPathCtrl ? m_modelPathCtrl->GetValue() : L"";

    // 磁盘 I/O 缓存：仅在模型路径变化时检查文件是否存在
    if (curPath != m_lastTransPath) {
        m_lastTransPath = curPath;
        m_lastTransFileExists = (!curPath.IsEmpty() && wxFileExists(curPath));
    }

    // 状态与端口无变化时直接跳过，避免每 1500ms 重复刷新 UI 控件
    if (info.state == m_lastTransState && info.port == m_lastTransPort) {
        return;
    }
    m_lastTransState = info.state;
    m_lastTransPort = info.port;

    auto palette = ThemeColors::GetCurrentPalette();

    if (info.state == ServerHealthState::Ready) {
        wxString label = TR_FMT("settings.status.ready_port", info.port);
        m_statusBadge->SetStatus(ServerHealthState::Ready, label);

        if (m_modelApiStatusText) {
            m_modelApiStatusText->SetLabel(TR_FMT("settings.api.running_port", info.port));
            m_modelApiStatusText->SetForegroundColour(palette.accentGreen);
        }
        if (m_modelApiUrlText) {
            m_modelApiUrlText->SetLabel(TR_FMT("settings.api.url_active", info.port));
            m_modelApiUrlText->SetForegroundColour(palette.textPrimary);
        }
    } else if (info.state == ServerHealthState::Loading) {
        m_statusBadge->SetStatus(ServerHealthState::Loading, TR("settings.status.loading"));
        if (m_modelApiStatusText) {
            m_modelApiStatusText->SetLabel(TR("settings.api.loading_trans"));
            m_modelApiStatusText->SetForegroundColour(palette.accentPrimary);
        }
    } else if (info.state == ServerHealthState::Unconfigured) {
        m_statusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.status.unconfigured"));
        if (m_modelApiStatusText) {
            m_modelApiStatusText->SetLabel(TR("settings.api.unconfigured_trans"));
            m_modelApiStatusText->SetForegroundColour(palette.textSecondary);
        }
        if (m_modelApiUrlText) {
            m_modelApiUrlText->SetLabel(TR("settings.api.url_unconfigured"));
            m_modelApiUrlText->SetForegroundColour(palette.textSecondary);
        }
    } else {
        if (m_lastTransFileExists) {
            m_statusBadge->SetStatus(ServerHealthState::Offline, TR("settings.status.offline_ready"));
            if (m_modelApiStatusText) {
                m_modelApiStatusText->SetLabel(TR("settings.api.offline_hint"));
                m_modelApiStatusText->SetForegroundColour(palette.textSecondary);
            }
        } else {
            m_statusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.status.unconfigured"));
            if (m_modelApiStatusText) {
                m_modelApiStatusText->SetLabel(TR("settings.api.model_unconfigured"));
                m_modelApiStatusText->SetForegroundColour(palette.textSecondary);
            }
        }
        if (m_modelApiUrlText) {
            m_modelApiUrlText->SetLabel(TR("settings.api.url_pending"));
            m_modelApiUrlText->SetForegroundColour(palette.textSecondary);
        }
    }
}

void SettingsView::UpdateOcrStatus() {
    if (!m_ocrStatusBadge || !m_modelManager)
        return;

    auto info = m_modelManager->GetHealthStatus(TargetModelType::Ocr);
    wxString curMainPath = m_ocrModelPathCtrl ? m_ocrModelPathCtrl->GetValue() : L"";
    wxString curMmprojPath = m_ocrMmprojPathCtrl ? m_ocrMmprojPathCtrl->GetValue() : L"";

    // 磁盘 I/O 缓存：仅在模型或 mmproj 路径变化时才检查文件是否存在
    if (curMainPath != m_lastOcrMainPath || curMmprojPath != m_lastOcrMmprojPath) {
        m_lastOcrMainPath = curMainPath;
        m_lastOcrMmprojPath = curMmprojPath;
        m_lastOcrFileExists = (!curMainPath.IsEmpty() && !curMmprojPath.IsEmpty() && wxFileExists(curMainPath) && wxFileExists(curMmprojPath));
    }

    // 状态与端口无变化时直接跳过
    if (info.state == m_lastOcrState && info.port == m_lastOcrPort) {
        return;
    }
    m_lastOcrState = info.state;
    m_lastOcrPort = info.port;

    auto palette = ThemeColors::GetCurrentPalette();

    if (info.state == ServerHealthState::Ready) {
        wxString label = TR_FMT("settings.status.ready_port", info.port);
        m_ocrStatusBadge->SetStatus(ServerHealthState::Ready, label);

        if (m_ocrApiStatusText) {
            m_ocrApiStatusText->SetLabel(TR_FMT("settings.api.running_port", info.port));
            m_ocrApiStatusText->SetForegroundColour(palette.accentGreen);
        }
        if (m_ocrApiUrlText) {
            m_ocrApiUrlText->SetLabel(TR_FMT("settings.api.url_active", info.port));
            m_ocrApiUrlText->SetForegroundColour(palette.textPrimary);
        }
    } else if (info.state == ServerHealthState::Loading) {
        m_ocrStatusBadge->SetStatus(ServerHealthState::Loading, TR("settings.status.loading"));
        if (m_ocrApiStatusText) {
            m_ocrApiStatusText->SetLabel(TR("settings.api.loading_ocr"));
            m_ocrApiStatusText->SetForegroundColour(palette.accentPrimary);
        }
    } else if (info.state == ServerHealthState::Unconfigured) {
        m_ocrStatusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.status.unconfigured"));
        if (m_ocrApiStatusText) {
            m_ocrApiStatusText->SetLabel(TR("settings.api.unconfigured_ocr"));
            m_ocrApiStatusText->SetForegroundColour(palette.textSecondary);
        }
        if (m_ocrApiUrlText) {
            m_ocrApiUrlText->SetLabel(TR("settings.api.url_unconfigured"));
            m_ocrApiUrlText->SetForegroundColour(palette.textSecondary);
        }
    } else {
        if (m_lastOcrFileExists) {
            m_ocrStatusBadge->SetStatus(ServerHealthState::Offline, TR("settings.status.offline_ready"));
            if (m_ocrApiStatusText) {
                m_ocrApiStatusText->SetLabel(TR("settings.api.offline_hint"));
                m_ocrApiStatusText->SetForegroundColour(palette.textSecondary);
            }
        } else {
            m_ocrStatusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.status.unconfigured_short"));
            if (m_ocrApiStatusText) {
                m_ocrApiStatusText->SetLabel(TR("settings.api.model_unconfigured"));
                m_ocrApiStatusText->SetForegroundColour(palette.textSecondary);
            }
        }
        if (m_ocrApiUrlText) {
            m_ocrApiUrlText->SetLabel(TR("settings.api.url_pending"));
            m_ocrApiUrlText->SetForegroundColour(palette.textSecondary);
        }
    }
}

void SettingsView::OnBrowseModel(wxCommandEvent& WXUNUSED(event)) {
    wxFileDialog openFileDialog(this, TR("settings.dlg.browse_trans"), "", "", "GGUF Model Files (*.gguf)|*.gguf|All Files (*.*)|*.*", wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_OK) {
        wxString path = openFileDialog.GetPath();
        SetModelPath(path);
    }
}

void SettingsView::OnBrowseOcrModel(wxCommandEvent& WXUNUSED(event)) {
    wxFileDialog openFileDialog(this, TR("settings.dlg.browse_ocr"), "", "", "GGUF Model Files (*.gguf)|*.gguf|All Files (*.*)|*.*", wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_OK) {
        wxString path = openFileDialog.GetPath();
        if (m_ocrModelPathCtrl)
            m_ocrModelPathCtrl->SetValue(path);
        UpdateOcrStatus();
    }
}

void SettingsView::OnBrowseOcrMmproj(wxCommandEvent& WXUNUSED(event)) {
    wxFileDialog openFileDialog(this, TR("settings.dlg.browse_mmproj"), "", "",
                                "mmproj Files (*.mmproj;*.gguf)|*.mmproj;*.gguf|mmproj Files (*.mmproj)|*.mmproj|GGUF Files (*.gguf)|*.gguf|All Files (*.*)|*.*", wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_OK) {
        wxString path = openFileDialog.GetPath();
        if (m_ocrMmprojPathCtrl)
            m_ocrMmprojPathCtrl->SetValue(path);
        UpdateOcrStatus();
    }
}

void SettingsView::OnOpenModelDir(wxCommandEvent& event) {
    wxString configuredPath;
    if (event.GetEventObject() == m_layoutOpenDirBtn) {
        if (m_layoutPathCtrl) {
            configuredPath = m_layoutPathCtrl->GetValue().Trim(true).Trim(false);
        }
    } else if (m_modelPathCtrl) {
        configuredPath = m_modelPathCtrl->GetValue().Trim(true).Trim(false);
    }

    wxString targetDir;
    if (!configuredPath.IsEmpty()) {
        if (wxDirExists(configuredPath)) {
            targetDir = configuredPath;
        } else {
            wxFileName fn(configuredPath);
            wxString parentDir = fn.GetPath();
            if (!parentDir.IsEmpty() && wxDirExists(parentDir)) {
                targetDir = parentDir;
            }
        }
    }

    if (targetDir.IsEmpty()) {
        targetDir = wxString::FromUTF8(Downloader::GetDefaultModelDir());
        if (!wxDirExists(targetDir)) {
            wxFileName::Mkdir(targetDir, 0777, wxPATH_MKDIR_FULL);
        }
    }

    wxLaunchDefaultApplication(targetDir);
}

void SettingsView::OnModelGpuModeChanged(wxCommandEvent& WXUNUSED(event)) {
    if (!m_modelGpuModeChoice || !m_modelNglCtrl)
        return;
    int sel = m_modelGpuModeChoice->GetSelection();
    bool isCustom = (sel == 2);
    if (sel == 0) {
        m_modelNglCtrl->SetValue("99");
    } else if (sel == 1) {
        m_modelNglCtrl->SetValue("0");
    }
    if (m_modelNglLabel)
        m_modelNglLabel->Show(isCustom);
    m_modelNglCtrl->Show(isCustom);
    if (m_modelCard)
        m_modelCard->Layout();
    UpdateLayoutAndScroll();
}

void SettingsView::OnOcrGpuModeChanged(wxCommandEvent& WXUNUSED(event)) {
    if (!m_ocrGpuModeChoice || !m_ocrNglCtrl)
        return;
    int sel = m_ocrGpuModeChoice->GetSelection();
    bool isCustom = (sel == 2);
    if (sel == 0) {
        m_ocrNglCtrl->SetValue("0");
        if (m_ocrMmprojOffloadCheck)
            m_ocrMmprojOffloadCheck->SetValue(false);
    } else if (sel == 1) {
        m_ocrNglCtrl->SetValue("99");
        if (m_ocrMmprojOffloadCheck)
            m_ocrMmprojOffloadCheck->SetValue(true);
    }
    if (m_ocrNglLabel)
        m_ocrNglLabel->Show(isCustom);
    m_ocrNglCtrl->Show(isCustom);
    if (m_ocrCard)
        m_ocrCard->Layout();
    UpdateLayoutAndScroll();
}

void SettingsView::CopyApiUrl(TargetModelType type, const wxString& modelTypeName) {
    if (!m_modelManager)
        return;
    auto info = m_modelManager->GetHealthStatus(type);
    int port = info.port;
    if (port <= 0 && m_configManager) {
        auto cfg = m_configManager->GetConfig();
        port = (type == TargetModelType::Translation) ? cfg.translationPort : cfg.ocrPort;
    }
    wxString url = (port > 0) ? wxString::Format("http://127.0.0.1:%d/v1/chat/completions", port) : "http://127.0.0.1:<port>/v1/chat/completions";

    if (ClipboardHelper::SetClipboardText(url.ToUTF8().data())) {
        wxMessageBox(TR_FMT("settings.msg.api_copied", modelTypeName, url), TR("common.copy_success"), wxOK | wxICON_INFORMATION, this);
    }
}

void SettingsView::OnCopyModelApiUrl(wxCommandEvent& WXUNUSED(event)) {
    CopyApiUrl(TargetModelType::Translation, TR("settings.model_name.trans"));
}

void SettingsView::OnCopyOcrApiUrl(wxCommandEvent& WXUNUSED(event)) {
    CopyApiUrl(TargetModelType::Ocr, TR("settings.model_name.ocr"));
}

void SettingsView::OnSaveConfig(wxCommandEvent& WXUNUSED(event)) {
    wxString path = m_modelPathCtrl ? m_modelPathCtrl->GetValue() : "";
    long ngl = 99;
    if (m_modelNglCtrl)
        m_modelNglCtrl->GetValue().ToLong(&ngl);
    long port = 0;
    if (m_modelPortCtrl)
        m_modelPortCtrl->GetValue().ToLong(&port);
    long ctxSize = 4096;
    if (m_modelCtxCtrl)
        m_modelCtxCtrl->GetValue().ToLong(&ctxSize);
    long transParallel = 1;
    if (m_modelParallelChoice) {
        int sel = m_modelParallelChoice->GetSelection();
        transParallel = (sel < 0) ? 1 : (sel + 1);
    }

    if (m_configManager) {
        m_configManager->SaveModelConfig(path.ToUTF8().data(), (int)ngl, (int)port, (int)ctxSize, 0, (int)transParallel);
    }

    m_lastTransPath.clear();
    UpdateTranslationStatus();

    if (!path.IsEmpty() && wxFileExists(path)) {
        wxMessageBox(TR("settings.msg.trans_saved"), TR("settings.msg.title"), wxOK | wxICON_INFORMATION, this);
    } else {
        wxMessageBox(TR("settings.msg.trans_saved_missing"), TR("settings.msg.title"), wxOK | wxICON_WARNING, this);
    }
}

void SettingsView::OnSaveOcrConfig(wxCommandEvent& WXUNUSED(event)) {
    wxString ocrPath = m_ocrModelPathCtrl ? m_ocrModelPathCtrl->GetValue() : L"";
    wxString mmprojPath = m_ocrMmprojPathCtrl ? m_ocrMmprojPathCtrl->GetValue() : L"";
    long ocrNgl = 0;
    if (m_ocrNglCtrl)
        m_ocrNglCtrl->GetValue().ToLong(&ocrNgl);
    long ocrPort = 0;
    if (m_ocrPortCtrl)
        m_ocrPortCtrl->GetValue().ToLong(&ocrPort);
    long ocrCtx = 4096;
    if (m_ocrCtxCtrl)
        m_ocrCtxCtrl->GetValue().ToLong(&ocrCtx);
    bool mmprojOffload = m_ocrMmprojOffloadCheck ? m_ocrMmprojOffloadCheck->GetValue() : false;

    if (m_configManager) {
        m_configManager->SaveOcrConfig(ocrPath.ToUTF8().data(), mmprojPath.ToUTF8().data(), (int)ocrNgl, (int)ocrPort, (int)ocrCtx, 0, mmprojOffload);
    }

    m_lastOcrMainPath.clear();
    UpdateOcrStatus();

    if (wxFileExists(ocrPath) && wxFileExists(mmprojPath)) {
        wxMessageBox(TR("settings.msg.ocr_saved"), TR("settings.msg.title"), wxOK | wxICON_INFORMATION, this);
    } else {
        wxMessageBox(TR("settings.msg.ocr_saved_missing"), TR("settings.msg.title"), wxOK | wxICON_WARNING, this);
    }
}

void SettingsView::OnStartModel(wxCommandEvent& WXUNUSED(event)) {
    if (!m_modelManager)
        return;
    wxCommandEvent dummy;
    OnSaveConfig(dummy);

    m_modelManager->EnsureModelAsync(TargetModelType::Translation, BindUi([this](const std::string& statusMsg) {
                                         if (m_modelApiStatusText) {
                                             m_modelApiStatusText->SetLabel(L"● " + wxString::FromUTF8(statusMsg));
                                         }
                                         UpdateTranslationStatus();
                                     }),
                                     BindUi([this](bool ok, const ServerStatusInfo& info) {
                                         UpdateTranslationStatus();
                                         if (ok) {
                                             wxMessageBox(TR_FMT("settings.msg.trans_started", info.port),
                                                          TR("settings.msg.start_success"), wxOK | wxICON_INFORMATION, this);
                                         } else {
                                             wxMessageBox(TR_FMT("settings.msg.trans_start_failed", info.message), TR("settings.msg.start_failed"), wxOK | wxICON_ERROR, this);
                                         }
                                     }));
}

void SettingsView::OnStopModel(wxCommandEvent& WXUNUSED(event)) {
    if (!m_modelManager)
        return;
    m_modelManager->StopModelAsync(TargetModelType::Translation, BindUi([this]() {
                                       UpdateTranslationStatus();
                                       wxMessageBox(TR("settings.msg.trans_stopped"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
                                   }));
}

void SettingsView::OnStartOcrModel(wxCommandEvent& WXUNUSED(event)) {
    if (!m_modelManager)
        return;
    wxCommandEvent dummy;
    OnSaveOcrConfig(dummy);

    m_modelManager->EnsureModelAsync(TargetModelType::Ocr, BindUi([this](const std::string& statusMsg) {
                                         if (m_ocrApiStatusText) {
                                             m_ocrApiStatusText->SetLabel(L"● " + wxString::FromUTF8(statusMsg));
                                         }
                                         UpdateOcrStatus();
                                     }),
                                     BindUi([this](bool ok, const ServerStatusInfo& info) {
                                         UpdateOcrStatus();
                                         if (ok) {
                                             wxMessageBox(TR_FMT("settings.msg.ocr_started", info.port),
                                                          TR("settings.msg.start_success"), wxOK | wxICON_INFORMATION, this);
                                         } else {
                                             wxMessageBox(TR_FMT("settings.msg.ocr_start_failed", info.message), TR("settings.msg.start_failed"), wxOK | wxICON_ERROR, this);
                                         }
                                     }));
}

void SettingsView::OnStopOcrModel(wxCommandEvent& WXUNUSED(event)) {
    if (!m_modelManager)
        return;
    m_modelManager->StopModelAsync(TargetModelType::Ocr, BindUi([this]() {
                                       UpdateOcrStatus();
                                       wxMessageBox(TR("settings.msg.ocr_stopped"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
                                   }));
}

void SettingsView::OnTestModel(wxCommandEvent& WXUNUSED(event)) {
    wxString path = m_modelPathCtrl ? m_modelPathCtrl->GetValue() : "";
    if (path.IsEmpty() || !wxFileExists(path)) {
        wxMessageBox(TR("settings.msg.trans_invalid_path"), TR("settings.msg.test_failed_title"), wxOK | wxICON_WARNING, this);
        return;
    }

    if (!m_modelManager)
        return;
    m_modelManager->EnsureModelAsync(TargetModelType::Translation, nullptr, BindUi([this](bool ok, const ServerStatusInfo& info) {
                                         UpdateTranslationStatus();
                                         if (ok) {
                                             wxMessageBox(TR_FMT("settings.msg.trans_test_ok", info.port), TR("settings.msg.test_ok_title"),
                                                          wxOK | wxICON_INFORMATION, this);
                                         } else {
                                             wxMessageBox(TR_FMT("settings.msg.trans_test_failed", info.message), TR("settings.msg.test_failed_title"), wxOK | wxICON_ERROR, this);
                                         }
                                     }));
}

void SettingsView::OnTestOcrModel(wxCommandEvent& WXUNUSED(event)) {
    wxString mainPath = m_ocrModelPathCtrl ? m_ocrModelPathCtrl->GetValue() : L"";
    wxString mmprojPath = m_ocrMmprojPathCtrl ? m_ocrMmprojPathCtrl->GetValue() : L"";

    bool mainOk = !mainPath.IsEmpty() && wxFileExists(mainPath);
    bool mmprojOk = !mmprojPath.IsEmpty() && wxFileExists(mmprojPath);

    if (!mainOk || !mmprojOk) {
        wxString msg = TR("settings.msg.ocr_check_failed_header");
        if (!mainOk)
            msg += TR("settings.msg.ocr_main_missing");
        if (!mmprojOk)
            msg += TR("settings.msg.ocr_mmproj_missing");
        wxMessageBox(msg, TR("settings.msg.ocr_test_tip"), wxOK | wxICON_WARNING, this);
        return;
    }

    if (!m_modelManager)
        return;
    m_modelManager->EnsureModelAsync(TargetModelType::Ocr, nullptr, BindUi([this](bool ok, const ServerStatusInfo& info) {
                                         UpdateOcrStatus();
                                         if (ok) {
                                             wxMessageBox(TR_FMT("settings.msg.ocr_test_ok", info.port), TR("settings.msg.test_ok_title"),
                                                          wxOK | wxICON_INFORMATION, this);
                                         } else {
                                             wxMessageBox(TR_FMT("settings.msg.ocr_test_failed", info.message), TR("settings.msg.test_failed_title"), wxOK | wxICON_ERROR, this);
                                         }
                                     }));
}

void SettingsView::UpdateLayoutStatus() {
    if (!m_layoutStatusBadge)
        return;

    wxString curPath = m_layoutPathCtrl ? m_layoutPathCtrl->GetValue() : L"";
    if (curPath.IsEmpty()) {
        m_layoutStatusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.status.unconfigured"));
        return;
    }

    if (curPath != m_lastLayoutPath) {
        m_lastLayoutPath = curPath;
        m_lastLayoutFileExists = wxFileExists(curPath);
    }

    if (m_lastLayoutFileExists) {
        m_layoutStatusBadge->SetStatus(ServerHealthState::Ready, TR("settings.layout.status_ready"));
    } else {
        m_layoutStatusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.layout.status_missing"));
    }
}

void SettingsView::OnBrowseLayoutModel(wxCommandEvent& WXUNUSED(event)) {
    wxFileDialog openFileDialog(this, TR("settings.dlg.browse_layout"), "", "", "ONNX Model Files (*.onnx)|*.onnx|All Files (*.*)|*.*", wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_OK) {
        wxString path = openFileDialog.GetPath();
        if (m_layoutPathCtrl)
            m_layoutPathCtrl->SetValue(path);
        m_lastLayoutPath.clear();
        UpdateLayoutStatus();
    }
}

void SettingsView::OnSaveLayoutConfig(wxCommandEvent& WXUNUSED(event)) {
    wxString layoutPath = m_layoutPathCtrl ? m_layoutPathCtrl->GetValue() : L"";
    int provider = m_layoutProviderChoice ? m_layoutProviderChoice->GetSelection() : 0;

    if (m_configManager) {
        m_configManager->SaveLayoutConfig(layoutPath.ToUTF8().data(), provider, 0);
    }

    if (m_modelManager) {
        m_modelManager->EnsureModelAsync(TargetModelType::DocLayout, nullptr, [this](bool, const ServerStatusInfo&) { UpdateLayoutStatus(); });
    }

    m_lastLayoutPath.clear();
    UpdateLayoutStatus();

    std::string resolved = DocLayoutEngine::ResolveLayoutModelPath(layoutPath.ToUTF8().data());
    if (!resolved.empty()) {
        wxMessageBox(TR("settings.msg.layout_saved"), TR("settings.msg.title"), wxOK | wxICON_INFORMATION, this);
    } else {
        wxMessageBox(TR("settings.msg.layout_saved_missing"), TR("settings.msg.title"), wxOK | wxICON_WARNING, this);
    }
}

void SettingsView::OnTestLayoutModel(wxCommandEvent& WXUNUSED(event)) {
    wxString path = m_layoutPathCtrl ? m_layoutPathCtrl->GetValue() : L"";
    std::string resolved = DocLayoutEngine::ResolveLayoutModelPath(path.ToUTF8().data());
    if (resolved.empty()) {
        wxMessageBox(TR("settings.msg.layout_invalid_path"), TR("settings.msg.test_failed_title"), wxOK | wxICON_WARNING, this);
        return;
    }

    int provider = m_layoutProviderChoice ? m_layoutProviderChoice->GetSelection() : 0;

    DocLayoutEngine testEngine;
    bool ok = testEngine.Initialize(resolved, provider, 4);
    UpdateLayoutStatus();

    if (ok) {
        wxMessageBox(TR_FMT("settings.msg.layout_test_ok", resolved), TR("settings.msg.test_ok_title"),
                     wxOK | wxICON_INFORMATION, this);
    } else {
        wxMessageBox(TR_FMT("settings.msg.layout_test_failed", testEngine.GetLastError()), TR("settings.msg.test_failed_title"), wxOK | wxICON_ERROR, this);
    }
}

void SettingsView::SyncAsrEngineUi() {
    bool isCohere = (m_selectedAsrEngine == 1);
    if (m_asrPathCtrl) {
        m_asrPathCtrl->SetHint(isCohere ? TR("settings.asr.cohere_path_placeholder")
                                        : TR("settings.asr.path_placeholder"));
    }
    if (m_asrFilesHintText) {
        m_asrFilesHintText->SetLabel(isCohere ? TR("settings.asr.cohere_files_hint")
                                              : TR("settings.asr.sensevoice_files_hint"));
    }
}

void SettingsView::OnAsrEngineChanged(wxCommandEvent& WXUNUSED(event)) {
    int newEngine = (m_asrEngineChoice && m_asrEngineChoice->GetSelection() == 1) ? 1 : 0;
    if (newEngine == m_selectedAsrEngine) return;

    // 切换前缓存当前输入框路径，避免覆盖另一引擎的配置路径
    if (m_asrPathCtrl) {
        if (m_selectedAsrEngine == 1) {
            m_cachedCoherePath = m_asrPathCtrl->GetValue();
        } else {
            m_cachedSenseVoicePath = m_asrPathCtrl->GetValue();
        }
    }

    m_selectedAsrEngine = newEngine;
    if (m_asrPathCtrl) {
        m_asrPathCtrl->SetValue(m_selectedAsrEngine == 1 ? m_cachedCoherePath : m_cachedSenseVoicePath);
    }
    SyncAsrEngineUi();
    m_lastAsrPath.clear();
    UpdateAsrStatus();
}

void SettingsView::UpdateAsrStatus() {
    if (!m_asrStatusBadge || !m_modelManager)
        return;

    auto info = m_modelManager->GetHealthStatus(TargetModelType::Asr);
    int engineType = (m_asrEngineChoice && m_asrEngineChoice->GetSelection() == 1) ? 1 : 0;
    wxString curAsrPath = m_asrPathCtrl ? m_asrPathCtrl->GetValue() : L"";
    wxString curVadPath = m_vadPathCtrl ? m_vadPathCtrl->GetValue() : L"";
    wxString cacheKey = wxString::Format(L"%d|%s", engineType, curAsrPath);

    bool pathChanged = (cacheKey != m_lastAsrPath || curVadPath != m_lastVadPath);
    if (pathChanged) {
        m_lastAsrPath = cacheKey;
        m_lastVadPath = curVadPath;
        if (engineType == 1) {
            CohereAsrEngine::ResolvedModelFiles files;
            std::string err;
            m_lastAsrFileExists = CohereAsrEngine::ResolveModelFiles(curAsrPath.ToUTF8().data(), files, err);
        } else {
            m_lastAsrFileExists = !SenseVoiceAsrEngine::ResolveModelPath(curAsrPath.ToUTF8().data()).empty();
        }
        m_lastVadFileExists = !SileroVadEngine::ResolveVadModelPath(curVadPath.ToUTF8().data()).empty();
    }

    if (!pathChanged && info.state == m_lastAsrState) {
        return;
    }
    m_lastAsrState = info.state;

    int savedEngineType = m_configManager ? m_configManager->GetConfig().asrEngineType : 0;
    auto palette = ThemeColors::GetCurrentPalette();
    if (info.state == ServerHealthState::Ready && engineType == savedEngineType) {
        m_asrStatusBadge->SetStatus(ServerHealthState::Ready, TR("settings.asr.status_loaded"));
    } else if (info.state == ServerHealthState::Loading) {
        m_asrStatusBadge->SetStatus(ServerHealthState::Loading, TR("settings.status.loading"));
    } else if (m_lastAsrFileExists) {
        m_asrStatusBadge->SetStatus(ServerHealthState::Offline, TR("settings.asr.status_ready_lazy"));
    } else {
        m_asrStatusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.asr.status_missing"));
    }

    if (m_vadStatusHintText) {
        if (m_lastVadFileExists) {
            m_vadStatusHintText->SetLabel(TR("settings.asr.vad_ready_hint"));
            m_vadStatusHintText->SetForegroundColour(palette.accentGreen);
        } else {
            m_vadStatusHintText->SetLabel(TR("settings.asr.vad_fallback_hint"));
            m_vadStatusHintText->SetForegroundColour(palette.textSecondary);
        }
    }
}

void SettingsView::OnBrowseAsrModel(wxCommandEvent& WXUNUSED(event)) {
    bool isCohere = (m_asrEngineChoice && m_asrEngineChoice->GetSelection() == 1);
    if (isCohere) {
        wxString curVal = m_asrPathCtrl ? m_asrPathCtrl->GetValue() : L"";
        wxDirDialog dirDialog(this, TR("settings.dlg.browse_asr"), curVal,
                              wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
        if (dirDialog.ShowModal() == wxID_OK) {
            wxString path = dirDialog.GetPath();
            if (m_asrPathCtrl)
                m_asrPathCtrl->SetValue(path);
            m_cachedCoherePath = path;
            m_lastAsrPath.clear();
            UpdateAsrStatus();
        }
        return;
    }

    wxFileDialog openFileDialog(this, TR("settings.dlg.browse_asr"), "", "",
                                "ONNX Model Files (*.onnx)|*.onnx|All Files (*.*)|*.*",
                                wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_OK) {
        wxString path = openFileDialog.GetPath();
        if (m_asrPathCtrl)
            m_asrPathCtrl->SetValue(path);
        m_cachedSenseVoicePath = path;
        m_lastAsrPath.clear();
        UpdateAsrStatus();
    }
}

void SettingsView::OnBrowseVadModel(wxCommandEvent& WXUNUSED(event)) {
    wxFileDialog openFileDialog(this, TR("settings.dlg.browse_vad"), "", "",
                                "ONNX Model Files (*.onnx)|*.onnx|All Files (*.*)|*.*",
                                wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_OK) {
        wxString path = openFileDialog.GetPath();
        if (m_vadPathCtrl)
            m_vadPathCtrl->SetValue(path);
        m_lastVadPath.clear();
        UpdateAsrStatus();
    }
}

void SettingsView::OnSaveAsrConfig(wxCommandEvent& WXUNUSED(event)) {
    int engineType = (m_asrEngineChoice && m_asrEngineChoice->GetSelection() == 1) ? 1 : 0;
    wxString curPath = m_asrPathCtrl ? m_asrPathCtrl->GetValue().Trim(true).Trim(false) : L"";
    wxString vadPath = m_vadPathCtrl ? m_vadPathCtrl->GetValue().Trim(true).Trim(false) : L"";
    int provider = m_asrProviderChoice ? m_asrProviderChoice->GetSelection() : 0;

    if (engineType == 1) {
        m_cachedCoherePath = curPath;
    } else {
        m_cachedSenseVoicePath = curPath;
    }

    std::string svPathUtf8 = m_cachedSenseVoicePath.ToUTF8().data();
    std::string coherePathUtf8 = m_cachedCoherePath.ToUTF8().data();

    if (m_configManager) {
        m_configManager->SaveAsrConfig(svPathUtf8, vadPath.ToUTF8().data(), provider, 0,
                                       engineType, &coherePathUtf8);
    }

    m_lastAsrPath.clear();
    m_lastVadPath.clear();
    UpdateAsrStatus();

    bool resolvedOk = false;
    std::string resolveErr;
    if (engineType == 1) {
        CohereAsrEngine::ResolvedModelFiles files;
        resolvedOk = CohereAsrEngine::ResolveModelFiles(coherePathUtf8, files, resolveErr);
    } else {
        resolvedOk = !SenseVoiceAsrEngine::ResolveModelPath(svPathUtf8).empty();
    }

    if (resolvedOk) {
        if (m_modelManager) {
            m_modelManager->EnsureModelAsync(TargetModelType::Asr, nullptr,
                BindUi([this](bool, const ServerStatusInfo&) {
                    m_lastAsrPath.clear();
                    UpdateAsrStatus();
                }));
        }
        wxMessageBox(TR("settings.msg.asr_saved"), TR("settings.msg.title"), wxOK | wxICON_INFORMATION, this);
    } else if (!resolveErr.empty()) {
        wxMessageBox(wxString::FromUTF8(resolveErr), TR("settings.msg.title"), wxOK | wxICON_WARNING, this);
    } else {
        wxMessageBox(TR("settings.msg.asr_saved_missing"), TR("settings.msg.title"), wxOK | wxICON_WARNING, this);
    }
}

void SettingsView::OnTestAsrModel(wxCommandEvent& WXUNUSED(event)) {
    int engineType = (m_asrEngineChoice && m_asrEngineChoice->GetSelection() == 1) ? 1 : 0;
    wxString asrPath = m_asrPathCtrl ? m_asrPathCtrl->GetValue().Trim(true).Trim(false) : L"";
    wxString vadPath = m_vadPathCtrl ? m_vadPathCtrl->GetValue().Trim(true).Trim(false) : L"";
    int provider = m_asrProviderChoice ? m_asrProviderChoice->GetSelection() : 0;

    std::string rawAsrPath = asrPath.ToUTF8().data();
    std::string resolvedAsr;
    std::string resolveErr;
    CohereAsrEngine::ResolvedModelFiles cohereFiles;
    if (engineType == 1) {
        if (!CohereAsrEngine::ResolveModelFiles(rawAsrPath, cohereFiles, resolveErr)) {
            wxMessageBox(wxString::FromUTF8(resolveErr), TR("settings.msg.test_failed_title"), wxOK | wxICON_WARNING, this);
            return;
        }
        resolvedAsr = cohereFiles.rootDir;
    } else {
        resolvedAsr = SenseVoiceAsrEngine::ResolveModelPath(rawAsrPath);
        if (resolvedAsr.empty()) {
            wxMessageBox(TR("settings.msg.asr_invalid_path"), TR("settings.msg.test_failed_title"), wxOK | wxICON_WARNING, this);
            return;
        }
    }

    AsrConfig cfg;
    // Cohere 传入原始输入路径以保留用户显式指定的量化后缀（否则自动按 q4 → fp32 → q4f16 匹配）
    cfg.modelPath = (engineType == 1) ? rawAsrPath : resolvedAsr;
    cfg.executionProvider = provider;
    cfg.threads = 4;

    bool asrOk = false;
    std::string errMsg;
    if (engineType == 1) {
        CohereAsrEngine testCohere;
        asrOk = testCohere.Initialize(cfg);
        errMsg = testCohere.GetLastError();
    } else {
        SenseVoiceAsrEngine testSv;
        asrOk = testSv.Initialize(cfg);
        errMsg = testSv.GetLastError();
    }

    if (!asrOk) {
        wxMessageBox(TR_FMT("settings.msg.asr_test_failed", errMsg),
                     TR("settings.msg.test_failed_title"), wxOK | wxICON_ERROR, this);
        return;
    }

    std::string resolvedVad = SileroVadEngine::ResolveVadModelPath(vadPath.ToUTF8().data());
    wxString vadSummary;
    if (!resolvedVad.empty()) {
        SileroVadEngine testVad;
        if (testVad.Initialize(resolvedVad, 1)) {
            vadSummary = TR_FMT("settings.msg.vad_test_ok", resolvedVad);
        } else {
            vadSummary = TR_FMT("settings.msg.vad_test_failed", testVad.GetLastError());
        }
    } else {
        vadSummary = TR("settings.msg.vad_test_fallback");
    }

    m_lastAsrPath.clear();
    UpdateAsrStatus();

    if (engineType == 1) {
        wxString encName = wxFileName(wxString::FromUTF8(cohereFiles.encoderPath)).GetFullName();
        wxString decName = wxFileName(wxString::FromUTF8(cohereFiles.decoderPath)).GetFullName();
        std::string variantLabel = cohereFiles.variant.empty() ? "fp32" : cohereFiles.variant;
        wxMessageBox(TR_FMT("settings.msg.cohere_test_ok",
                            variantLabel, encName, decName, cohereFiles.rootDir, vadSummary),
                     TR("settings.msg.test_ok_title"), wxOK | wxICON_INFORMATION, this);
    } else {
        wxMessageBox(TR_FMT("settings.msg.asr_test_ok", resolvedAsr, vadSummary),
                     TR("settings.msg.test_ok_title"), wxOK | wxICON_INFORMATION, this);
    }
}

void SettingsView::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    m_theme.Apply(this, palette);

    // 强制重置状态缓存，以便根据新主题调色板重新绘制颜色
    m_lastTransState = ServerHealthState::Unconfigured;
    m_lastTransPort = -1;
    m_lastTransPath.clear();
    m_lastOcrState = ServerHealthState::Unconfigured;
    m_lastOcrPort = -1;
    m_lastOcrMainPath.clear();
    m_lastOcrMmprojPath.clear();
    m_lastAsrPath.clear();
    m_lastVadPath.clear();

    UpdateTranslationStatus();
    UpdateOcrStatus();
    UpdateLayoutStatus();
    UpdateAsrStatus();
    UpdateDictListSummary();
    UpdateLayoutAndScroll();
    Refresh();
}

void SettingsView::ApplyLanguage() {
    m_i18n.Apply(this);

    m_lastTransState = ServerHealthState::Unconfigured;
    m_lastTransPort = -1;
    m_lastTransPath.clear();
    m_lastOcrState = ServerHealthState::Unconfigured;
    m_lastOcrPort = -1;
    m_lastOcrMainPath.clear();
    m_lastOcrMmprojPath.clear();
    m_lastLayoutPath.clear();
    m_lastAsrPath.clear();
    m_lastVadPath.clear();
    m_renderedDictKeys.clear();

    UpdateTranslationStatus();
    UpdateOcrStatus();
    UpdateLayoutStatus();
    UpdateAsrStatus();
    UpdateDictListSummary();

    if (m_topStickyPanel) {
        m_topStickyPanel->Layout();
        m_topStickyPanel->Refresh();
    }
    if (m_contentPanel) {
        m_contentPanel->Layout();
    }
    UpdateLayoutAndScroll();
    Refresh();
}

void SettingsView::OnSize(wxSizeEvent& event) {
    Layout();
    UpdateLayoutAndScroll();
    event.Skip();
}

void SettingsView::OnMouseWheel(wxMouseEvent& event) {
    int rotation = event.GetWheelRotation();
    if (rotation == 0)
        return;
    int delta = (rotation > 0 ? -50_dip : 50_dip);
    ScrollTo(m_scrollOffsetY + delta);
    if (m_scrollBar) {
        m_scrollBar->NotifyActivity();
    }
}

void SettingsView::BindMouseWheelRecursively(wxWindow* win) {
    if (!win)
        return;
    if (dynamic_cast<TextCtrl*>(win)) {
        // TextCtrl 拥有独立的内部文本滚动与专属 ScrollBar，不应被父级设置页面滚轮拦截
        return;
    }
    win->Unbind(wxEVT_MOUSEWHEEL, &SettingsView::OnMouseWheel, this);
    win->Bind(wxEVT_MOUSEWHEEL, &SettingsView::OnMouseWheel, this);
    for (wxWindowList::compatibility_iterator node = win->GetChildren().GetFirst(); node; node = node->GetNext()) {
        BindMouseWheelRecursively(node->GetData());
    }
}

void SettingsView::OnSegmentChanged(int index) {
    if (!m_contentPanel)
        return;

    int targetY = 0;
    switch (index) {
    case 0:
        targetY = 0;
        break;
    case 1:
        targetY = std::max(0, m_cachedSelY - 12_dip);
        break;
    case 2:
        targetY = std::max(0, m_cachedDictY - 12_dip);
        break;
    case 3:
        targetY = std::max(0, m_cachedLogY - 12_dip);
        break;
    default:
        break;
    }

    m_isProgrammaticScrolling = true;
    ScrollTo(targetY);
    m_isProgrammaticScrolling = false;
}

void SettingsView::UpdateSegmentFromScroll() {
    if (m_isProgrammaticScrolling || !m_segmentedBar)
        return;

    int currentY = m_scrollOffsetY;
    int targetIndex = 0;

    if (m_cachedMaxScroll > 0 && currentY >= m_cachedMaxScroll - 30_dip) {
        targetIndex = 3;
    } else if (currentY + 60_dip >= m_cachedLogY) {
        targetIndex = 3;
    } else if (currentY + 60_dip >= m_cachedDictY) {
        targetIndex = 2;
    } else if (currentY + 60_dip >= m_cachedSelY) {
        targetIndex = 1;
    } else {
        targetIndex = 0;
    }

    if (m_segmentedBar->GetActiveIndex() != targetIndex) {
        m_segmentedBar->SetActiveIndex(targetIndex, false);
    }
}

void SettingsView::ScrollTo(int targetY) {
    if (!m_viewport || !m_contentPanel)
        return;

    int newOffsetY = std::clamp(targetY, 0, m_cachedMaxScroll);
    if (newOffsetY == m_scrollOffsetY)
        return;

    m_scrollOffsetY = newOffsetY;
    m_contentPanel->Move(0, -m_scrollOffsetY);

    if (m_scrollBar) {
        int vpHeight = m_viewport->GetClientSize().y;
        int contentHeight = m_contentPanel->GetSize().y;
        m_scrollBar->SetScrollParams(m_scrollOffsetY, vpHeight, contentHeight);
    }

    UpdateSegmentFromScroll();
}

void SettingsView::UpdateLayoutAndScroll() {
    if (!m_viewport || !m_contentPanel)
        return;

    int vpWidth = m_viewport->GetClientSize().x;
    int vpHeight = m_viewport->GetClientSize().y;
    if (vpWidth <= 0 || vpHeight <= 0)
        return;

    m_contentPanel->SetSize(vpWidth, -1);
    m_contentPanel->Layout();

    int contentHeight = m_mainSizer ? m_mainSizer->GetMinSize().y : m_contentPanel->GetMinSize().y;
    contentHeight = std::max(contentHeight, vpHeight);

    m_cachedMaxScroll = std::max(0, contentHeight - vpHeight);
    m_scrollOffsetY = std::clamp(m_scrollOffsetY, 0, m_cachedMaxScroll);

    // 缓存卡片相对于内容面板的垂直绝对坐标 (消除高频滚轮滚动时 Win32 IPC 查询开销)
    m_cachedSelY = m_selectionCard ? m_selectionCard->GetPosition().y : 999999;
    m_cachedDictY = m_dictCard ? m_dictCard->GetPosition().y : 999999;
    m_cachedLogY = m_logCard ? m_logCard->GetPosition().y : 999999;

    m_contentPanel->SetSize(0, -m_scrollOffsetY, vpWidth, contentHeight);

    if (m_scrollBar) {
        m_scrollBar->SetScrollParams(m_scrollOffsetY, vpHeight, contentHeight);
    }

    UpdateSegmentFromScroll();
}

void SettingsView::SetSelectionConfig(const AppConfig& cfg) {
    if (m_selectionEnableCheck) {
        m_selectionEnableCheck->SetValue(cfg.selectionTranslateEnabled);
    }
    if (m_selectionModeRadio) {
        m_selectionModeRadio->SetSelection(cfg.selectionTriggerMode);
    }
    if (m_modifierKeyChoice) {
        m_modifierKeyChoice->SetSelection(cfg.selectionModifierKey);
        m_modifierKeyChoice->Enable(cfg.selectionTriggerMode == 1);
    }
    if (m_preserveClipCheck) {
        m_preserveClipCheck->SetValue(cfg.preserveClipboard);
    }
}

void SettingsView::OnSelectionModeChanged(wxCommandEvent& WXUNUSED(event)) {
    if (m_selectionModeRadio && m_modifierKeyChoice) {
        int sel = m_selectionModeRadio->GetSelection();
        m_modifierKeyChoice->Enable(sel == 1);
    }
}

void SettingsView::OnSaveSelectionConfig(wxCommandEvent& WXUNUSED(event)) {
    if (!m_configManager)
        return;

    bool enabled = m_selectionEnableCheck ? m_selectionEnableCheck->GetValue() : true;
    int mode = m_selectionModeRadio ? m_selectionModeRadio->GetSelection() : 0;
    int modifierKey = m_modifierKeyChoice ? m_modifierKeyChoice->GetSelection() : 0;
    bool preserveClip = m_preserveClipCheck ? m_preserveClipCheck->GetValue() : true;

    m_configManager->SaveSelectionConfig(enabled, mode, modifierKey, preserveClip);

    if (m_selectionStatusText) {
        m_selectionStatusText->SetLabel(TR("settings.msg.selection_saved"));
    }
}

void SettingsView::SetDictConfig(const AppConfig& cfg) {
    if (m_dictDirPathCtrl) {
        m_dictDirPathCtrl->SetValue(wxString::FromUTF8(cfg.dictDirPath));
    }
    UpdateDictListSummary();
}

void SettingsView::OnBrowseDictDir(wxCommandEvent& WXUNUSED(event)) {
    wxString defaultDir = m_dictDirPathCtrl ? m_dictDirPathCtrl->GetValue() : wxString::FromUTF8(ConfigManager::GetDefaultDictDir());
    wxDirDialog dirDialog(this, TR("settings.dlg.browse_dict_dir"), defaultDir, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);

    if (dirDialog.ShowModal() == wxID_OK) {
        wxString path = dirDialog.GetPath();
        if (m_dictDirPathCtrl) {
            m_dictDirPathCtrl->SetValue(path);
        }
    }
}

void SettingsView::OnOpenDictDir(wxCommandEvent& WXUNUSED(event)) {
    wxString dirPath = m_dictDirPathCtrl ? m_dictDirPathCtrl->GetValue() : wxString::FromUTF8(ConfigManager::GetDefaultDictDir());
    if (dirPath.IsEmpty() || !wxDirExists(dirPath)) {
        dirPath = wxString::FromUTF8(ConfigManager::GetDefaultDictDir());
    }
    if (!wxDirExists(dirPath)) {
        wxFileName::Mkdir(dirPath, 0777, wxPATH_MKDIR_FULL);
    }
    wxLaunchDefaultApplication(dirPath);
}

void SettingsView::OnSaveDictConfig(wxCommandEvent& WXUNUSED(event)) {
    if (!m_configManager)
        return;

    wxString dirPath = m_dictDirPathCtrl ? m_dictDirPathCtrl->GetValue() : "";
    m_configManager->SaveDictDir(dirPath.ToUTF8().data());

    if (m_modelManager && m_modelManager->GetDictEngine()) {
        m_modelManager->GetDictEngine()->LoadDictionaries(dirPath.ToUTF8().data());
    }

    m_renderedDictKeys.clear();
    UpdateDictListSummary();

    if (m_dictStatusText) {
        m_dictStatusText->SetLabel(TR("settings.msg.dict_saved"));
    }
}

void SettingsView::OnReloadDicts(wxCommandEvent& WXUNUSED(event)) {
    wxString dirPath = m_dictDirPathCtrl ? m_dictDirPathCtrl->GetValue() : "";
    if (m_modelManager && m_modelManager->GetDictEngine()) {
        size_t count = m_modelManager->GetDictEngine()->LoadDictionaries(dirPath.ToUTF8().data());
        m_renderedDictKeys.clear();
        UpdateDictListSummary();
        if (m_dictStatusText) {
            m_dictStatusText->SetLabel(TR_FMT("settings.msg.dict_rescanned", count));
        }
    }
}

void SettingsView::UpdateDictListSummary() {
    if (!m_modelManager || !m_modelManager->GetDictEngine())
        return;

    auto dictEngine = m_modelManager->GetDictEngine();
    auto dicts = dictEngine->GetLoadedDictionaries();
    size_t totalWords = dictEngine->GetTotalWordCount();

    if (m_dictStatusBadge) {
        if (dicts.empty()) {
            m_dictStatusBadge->SetStatus(ServerHealthState::Unconfigured, TR("settings.dict.badge_none"));
        } else {
            m_dictStatusBadge->SetStatus(ServerHealthState::Ready, TR_FMT("settings.dict.badge_ready", dicts.size(), totalWords));
        }
    }

    if (!m_dictListContainer || !m_dictListSizer)
        return;

    auto palette = ThemeColors::GetCurrentPalette();
    ThemeMode currentTheme = (palette.windowBg.Red() < 100) ? ThemeMode::Dark : ThemeMode::Light;

    // 脏状态检查：若词典列表与主题外观均无变化，跳过高开销的销毁重建与递归绑定
    bool isDirty = (m_renderedTheme != currentTheme) || (m_renderedDictKeys.size() != dicts.size());
    if (!isDirty) {
        for (size_t i = 0; i < dicts.size(); ++i) {
            if (m_renderedDictKeys[i].bookName != dicts[i].bookName || m_renderedDictKeys[i].ifoPath != dicts[i].ifoPath || m_renderedDictKeys[i].wordCount != dicts[i].wordCount) {
                isDirty = true;
                break;
            }
        }
    }

    if (!isDirty) {
        return;
    }

    m_renderedTheme = currentTheme;
    m_renderedDictKeys.clear();
    m_renderedDictKeys.reserve(dicts.size());
    for (const auto& d : dicts) {
        m_renderedDictKeys.push_back({d.bookName, d.ifoPath, d.wordCount});
    }

    if (m_dictListContainer) {
        m_dictListContainer->SetBackgroundColour(palette.cardBg);
    }
    if (m_dictListTitleText) {
        m_dictListTitleText->SetForegroundColour(palette.textSecondary);
    }
    m_dictListContainer->Freeze();
    m_dictListContainer->DestroyChildren();
    m_dictListSizer->Clear();

    if (dicts.empty()) {
        wxPanel* emptyBox = new wxPanel(m_dictListContainer, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
        emptyBox->SetBackgroundColour(palette.cardBg);
        SetupInnerConsoleStyle(emptyBox);

        wxBoxSizer* emptySizer = new wxBoxSizer(wxHORIZONTAL);
        wxBitmapBundle infoBundle = IconManager::GetIconBundle(SVG::INFO, wxSize(18, 18), palette.textSecondary);
        wxStaticBitmap* infoIcon = new wxStaticBitmap(emptyBox, wxID_ANY, infoBundle);

        wxBoxSizer* emptyTextSizer = new wxBoxSizer(wxVERTICAL);
        wxStaticText* emptyTitle = new wxStaticText(emptyBox, wxID_ANY, TR("settings.dict.empty_title"));
        emptyTitle->SetFont(ThemeFont::GetFont(FontRole::Control, true));
        emptyTitle->SetForegroundColour(palette.textSecondary);

        wxStaticText* emptyDesc = new wxStaticText(emptyBox, wxID_ANY, TR("settings.dict.empty_desc"));
        emptyDesc->SetFont(ThemeFont::GetFont(FontRole::Caption));
        emptyDesc->SetForegroundColour(palette.textSecondary);

        emptyTextSizer->Add(emptyTitle, 0, wxBOTTOM, 2_dip);
        emptyTextSizer->Add(emptyDesc, 0);

        emptySizer->Add(infoIcon, 0, wxALIGN_CENTER_VERTICAL | wxALL, 12_dip);
        emptySizer->Add(emptyTextSizer, 1, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM | wxRIGHT, 10_dip);
        emptyBox->SetSizer(emptySizer);

        m_dictListSizer->Add(emptyBox, 0, wxEXPAND | wxBOTTOM, 4_dip);
    } else {
        int cols = 1;
        if (dicts.size() >= 3) {
            cols = 3;
        } else if (dicts.size() == 2) {
            cols = 2;
        }

        wxGridSizer* gridSizer = new wxGridSizer(0, cols, 8_dip, 8_dip);

        bool isDark = (palette.windowBg.Red() < 100);

        for (size_t i = 0; i < dicts.size(); ++i) {
            const auto& d = dicts[i];
            wxPanel* itemCard = new wxPanel(m_dictListContainer, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
            itemCard->SetBackgroundColour(palette.windowBg);
            SetupRoundedPanelStyle(itemCard, 6.0_dip, true);

            wxBoxSizer* cardSizer = new wxBoxSizer(wxVERTICAL);

            // 1. 顶部主要信息行: [图标] [#1  书名] ... 伸缩 ... [词条数徽章]
            wxBoxSizer* topRow = new wxBoxSizer(wxHORIZONTAL);
            wxBitmapBundle dictBundle = IconManager::GetIconBundle(SVG::DICTIONARY, wxSize(14, 14), palette.accentPrimary);
            wxStaticBitmap* dictIcon = new wxStaticBitmap(itemCard, wxID_ANY, dictBundle);
            topRow->Add(dictIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);

            wxString bookTitle = wxString::FromUTF8(d.bookName);
            if (bookTitle.IsEmpty()) {
                bookTitle = TR("settings.dict.unnamed");
            }
            wxString titleStr = wxString::Format(L"#%zu  %s", i + 1, bookTitle);
            wxStaticText* nameText = new wxStaticText(itemCard, wxID_ANY, titleStr, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
            nameText->SetMinSize(wxSize(1, -1));
            nameText->SetFont(ThemeFont::GetFont(FontRole::Control, true));
            nameText->SetForegroundColour(palette.textPrimary);
            nameText->SetBackgroundColour(palette.windowBg);
            topRow->Add(nameText, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);

            // 词条数字格式化（如 435,468 词）
            wxString countNumStr = FormatNumberWithCommas(d.wordCount);
            wxString countLabel = TR_FMT("settings.dict.word_count_pill", countNumStr);

            // 词条数精致胶囊徽章（全卡片唯一保留背景色高亮）
            wxPanel* countPill = new wxPanel(itemCard, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
            countPill->SetBackgroundStyle(wxBG_STYLE_PAINT);
            countPill->Bind(wxEVT_PAINT, [countPill, isDark](wxPaintEvent&) {
                wxAutoBufferedPaintDC dc(countPill);
                wxSize size = countPill->GetClientSize();
                if (size.x <= 0 || size.y <= 0)
                    return;
                auto palette = ThemeColors::GetCurrentPalette();
                dc.SetBackground(wxBrush(palette.windowBg));
                dc.Clear();
                std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
                if (gc) {
                    wxColour pillBg = isDark ? wxColour(20, 48, 85) : wxColour(238, 242, 255);
                    wxColour pillBorder = isDark ? wxColour(35, 70, 125) : wxColour(218, 226, 253);
                    gc->SetBrush(gc->CreateBrush(wxBrush(pillBg)));
                    gc->SetPen(gc->CreatePen(wxPen(pillBorder, 1.0)));
                    gc->DrawRoundedRectangle(1, 1, size.x - 2, size.y - 2, 4.0_dip);
                }
            });
            wxColour pillBg = isDark ? wxColour(20, 48, 85) : wxColour(238, 242, 255);
            countPill->SetBackgroundColour(pillBg);
            wxBoxSizer* countPillSizer = new wxBoxSizer(wxHORIZONTAL);
            wxStaticText* countLabelText = new wxStaticText(countPill, wxID_ANY, countLabel);
            countLabelText->SetFont(ThemeFont::GetFont(FontRole::Caption, true));
            countLabelText->SetForegroundColour(palette.accentPrimary);
            countLabelText->SetBackgroundColour(pillBg);
            countPillSizer->Add(countLabelText, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 5_dip);
            countPill->SetSizer(countPillSizer);

            topRow->Add(countPill, 0, wxALIGN_CENTER_VERTICAL);
            cardSizer->Add(topRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 8_dip);

            // 2. 底部信息行: [文件夹图标] [简写路径] ... 伸缩 ... [格式文本] [版本文本] (背景统一透明/卡片底色)
            wxBoxSizer* bottomRow = new wxBoxSizer(wxHORIZONTAL);

            // 路径简写: 取所属文件夹名称 + ifo 文件名 (如 "stardict-langdao-ec-gb/langdao-ec-gb.ifo")
            wxFileName fn(wxString::FromUTF8(d.ifoPath));
            wxString fileName = fn.GetFullName();
            const auto& dirs = fn.GetDirs();
            wxString shortPath;
            if (!dirs.IsEmpty()) {
                shortPath = dirs.Last() + "/" + fileName;
            } else {
                shortPath = fileName;
            }

            wxBitmapBundle folderBundle = IconManager::GetIconBundle(SVG::FOLDER_OPEN, wxSize(12, 12), palette.textSecondary);
            wxStaticBitmap* folderIcon = new wxStaticBitmap(itemCard, wxID_ANY, folderBundle);
            bottomRow->Add(folderIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4_dip);

            wxStaticText* pathText = new wxStaticText(itemCard, wxID_ANY, shortPath, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_MIDDLE);
            pathText->SetMinSize(wxSize(1, -1));
            pathText->SetFont(ThemeFont::GetMonoFont(FontRole::Caption));
            pathText->SetForegroundColour(palette.textSecondary);
            pathText->SetBackgroundColour(palette.windowBg);
            bottomRow->Add(pathText, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6_dip);

            // 格式文本标签 (无背景色，自然融入卡片)
            wxStaticText* formatLabel = new wxStaticText(itemCard, wxID_ANY, d.isDz ? L"DZ" : TR("settings.dict.format_plain"));
            formatLabel->SetFont(ThemeFont::GetFont(FontRole::Caption));
            formatLabel->SetForegroundColour(palette.textSecondary);
            formatLabel->SetBackgroundColour(palette.windowBg);
            bottomRow->Add(formatLabel, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, (d.version.empty() ? 0 : 5_dip));

            // 版本文本标签 (无背景色，自然融入卡片)
            wxStaticText* verLabel = nullptr;
            if (!d.version.empty()) {
                verLabel = new wxStaticText(itemCard, wxID_ANY, "v" + wxString::FromUTF8(d.version));
                verLabel->SetFont(ThemeFont::GetMonoFont(FontRole::Caption));
                verLabel->SetForegroundColour(palette.textSecondary);
                verLabel->SetBackgroundColour(palette.windowBg);
                bottomRow->Add(verLabel, 0, wxALIGN_CENTER_VERTICAL);
            }

            cardSizer->Add(bottomRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM | wxTOP, 6_dip);
            itemCard->SetSizer(cardSizer);

            // 悬停提示: 显示完整文件路径及全部元数据
            wxString verLine = d.version.empty() ? wxString() : TR_FMT("settings.dict.tooltip_version", d.version);
            wxString fullInfoTooltip = TR_FMT("settings.dict.tooltip",
                                              bookTitle,
                                              countNumStr,
                                              d.isDz ? TR("settings.dict.format_dz_full") : TR("settings.dict.format_plain_full"),
                                              verLine,
                                              d.ifoPath);
            itemCard->SetToolTip(fullInfoTooltip);
            nameText->SetToolTip(fullInfoTooltip);
            pathText->SetToolTip(fullInfoTooltip);
            folderIcon->SetToolTip(fullInfoTooltip);
            dictIcon->SetToolTip(fullInfoTooltip);
            countPill->SetToolTip(fullInfoTooltip);
            countLabelText->SetToolTip(fullInfoTooltip);
            formatLabel->SetToolTip(fullInfoTooltip);
            if (verLabel) {
                verLabel->SetToolTip(fullInfoTooltip);
            }

            gridSizer->Add(itemCard, 1, wxEXPAND);
        }

        m_dictListSizer->Add(gridSizer, 0, wxEXPAND | wxBOTTOM, 6_dip);
    }

    m_dictListContainer->Layout();
    m_dictListContainer->Thaw();

    BindMouseWheelRecursively(m_dictListContainer);

    if (m_contentPanel) {
        m_contentPanel->Layout();
    }
    UpdateLayoutAndScroll();
}

void SettingsView::SetLogConfig(const AppConfig& cfg) {
    if (m_saveLogToFileCheck) {
        m_saveLogToFileCheck->SetValue(cfg.saveLogToFile);
    }
}

void SettingsView::OnSaveLogConfig(wxCommandEvent& WXUNUSED(event)) {
    if (!m_configManager)
        return;

    bool saveToFile = m_saveLogToFileCheck ? m_saveLogToFileCheck->GetValue() : false;
    m_configManager->SaveLogConfig(saveToFile);

    if (m_logStatusText) {
        m_logStatusText->SetLabel(saveToFile ? TR("settings.msg.log_enabled") : TR("settings.msg.log_disabled"));
    }
}

void SettingsView::OnOpenLogDirFromSettings(wxCommandEvent& WXUNUSED(event)) {
    std::string logDir = ConfigManager::GetDefaultLogDir();
    wxString dirPath = wxString::FromUTF8(logDir);
    if (!wxDirExists(dirPath)) {
        wxFileName::Mkdir(dirPath, 0777, wxPATH_MKDIR_FULL);
    }
    wxLaunchDefaultApplication(dirPath);
}

void SettingsView::PopulateUiLanguageChoice() {
    if (!m_uiLangChoice)
        return;

    std::string curPref = I18nManager::GetInstance().GetPreference();
    m_uiLangCodes.clear();
    m_uiLangChoice->Clear();

    m_uiLangCodes.push_back("auto");
    m_uiLangChoice->Append(TR("settings.pref.lang.auto"));

    auto langs = I18nManager::GetInstance().GetAvailableLanguages();
    for (const auto& meta : langs) {
        m_uiLangCodes.push_back(meta.code);
        m_uiLangChoice->Append(wxString::FromUTF8(meta.name));
    }

    int targetSel = 0;
    for (size_t i = 0; i < m_uiLangCodes.size(); ++i) {
        if (m_uiLangCodes[i] == curPref) {
            targetSel = static_cast<int>(i);
            break;
        }
    }
    m_uiLangChoice->SetSelection(targetSel);
}

void SettingsView::SetUiLanguageConfig(const AppConfig& cfg) {
    if (!m_uiLangChoice)
        return;
    for (size_t i = 0; i < m_uiLangCodes.size(); ++i) {
        if (m_uiLangCodes[i] == cfg.uiLanguage) {
            m_uiLangChoice->SetSelection(static_cast<int>(i));
            return;
        }
    }
    m_uiLangChoice->SetSelection(0);
}

void SettingsView::OnUiLanguageChanged(wxCommandEvent& WXUNUSED(event)) {
    if (!m_uiLangChoice)
        return;
    int sel = m_uiLangChoice->GetSelection();
    if (sel < 0 || static_cast<size_t>(sel) >= m_uiLangCodes.size())
        return;

    std::string langCode = m_uiLangCodes[static_cast<size_t>(sel)];
    if (m_configManager) {
        m_configManager->SaveUiLanguageAsync(langCode);
    }
    I18nManager::GetInstance().SetLanguage(langCode);
}

void SettingsView::SetThemeConfig(const AppConfig& cfg) {
    if (!m_themeRadioBox)
        return;
    if (cfg.themeMode == "Dark") {
        m_themeRadioBox->SetSelection(1);
    } else if (cfg.themeMode == "System") {
        m_themeRadioBox->SetSelection(2);
    } else {
        m_themeRadioBox->SetSelection(0);
    }
}

void SettingsView::OnThemeRadioChanged(wxCommandEvent& WXUNUSED(event)) {
    if (!m_themeRadioBox)
        return;
    int sel = m_themeRadioBox->GetSelection();
    std::string themeModeStr = "Light";
    if (sel == 1) {
        themeModeStr = "Dark";
    } else if (sel == 2) {
        themeModeStr = "System";
    }

    if (m_configManager) {
        m_configManager->SaveThemeModeAsync(themeModeStr);
    }

    ThemeManager::GetInstance().SetPreferenceByString(themeModeStr);
}

void SettingsView::OnShowAboutDialog(wxCommandEvent& WXUNUSED(event)) {
    AboutDialog dlg(this);
    dlg.ShowModal();
}

} // namespace LinguaAlpaca::UI
