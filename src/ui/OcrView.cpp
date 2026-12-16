#include "OcrView.hpp"
#include "core/I18n.hpp"
#include "core/ClipboardHelper.hpp"
#include "core/WinTtsHelper.hpp"
#include "core/pdf/PdfHelper.hpp"
#include "core/document/DocumentPipeline.hpp"
#include "core/markdown/EpubExporter.hpp"
#include "core/markdown/HtmlExporter.hpp"
#include "engine/DocLayoutEngine.hpp"
#include "theme/IconManager.hpp"
#include "theme/Theme.hpp"
#include <base64.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include <fstream>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/datetime.h>
#include <wx/dcbuffer.h>
#include <wx/filedlg.h>
#include <wx/uri.h>
#include <wx/filename.h>
#include <wx/graphics.h>
#include <wx/mstream.h>
#include <wx/base64.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>

namespace LinguaAlpaca::UI {

OcrView::OcrView(wxWindow* parent, std::shared_ptr<ModelManager> modelManager, wxWindowID id)
    : wxPanel(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_modelManager(std::move(modelManager)) {
    InitUI();

    m_healthTimer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { UpdateStatusBadge(); });
    m_pdfDebounceTimer.Bind(wxEVT_TIMER, &OcrView::OnPdfDebounceTimer, this);
    StartRenderWorker();
}

OcrView::~OcrView() {
    if (m_healthTimer.IsRunning()) {
        m_healthTimer.Stop();
    }
    if (m_pdfDebounceTimer.IsRunning()) {
        m_pdfDebounceTimer.Stop();
    }
    StopRenderWorker();
    ClearPageCache();
    WinTtsHelper::GetInstance().Stop();
}

bool OcrView::Show(bool show) {
    bool res = wxPanel::Show(show);
    if (show) {
        UpdateStatusBadge();
        if (!m_healthTimer.IsRunning()) {
            m_healthTimer.Start(1500);
        }
    } else {
        if (m_healthTimer.IsRunning()) {
            m_healthTimer.Stop();
        }
        if (m_pdfDebounceTimer.IsRunning()) {
            m_pdfDebounceTimer.Stop();
        }
    }
    return res;
}

void OcrView::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

    // 1. Header Bar: Icon + Title ("文档与图片 OCR 解析") + Status Badge
    wxBoxSizer* headerSizer = new wxBoxSizer(wxHORIZONTAL);

    wxBitmapBundle titleBundle = IconManager::GetIconBundle(SVG::OCR, wxSize(24, 24), palette.accentPrimary);
    wxStaticBitmap* titleIcon = new wxStaticBitmap(this, wxID_ANY, titleBundle);

    m_titleText = new wxStaticText(this, wxID_ANY, TR("ocr.title"));
    m_titleText->SetFont(ThemeFont::GetFont(FontRole::DisplayTitle));
    m_titleText->SetForegroundColour(palette.textPrimary);

    m_statusBadge = new StatusBadge(this);

    headerSizer->Add(titleIcon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, Layout::TitleIconGap());
    headerSizer->Add(m_titleText, 0, wxALIGN_CENTER_VERTICAL);
    headerSizer->AddStretchSpacer(1);
    headerSizer->Add(m_statusBadge, 0, wxALIGN_CENTER_VERTICAL);

    mainSizer->Add(headerSizer, 0, wxEXPAND | wxALL, Layout::PagePadding());

    // 2. Middle Content Area (Left: Dropzone Card ~45%, Right: Recognized Text Card ~55%)
    wxBoxSizer* contentSizer = new wxBoxSizer(wxHORIZONTAL);

    // Dropzone Card
    m_dropzonePanel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxFULL_REPAINT_ON_RESIZE);
    m_dropzonePanel->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_dropzonePanel->SetCursor(wxCursor(wxCURSOR_HAND));
    m_dropzonePanel->SetBackgroundColour(palette.cardBg);

    wxBoxSizer* dropSizer = new wxBoxSizer(wxVERTICAL);

    wxBitmapBundle uploadBundle = IconManager::GetIconBundle(SVG::CLOUD_UPLOAD, wxSize(44, 44), palette.accentPrimary);
    m_uploadIconBmp = new wxStaticBitmap(m_dropzonePanel, wxID_ANY, uploadBundle);

    m_dropTextPrimary = new wxStaticText(m_dropzonePanel, wxID_ANY, TR("ocr.drop.primary"));
    m_dropTextPrimary->SetFont(ThemeFont::GetFont(FontRole::Body, true));
    m_dropTextPrimary->SetForegroundColour(palette.textPrimary);

#ifdef __APPLE__
    m_dropTextSecondary = new wxStaticText(m_dropzonePanel, wxID_ANY, TR("ocr.drop.secondary_mac"));
#else
    m_dropTextSecondary = new wxStaticText(m_dropzonePanel, wxID_ANY, TR("ocr.drop.secondary_win"));
#endif
    m_dropTextSecondary->SetFont(ThemeFont::GetFont(FontRole::Caption));
    m_dropTextSecondary->SetForegroundColour(palette.textSecondary);

    dropSizer->AddStretchSpacer(1);
    dropSizer->Add(m_uploadIconBmp, 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, 8_dip);
    dropSizer->Add(m_dropTextPrimary, 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, 6_dip);
    dropSizer->Add(m_dropTextSecondary, 0, wxALIGN_CENTER_HORIZONTAL);
    dropSizer->AddStretchSpacer(1);

    m_dropzonePanel->SetSizer(dropSizer);
    m_dropzonePanel->SetDropTarget(new OcrFileDropTarget(this));

    m_dropzonePanel->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        m_dropzonePanel->Refresh();
        event.Skip();
    });
    m_dropzonePanel->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_dropzonePanel);
        wxSize size = m_dropzonePanel->GetClientSize();
        if (size.x <= 0 || size.y <= 0)
            return;

        auto p = ThemeColors::GetCurrentPalette();
        dc.SetBackground(wxBrush(p.windowBg));
        dc.Clear();

        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc)
            return;

        wxGraphicsPath path = gc->CreatePath();
        path.AddRoundedRectangle(4_dip, 4_dip, size.x - 8_dip, size.y - 8_dip, 8_dip);

        gc->SetBrush(gc->CreateBrush(wxBrush(p.cardBg)));
        gc->FillPath(path);

        if (m_loadedImage.IsOk() && !m_loadedImagePath.IsEmpty()) {
            int pad = 4_dip;
            int availW = size.x - pad * 2;
            int availH = size.y - pad * 2;
            if (availW > 0 && availH > 0) {
                int imgW = m_loadedImage.GetWidth();
                int imgH = m_loadedImage.GetHeight();
                // 单页模式：按卡片尺寸计算能完整显示单页的最大等比缩放比例 (Fit Page)
                double scale = std::min(static_cast<double>(availW) / imgW, static_cast<double>(availH) / imgH);
                int drawW = static_cast<int>(std::round(imgW * scale));
                int drawH = static_cast<int>(std::round(imgH * scale));
                int drawX = pad + (availW - drawW) / 2;
                int drawY = pad + (availH - drawH) / 2;

                if (!m_cachedDisplayBmp.IsOk() || m_cachedDrawW != drawW || m_cachedDrawH != drawH || m_cachedDisplayPage != m_pdfCurrentPage || m_cachedImagePath != m_loadedImagePath) {
                    wxImage scaledImg = m_loadedImage;
                    scaledImg.Rescale(drawW, drawH, wxIMAGE_QUALITY_HIGH);
                    m_cachedDisplayBmp = wxBitmap(scaledImg);
                    m_cachedDrawW = drawW;
                    m_cachedDrawH = drawH;
                    m_cachedDisplayPage = m_pdfCurrentPage;
                    m_cachedImagePath = m_loadedImagePath;
                }

                // 绘制纸张投影底衬，提升文档与背景卡片的对比度
                if (m_isPdfDoc) {
                    gc->SetBrush(gc->CreateBrush(wxBrush(wxColour(0, 0, 0, 16))));
                    gc->SetPen(*wxTRANSPARENT_PEN);
                    gc->DrawRoundedRectangle(drawX + 1_dip, drawY + 2_dip, drawW, drawH, 2.0_dip);
                }

                gc->Clip(4_dip, 4_dip, size.x - 8_dip, size.y - 8_dip);
                gc->DrawBitmap(m_cachedDisplayBmp, drawX, drawY, drawW, drawH);

                // 绘制纸张微细边框
                if (m_isPdfDoc) {
                    gc->SetBrush(*wxTRANSPARENT_BRUSH);
                    gc->SetPen(gc->CreatePen(wxPen(wxColour(0, 0, 0, 24), 1)));
                    gc->DrawRectangle(drawX, drawY, drawW, drawH);
                }

                // 悬浮在图片上时，绘制半透明暗色遮罩与交互按钮 (识别进行中仍支持预览与翻页查看)
                if (m_isDropzoneHovered || m_isDraggingPdfSlider) {
                    // 1. 半透明暗色遮罩 (识别中时使用轻量遮罩，不阻挡校对视图)
                    int maskAlpha = (m_currentState == OcrTaskState::Recognizing) ? 40 : 85;
                    gc->SetBrush(gc->CreateBrush(wxBrush(wxColour(0, 0, 0, maskAlpha))));
                    gc->FillPath(path);

                    wxColour topText = wxColour(30, 41, 59);

                    // 2. 左上角「页数」胶囊 (仅在鼠标进入左侧区域时显示，颜色与右上角预览按钮完全统一)
                    if (m_isPdfDoc && m_pdfTotalPages > 1) {
                        wxString pageStr = TR_FMT("ocr.pdf.page_indicator", m_pdfCurrentPage + 1, m_pdfTotalPages);
                        gc->SetFont(ThemeFont::GetFont(FontRole::Control, true), topText);
                        double pTw = 0, pTh = 0;
                        gc->GetTextExtent(pageStr, &pTw, &pTh);

                        int pagePillW = static_cast<int>(pTw) + 20_dip;
                        int pagePillH = 30_dip;
                        int pagePillX = 14_dip;
                        int pagePillY = 12_dip;

                        gc->SetBrush(gc->CreateBrush(wxBrush(wxColour(255, 255, 255, 190))));
                        gc->SetPen(*wxTRANSPARENT_PEN);
                        gc->DrawRoundedRectangle(pagePillX, pagePillY, pagePillW, pagePillH, 6.0_dip);
                        gc->DrawText(pageStr, pagePillX + (pagePillW - pTw) / 2.0, pagePillY + (pagePillH - pTh) / 2.0);
                    }

                    // 3. 右上角「预览」按钮 (无论是否在识别中，均支持点击预览！)
                    int topBtnW = 76_dip;
                    int topBtnH = 30_dip;
                    int topBtnX = size.x - topBtnW - 14_dip;
                    int topBtnY = 12_dip;
                    m_previewBtnRect = wxRect(topBtnX, topBtnY, topBtnW, topBtnH);

                    bool isTopHovered = (m_hoveredAction == DropzoneHoverAction::Preview);
                    wxColour topBg = isTopHovered ? wxColour(255, 255, 255, 240) : wxColour(255, 255, 255, 190);

                    gc->SetBrush(gc->CreateBrush(wxBrush(topBg)));
                    gc->SetPen(*wxTRANSPARENT_PEN);
                    gc->DrawRoundedRectangle(topBtnX, topBtnY, topBtnW, topBtnH, 6.0_dip);

                    wxSize topIconSz = dip(14, 14);
                    wxBitmap eyeBmp = IconManager::GetIconBitmap(m_dropzonePanel, SVG::EYE, topIconSz, topText);

                    wxFont topFont = ThemeFont::GetFont(FontRole::Control, true);
                    gc->SetFont(topFont, topText);
                    double eyeTw = 0, eyeTh = 0;
                    wxString previewLabel = TR("ocr.btn.preview");
                    gc->GetTextExtent(previewLabel, &eyeTw, &eyeTh);

                    double topContentW = topIconSz.x + 4_dip + eyeTw;
                    double topStartX = topBtnX + (topBtnW - topContentW) / 2.0;
                    if (eyeBmp.IsOk()) {
                        gc->DrawBitmap(eyeBmp, topStartX, topBtnY + (topBtnH - topIconSz.y) / 2.0, topIconSz.x, topIconSz.y);
                    }
                    gc->DrawText(previewLabel, topStartX + topIconSz.x + 4_dip, topBtnY + (topBtnH - eyeTh) / 2.0);

                    // 4. 居中「替换文档」按钮 (仅在非识别状态下显示)
                    if (m_currentState != OcrTaskState::Recognizing) {
                        int centerBtnW = 130_dip;
                        int centerBtnH = 38_dip;
                        int centerBtnX = (size.x - centerBtnW) / 2;
                        int centerBtnY = (size.y - centerBtnH) / 2;
                        m_centerBtnRect = wxRect(centerBtnX, centerBtnY, centerBtnW, centerBtnH);

                        bool isCenterHovered = (m_hoveredAction == DropzoneHoverAction::Replace);
                        wxColour centerBg = isCenterHovered ? p.accentHover : p.accentPrimary;

                        gc->SetBrush(gc->CreateBrush(wxBrush(centerBg)));
                        gc->SetPen(*wxTRANSPARENT_PEN);
                        gc->DrawRoundedRectangle(centerBtnX, centerBtnY, centerBtnW, centerBtnH, 10.0_dip);

                        wxSize centerIconSz = dip(16, 16);
                        wxBitmap cloudBmp = IconManager::GetIconBitmap(m_dropzonePanel, SVG::CLOUD_UPLOAD, centerIconSz, *wxWHITE);

                        wxFont centerFont = ThemeFont::GetFont(FontRole::Control, true);
                        gc->SetFont(centerFont, *wxWHITE);
                        double cTw = 0, cTh = 0;
                        wxString replaceLabel = L" " + TR("ocr.btn.replace_doc");
                        gc->GetTextExtent(replaceLabel, &cTw, &cTh);

                        double centerContentW = centerIconSz.x + 4_dip + cTw;
                        double centerStartX = centerBtnX + (centerBtnW - centerContentW) / 2.0;
                        if (cloudBmp.IsOk()) {
                            gc->DrawBitmap(cloudBmp, centerStartX, centerBtnY + (centerBtnH - centerIconSz.y) / 2.0, centerIconSz.x, centerIconSz.y);
                        }
                        gc->DrawText(replaceLabel, centerStartX + centerIconSz.x + 4_dip, centerBtnY + (centerBtnH - cTh) / 2.0);
                    } else {
                        m_centerBtnRect = wxRect();
                    }

                    // 5. 若是多页 PDF，绘制右侧垂直滑动条 (统一采用与预览按钮一致的半透明毛玻璃 / 白底卡片视觉)
                    if (m_isPdfDoc && m_pdfTotalPages > 1) {
                        int sliderTrackW = (m_isHoveringPdfSlider || m_isDraggingPdfSlider) ? 10_dip : 6_dip;
                        int sliderX = size.x - sliderTrackW - 14_dip;
                        int sliderY = 52_dip; // 避开右上角预览按钮 (12_dip + 30_dip = 42_dip)
                        int sliderH = size.y - sliderY - 20_dip;

                        if (sliderH > 40_dip) {
                            m_pdfSliderTrackRect = wxRect(sliderX - 6_dip, sliderY, sliderTrackW + 12_dip, sliderH);

                            // 滑道背景：半透明浅色滑轨
                            wxColour trackBg = (m_isHoveringPdfSlider || m_isDraggingPdfSlider) ? wxColour(255, 255, 255, 90) : wxColour(255, 255, 255, 50);
                            gc->SetBrush(gc->CreateBrush(wxBrush(trackBg)));
                            gc->SetPen(*wxTRANSPARENT_PEN);
                            gc->DrawRoundedRectangle(sliderX, sliderY, sliderTrackW, sliderH, sliderTrackW / 2.0);

                            // 滑块高度与位置
                            int minThumbH = 26_dip;
                            int thumbH = std::clamp(static_cast<int>(sliderH / m_pdfTotalPages), minThumbH, sliderH / 3);
                            int availableH = sliderH - thumbH;
                            int thumbY = sliderY + static_cast<int>(std::round(static_cast<double>(availableH) * m_pdfCurrentPage / (m_pdfTotalPages - 1)));
                            m_pdfSliderThumbRect = wxRect(sliderX - 6_dip, thumbY, sliderTrackW + 12_dip, thumbH);

                            // 滑块颜色：与预览按钮保持完全统一 (普通 190 / 悬停与拖拽 240)
                            wxColour thumbColor = (m_isHoveringPdfSlider || m_isDraggingPdfSlider) ? wxColour(255, 255, 255, 240) : wxColour(255, 255, 255, 190);
                            gc->SetBrush(gc->CreateBrush(wxBrush(thumbColor)));
                            gc->DrawRoundedRectangle(sliderX, thumbY, sliderTrackW, thumbH, sliderTrackW / 2.0);

                            // 悬停或拖拽滑块时，在滑块左侧绘制实时浮动页码指示气泡 (样式与预览按钮完全统一)
                            if (m_isHoveringPdfSlider || m_isDraggingPdfSlider) {
                                int displayPage = m_isDraggingPdfSlider ? (m_pdfCurrentPage + 1) : (m_sliderHoverPage + 1);
                                wxString tipStr = TR_FMT("ocr.pdf.page_tooltip", displayPage);
                                gc->SetFont(ThemeFont::GetFont(FontRole::Control, true), topText);
                                double tTw = 0, tTh = 0;
                                gc->GetTextExtent(tipStr, &tTw, &tTh);
                                int tipW = static_cast<int>(tTw) + 18_dip;
                                int tipH = 30_dip; // 与预览按钮高度完全一致
                                int tipX = sliderX - tipW - 8_dip;
                                int tipTargetY = m_isDraggingPdfSlider ? (thumbY + (thumbH - tipH) / 2) : (m_lastMouseY - tipH / 2);
                                int tipY = std::clamp(tipTargetY, sliderY, sliderY + sliderH - tipH);

                                gc->SetBrush(gc->CreateBrush(wxBrush(wxColour(255, 255, 255, 240))));
                                gc->SetPen(*wxTRANSPARENT_PEN);
                                gc->DrawRoundedRectangle(tipX, tipY, tipW, tipH, 6.0_dip);
                                gc->DrawText(tipStr, tipX + (tipW - tTw) / 2.0, tipY + (tipH - tTh) / 2.0);
                            }
                        }
                    } else {
                        m_pdfSliderTrackRect = wxRect();
                        m_pdfSliderThumbRect = wxRect();
                    }
                } else {
                    m_previewBtnRect = wxRect();
                    m_centerBtnRect = wxRect();
                    m_pdfSliderTrackRect = wxRect();
                    m_pdfSliderThumbRect = wxRect();
                }

                gc->ResetClip();

                wxPen pen(p.cardBorder, 1);
                gc->SetPen(pen);
                gc->StrokePath(path);
            }
        } else {
            m_previewBtnRect = wxRect();
            m_centerBtnRect = wxRect();
            m_pdfSliderTrackRect = wxRect();
            m_pdfSliderThumbRect = wxRect();
            m_isDraggingPdfSlider = false;
            m_isHoveringPdfSlider = false;
            wxPen pen(p.cardBorder, 2, wxPENSTYLE_SHORT_DASH);
            gc->SetPen(pen);
            gc->StrokePath(path);
        }
    });

    contentSizer->Add(m_dropzonePanel, 45, wxEXPAND | wxRIGHT, Layout::CardGap());

    // Right Column: Recognized Text Card (Ratio 55%)
    m_resultCard = new CardPanel(this, TR("ocr.result_card"), true, true);
    if (m_resultCard->GetTextCtrl()) {
        m_resultCard->GetTextCtrl()->SetHint(TR("ocr.result_hint"));
    }

    if (m_resultCard->GetMarkdownView()) {
        m_resultCard->GetMarkdownView()->SetOnImageClickCallback([this](const wxString& imgSrc) {
            wxString localPath = imgSrc;
            if (localPath.StartsWith("data:")) {
                int commaPos = localPath.Find(',');
                if (commaPos != wxNOT_FOUND) {
                    wxString b64Data = localPath.Mid(commaPos + 1);
                    wxMemoryBuffer buf = wxBase64Decode(b64Data);
                    if (!buf.IsEmpty()) {
                        wxMemoryInputStream memStream(buf.GetData(), buf.GetDataLen());
                        wxImage img;
                        if (img.LoadFile(memStream)) {
                            ImagePreviewDialog dialog(this, img, TR("ocr.figure_preview"));
                            dialog.ShowModal();
                            return;
                        }
                    }
                }
            }

            if (localPath.StartsWith("lingua-asset://")) {
                wxString rest = localPath.Mid(15);
                int slashPos = rest.Find('/');
                if (slashPos != wxNOT_FOUND) {
                    localPath = wxURI::Unescape(rest.Mid(slashPos + 1));
                }
            } else if (localPath.StartsWith("file:///")) {
#ifdef _WIN32
                localPath = wxURI::Unescape(localPath.Mid(8));
#else
                localPath = wxURI::Unescape(localPath.Mid(7));
#endif
            }
#ifdef _WIN32
            localPath.Replace("/", "\\");
#endif
            wxString targetFile = localPath;
            if (!wxFileExists(targetFile)) {
                if (!m_lastOutputDir.IsEmpty()) {
                    wxString candidate = m_lastOutputDir + wxFileName::GetPathSeparator() + localPath;
#ifdef _WIN32
                    candidate.Replace("/", "\\");
#endif
                    if (wxFileExists(candidate)) {
                        targetFile = candidate;
                    }
                }
            }
            if (!wxFileExists(targetFile) && !m_loadedImagePath.IsEmpty()) {
                wxFileName docFn(m_loadedImagePath);
                const wxUniChar sep = wxFileName::GetPathSeparator();
                wxString candidate = docFn.GetPath() + sep + docFn.GetName() + sep + localPath;
#ifdef _WIN32
                candidate.Replace("/", "\\");
#endif
                if (wxFileExists(candidate)) {
                    targetFile = candidate;
                }
            }

            if (wxFileExists(targetFile)) {
                wxImage img;
                if (img.LoadFile(targetFile)) {
                    ImagePreviewDialog dialog(this, img, TR_FMT("ocr.figure_preview_named", wxFileName(targetFile).GetFullName()));
                    dialog.ShowModal();
                }
            }
        });
    }

    m_resultCard->AddToolIcon(1, SVG::SPEAKER, TR("ocr.tool.speak"), [this]() {
        if (!m_resultCard)
            return;
        if (!m_lastMarkdownResult.IsEmpty()) {
            WinTtsHelper::GetInstance().Speak(m_lastMarkdownResult.ToStdWstring(), LanguageCode::AutoDetect);
            return;
        }
        if (m_resultCard->GetTextCtrl()) {
            wxString text = m_resultCard->GetTextCtrl()->GetValue();
            if (!text.IsEmpty()) {
                WinTtsHelper::GetInstance().Speak(text.ToStdWstring(), LanguageCode::AutoDetect);
            }
        }
    });

    m_resultCard->AddToolIcon(2, SVG::COPY, TR("ocr.tool.copy"), [this]() {
        if (!m_resultCard)
            return;
        wxString textToCopy = m_lastMarkdownResult;
        if (textToCopy.IsEmpty() && m_resultCard->GetTextCtrl()) {
            textToCopy = m_resultCard->GetTextCtrl()->GetValue();
        }
        if (!textToCopy.IsEmpty() && ClipboardHelper::SetClipboardText(textToCopy.ToUTF8().data())) {
            wxMessageBox(TR("ocr.msg.copied"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
        }
    });

    m_resultCard->AddToolIcon(3, SVG::FOLDER_OPEN, TR("ocr.tool.open_output"), [this]() { OpenOutputDir(); });

    m_resultCard->AddToolIcon(4, SVG::EXPORT, TR("ocr.tool.export"), [this]() { ShowExportMenu(); });

    m_resultCard->AddToolIcon(5, SVG::CLEAR, TR("ocr.tool.clear"), [this]() {
        if (!m_resultCard)
            return;
        WinTtsHelper::GetInstance().Stop();
        m_resultCard->Clear();
        m_lastMarkdownResult.Clear();
        m_lastJsonResult.Clear();
        m_lastRenderedMarkdown.clear();
        m_lastRenderTimestamp = 0;
        m_lastRenderedPage = -1;
        m_resumeFromPage = 0;
        m_resumeInitialMarkdown.clear();
        m_resumeInitialJson.clear();
        if (m_openFolderBtn) {
            m_openFolderBtn->Hide();
            if (GetSizer())
                GetSizer()->Layout();
        }
        if (m_recognizeBtn) {
            m_recognizeBtn->SetLabel(TR("ocr.btn.start"));
        }
    });

    contentSizer->Add(m_resultCard, 55, wxEXPAND);

    mainSizer->Add(contentSizer, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    // 独立的现代化文档解析进度与状态组件
    m_progressPanel = new OcrProgressPanel(this);
    mainSizer->Add(m_progressPanel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::ContentPadding());

    // 3. Bottom Action Bar: Recognize / Stop / OpenFolder / Translate Buttons
    wxBoxSizer* bottomSizer = new wxBoxSizer(wxHORIZONTAL);

    m_recognizeBtn = new CustomButton(this, wxID_ANY, TR("ocr.btn.start"), ButtonStyle::Primary, wxDefaultPosition, dip(-1, 42));
    m_recognizeBtn->SetMinSize(dip(155, 42));
    m_recognizeBtn->SetIcon(SVG::LAYOUT, dip(16, 16), *wxWHITE);

    m_stopBtn = new CustomButton(this, wxID_ANY, TR("ocr.btn.stop"), ButtonStyle::Danger, wxDefaultPosition, dip(145, 42));
    m_stopBtn->SetIcon(SVG::STOP, dip(16, 16), *wxWHITE);
    m_stopBtn->Hide();

    m_enableTranslateCheck = new CustomButton(this, wxID_ANY, TR_FMT("ocr.opt.bilingual", ModelPresets::Translation::kShortName), ButtonStyle::CheckBox);
    m_enableTranslateCheck->SetValue(false);
    m_enableTranslateCheck->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_enableTranslateCheck->SetForegroundColour(palette.textPrimary);
    m_enableTranslateCheck->SetToolTip(TR("ocr.opt.bilingual_tip"));
    m_enableTranslateCheck->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& ev) { PersistDocumentConfigOption("translate_enabled", ev.IsChecked()); });

    m_fastTextModeCheck = new CustomButton(this, wxID_ANY, TR("ocr.opt.fast_text"), ButtonStyle::CheckBox);
    m_fastTextModeCheck->SetValue(false);
    m_fastTextModeCheck->SetFont(ThemeFont::GetFont(FontRole::Control));
    m_fastTextModeCheck->SetForegroundColour(palette.textPrimary);
    m_fastTextModeCheck->SetToolTip(TR("ocr.opt.fast_text_tip"));
    m_fastTextModeCheck->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& ev) { PersistDocumentConfigOption("fast_text_mode", ev.IsChecked()); });

    m_openFolderBtn = new CustomButton(this, wxID_ANY, TR("ocr.btn.open_output_dir"), ButtonStyle::Secondary, wxDefaultPosition, dip(165, 42));
    m_openFolderBtn->SetIcon(SVG::FOLDER_OPEN, dip(16, 16), palette.textPrimary);
    m_openFolderBtn->Hide();

    bottomSizer->Add(m_recognizeBtn, 0);
    bottomSizer->Add(m_stopBtn, 0);
    bottomSizer->Add(m_enableTranslateCheck, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    bottomSizer->Add(m_fastTextModeCheck, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 16_dip);
    bottomSizer->AddStretchSpacer(1);
    bottomSizer->Add(m_openFolderBtn, 0, wxALIGN_CENTER_VERTICAL);

    mainSizer->Add(bottomSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, Layout::PagePadding());

    m_theme.BindText(TextRole::Primary, m_titleText, m_dropTextPrimary);
    m_theme.BindText(TextRole::Secondary, m_dropTextSecondary);
    m_theme.BindBg(BgRole::Card, true, m_dropzonePanel);
    m_theme.BindIcon(m_uploadIconBmp, SVG::CLOUD_UPLOAD, wxSize(44, 44));

    SetSizer(mainSizer);

    UpdateStatusBadge();
    Layout();

    // Event Bindings
    m_recognizeBtn->Bind(wxEVT_BUTTON, &OcrView::OnRecognizeClicked, this);
    m_stopBtn->Bind(wxEVT_BUTTON, &OcrView::OnStopClicked, this);

    m_dropzonePanel->Bind(wxEVT_LEFT_DOWN, &OcrView::OnDropzoneLeftDown, this);
    m_dropzonePanel->Bind(wxEVT_LEFT_UP, &OcrView::OnDropzoneLeftUp, this);
    m_dropzonePanel->Bind(wxEVT_MOUSEWHEEL, &OcrView::OnDropzoneMouseWheel, this);
    m_dropzonePanel->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
        m_isDraggingPdfSlider = false;
        if (m_dropzonePanel)
            m_dropzonePanel->Refresh();
    });
    m_dropzonePanel->Bind(wxEVT_ENTER_WINDOW, &OcrView::OnDropzoneMouseEnter, this);
    m_dropzonePanel->Bind(wxEVT_LEAVE_WINDOW, &OcrView::OnDropzoneMouseLeave, this);
    m_dropzonePanel->Bind(wxEVT_MOTION, &OcrView::OnDropzoneMouseMove, this);

    auto showMenuHandler = [this](wxMouseEvent& event) { ShowDropzoneContextMenu(event.GetPosition()); };
    m_dropzonePanel->Bind(wxEVT_RIGHT_DOWN, showMenuHandler);

    m_openFolderBtn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OpenOutputDir(); });
    m_uploadIconBmp->Bind(wxEVT_RIGHT_DOWN, showMenuHandler);
    m_dropTextPrimary->Bind(wxEVT_RIGHT_DOWN, showMenuHandler);
    m_dropTextSecondary->Bind(wxEVT_RIGHT_DOWN, showMenuHandler);

    m_uploadIconBmp->Bind(wxEVT_LEFT_DOWN, &OcrView::OnSelectImageClicked, this);
    m_dropTextPrimary->Bind(wxEVT_LEFT_DOWN, &OcrView::OnSelectImageClicked, this);
    m_dropTextSecondary->Bind(wxEVT_LEFT_DOWN, &OcrView::OnSelectImageClicked, this);

    // 全局快捷键: Ctrl+V 粘贴剪贴板图片
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& event) {
        if ((event.GetKeyCode() == 'V' || event.GetKeyCode() == 'v') && (event.ControlDown() || event.CmdDown())) {
            wxWindow* focused = wxWindow::FindFocus();
            if (focused && focused->IsKindOf(wxCLASSINFO(wxTextCtrl))) {
                event.Skip();
                return;
            }
            if (PasteImageFromClipboard()) {
                return;
            }
        }
        event.Skip();
    });

    if (m_resultCard && m_resultCard->GetTextCtrl()) {
        m_resultCard->GetTextCtrl()->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
            if (m_resultCard && m_resultCard->GetTextCtrl()) {
                wxString text = m_resultCard->GetTextCtrl()->GetValue();
                m_resultCard->SetCharacterCount(text.Length());
            }
        });
    }

    m_i18n.BindLabel(m_titleText, "ocr.title");
    m_i18n.BindLabel(m_dropTextPrimary, "ocr.drop.primary");
#ifdef __APPLE__
    m_i18n.BindLabel(m_dropTextSecondary, "ocr.drop.secondary_mac");
#else
    m_i18n.BindLabel(m_dropTextSecondary, "ocr.drop.secondary_win");
#endif
    m_i18n.BindCustom(m_resultCard, [](CardPanel* c) {
        c->SetTitle(TR("ocr.result_card"));
        if (c->GetTextCtrl()) {
            c->GetTextCtrl()->SetHint(TR("ocr.result_hint"));
        }
        c->SetToolIconTooltip(1, TR("ocr.tool.speak"));
        c->SetToolIconTooltip(2, TR("ocr.tool.copy"));
        c->SetToolIconTooltip(3, TR("ocr.tool.open_output"));
        c->SetToolIconTooltip(4, TR("ocr.tool.export"));
        c->SetToolIconTooltip(5, TR("ocr.tool.clear"));
    });
    m_i18n.BindLabel(m_stopBtn, "ocr.btn.stop");
    m_i18n.BindCustom(m_enableTranslateCheck, [](CustomButton* b) {
        b->SetLabel(TR_FMT("ocr.opt.bilingual", ModelPresets::Translation::kShortName));
        b->SetToolTip(TR("ocr.opt.bilingual_tip"));
    });
    m_i18n.BindLabel(m_fastTextModeCheck, "ocr.opt.fast_text");
    m_i18n.BindTooltip(m_fastTextModeCheck, "ocr.opt.fast_text_tip");
    m_i18n.BindLabel(m_openFolderBtn, "ocr.btn.open_output_dir");
    m_i18n.BindAction([this]() {
        UpdateStatusBadge();
        if (m_recognizeBtn) {
            if (m_resumeFromPage > 0 && m_pdfTotalPages > 0) {
                m_recognizeBtn->SetLabel(TR_FMT("ocr.btn.resume", m_resumeFromPage + 1, m_pdfTotalPages));
            } else if (!m_lastMarkdownResult.IsEmpty()) {
                m_recognizeBtn->SetLabel(TR("ocr.btn.restart"));
            } else {
                m_recognizeBtn->SetLabel(TR("ocr.btn.start"));
            }
        }
        if (m_dropzonePanel) {
            m_dropzonePanel->Refresh();
        }
    });
}

void OcrView::ApplyLanguage() {
    m_i18n.Apply(this);
}

void OcrView::UpdateStatusBadge() {
    if (!m_statusBadge)
        return;

    ServerStatusInfo info;
    if (m_modelManager) {
        info = m_modelManager->GetHealthStatus(TargetModelType::Ocr);
    }

    wxString label;
    switch (info.state) {
    case ServerHealthState::Ready:
        label = TR("ocr.status.ready");
        break;
    case ServerHealthState::Loading:
        label = TR("ocr.status.loading");
        break;
    case ServerHealthState::Unconfigured:
        label = TR("ocr.status.unconfigured");
        break;
    case ServerHealthState::Offline:
        label = TR("status.offline");
        break;
    case ServerHealthState::Error:
    default:
        label = TR("status.error");
        break;
    }

    m_statusBadge->SetStatus(info.state, label);
}

void OcrView::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.windowBg);

    m_theme.Apply(this, palette);

    UpdateStatusBadge();
    Refresh();
}

void OcrView::OpenImageDialog() {
    wxFileDialog openFileDialog(this, TR("ocr.dlg.select_doc"), "", "", TR("ocr.dlg.file_filter"), wxFD_OPEN | wxFD_FILE_MUST_EXIST);

    if (openFileDialog.ShowModal() == wxID_OK) {
        LoadImageFile(openFileDialog.GetPath());
    }
}

void OcrView::OpenImagePreview() {
    if (m_loadedImage.IsOk()) {
        ImagePreviewDialog dialog(this, m_loadedImage, TR_FMT("ocr.image_preview_named", m_imageFileName));
        dialog.ShowModal();
    }
}

void OcrView::OnSelectImageClicked(wxMouseEvent& WXUNUSED(event)) {
    if (!m_loadedImage.IsOk()) {
        OpenImageDialog();
    }
}

void OcrView::OnDropzoneMouseEnter(wxMouseEvent& event) {
    m_isDropzoneHovered = true;
    if (m_dropzonePanel) {
        m_dropzonePanel->Refresh();
    }
    event.Skip();
}

void OcrView::OnDropzoneMouseLeave(wxMouseEvent& event) {
    m_isDropzoneHovered = false;
    m_hoveredAction = DropzoneHoverAction::None;
    m_isHoveringPdfSlider = false;
    if (!m_isDraggingPdfSlider && m_dropzonePanel) {
        m_dropzonePanel->SetCursor(wxCursor(wxCURSOR_HAND));
        m_dropzonePanel->Refresh();
    }
    event.Skip();
}

void OcrView::OnDropzoneMouseMove(wxMouseEvent& event) {
    if (!m_loadedImage.IsOk() || m_loadedImagePath.IsEmpty()) {
        event.Skip();
        return;
    }

    wxPoint pt = event.GetPosition();
    m_lastMouseY = pt.y;

    // 1. 若当前正在拖拽 PDF 垂直滑块
    if (m_isDraggingPdfSlider) {
        int deltaY = pt.y - m_sliderDragStartMouseY;
        int sliderH = m_pdfSliderTrackRect.height;
        int minThumbH = 26_dip;
        int thumbH = std::clamp(static_cast<int>(sliderH / m_pdfTotalPages), minThumbH, sliderH / 3);
        int availableH = sliderH - thumbH;
        if (availableH > 0 && m_pdfTotalPages > 1) {
            double pagePerPixel = static_cast<double>(m_pdfTotalPages - 1) / availableH;
            int newPage = std::clamp(m_sliderDragStartPage + static_cast<int>(std::round(deltaY * pagePerPixel)), 0, m_pdfTotalPages - 1);
            if (newPage != m_pdfCurrentPage) {
                m_pdfScrollY = 0;
                m_pdfCurrentPage = newPage;
                wxImage cached;
                if (TryGetPageCache(newPage, cached)) {
                    m_loadedImage = cached;
                    m_cachedDisplayBmp = wxNullBitmap;
                    m_pdfDebounceTimer.Stop();
                } else {
                    // 用户正在高速拖拽滑块中，不触发昂贵光栅化
                    // 仅当用户在某个页面停顿超过 120ms 时，才调度后台渲染
                    m_pdfDebounceTimer.StartOnce(120);
                }
            }
        }
        if (m_dropzonePanel) {
            m_dropzonePanel->Refresh();
        }
        return;
    }

    DropzoneHoverAction newAction = DropzoneHoverAction::None;
    bool newHoverSlider = false;

    // 2. 检查是否悬停在 PDF 垂直滑动条 (滑道或滑块) 上
    if (m_isPdfDoc && m_pdfTotalPages > 1 && m_pdfSliderTrackRect.Contains(pt)) {
        newAction = DropzoneHoverAction::PdfSlider;
        newHoverSlider = true;
        int relativeY = pt.y - m_pdfSliderTrackRect.y;
        double ratio = std::clamp(static_cast<double>(relativeY) / m_pdfSliderTrackRect.height, 0.0, 1.0);
        m_sliderHoverPage = std::clamp(static_cast<int>(std::round(ratio * (m_pdfTotalPages - 1))), 0, m_pdfTotalPages - 1);
    } else {
        if (m_previewBtnRect.Contains(pt)) {
            newAction = DropzoneHoverAction::Preview;
        } else if (m_centerBtnRect.Contains(pt) && m_currentState != OcrTaskState::Recognizing) {
            newAction = DropzoneHoverAction::Replace;
        }
    }

    bool needRefresh = (newAction != m_hoveredAction || newHoverSlider != m_isHoveringPdfSlider);
    if (newHoverSlider) {
        needRefresh = true; // 随鼠标移动更新提示气泡 Y 坐标
    }

    m_hoveredAction = newAction;
    m_isHoveringPdfSlider = newHoverSlider;

    if (m_dropzonePanel) {
        if (newHoverSlider) {
            m_dropzonePanel->SetCursor(wxCursor(wxCURSOR_SIZENS));
        } else {
            m_dropzonePanel->SetCursor(wxCursor(wxCURSOR_HAND));
        }
        if (needRefresh) {
            m_dropzonePanel->Refresh();
        }
    }
    event.Skip();
}

void OcrView::OnDropzoneLeftDown(wxMouseEvent& event) {
    if (m_loadedImage.IsOk()) {
        wxPoint pt = event.GetPosition();

        // 优先处理 PDF 垂直滑块点击与拖拽
        if (m_isPdfDoc && m_pdfTotalPages > 1) {
            if (m_pdfSliderThumbRect.Contains(pt)) {
                m_isDraggingPdfSlider = true;
                m_sliderDragStartMouseY = pt.y;
                m_sliderDragStartPage = m_pdfCurrentPage;
                if (m_dropzonePanel && !m_dropzonePanel->HasCapture()) {
                    m_dropzonePanel->CaptureMouse();
                }
                if (m_dropzonePanel) {
                    m_dropzonePanel->Refresh();
                }
                return;
            }
            if (m_pdfSliderTrackRect.Contains(pt)) {
                // 点击滑道：直接按相对位置跳页并立即开启拖拽
                int relativeY = pt.y - m_pdfSliderTrackRect.y;
                double ratio = std::clamp(static_cast<double>(relativeY) / m_pdfSliderTrackRect.height, 0.0, 1.0);
                int targetPage = std::clamp(static_cast<int>(std::round(ratio * (m_pdfTotalPages - 1))), 0, m_pdfTotalPages - 1);
                m_pdfScrollY = 0;
                SetPdfPage(targetPage);
                m_isDraggingPdfSlider = true;
                m_sliderDragStartMouseY = pt.y;
                m_sliderDragStartPage = targetPage;
                if (m_dropzonePanel && !m_dropzonePanel->HasCapture()) {
                    m_dropzonePanel->CaptureMouse();
                }
                if (m_dropzonePanel) {
                    m_dropzonePanel->Refresh();
                }
                return;
            }
        }

        if (m_previewBtnRect.Contains(pt)) {
            OpenImagePreview();
            return;
        }
    }

    // 识别进行中禁止通过点击背景替换文档
    if (m_currentState == OcrTaskState::Recognizing)
        return;

    OpenImageDialog();
}

void OcrView::OnDropzoneLeftUp(wxMouseEvent& event) {
    if (m_isDraggingPdfSlider) {
        m_isDraggingPdfSlider = false;
        m_pdfDebounceTimer.Stop();
        if (m_dropzonePanel && m_dropzonePanel->HasCapture()) {
            m_dropzonePanel->ReleaseMouse();
        }
        wxImage cached;
        if (TryGetPageCache(m_pdfCurrentPage, cached)) {
            m_loadedImage = cached;
            m_cachedDisplayBmp = wxNullBitmap;
        } else {
            RequestPdfPageAsync(m_pdfCurrentPage);
        }
        if (m_dropzonePanel) {
            m_dropzonePanel->Refresh();
        }
        return;
    }
    event.Skip();
}

void OcrView::OnDropzoneMouseWheel(wxMouseEvent& event) {
    if (m_isPdfDoc && m_pdfTotalPages > 1) {
        int rot = event.GetWheelRotation();
        int delta = (rot > 0) ? -1 : ((rot < 0) ? 1 : 0);
        if (delta != 0) {
            int newPage = std::clamp(m_pdfCurrentPage + delta, 0, m_pdfTotalPages - 1);
            if (newPage != m_pdfCurrentPage) {
                SetPdfPage(newPage);
            }
        }
        return;
    }
    event.Skip();
}

void OcrView::OnImageFileDropped(const wxString& filePath) {
    LoadImageFile(filePath);
}

void OcrView::LoadImageFile(const wxString& filePath) {
    if (!wxFileExists(filePath))
        return;

    m_loadedImagePath = filePath;
    m_imageFileName = wxFileName(filePath).GetFullName();
    m_isPdfDoc = PdfHelper::IsPdfFile(filePath.ToUTF8().data());

    wxFileName docFn(filePath);
    m_lastOutputDir = docFn.GetPath() + wxFileName::GetPathSeparator() + docFn.GetName();

    ClearPageCache();
    m_cachedDisplayBmp = wxNullBitmap;
    m_pdfDebounceTimer.Stop();
    m_pdfScrollY = 0;

    if (m_isPdfDoc) {
        if (m_fastTextModeCheck) {
            m_fastTextModeCheck->Enable();
        }
        m_pdfTotalPages = PdfHelper::GetPageCount(filePath.ToUTF8().data());
        m_pdfCurrentPage = 0;
        if (PdfHelper::RenderPage(filePath.ToUTF8().data(), 0, m_loadedImage, 1000)) {
            PutPageCache(0, m_loadedImage);
            if (m_pdfTotalPages > 1) {
                std::lock_guard<std::mutex> lock(m_workerMutex);
                m_pendingTask = WorkerTask{filePath.ToUTF8().data(), 1, 0, 1000, true};
                m_workerCv.notify_one();
            }
        }
        if (m_progressPanel) {
            m_progressPanel->SetIdle(TR_FMT("ocr.progress.pdf_ready", m_pdfTotalPages));
        }
    } else {
        if (m_fastTextModeCheck) {
            m_fastTextModeCheck->SetValue(false);
            m_fastTextModeCheck->Disable();
        }
        m_pdfTotalPages = 1;
        m_pdfCurrentPage = 0;
        m_loadedImage.LoadFile(filePath);
        if (m_progressPanel) {
            m_progressPanel->SetIdle(TR("ocr.progress.image_ready"));
        }
    }

    if (m_recognizeBtn) {
        m_recognizeBtn->SetLabel(TR("ocr.btn.start"));
        m_recognizeBtn->SetIcon(SVG::LAYOUT, dip(16, 16), *wxWHITE);
        m_recognizeBtn->Refresh();
    }

    UpdateDropzoneUI();

    // 检查并弹框提示是否恢复之前的历史进度
    CheckAndPromptResume(filePath);
}

void OcrView::PersistDocumentConfigOption(const char* key, bool value) {
    if (m_loadedImagePath.IsEmpty() || !key)
        return;

    wxFileName docFn(m_loadedImagePath);
    std::string baseDocName = docFn.GetName().ToUTF8().data();
    const wxUniChar sep = wxFileName::GetPathSeparator();
    wxString outDir = docFn.GetPath() + sep + wxString::FromUTF8(baseDocName);
    wxString jsonPath = outDir + sep + wxString::FromUTF8(baseDocName) + ".json";
    if (!wxFileExists(jsonPath))
        return;

    try {
        std::ifstream f(std::string(jsonPath.ToUTF8().data()), std::ios::binary);
        if (f) {
            nlohmann::json j;
            f >> j;
            f.close();
            j[key] = value;
            std::ofstream out(std::string(jsonPath.ToUTF8().data()), std::ios::binary);
            out << j.dump(2);
        }
    } catch (...) {
    }
}

bool OcrView::CheckAndPromptResume(const wxString& filePath) {
    if (filePath.IsEmpty() || !wxFileExists(filePath))
        return false;

    wxFileName docFn(filePath);
    wxString outDirWx = docFn.GetPath() + wxFileName::GetPathSeparator() + docFn.GetName();
    std::string outDir = outDirWx.ToUTF8().data();

    auto resumeInfo = DocumentPipeline::CheckResumeInfo(filePath.ToUTF8().data(), outDir);
    if (!resumeInfo.hasResumeData) {
        m_resumeFromPage = 0;
        m_resumeInitialMarkdown.clear();
        m_resumeInitialJson.clear();
        if (m_enableTranslateCheck) {
            m_enableTranslateCheck->SetValue(false);
        }
        return false;
    }

    if (m_enableTranslateCheck) {
        m_enableTranslateCheck->SetValue(resumeInfo.translateEnabled);
    }
    if (m_fastTextModeCheck && m_isPdfDoc) {
        m_fastTextModeCheck->SetValue(resumeInfo.fastTextMode);
    }

    int total = resumeInfo.totalPages > 0 ? resumeInfo.totalPages : (m_pdfTotalPages > 0 ? m_pdfTotalPages : 1);
    int completed = resumeInfo.completedPages;

    if (resumeInfo.isCompleted || (total > 0 && completed >= total)) {
        wxString msg = TR_FMT("ocr.resume.completed_msg", total);
        int answer = wxMessageBox(msg, TR("ocr.resume.completed_title"), wxYES_NO | wxICON_QUESTION, this);
        if (answer == wxYES) {
            m_lastOutputDir = wxString::FromUTF8(outDir);
            m_lastMarkdownResult = wxString::FromUTF8(resumeInfo.markdown);
            m_lastJsonResult = wxString::FromUTF8(resumeInfo.jsonStructured);
            if (m_resultCard) {
                m_resultCard->SetMarkdown(resumeInfo.markdown, outDir, false);
                m_resultCard->SetCharacterCount(resumeInfo.markdown.size());
            }
            if (m_progressPanel) {
                m_progressPanel->SetCompleted(total, wxString::FromUTF8(outDir));
            }
            if (m_openFolderBtn) {
                m_openFolderBtn->Show();
                if (GetSizer())
                    GetSizer()->Layout();
            }
            if (m_recognizeBtn) {
                m_recognizeBtn->SetLabel(TR("ocr.btn.restart"));
            }
            m_resumeFromPage = 0;
            m_resumeInitialMarkdown.clear();
            m_resumeInitialJson.clear();
            return true;
        } else {
            m_resumeFromPage = 0;
            m_resumeInitialMarkdown.clear();
            m_resumeInitialJson.clear();
            if (m_resultCard) {
                m_resultCard->Clear();
                m_resultCard->SetCharacterCount(0);
            }
            m_lastMarkdownResult.Clear();
            m_lastJsonResult.Clear();
            if (m_openFolderBtn) {
                m_openFolderBtn->Hide();
                if (GetSizer())
                    GetSizer()->Layout();
            }
            return false;
        }
    } else if (resumeInfo.lastProcessedPage > 0) {
        int targetPage = resumeInfo.lastProcessedPage; // 1-indexed: 旧一页 (例如第 26 页)
        int fullyDone = resumeInfo.completedPages;     // 1-indexed: 旧一页之前已完全确认的页数 (例如第 25 页)
        int pct = (fullyDone * 100) / (total > 0 ? total : 1);
        wxString msg = TR_FMT("ocr.resume.partial_msg", targetPage, total, fullyDone);
        int answer = wxMessageBox(msg, TR("ocr.resume.partial_title"), wxYES_NO | wxICON_QUESTION, this);
        if (answer == wxYES) {
            m_lastOutputDir = wxString::FromUTF8(outDir);
            std::string cleanMd = DocumentPipeline::ExtractMarkdownUpToPage(resumeInfo.markdown, fullyDone);
            m_lastMarkdownResult = wxString::FromUTF8(cleanMd);
            m_lastJsonResult = wxString::FromUTF8(resumeInfo.jsonStructured);
            if (m_resultCard) {
                m_resultCard->SetMarkdown(cleanMd, outDir, false);
                m_resultCard->SetCharacterCount(cleanMd.size());
            }
            if (m_progressPanel) {
                m_progressPanel->SetProgress(fullyDone, total, pct, TR_FMT("ocr.resume.restored_progress", fullyDone, total, targetPage));
            }
            if (m_openFolderBtn) {
                m_openFolderBtn->Show();
                if (GetSizer())
                    GetSizer()->Layout();
            }
            if (m_recognizeBtn) {
                m_recognizeBtn->SetLabel(TR_FMT("ocr.btn.resume", targetPage, total));
            }
            if (GetSizer()) {
                GetSizer()->Layout();
            }
            m_resumeFromPage = fullyDone; // 0-indexed: 例如第 26 页对应 0-indexed 为 25
            m_resumeInitialMarkdown = cleanMd;
            m_resumeInitialJson = resumeInfo.jsonStructured;
            return true;
        } else {
            m_resumeFromPage = 0;
            m_resumeInitialMarkdown.clear();
            m_resumeInitialJson.clear();
            if (m_resultCard) {
                m_resultCard->Clear();
                m_resultCard->SetCharacterCount(0);
            }
            m_lastMarkdownResult.Clear();
            m_lastJsonResult.Clear();
            if (m_openFolderBtn) {
                m_openFolderBtn->Hide();
                if (GetSizer())
                    GetSizer()->Layout();
            }
        }
    }

    return false;
}

void OcrView::PutPageCache(int page, const wxImage& img) {
    if (!img.IsOk())
        return;
    std::lock_guard<std::mutex> lock(m_pageCacheMutex);
    auto it = m_pdfPageCache.find(page);
    if (it != m_pdfPageCache.end()) {
        m_pdfPageCacheOrder.remove(page);
        m_pdfPageCacheOrder.push_front(page);
        it->second = img;
        return;
    }
    if (m_pdfPageCacheOrder.size() >= MAX_PDF_PAGE_CACHE) {
        int oldest = m_pdfPageCacheOrder.back();
        m_pdfPageCacheOrder.pop_back();
        m_pdfPageCache.erase(oldest);
    }
    m_pdfPageCache[page] = img;
    m_pdfPageCacheOrder.push_front(page);
}

bool OcrView::TryGetPageCache(int page, wxImage& outImg) {
    std::lock_guard<std::mutex> lock(m_pageCacheMutex);
    auto it = m_pdfPageCache.find(page);
    if (it != m_pdfPageCache.end()) {
        m_pdfPageCacheOrder.remove(page);
        m_pdfPageCacheOrder.push_front(page);
        outImg = it->second;
        return true;
    }
    return false;
}

void OcrView::ClearPageCache() {
    {
        std::lock_guard<std::mutex> lock(m_workerMutex);
        m_pendingTask.reset();
    }
    std::lock_guard<std::mutex> lock(m_pageCacheMutex);
    m_pdfPageCache.clear();
    m_pdfPageCacheOrder.clear();
}

void OcrView::StartRenderWorker() {
    m_workerStop = false;
    m_renderWorker = std::thread([this]() {
#ifdef _WIN32
        // 为工作线程初始化 COM MTA 多线程套间，保证 WinRT 异步操作永不挂起
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif

        while (true) {
            WorkerTask task;
            {
                std::unique_lock<std::mutex> lock(m_workerMutex);
                m_workerCv.wait(lock, [this]() { return m_workerStop || m_pendingTask.has_value(); });

                if (m_workerStop) {
                    break;
                }

                task = *m_pendingTask;
                m_pendingTask.reset();
            }

            // 执行光栅化（在无锁状态下执行，保证主线程完全不被阻塞）
            wxImage img;
            bool ok = PdfHelper::RenderPage(task.filePath, task.pageIndex, img, task.targetWidth);
            if (ok && img.IsOk()) {
                auto onPageReady = BindUi([this, page = task.pageIndex, reqId = task.reqId, isPrefetch = task.isPrefetch](wxImage renderedImg) {
                    PutPageCache(page, renderedImg);
                    if (!isPrefetch && reqId == m_pdfRenderRequestId.load() && m_pdfCurrentPage == page) {
                        m_loadedImage = renderedImg;
                        m_cachedDisplayBmp = wxNullBitmap;
                        if (m_dropzonePanel) {
                            m_dropzonePanel->Refresh();
                        }
                    }
                });
                onPageReady(std::move(img));
            }

            // 如果当前没有新的主任务，且刚才渲染的不是预加载任务，则自动尝试预加载下一页
            {
                std::lock_guard<std::mutex> lock(m_workerMutex);
                if (!m_workerStop && !m_pendingTask.has_value() && !task.isPrefetch) {
                    int nextP = task.pageIndex + 1;
                    bool alreadyCached = false;
                    if (nextP < m_pdfTotalPages) {
                        std::lock_guard<std::mutex> cLock(m_pageCacheMutex);
                        alreadyCached = (m_pdfPageCache.find(nextP) != m_pdfPageCache.end());
                    }
                    if (nextP < m_pdfTotalPages && !alreadyCached) {
                        m_pendingTask = WorkerTask{task.filePath, nextP, 0, task.targetWidth, true};
                    }
                }
            }
        }

#ifdef _WIN32
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
#endif
    });
}

void OcrView::StopRenderWorker() {
    {
        std::lock_guard<std::mutex> lock(m_workerMutex);
        m_workerStop = true;
        m_pendingTask.reset();
    }
    m_workerCv.notify_all();
    if (m_renderWorker.joinable()) {
        m_renderWorker.join();
    }
}

void OcrView::OnPdfDebounceTimer(wxTimerEvent& WXUNUSED(event)) {
    RequestPdfPageAsync(m_pdfCurrentPage);
}

void OcrView::SetPdfPage(int page) {
    if (!m_isPdfDoc || m_pdfTotalPages <= 1)
        return;
    int clampedPage = std::clamp(page, 0, m_pdfTotalPages - 1);
    if (clampedPage == m_pdfCurrentPage && m_loadedImage.IsOk())
        return;
    m_pdfCurrentPage = clampedPage;

    wxImage cached;
    if (TryGetPageCache(clampedPage, cached)) {
        m_loadedImage = cached;
        m_cachedDisplayBmp = wxNullBitmap;
        if (m_dropzonePanel)
            m_dropzonePanel->Refresh();
    } else {
        RequestPdfPageAsync(clampedPage);
        if (m_dropzonePanel)
            m_dropzonePanel->Refresh();
    }
}

void OcrView::RequestPdfPageAsync(int page) {
    if (!m_isPdfDoc || m_pdfTotalPages <= 1 || m_loadedImagePath.IsEmpty())
        return;

    int clampedPage = std::clamp(page, 0, m_pdfTotalPages - 1);

    wxImage cached;
    if (TryGetPageCache(clampedPage, cached)) {
        m_loadedImage = cached;
        m_cachedDisplayBmp = wxNullBitmap;
        if (m_dropzonePanel)
            m_dropzonePanel->Refresh();
        return;
    }

    uint64_t reqId = ++m_pdfRenderRequestId;
    {
        std::lock_guard<std::mutex> lock(m_workerMutex);
        m_pendingTask = WorkerTask{m_loadedImagePath.ToUTF8().data(), clampedPage, reqId, 1000, false};
    }
    m_workerCv.notify_one();
}

void OcrView::OpenOutputDir() {
    if (m_lastOutputDir.IsEmpty()) {
        if (!m_loadedImagePath.IsEmpty()) {
            wxFileName fn(m_loadedImagePath);
            m_lastOutputDir = fn.GetPath() + wxFileName::GetPathSeparator() + fn.GetName();
        }
    }
    if (m_lastOutputDir.IsEmpty() || !wxDirExists(m_lastOutputDir)) {
        wxMessageBox(TR("ocr.msg.output_dir_missing"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
        return;
    }
    wxLaunchDefaultApplication(m_lastOutputDir);
}

void OcrView::ShowExportMenu() {
    enum {
        ID_EXPORT_HTML = wxID_HIGHEST + 410,
        ID_EXPORT_EPUB
    };

    wxMenu menu;
    menu.Append(ID_EXPORT_HTML, TR("ocr.export.menu_html"));
    menu.Append(ID_EXPORT_EPUB, TR("ocr.export.menu_epub"));

    menu.Bind(wxEVT_MENU, [this](wxCommandEvent& ev) {
        if (ev.GetId() == ID_EXPORT_HTML) {
            ExportToHtml();
        } else if (ev.GetId() == ID_EXPORT_EPUB) {
            ExportToEpub();
        }
    });

    PopupMenu(&menu);
}

void OcrView::ExportToHtml() {
    wxString textToExport = m_lastMarkdownResult;
    if (textToExport.IsEmpty() && m_resultCard && m_resultCard->GetTextCtrl()) {
        textToExport = m_resultCard->GetTextCtrl()->GetValue();
    }
    if (textToExport.IsEmpty()) {
        wxMessageBox(TR("ocr.msg.nothing_to_export"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
        return;
    }

    // 默认保存文件名
    wxString defaultFileName = TR("ocr.export.default_filename");
    if (!m_loadedImagePath.IsEmpty()) {
        wxFileName inputFn(m_loadedImagePath);
        defaultFileName = inputFn.GetName() + L".html";
    }

    // 默认保存目录
    wxString defaultDir = wxEmptyString;
    if (!m_lastOutputDir.IsEmpty() && wxDirExists(m_lastOutputDir)) {
        defaultDir = m_lastOutputDir;
    } else if (!m_loadedImagePath.IsEmpty()) {
        defaultDir = wxFileName(m_loadedImagePath).GetPath();
    }

    wxFileDialog saveFileDialog(this, TR("ocr.export.dialog_title"), defaultDir, defaultFileName, TR("ocr.export.file_filter"), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

    if (saveFileDialog.ShowModal() == wxID_CANCEL) {
        return;
    }

    wxString savePath = saveFileDialog.GetPath();
    wxString docTitle = wxFileName(savePath).GetName();

    std::string baseDir = std::string(m_lastOutputDir.ToUTF8().data());
    if (baseDir.empty() && !m_loadedImagePath.IsEmpty()) {
        wxFileName fn(m_loadedImagePath);
        baseDir = std::string((fn.GetPath() + wxFileName::GetPathSeparator() + fn.GetName()).ToUTF8().data());
    }

    wxString preRenderedHtml;
    if (m_resultCard) {
        preRenderedHtml = m_resultCard->GetRenderedHtml();
    }

    bool success = HtmlExporter::ExportToStandaloneHtml(std::string(textToExport.ToUTF8().data()), baseDir, std::string(savePath.ToUTF8().data()), std::string(docTitle.ToUTF8().data()),
                                                        std::string(preRenderedHtml.ToUTF8().data()));

    if (success) {
        int res = wxMessageBox(TR_FMT("ocr.export.success_msg", savePath), TR("ocr.export.success_title"), wxYES_NO | wxICON_INFORMATION, this);
        if (res == wxYES) {
            wxLaunchDefaultApplication(savePath);
        }
    } else {
        wxMessageBox(TR("ocr.export.failed_msg"), TR("common.error"), wxOK | wxICON_ERROR, this);
    }
}

void OcrView::ExportToEpub() {
    wxString textToExport = m_lastMarkdownResult;
    if (textToExport.IsEmpty() && m_resultCard && m_resultCard->GetTextCtrl()) {
        textToExport = m_resultCard->GetTextCtrl()->GetValue();
    }
    if (textToExport.IsEmpty()) {
        wxMessageBox(TR("ocr.msg.nothing_to_export"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
        return;
    }

    wxString defaultFileName = TR("ocr.export.epub_default_filename");
    if (!m_loadedImagePath.IsEmpty()) {
        wxFileName inputFn(m_loadedImagePath);
        defaultFileName = inputFn.GetName() + L".epub";
    }

    wxString defaultDir = wxEmptyString;
    if (!m_lastOutputDir.IsEmpty() && wxDirExists(m_lastOutputDir)) {
        defaultDir = m_lastOutputDir;
    } else if (!m_loadedImagePath.IsEmpty()) {
        defaultDir = wxFileName(m_loadedImagePath).GetPath();
    }

    wxFileDialog saveFileDialog(this, TR("ocr.export.epub_dialog_title"), defaultDir, defaultFileName,
                                TR("ocr.export.epub_file_filter"), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

    if (saveFileDialog.ShowModal() == wxID_CANCEL) {
        return;
    }

    wxString savePath = saveFileDialog.GetPath();
    wxString docTitle = wxFileName(savePath).GetName();

    std::string baseDir = std::string(m_lastOutputDir.ToUTF8().data());
    if (baseDir.empty() && !m_loadedImagePath.IsEmpty()) {
        wxFileName fn(m_loadedImagePath);
        baseDir = std::string((fn.GetPath() + wxFileName::GetPathSeparator() + fn.GetName()).ToUTF8().data());
    }

    std::string mdUtf8 = std::string(textToExport.ToUTF8().data());
    wxString preRenderedXhtml;
    if (m_resultCard) {
        preRenderedXhtml = m_resultCard->GetEpubXhtml(mdUtf8);
    }

    EpubExportOptions options;
    options.title = std::string(docTitle.ToUTF8().data());
    options.author = "LinguaAlpaca";
    options.coverSourcePath = std::string(m_loadedImagePath.ToUTF8().data());
    options.includeCover = true;

    bool success = EpubExporter::ExportToEpub(
        mdUtf8,
        baseDir,
        std::string(savePath.ToUTF8().data()),
        options,
        std::string(preRenderedXhtml.ToUTF8().data())
    );

    if (success) {
        int res = wxMessageBox(TR_FMT("ocr.export.epub_success_msg", savePath), TR("ocr.export.success_title"), wxYES_NO | wxICON_INFORMATION, this);
        if (res == wxYES) {
            wxLaunchDefaultApplication(savePath);
        }
    } else {
        wxMessageBox(TR("ocr.export.epub_failed_msg"), TR("common.error"), wxOK | wxICON_ERROR, this);
    }
}

bool OcrView::PasteImageFromClipboard() {
    if (m_currentState == OcrTaskState::Recognizing)
        return false;

    wxImage img;
    wxString fileName;
    wxString filePath;

    if (ClipboardHelper::GetClipboardImage(img, &fileName, &filePath)) {
        // 防御性校验：如果剪贴板未能成功保存为真实文件路径，兜底落盘为临时图片文件
        if (filePath.IsEmpty() || !wxFileExists(filePath)) {
            wxString tempDir = wxStandardPaths::Get().GetTempDir() + wxFileName::GetPathSeparator() + "LinguaAlpaca";
            if (!wxDirExists(tempDir)) {
                wxFileName::Mkdir(tempDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);
            }
            static std::atomic<uint64_t> s_ocrClipCounter{0};
            wxString timeStr = wxDateTime::Now().Format("%Y%m%d_%H%M%S");
            wxString tempPath = tempDir + wxFileName::GetPathSeparator() + wxString::Format("clipboard_%s_%llu.png", timeStr, ++s_ocrClipCounter);
            if (img.SaveFile(tempPath, wxBITMAP_TYPE_PNG)) {
                filePath = tempPath;
                if (fileName.IsEmpty() || fileName == L"剪贴板截图.png" || fileName == L"[剪贴板截图]") {
                    fileName = wxFileName(tempPath).GetFullName();
                }
            }
        }

        ClearPageCache();
        m_cachedDisplayBmp = wxNullBitmap;
        m_pdfDebounceTimer.Stop();
        PdfHelper::ClearCache();

        m_loadedImagePath = filePath;
        m_imageFileName = fileName;
        m_loadedImage = img;
        m_isPdfDoc = false;
        m_pdfTotalPages = 1;
        m_pdfCurrentPage = 0;
        if (m_fastTextModeCheck) {
            m_fastTextModeCheck->SetValue(false);
            m_fastTextModeCheck->Disable();
        }

        if (!filePath.IsEmpty()) {
            wxFileName docFn(filePath);
            m_lastOutputDir = docFn.GetPath() + wxFileName::GetPathSeparator() + docFn.GetName();
        }

        if (m_progressPanel) {
            m_progressPanel->SetIdle(TR("ocr.progress.image_ready"));
        }
        if (m_recognizeBtn) {
            m_recognizeBtn->SetLabel(TR("ocr.btn.start"));
        }

        UpdateDropzoneUI();
        return true;
    }

    return false;
}

void OcrView::ShowDropzoneContextMenu(const wxPoint& pos) {
    if (m_currentState == OcrTaskState::Recognizing)
        return;

    wxMenu menu;
#ifdef __APPLE__
    menu.Append(1001, TR("ocr.ctx.paste_mac"));
#else
    menu.Append(1001, TR("ocr.ctx.paste_win"));
#endif
    menu.Append(1002, TR("ocr.ctx.select_local"));
    if (m_loadedImage.IsOk()) {
        menu.AppendSeparator();
        menu.Append(1003, TR("ocr.ctx.preview"));
        menu.Append(1004, TR("ocr.ctx.clear"));
    }

    menu.Bind(wxEVT_MENU, [this](wxCommandEvent& e) {
        switch (e.GetId()) {
        case 1001:
            if (!PasteImageFromClipboard()) {
#ifdef __APPLE__
                wxMessageBox(TR("ocr.msg.clipboard_empty_mac"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
#else
                wxMessageBox(TR("ocr.msg.clipboard_empty_win"),
                             TR("common.tip"), wxOK | wxICON_INFORMATION, this);
#endif
            }
            break;
        case 1002:
            OpenImageDialog();
            break;
        case 1003:
            OpenImagePreview();
            break;
        case 1004:
            ClearPageCache();
            m_cachedDisplayBmp = wxNullBitmap;
            m_pdfDebounceTimer.Stop();
            PdfHelper::ClearCache();
            m_loadedImagePath.Clear();
            m_imageFileName.Clear();
            m_loadedImage.Destroy();
            m_isPdfDoc = false;
            m_pdfTotalPages = 0;
            m_pdfCurrentPage = 0;
            m_pdfSliderTrackRect = wxRect();
            m_pdfSliderThumbRect = wxRect();
            m_isDraggingPdfSlider = false;
            m_isHoveringPdfSlider = false;
            m_resumeFromPage = 0;
            m_resumeInitialMarkdown.clear();
            m_resumeInitialJson.clear();
            if (m_recognizeBtn) {
                m_recognizeBtn->SetLabel(TR("ocr.btn.start"));
            }
            if (m_progressPanel) {
                m_progressPanel->Reset();
            }
            UpdateDropzoneUI();
            break;
        }
    });

    m_dropzonePanel->PopupMenu(&menu, pos);
}

void OcrView::UpdateDropzoneUI() {
    bool hasImage = m_loadedImage.IsOk();

    if (hasImage) {
        if (m_uploadIconBmp)
            m_uploadIconBmp->Hide();
        if (m_dropTextPrimary)
            m_dropTextPrimary->Hide();
        if (m_dropTextSecondary)
            m_dropTextSecondary->Hide();
    } else {
        if (m_uploadIconBmp)
            m_uploadIconBmp->Show();
        if (m_dropTextPrimary)
            m_dropTextPrimary->Show();
        if (m_dropTextSecondary)
            m_dropTextSecondary->Show();
    }

    m_isDropzoneHovered = false;
    m_hoveredAction = DropzoneHoverAction::None;

    if (m_dropzonePanel) {
        m_dropzonePanel->Layout();
        m_dropzonePanel->Refresh();
    }
}

void OcrView::SetState(OcrTaskState state) {
    m_currentState = state;
    if (state == OcrTaskState::Recognizing) {
        m_recognizeBtn->Hide();
        m_stopBtn->Show();
        if (m_enableTranslateCheck) {
            m_enableTranslateCheck->Disable();
        }
        if (m_fastTextModeCheck) {
            m_fastTextModeCheck->Disable();
        }
    } else {
        m_recognizeBtn->Show();
        m_stopBtn->Hide();
        if (m_enableTranslateCheck) {
            m_enableTranslateCheck->Enable();
        }
        if (m_fastTextModeCheck) {
            m_fastTextModeCheck->Enable(!m_loadedImage.IsOk() || m_isPdfDoc);
        }
    }
    if (m_dropzonePanel) {
        m_dropzonePanel->Refresh();
    }
    GetSizer()->Layout();
}

void OcrView::OnRecognizeClicked(wxCommandEvent& WXUNUSED(event)) {
    if (m_currentState != OcrTaskState::Idle)
        return;

    if (!m_loadedImage.IsOk()) {
        wxMessageBox(TR("ocr.msg.upload_first"), TR("common.tip"), wxOK | wxICON_INFORMATION, this);
        return;
    }

    if (!m_modelManager) {
        wxMessageBox(TR("ocr.msg.manager_uninit"), TR("common.error"), wxOK | wxICON_ERROR, this);
        return;
    }

    // 双重防御保护：确保 m_loadedImagePath 在磁盘上切实存在
    if (m_loadedImagePath.IsEmpty() || !wxFileExists(m_loadedImagePath)) {
        wxString tempDir = wxStandardPaths::Get().GetTempDir() + wxFileName::GetPathSeparator() + "LinguaAlpaca";
        if (!wxDirExists(tempDir)) {
            wxFileName::Mkdir(tempDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);
        }
        static std::atomic<uint64_t> s_runClipCounter{0};
        wxString timeStr = wxDateTime::Now().Format("%Y%m%d_%H%M%S");
        wxString tempPath = tempDir + wxFileName::GetPathSeparator() + wxString::Format("clipboard_%s_%llu.png", timeStr, ++s_runClipCounter);
        if (m_loadedImage.SaveFile(tempPath, wxBITMAP_TYPE_PNG)) {
            m_loadedImagePath = tempPath;
            if (m_imageFileName.IsEmpty() || m_imageFileName == L"剪贴板截图.png" || m_imageFileName == L"[剪贴板截图]") {
                m_imageFileName = wxFileName(tempPath).GetFullName();
            }
            wxFileName docFn(tempPath);
            m_lastOutputDir = docFn.GetPath() + wxFileName::GetPathSeparator() + docFn.GetName();
        } else {
            wxMessageBox(TR("ocr.msg.temp_save_failed"), TR("common.error"), wxOK | wxICON_ERROR, this);
            return;
        }
    }

    WinTtsHelper::GetInstance().Stop();
    DoExecuteDocumentPipeline(m_loadedImagePath.ToUTF8().data());
}

void OcrView::DoExecuteDocumentPipeline(const std::string& docPath) {
    if (!m_modelManager) {
        SetState(OcrTaskState::Idle);
        return;
    }

    WinTtsHelper::GetInstance().Stop();
    m_lastRenderTimestamp = 0;
    m_lastRenderedPage = -1;
    m_lastRenderedMarkdown = (m_resumeFromPage > 0) ? m_resumeInitialMarkdown : "";

    // 仅在非断点续传时清空结果卡片与重置计数
    if (m_resumeFromPage <= 0) {
        if (m_resultCard) {
            m_resultCard->Clear();
            m_resultCard->SetCharacterCount(0);
        }
        m_lastMarkdownResult.Clear();
        m_lastJsonResult.Clear();
    }

    if (m_openFolderBtn) {
        m_openFolderBtn->Hide();
        if (GetSizer())
            GetSizer()->Layout();
    }

    bool enableTranslate = m_enableTranslateCheck ? m_enableTranslateCheck->GetValue() : false;
    bool fastTextMode = (m_isPdfDoc && m_fastTextModeCheck) ? m_fastTextModeCheck->GetValue() : false;

    if (m_progressPanel) {
        if (m_resumeFromPage > 0) {
            m_progressPanel->SetStarting(TR_FMT(enableTranslate ? "ocr.pipeline.resuming_bilingual" : "ocr.pipeline.resuming", m_resumeFromPage + 1));
        } else if (fastTextMode) {
            m_progressPanel->SetStarting(TR(enableTranslate ? "ocr.pipeline.starting_fast_bilingual" : "ocr.pipeline.starting_fast"));
        } else {
            m_progressPanel->SetStarting(TR(enableTranslate ? "ocr.pipeline.starting_ocr_bilingual" : "ocr.pipeline.starting_ocr"));
        }
    }

    SetState(OcrTaskState::Recognizing);

    int totalPages = m_pdfTotalPages > 0 ? m_pdfTotalPages : 1;

    // Helper: 真正启动 Pipeline 执行
    auto launchPipeline = [this, docPath, enableTranslate, fastTextMode, totalPages]() {
        wxFileName fn(wxString::FromUTF8(docPath));
        wxString outDirWx = fn.GetPath() + wxFileName::GetPathSeparator() + fn.GetName();
        std::string outDir = outDirWx.ToUTF8().data();
        m_lastOutputDir = outDirWx;

        auto pipeline = m_modelManager->GetDocumentPipeline();
        if (!pipeline) {
            SetState(OcrTaskState::Idle);
            if (m_progressPanel) {
                m_progressPanel->SetError(TR("ocr.err.pipeline_not_ready"));
            }
            return;
        }

        DocProgressCallback onProgress = BindUi([this](int curPage, int totalPages, std::string stageDesc, std::string currentMd) {
            int displayPage = curPage + 1;
            int percent = 0;
            const bool isRasterizing = (stageDesc.find("光栅化") != std::string::npos || stageDesc.find("Rasteriz") != std::string::npos);
            const bool isLayout = (stageDesc.find("版面分析") != std::string::npos || stageDesc.find("layout") != std::string::npos || stageDesc.find("Layout") != std::string::npos);
            const bool isFastText = (stageDesc.find("极速文本提取") != std::string::npos || stageDesc.find("Fast text") != std::string::npos);
            const bool isOcr = (stageDesc.find("识别") != std::string::npos || stageDesc.find("Recogniz") != std::string::npos || stageDesc.find("recognition") != std::string::npos);

            if (totalPages <= 1) {
                // 单页图像模式
                if (isRasterizing)
                    percent = 15;
                else if (isLayout)
                    percent = 35;
                else if (isFastText)
                    percent = 80;
                else if (isOcr) {
                    int elIdx = 0, elTotal = 0;
                    const char* s = strchr(stageDesc.c_str(), '(');
                    if (s && sscanf(s, "(%d/%d)", &elIdx, &elTotal) == 2 && elTotal > 0) {
                        percent = 35 + static_cast<int>(55.0 * elIdx / elTotal);
                    } else {
                        percent = 60;
                    }
                } else {
                    percent = 85;
                }
            } else {
                // 多页 PDF 模式
                double pageFraction = 0.2;
                if (isRasterizing)
                    pageFraction = 0.1;
                else if (isLayout)
                    pageFraction = 0.35;
                else if (isFastText)
                    pageFraction = 0.85;
                else if (isOcr) {
                    int elIdx = 0, elTotal = 0;
                    const char* s = strchr(stageDesc.c_str(), '(');
                    if (s && sscanf(s, "(%d/%d)", &elIdx, &elTotal) == 2 && elTotal > 0) {
                        pageFraction = 0.35 + 0.6 * elIdx / elTotal;
                    } else {
                        pageFraction = 0.6;
                    }
                } else {
                    pageFraction = 0.9;
                }
                percent = (std::clamp)(static_cast<int>(((curPage + pageFraction) / totalPages) * 100.0), 1, 99);
            }

            // 1. 更新独立进度组件
            if (m_progressPanel) {
                m_progressPanel->SetProgress(displayPage, totalPages, percent, wxString::FromUTF8(stageDesc));
            }

            // 2. 接收 Markdown 结果并进行智能平滑节流
            auto now = std::chrono::steady_clock::now();
            uint64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
            bool isPageDone = (stageDesc.find("页解析完成") != std::string::npos || stageDesc.find("parsed") != std::string::npos);
            bool isTextModified = (!currentMd.empty() && currentMd != m_lastRenderedMarkdown);
            bool shouldRender = false;

            if (isTextModified) {
                if (totalPages <= 1) {
                    if (isPageDone || (nowMs - m_lastRenderTimestamp >= 1200)) {
                        shouldRender = true;
                    }
                } else {
                    if (isPageDone) {
                        shouldRender = true;
                    } else if (currentMd.size() < 12000 && (nowMs - m_lastRenderTimestamp >= 3000)) {
                        shouldRender = true;
                    }
                }
            }

            m_lastMarkdownResult = wxString::FromUTF8(currentMd);

            if (m_resultCard) {
                if (shouldRender) {
                    m_lastRenderTimestamp = nowMs;
                    m_lastRenderedPage = curPage;
                    m_lastRenderedMarkdown = currentMd;
                    m_resultCard->SetMarkdown(currentMd, std::string(m_lastOutputDir.ToUTF8().data()), true);
                }
            }
        });

        DocCompleteCallback onComplete = BindUi([this, enableTranslate](bool success, std::string fullMd, std::string jsonStructured, std::string error) {
            SetState(OcrTaskState::Idle);
            if (success) {
                m_resumeFromPage = 0;
                m_resumeInitialMarkdown.clear();
                m_resumeInitialJson.clear();
                m_lastRenderedMarkdown = fullMd;
                m_lastMarkdownResult = wxString::FromUTF8(fullMd);
                m_lastJsonResult = wxString::FromUTF8(jsonStructured);
                if (m_resultCard) {
                    m_resultCard->SetMarkdown(fullMd, std::string(m_lastOutputDir.ToUTF8().data()), true);
                    m_resultCard->SetCharacterCount(fullMd.size());
                }
                if (m_progressPanel) {
                    m_progressPanel->SetCompleted(m_pdfTotalPages > 0 ? m_pdfTotalPages : 1, m_lastOutputDir);
                }
                if (m_openFolderBtn) {
                    m_openFolderBtn->Show();
                    if (GetSizer())
                        GetSizer()->Layout();
                }
                if (m_recognizeBtn) {
                    m_recognizeBtn->SetLabel(TR("ocr.btn.restart"));
                }
                wxMessageBox(TR_FMT("ocr.msg.complete_body", enableTranslate ? TR("ocr.msg.complete_bilingual_suffix") : wxString(), m_lastOutputDir,
                                    enableTranslate ? TR("ocr.msg.complete_bilingual_note") : wxString()),
                             TR("ocr.msg.complete_title"), wxOK | wxICON_INFORMATION, this);
            } else {
                // 中断或失败状态完全由独立进度组件展示，彻底避免冲掉 m_resultCard 识别结果
                m_lastRenderedMarkdown = fullMd;
                m_lastMarkdownResult = wxString::FromUTF8(fullMd);
                m_lastJsonResult = wxString::FromUTF8(jsonStructured);
                if (m_resultCard) {
                    m_resultCard->SetMarkdown(fullMd, std::string(m_lastOutputDir.ToUTF8().data()), true);
                    m_resultCard->SetCharacterCount(fullMd.size());
                }
                if (m_openFolderBtn) {
                    m_openFolderBtn->Show();
                    if (GetSizer())
                        GetSizer()->Layout();
                }

                int targetPage = 0;
                int fullyDone = 0;
                try {
                    if (!jsonStructured.empty()) {
                        auto j = nlohmann::json::parse(jsonStructured);
                        int comp = j.value("completed_pages", 0);
                        int lastPIdx = 0;
                        bool lastPComp = true;
                        if (j.contains("pages") && j["pages"].is_array() && !j["pages"].empty()) {
                            lastPIdx = j["pages"].back().value("page_index", static_cast<int>(j["pages"].size()));
                            lastPComp = j["pages"].back().value("is_page_completed", true);
                        }
                        if (j.contains("last_interrupted_page")) {
                            targetPage = j.value("last_interrupted_page", 0);
                        } else if (!lastPComp && lastPIdx > 0) {
                            targetPage = lastPIdx;
                        } else {
                            targetPage = (std::max)(lastPIdx, comp);
                        }
                        fullyDone = (std::max)(0, targetPage - 1);
                    }
                } catch (...) {
                }

                int total = m_pdfTotalPages > 0 ? m_pdfTotalPages : 1;
                if (targetPage > 0 && targetPage <= total) {
                    m_resumeFromPage = fullyDone;
                    m_resumeInitialMarkdown = fullMd;
                    m_resumeInitialJson = jsonStructured;
                    if (m_recognizeBtn) {
                        m_recognizeBtn->SetLabel(TR_FMT("ocr.btn.resume", targetPage, total));
                    }
                    if (GetSizer()) {
                        GetSizer()->Layout();
                    }
                }

                if (error == "用户已取消解析" || error == TR_STD("pipeline.cancelled")) {
                    if (m_progressPanel) {
                        m_progressPanel->SetCancelled(fullyDone > 0 ? fullyDone : (m_pdfCurrentPage + 1), total, TR("ocr.msg.user_cancelled"));
                    }
                } else {
                    if (m_progressPanel) {
                        m_progressPanel->SetError(TR_FMT("ocr.err.interrupted", error));
                    }
                }
            }
        });

        pipeline->StartParseAsync(docPath, outDir, enableTranslate, onProgress, onComplete, m_resumeFromPage, m_resumeInitialMarkdown, m_resumeInitialJson, fastTextMode);
    };

    // Helper: 按需准备翻译模型并启动流水线
    auto ensureTranslationAndLaunch = [this, totalPages, enableTranslate, launchPipeline]() {
        if (enableTranslate) {
            m_modelManager->EnsureModelAsync(TargetModelType::Translation, BindUi([this, totalPages](const std::string& statusMsg) {
                                                 if (m_progressPanel) {
                                                     m_progressPanel->SetProgress(0, totalPages, 12, TR_FMT("ocr.pipeline.prep_trans", statusMsg));
                                                 }
                                             }),
                                             BindUi([this, launchPipeline](bool transOk, const ServerStatusInfo& transInfo) { launchPipeline(); }));
        } else {
            launchPipeline();
        }
    };

    // 1. 先确保版面分析模型装载就绪 (若未配置则优雅降级为单阶段全页识别)
    m_modelManager->EnsureModelAsync(TargetModelType::DocLayout, BindUi([this, totalPages](const std::string& statusMsg) {
                                         if (m_progressPanel) {
                                             m_progressPanel->SetProgress(0, totalPages, 3, TR_FMT("ocr.pipeline.prep_layout", statusMsg));
                                         }
                                     }),
                                     BindUi([this, totalPages, fastTextMode, ensureTranslationAndLaunch](bool layoutOk, const ServerStatusInfo& layoutInfo) {
                                         // 若开启了 PDF 纯文本极速模式，无需在启动前强制等待装载庞大的 OCR 视觉模型；
                                         // 流水线在遇到公式/表格或扫描页时会自动按需唤醒 OCR 服务
                                         if (fastTextMode) {
                                             ensureTranslationAndLaunch();
                                             return;
                                         }

                                         // 2. 标准模式：继续确保 OCR 视觉模型服务就绪 (PaddleOCR-VL via llama.cpp)
                                         m_modelManager->EnsureModelAsync(TargetModelType::Ocr, BindUi([this, layoutOk, totalPages](const std::string& statusMsg) {
                                                                              if (m_progressPanel) {
                                                                                  m_progressPanel->SetProgress(
                                                                                      0, totalPages, 8,
                                                                                      TR_FMT(layoutOk ? "ocr.pipeline.prep_ocr_two_stage" : "ocr.pipeline.prep_ocr_single_stage", statusMsg));
                                                                              }
                                                                              UpdateStatusBadge();
                                                                          }),
                                                                          BindUi([this, ensureTranslationAndLaunch](bool ocrOk, const ServerStatusInfo& ocrInfo) {
                                                                              if (!ocrOk) {
                                                                                  SetState(OcrTaskState::Idle);
                                                                                  if (m_progressPanel) {
                                                                                      m_progressPanel->SetError(TR_FMT("ocr.err.model_not_ready", ocrInfo.message));
                                                                                  }
                                                                                  UpdateStatusBadge();
                                                                                  return;
                                                                              }
                                                                              ensureTranslationAndLaunch();
                                                                          }));
                                     }));
}

void OcrView::OnStopClicked(wxCommandEvent& WXUNUSED(event)) {
    if (m_modelManager) {
        auto pipeline = m_modelManager->GetDocumentPipeline();
        if (pipeline) {
            pipeline->Cancel();
        }
        m_modelManager->CancelInference();
    }
    WinTtsHelper::GetInstance().Stop();
    SetState(OcrTaskState::Idle);
    if (m_progressPanel) {
        m_progressPanel->SetCancelled(m_pdfCurrentPage + 1, m_pdfTotalPages, TR("ocr.msg.stopped"));
    }
}
} // namespace LinguaAlpaca::UI
