#pragma execution_character_set("utf-8")
#include "SubtitleOverlayFrame.hpp"

#include "core/I18n.hpp"
#include "../theme/AppIcons.hpp"
#include "../theme/IconManager.hpp"
#include "../theme/Theme.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <wx/dcbuffer.h>
#include <wx/display.h>
#include <wx/graphics.h>

#ifdef __APPLE__
#import <Cocoa/Cocoa.h>
#elif defined(__WXMSW__)
#include <wx/msw/wrapgdip.h>
#endif

namespace LinguaAlpaca::UI {

SubtitleOverlayFrame::SubtitleOverlayFrame(std::shared_ptr<ModelManager> modelManager, wxWindow* parent)
    : wxFrame(parent, wxID_ANY, "", wxDefaultPosition, dip(760, 108),
              wxFRAME_NO_TASKBAR | wxSTAY_ON_TOP | wxBORDER_NONE)
    , m_modelManager(std::move(modelManager)) {
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetClientSize(dip(760, 108));

    LoadInitialPrefs();
    SetupPlatformWindow();
    PositionAtBottomCenter();
    UpdateToolbarLayout();

    if (m_modelManager) {
        m_subtitleService = m_modelManager->GetLiveSubtitleService();
    }

    if (m_subtitleService) {
        m_isRunning = m_subtitleService->IsRunning();
        m_subListenerId = m_subtitleService->AddSubtitleListener(
            BindUi([this](const SubtitleSegment& seg) {
                HandleSegment(seg);
            }));
        m_stateListenerId = m_subtitleService->AddStateListener(
            BindUi([this](bool running, const std::string&) {
                m_isRunning = running;
                if (!running) {
                    m_silenceTimer.Stop();
                    ClearPendingSlot();
                    m_activeSegmentId = 0;
                    m_activeFinalTime = {};
                    m_activeFinalReadyTime = {};
                    m_activeTranslationSkipped = false;
                }
                if (IsShown()) {
                    RequestRedraw();
                }
            }));
    }

    m_langCallbackId = I18nManager::GetInstance().AddLanguageChangedCallback([this](const std::string&) {
        if (IsShown()) {
            RequestRedraw();
        }
    });

    m_silenceTimer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        ClearPendingSlot();
        m_sourceText.clear();
        m_translatedText.clear();
        m_isDraft = false;
        m_activeTranslationSkipped = false;
        m_activeFinalTime = {};
        m_activeFinalReadyTime = {};
        if (IsShown()) {
            UpdateDynamicHeight();
            RequestRedraw();
        }
    });

    m_dwellTimer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
        if (m_pending.hasData) {
            PromotePendingToActive();
        }
    });

    Bind(wxEVT_PAINT, &SubtitleOverlayFrame::OnPaint, this);
    Bind(wxEVT_LEFT_DOWN, &SubtitleOverlayFrame::OnLeftDown, this);
    Bind(wxEVT_LEFT_UP, &SubtitleOverlayFrame::OnLeftUp, this);
    Bind(wxEVT_MOTION, &SubtitleOverlayFrame::OnMouseMove, this);
    Bind(wxEVT_ENTER_WINDOW, &SubtitleOverlayFrame::OnMouseEnter, this);
    Bind(wxEVT_LEAVE_WINDOW, &SubtitleOverlayFrame::OnMouseLeave, this);
    Bind(wxEVT_MOUSE_CAPTURE_LOST, &SubtitleOverlayFrame::OnMouseCaptureLost, this);
    Bind(wxEVT_SIZE, &SubtitleOverlayFrame::OnSize, this);
}

SubtitleOverlayFrame::~SubtitleOverlayFrame() {
    if (m_silenceTimer.IsRunning()) {
        m_silenceTimer.Stop();
    }
    if (m_dwellTimer.IsRunning()) {
        m_dwellTimer.Stop();
    }
    if (m_langCallbackId != 0) {
        I18nManager::GetInstance().RemoveLanguageChangedCallback(m_langCallbackId);
        m_langCallbackId = 0;
    }
    if (m_subtitleService) {
        if (m_subListenerId != 0) m_subtitleService->RemoveSubtitleListener(m_subListenerId);
        if (m_stateListenerId != 0) m_subtitleService->RemoveStateListener(m_stateListenerId);
    }
}

void SubtitleOverlayFrame::LoadInitialPrefs() {
    if (!m_modelManager || !m_modelManager->GetConfigManager()) return;
    auto cfg = m_modelManager->GetConfigManager()->GetConfig();
    m_bilingual = cfg.subtitleBilingual;
    m_fontSize = std::clamp(cfg.subtitleFontSize, 12, 36);
    m_opacityPercent = std::clamp(cfg.subtitleOpacity, 40, 100);
    m_clickThrough = cfg.subtitleClickThrough;
}

void SubtitleOverlayFrame::SetupPlatformWindow() {
#ifdef __APPLE__
    NSView* nsview = (NSView*)GetHandle();
    if (nsview) {
        NSWindow* nswin = [nsview window];
        if (nswin) {
            // 使用最高浮动层级（高于普通窗口、画中画及全屏视频），防止被其他应用遮挡
            [nswin setLevel:NSScreenSaverWindowLevel];
            [nswin setCollectionBehavior:NSWindowCollectionBehaviorCanJoinAllSpaces |
                                         NSWindowCollectionBehaviorFullScreenAuxiliary |
                                         NSWindowCollectionBehaviorStationary |
                                         NSWindowCollectionBehaviorIgnoresCycle];
            [nswin setHidesOnDeactivate:NO];
            [nswin setCanHide:NO];
            [nswin setOpaque:NO];
            [nswin setBackgroundColor:[NSColor clearColor]];
            [nswin setHasShadow:YES];
        }
    }
#elif defined(__WXMSW__)
    HWND hwnd = (HWND)GetHWND();
    if (hwnd) {
        LONG_PTR exStyle = ::GetWindowLongPtr(hwnd, GWL_EXSTYLE);
        exStyle |= (WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE);
        ::SetWindowLongPtr(hwnd, GWL_EXSTYLE, exStyle);
        ::SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
#endif
    ApplyPlatformOpacity(m_opacityPercent);
    ApplyPlatformClickThrough(m_clickThrough);
}

void SubtitleOverlayFrame::ApplyPlatformClickThrough(bool locked) {
#ifdef __APPLE__
    NSView* nsview = (NSView*)GetHandle();
    if (nsview) {
        NSWindow* nswin = [nsview window];
        if (nswin) {
            [nswin setIgnoresMouseEvents:(locked ? YES : NO)];
        }
    }
#elif defined(__WXMSW__)
    HWND hwnd = (HWND)GetHWND();
    if (hwnd) {
        LONG_PTR exStyle = ::GetWindowLongPtr(hwnd, GWL_EXSTYLE);
        exStyle |= WS_EX_LAYERED;
        if (locked) {
            exStyle |= WS_EX_TRANSPARENT;
        } else {
            exStyle &= ~WS_EX_TRANSPARENT;
        }
        ::SetWindowLongPtr(hwnd, GWL_EXSTYLE, exStyle);
    }
#else
    (void)locked;
#endif
}

void SubtitleOverlayFrame::ApplyPlatformOpacity(int opacityPercent) {
    m_opacityPercent = std::clamp(opacityPercent, 40, 100);
    // Windows 与 macOS 统一通过逐像素 Alpha 背景色 (bgAlpha) 控制窗体通透度，
    // 保持字幕文字 100% 实色清晰；不调用 SetTransparent 避免与 UpdateLayeredWindow 冲突
    if (IsShown()) {
        RequestRedraw();
    }
}

void SubtitleOverlayFrame::PositionAtBottomCenter() {
    wxDisplay display(0u);
    wxRect workArea = display.GetClientArea();
    wxSize sz = GetSize();
    int x = workArea.x + (workArea.width - sz.x) / 2;
    int y = workArea.y + workArea.height - sz.y - 48_dip;
    if (y < workArea.y + 10_dip) y = workArea.y + 10_dip;
    SetPosition(wxPoint(x, y));
}

bool SubtitleOverlayFrame::Show(bool show) {
    if (show && !m_hasCustomPos) {
        PositionAtBottomCenter();
    }
    bool res = wxFrame::Show(show);
    if (show) {
        SetupPlatformWindow();
        UpdateDynamicHeight();
#ifdef __APPLE__
        NSView* nsview = (NSView*)GetHandle();
        if (nsview && [nsview window]) {
            // orderFrontRegardless 在不抢占其他应用焦点的前提下强制置顶显示
            [[nsview window] orderFrontRegardless];
        }
#elif defined(__WXMSW__)
        HWND hwnd = (HWND)GetHWND();
        if (hwnd) {
            ::SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
#else
        Raise();
#endif
        RequestRedraw();
    } else {
        m_isHovered = false;
        m_hoveredAction = ToolbarAction::None;
        if (m_silenceTimer.IsRunning()) {
            m_silenceTimer.Stop();
        }
        ClearPendingSlot();
    }
    if (m_onVisibilityChanged) {
        m_onVisibilityChanged(show);
    }
    return res;
}

void SubtitleOverlayFrame::ToggleVisibility() {
    Show(!IsShown());
}

void SubtitleOverlayFrame::ApplyDisplayConfig(bool bilingual, int fontSize, int opacityPercent, bool clickThrough) {
    m_bilingual = bilingual;
    m_fontSize = std::clamp(fontSize, 12, 36);
    ApplyPlatformOpacity(opacityPercent);
    SetClickThrough(clickThrough);
    UpdateDynamicHeight();
    if (IsShown()) {
        RequestRedraw();
    }
}

void SubtitleOverlayFrame::SetClickThrough(bool locked) {
    m_clickThrough = locked;
    if (locked) {
        m_isHovered = false;
        m_hoveredAction = ToolbarAction::None;
    }
    ApplyPlatformClickThrough(locked);
    if (IsShown()) {
        RequestRedraw();
    }
}

void SubtitleOverlayFrame::ClearPendingSlot() {
    if (m_dwellTimer.IsRunning()) {
        m_dwellTimer.Stop();
    }
    m_pending = {};
}

void SubtitleOverlayFrame::PromotePendingToActive() {
    if (m_dwellTimer.IsRunning()) {
        m_dwellTimer.Stop();
    }
    if (!m_pending.hasData) {
        return;
    }

    auto now = std::chrono::steady_clock::now();
    m_activeSegmentId = m_pending.segId;
    m_sourceText = m_pending.sourceText;
    m_translatedText = m_pending.translatedText;
    m_isDraft = !m_pending.isFinal;
    m_activeTranslationSkipped = m_pending.translationSkipped;
    m_activeFinalTime = m_pending.isFinal ? now : std::chrono::steady_clock::time_point{};
    bool ready = m_pending.isFinal &&
                 (!m_bilingual || m_pending.translationSkipped || !m_pending.translatedText.IsEmpty());
    m_activeFinalReadyTime = ready ? now : std::chrono::steady_clock::time_point{};
    m_pending = {};

    if (IsShown()) {
        m_silenceTimer.StartOnce(6000);
        UpdateDynamicHeight();
        RequestRedraw();
    }
}

int64_t SubtitleOverlayFrame::ComputeAdaptiveDwellMs() const {
    const wxString& primary = (m_bilingual && !m_translatedText.IsEmpty()) ? m_translatedText : m_sourceText;
    double readingUnits = 0.0;
    for (wxUniChar ch : primary) {
        if (ch.GetValue() > 0x7F) {
            readingUnits += 1.0; // 中/日/韩等表意字符按 1 阅读单位计
        } else if (ch != ' ' && ch != '\t' && ch != '\n') {
            readingUnits += 0.45; // 英文按约 2.2 字符折合 1 阅读单位
        }
    }
    int64_t ms = 600 + static_cast<int64_t>(std::llround(readingUnits * 45.0));
    return std::clamp<int64_t>(ms, 750, 1800);
}

void SubtitleOverlayFrame::HandleSegment(const SubtitleSegment& seg) {
    constexpr int64_t kMinDwellReadySwapMs = 550;   // 当新句也已定稿且译文就绪时的最小保底逗留
    constexpr int64_t kWaitActiveTransMs = 800;     // 上一句刚定稿等待译文到达的短保护窗
    constexpr int64_t kPendingTransGraceMs = 300;   // 双语模式下等待新句首段译文的短暂缓冲，避免译文区闪白

    // 严格忽略早于当前展示句 ID 的过期帧，防止历史旧句回闪
    if (seg.id < m_activeSegmentId) {
        return;
    }

    auto now = std::chrono::steady_clock::now();

    // 1. 同句原地更新（即使 m_pending 已有新句蓄力，依然允许当前定稿补全刚到达的译文）
    if (seg.id == m_activeSegmentId) {
        if (!seg.sourceText.empty()) {
            m_sourceText = wxString::FromUTF8(seg.sourceText);
        }
        if (!seg.translatedText.empty()) {
            m_translatedText = wxString::FromUTF8(seg.translatedText);
        }
        if (seg.isFinal) {
            if (m_isDraft || m_activeFinalTime == std::chrono::steady_clock::time_point{}) {
                m_activeFinalTime = now;
            }
            m_isDraft = false;
        }
        m_activeTranslationSkipped = seg.translationSkipped;
        bool activeNowReady = !m_isDraft &&
                              (!m_bilingual || m_activeTranslationSkipped || !m_translatedText.IsEmpty());
        if (activeNowReady && m_activeFinalReadyTime == std::chrono::steady_clock::time_point{}) {
            m_activeFinalReadyTime = now;
        }

        if (IsShown()) {
            m_silenceTimer.StartOnce(6000);
            // 流式译文中间帧禁止窗口收缩，彻底消除重译过程中的上下抽动
            UpdateDynamicHeight(!seg.isTranslationPartial);
            RequestRedraw();
        }
        return;
    }

    // 2. 新句到来 (seg.id > m_activeSegmentId)：先合入 Pending 预备槽
    if (m_pending.hasData && m_pending.segId == seg.id) {
        if (!seg.sourceText.empty()) {
            m_pending.sourceText = wxString::FromUTF8(seg.sourceText);
        }
        if (!seg.translatedText.empty()) {
            m_pending.translatedText = wxString::FromUTF8(seg.translatedText);
        }
        if (seg.isFinal) {
            m_pending.isFinal = true;
        }
        m_pending.translationSkipped = seg.translationSkipped;
    } else if (!m_pending.hasData || seg.id > m_pending.segId) {
        m_pending.hasData = true;
        m_pending.segId = seg.id;
        m_pending.sourceText = wxString::FromUTF8(seg.sourceText);
        m_pending.translatedText = wxString::FromUTF8(seg.translatedText);
        m_pending.isFinal = seg.isFinal;
        m_pending.translationSkipped = seg.translationSkipped;
        m_pending.firstSeenTime = now;
    } else {
        return;
    }

    // 3. 判定 Active 槽是否处于自适应 Min-Dwell 最小逗留保护期
    bool activeInDwell = false;
    int64_t dwellElapsedMs = 0;
    int64_t dwellTargetMs = ComputeAdaptiveDwellMs();

    if (m_activeSegmentId != 0 && !m_isDraft) {
        if (m_activeFinalReadyTime != std::chrono::steady_clock::time_point{}) {
            dwellElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_activeFinalReadyTime).count();
            activeInDwell = (dwellElapsedMs < dwellTargetMs);
        } else if (m_bilingual && !m_activeTranslationSkipped &&
                   m_activeFinalTime != std::chrono::steady_clock::time_point{}) {
            // 上一句刚定稿、译文正在路上：短暂保护避免被新草稿抢占丢掉上一句译文
            dwellElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_activeFinalTime).count();
            dwellTargetMs = kWaitActiveTransMs;
            activeInDwell = (dwellElapsedMs < kWaitActiveTransMs);
        }
    }

    bool pendingReadySwap = m_pending.isFinal &&
                            (!m_bilingual || m_pending.translationSkipped || !m_pending.translatedText.IsEmpty());

    // 4. 若 Active 刚满逗留期但 Pending 在双语模式下尚无译文，再给 300ms 缓冲等首段译文到达
    bool waitPendingTrans = false;
    int64_t pendingGraceRemainMs = 0;
    if (!activeInDwell && m_bilingual && !m_translatedText.IsEmpty() &&
        !m_pending.isFinal && !m_pending.translationSkipped && m_pending.translatedText.IsEmpty()) {
        int64_t pendingAgeMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_pending.firstSeenTime).count();
        if (pendingAgeMs < kPendingTransGraceMs) {
            waitPendingTrans = true;
            pendingGraceRemainMs = kPendingTransGraceMs - pendingAgeMs;
        }
    }

    if ((!activeInDwell && !waitPendingTrans) || (pendingReadySwap && dwellElapsedMs >= kMinDwellReadySwapMs)) {
        PromotePendingToActive();
    } else if (IsShown() && !m_dwellTimer.IsRunning()) {
        int64_t remainMs = activeInDwell ? (dwellTargetMs - dwellElapsedMs) : pendingGraceRemainMs;
        m_dwellTimer.StartOnce(static_cast<int>(std::max<int64_t>(50, remainMs)));
    }
}

void SubtitleOverlayFrame::ResolveDisplayLines(wxString& outTopText,
                                               wxString& outBottomText,
                                               bool& outHasSpeech) const {
    outTopText.clear();
    outBottomText.clear();
    bool hasSrc = !m_sourceText.IsEmpty();
    bool hasTgt = !m_translatedText.IsEmpty();
    outHasSpeech = hasSrc || hasTgt;

    if (outHasSpeech) {
        if (m_bilingual) {
            if (hasSrc) {
                outTopText = m_sourceText;
            }
            if (hasTgt && m_translatedText != m_sourceText) {
                outBottomText = m_translatedText;
            } else if (!hasSrc && hasTgt) {
                outBottomText = m_translatedText;
            }
        } else {
            // 单语模式：停止翻译，直接展示原语句
            outBottomText = hasSrc ? m_sourceText : m_translatedText;
        }
    } else {
        outBottomText = m_isRunning ? TR("subtitle.overlay.waiting") : TR("subtitle.overlay.paused");
    }
}

std::vector<wxString> SubtitleOverlayFrame::WrapTextToLines(wxGraphicsContext& gc,
                                                            const wxString& text,
                                                            double maxWidth,
                                                            size_t maxLines) {
    std::vector<wxString> lines;
    if (text.IsEmpty()) return lines;
    if (maxWidth <= 20.0) {
        lines.push_back(text);
        return lines;
    }

    auto pushWrappedParagraph = [&](const wxString& para) {
        if (para.IsEmpty()) return;
        wxString current;
        size_t i = 0;
        const size_t n = para.length();

        while (i < n) {
            wxUniChar ch = para[i];
            // 识别连续英文/数字单词，优先按词边界换行，避免英文单词被拦腰截断
            bool isAsciiWord = (ch < 128) && (std::isalnum(static_cast<unsigned char>(ch)) || ch == '\'' || ch == '-');
            wxString token;
            if (isAsciiWord) {
                size_t start = i;
                while (i < n) {
                    wxUniChar c = para[i];
                    if ((c < 128) && (std::isalnum(static_cast<unsigned char>(c)) || c == '\'' || c == '-')) {
                        ++i;
                    } else {
                        break;
                    }
                }
                token = para.Mid(start, i - start);
            } else {
                token = para.Mid(i, 1);
                ++i;
            }

            // 忽略行首前导空格
            if (current.IsEmpty() && token == L" ") {
                continue;
            }

            wxString candidate = current + token;
            double w = 0, h = 0;
            gc.GetTextExtent(candidate, &w, &h);
            if (w <= maxWidth) {
                current = candidate;
            } else if (!current.IsEmpty()) {
                lines.push_back(current.Trim(true));
                current.clear();
                if (token == L" ") continue;

                // 单个超长英文词超过整行宽度时按字符拆分
                gc.GetTextExtent(token, &w, &h);
                if (w <= maxWidth) {
                    current = token;
                } else {
                    for (size_t k = 0; k < token.length(); ++k) {
                        wxString chStr = token.Mid(k, 1);
                        wxString next = current + chStr;
                        gc.GetTextExtent(next, &w, &h);
                        if (w <= maxWidth || current.IsEmpty()) {
                            current = next;
                        } else {
                            lines.push_back(current);
                            current = chStr;
                        }
                    }
                }
            } else {
                // 空行放入超长 token，按字符拆分
                for (size_t k = 0; k < token.length(); ++k) {
                    wxString chStr = token.Mid(k, 1);
                    wxString next = current + chStr;
                    gc.GetTextExtent(next, &w, &h);
                    if (w <= maxWidth || current.IsEmpty()) {
                        current = next;
                    } else {
                        lines.push_back(current);
                        current = chStr;
                    }
                }
            }
        }
        if (!current.Trim(true).IsEmpty()) {
            lines.push_back(current.Trim(true));
        }
    };

    // 支持文本中可能包含的显式换行符
    size_t start = 0;
    while (start <= text.length()) {
        int nl = text.find(L'\n', start);
        if (nl == wxNOT_FOUND) {
            pushWrappedParagraph(text.Mid(start));
            break;
        }
        pushWrappedParagraph(text.Mid(start, nl - start));
        start = static_cast<size_t>(nl) + 1;
    }

    // 超出最大显示行数时保留最新的尾部若干行，并在首行加省略号提示
    if (maxLines > 0 && lines.size() > maxLines) {
        std::vector<wxString> tail(lines.end() - static_cast<std::ptrdiff_t>(maxLines), lines.end());
        if (!tail.empty()) {
            tail[0] = L"…" + tail[0];
        }
        return tail;
    }
    return lines;
}

void SubtitleOverlayFrame::EnsureTextLayoutCache(wxGraphicsContext& gc, double maxTextW) {
    wxString topText;
    wxString bottomText;
    bool hasSpeech = false;
    ResolveDisplayLines(topText, bottomText, hasSpeech);

    if (m_cachedTopText == topText &&
        m_cachedBotText == bottomText &&
        m_cachedHasSpeech == hasSpeech &&
        m_cachedFontSize == m_fontSize &&
        std::abs(m_cachedMaxTextW - maxTextW) < 0.5) {
        return;
    }

    m_cachedTopText = topText;
    m_cachedBotText = bottomText;
    m_cachedHasSpeech = hasSpeech;
    m_cachedFontSize = m_fontSize;
    m_cachedMaxTextW = maxTextW;
    m_cachedTopLines.clear();
    m_cachedTopWidths.clear();
    m_cachedTopLineH = 0.0;
    m_cachedBotLines.clear();
    m_cachedBotWidths.clear();
    m_cachedBotLineH = 0.0;

    wxFont subFont(m_fontSize, wxFONTFAMILY_DEFAULT,
                   wxFONTSTYLE_NORMAL,
                   wxFONTWEIGHT_NORMAL,
                   false, ThemeFont::GetDefaultFamily());
    wxFont mainFont(m_fontSize, wxFONTFAMILY_DEFAULT,
                    wxFONTSTYLE_NORMAL,
                    hasSpeech ? wxFONTWEIGHT_BOLD : wxFONTWEIGHT_NORMAL,
                    false, ThemeFont::GetDefaultFamily());

    if (!topText.IsEmpty()) {
        gc.SetFont(subFont, *wxWHITE);
        m_cachedTopLines = WrapTextToLines(gc, topText, maxTextW, 2);
        double tmpW = 0.0;
        gc.GetTextExtent(L"Ag中", &tmpW, &m_cachedTopLineH);
        m_cachedTopWidths.reserve(m_cachedTopLines.size());
        for (const auto& line : m_cachedTopLines) {
            double lw = 0.0, lh = 0.0;
            gc.GetTextExtent(line, &lw, &lh);
            m_cachedTopWidths.push_back(lw);
        }
    }

    if (!bottomText.IsEmpty()) {
        gc.SetFont(mainFont, *wxWHITE);
        size_t maxBotLines = m_cachedTopLines.empty() ? 3 : 2;
        m_cachedBotLines = WrapTextToLines(gc, bottomText, maxTextW, maxBotLines);
        double tmpW = 0.0;
        gc.GetTextExtent(L"Ag中", &tmpW, &m_cachedBotLineH);
        m_cachedBotWidths.reserve(m_cachedBotLines.size());
        for (const auto& line : m_cachedBotLines) {
            double lw = 0.0, lh = 0.0;
            gc.GetTextExtent(line, &lw, &lh);
            m_cachedBotWidths.push_back(lw);
        }
    }
}

void SubtitleOverlayFrame::UpdateDynamicHeight(bool allowShrink) {
    wxSize sz = GetClientSize();
    if (sz.x <= 0) return;

    wxClientDC dc(this);
    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) return;

    double padX = 24.0_dip;
    double maxTextW = std::max(100.0, sz.x - padX * 2.0);
    double lineSpacing = 4.0_dip;
    double blockGap = 8.0_dip;

    EnsureTextLayoutCache(*gc, maxTextW);

    double totalTextH = 0.0;
    if (!m_cachedTopLines.empty()) {
        totalTextH += m_cachedTopLines.size() * m_cachedTopLineH + (m_cachedTopLines.size() - 1) * lineSpacing;
        if (!m_cachedBotLines.empty()) {
            totalTextH += blockGap;
        }
    }
    if (!m_cachedBotLines.empty()) {
        totalTextH += m_cachedBotLines.size() * m_cachedBotLineH + (m_cachedBotLines.size() - 1) * lineSpacing;
    }

    // 上下对称留白（悬停工具栏采用 Z 轴浮层叠绘，不挤占文本区高度）
    int desiredH = static_cast<int>(std::ceil(totalTextH + 36.0_dip));
    int clampedH = std::clamp(desiredH, 84_dip, 320_dip);
    if (!allowShrink && clampedH < sz.y) {
        clampedH = sz.y;
    }

    if (std::abs(sz.y - clampedH) > 4) {
        // 以底边为锚点向上平滑增高/收缩，避免字幕条冲出屏幕底部
        wxRect oldRect = GetRect();
        int newY = oldRect.y + oldRect.height - clampedH;
        int dispIdx = wxDisplay::GetFromWindow(this);
        wxDisplay display(dispIdx != wxNOT_FOUND ? static_cast<unsigned>(dispIdx) : 0u);
        wxRect workArea = display.GetClientArea();
        if (newY < workArea.y + 10_dip) {
            newY = workArea.y + 10_dip;
        }
        SetSize(oldRect.x, newY, oldRect.width, clampedH);
        UpdateToolbarLayout();
    }
}

void SubtitleOverlayFrame::UpdateToolbarLayout() {
    m_toolbarButtons.clear();
    wxSize sz = GetClientSize();
    int btnSize = 24_dip;
    int gap = 6_dip;
    int rightMargin = 12_dip;
    int topMargin = 8_dip;

    const ToolbarAction actions[] = {
        ToolbarAction::ToggleRun,
        ToolbarAction::ToggleBilingual,
        ToolbarAction::FontDecrease,
        ToolbarAction::FontIncrease,
        ToolbarAction::LockClickThrough,
        ToolbarAction::HideOverlay
    };
    const int count = static_cast<int>(sizeof(actions) / sizeof(actions[0]));
    int startX = sz.x - rightMargin - count * btnSize - (count - 1) * gap;

    for (int i = 0; i < count; ++i) {
        m_toolbarButtons.push_back({
            actions[i],
            wxRect(startX + i * (btnSize + gap), topMargin, btnSize, btnSize)
        });
    }
}

SubtitleOverlayFrame::ToolbarAction SubtitleOverlayFrame::HitTestToolbar(const wxPoint& pt) const {
    if (!m_isHovered || m_clickThrough) return ToolbarAction::None;
    for (const auto& b : m_toolbarButtons) {
        if (b.rect.Contains(pt)) return b.action;
    }
    return ToolbarAction::None;
}

void SubtitleOverlayFrame::RequestRedraw() {
#ifdef __WXMSW__
    if (IsShown()) {
        RenderLayeredWindow();
    }
#else
    Refresh(false);
#endif
}

#ifdef __WXMSW__
void SubtitleOverlayFrame::RenderLayeredWindow() {
    HWND hwnd = (HWND)GetHWND();
    if (!hwnd) return;

    wxSize sz = GetClientSize();
    const int w = sz.x;
    const int h = sz.y;
    if (w <= 0 || h <= 0) return;

    wxGraphicsRenderer* renderer = wxGraphicsRenderer::GetGDIPlusRenderer();
    if (!renderer) return;
    // 确保 GDI+ 已由 wxGDIPlusRenderer 初始化
    std::unique_ptr<wxGraphicsContext> initGuard(renderer->CreateMeasuringContext());
    if (!initGuard) return;
    initGuard.reset();

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // Top-down 32bpp DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pvBits = nullptr;
    HDC hdcScreen = ::GetDC(nullptr);
    HDC hdcMem = ::CreateCompatibleDC(hdcScreen);
    HBITMAP hBmp = ::CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &pvBits, nullptr, 0);
    HGDIOBJ hOldBmp = hBmp ? ::SelectObject(hdcMem, hBmp) : nullptr;

    if (hBmp && pvBits) {
        std::memset(pvBits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);

        {
            Gdiplus::Bitmap memBmp(w, h, w * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(pvBits));
            wxSize dpi = GetDPI();
            if (dpi.x > 0 && dpi.y > 0) {
                memBmp.SetResolution(static_cast<Gdiplus::REAL>(dpi.x),
                                     static_cast<Gdiplus::REAL>(dpi.y));
            }

            // wxGDIPlusContext 接管 nativeG 并在析构时 delete，因此必须堆分配且先于 memBmp 释放
            auto* nativeG = new Gdiplus::Graphics(&memBmp);
            std::unique_ptr<wxGraphicsContext> gc(renderer->CreateContextFromNativeContext(nativeG));
            if (gc) {
                nativeG->SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
                nativeG->SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                nativeG->SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
                // 避免 ClearType 破坏分层窗口逐像素 Alpha 通道
                nativeG->SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
                RenderContent(*gc, sz);
            } else {
                delete nativeG;
            }
            gc.reset();
        }

        RECT rc = {};
        ::GetWindowRect(hwnd, &rc);
        POINT ptSrc = {0, 0};
        POINT ptDst = {rc.left, rc.top};
        SIZE size = {w, h};
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        ::UpdateLayeredWindow(hwnd, hdcScreen, &ptDst, &size, hdcMem, &ptSrc, 0, &blend, ULW_ALPHA);
    }

    if (hOldBmp) ::SelectObject(hdcMem, hOldBmp);
    if (hBmp) ::DeleteObject(hBmp);
    ::DeleteDC(hdcMem);
    ::ReleaseDC(nullptr, hdcScreen);
}
#endif

void SubtitleOverlayFrame::OnPaint(wxPaintEvent& WXUNUSED(event)) {
#ifdef __WXMSW__
    wxPaintDC dc(this);
    RenderLayeredWindow();
#else
    wxAutoBufferedPaintDC dc(this);
    wxSize sz = GetClientSize();
    if (sz.x <= 0 || sz.y <= 0) return;

#ifdef __APPLE__
    dc.SetBackground(wxBrush(wxColour(0, 0, 0, 0)));
    dc.Clear();
#else
    dc.SetBackground(wxBrush(wxColour(15, 23, 42)));
    dc.Clear();
#endif

    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) return;
    RenderContent(*gc, sz);
#endif
}

void SubtitleOverlayFrame::RenderContent(wxGraphicsContext& gcRef, const wxSize& sz) {
    wxGraphicsContext* gc = &gcRef;

    // 窗体背景使用更轻盈的半透明质感（默认约 45% 不透明度），而字体始终保持 100% 实色不透明
    int bgAlpha = std::clamp(m_opacityPercent * 140 / 100, 45, 165);
    wxColour bgCol(15, 23, 42, static_cast<unsigned char>(bgAlpha));
    wxColour borderCol = m_isHovered
        ? wxColour(96, 165, 250, 170)
        : wxColour(255, 255, 255, 55);

    double radius = 14.0_dip;
    gc->SetBrush(gc->CreateBrush(wxBrush(bgCol)));
    gc->SetPen(gc->CreatePen(wxPen(borderCol, 1)));
    gc->DrawRoundedRectangle(1.0, 1.0, sz.x - 2.0, sz.y - 2.0, radius);

    // 1. 文本沉浸渲染区（固定对称留白，悬停时不抖动、不被工具栏挤占高度）
    double padX = 24.0_dip;
    double maxTextW = std::max(100.0, sz.x - padX * 2.0);
    double contentTop = 14.0_dip;
    double contentH = std::max(20.0, sz.y - 28.0_dip);

    EnsureTextLayoutCache(*gc, maxTextW);
    bool hasSpeech = m_cachedHasSpeech;

    wxFont subFont(m_fontSize, wxFONTFAMILY_DEFAULT,
                   wxFONTSTYLE_NORMAL,
                   wxFONTWEIGHT_NORMAL,
                   false, ThemeFont::GetDefaultFamily());
    wxFont mainFont(m_fontSize, wxFONTFAMILY_DEFAULT,
                    wxFONTSTYLE_NORMAL,
                    hasSpeech ? wxFONTWEIGHT_BOLD : wxFONTWEIGHT_NORMAL,
                    false, ThemeFont::GetDefaultFamily());

    // 字体始终使用 100% 实色不透明 + 轻微暗色描边阴影，保证高透明背景下在亮/暗画面上都清晰锐利
    wxColour mainColor = hasSpeech
        ? (m_isDraft ? wxColour(241, 245, 249, 255) : wxColour(255, 255, 255, 255))
        : wxColour(203, 213, 225, 255);
    wxColour subColor = m_isDraft ? wxColour(205, 226, 255, 255) : wxColour(219, 234, 254, 255);
    wxColour textShadow(0, 0, 0, 185);

    double lineSpacing = 4.0_dip;
    double blockGap = 8.0_dip;

    double topBlockH = m_cachedTopLines.empty()
        ? 0.0
        : (m_cachedTopLines.size() * m_cachedTopLineH + (m_cachedTopLines.size() - 1) * lineSpacing);
    double botBlockH = m_cachedBotLines.empty()
        ? 0.0
        : (m_cachedBotLines.size() * m_cachedBotLineH + (m_cachedBotLines.size() - 1) * lineSpacing);

    double totalH = topBlockH + botBlockH + ((!m_cachedTopLines.empty() && !m_cachedBotLines.empty()) ? blockGap : 0.0);
    double curY = contentTop + std::max(0.0, (contentH - totalH) / 2.0);

    if (!m_cachedTopLines.empty()) {
        for (size_t i = 0; i < m_cachedTopLines.size(); ++i) {
            double lw = (i < m_cachedTopWidths.size()) ? m_cachedTopWidths[i] : 0.0;
            double tx = (sz.x - lw) / 2.0;
            gc->SetFont(subFont, textShadow);
            gc->DrawText(m_cachedTopLines[i], tx + 0.8, curY + 1.2);
            gc->SetFont(subFont, subColor);
            gc->DrawText(m_cachedTopLines[i], tx, curY);
            curY += m_cachedTopLineH + (i + 1 < m_cachedTopLines.size() ? lineSpacing : 0.0);
        }
        if (!m_cachedBotLines.empty()) {
            curY += blockGap;
        }
    }

    if (!m_cachedBotLines.empty()) {
        for (size_t i = 0; i < m_cachedBotLines.size(); ++i) {
            double lw = (i < m_cachedBotWidths.size()) ? m_cachedBotWidths[i] : 0.0;
            double tx = (sz.x - lw) / 2.0;
            gc->SetFont(mainFont, textShadow);
            gc->DrawText(m_cachedBotLines[i], tx + 0.8, curY + 1.2);
            gc->SetFont(mainFont, mainColor);
            gc->DrawText(m_cachedBotLines[i], tx, curY);
            curY += m_cachedBotLineH + (i + 1 < m_cachedBotLines.size() ? lineSpacing : 0.0);
        }
    }

    // 2. Z 轴浮层悬停迷你工具栏（叠绘在文本层之上，带深色半透明胶囊托底保证清晰可辨）
    if (m_isHovered && !m_clickThrough && !m_toolbarButtons.empty()) {
        int barPadX = 5_dip;
        int barPadY = 4_dip;
        int minX = m_toolbarButtons.front().rect.x - barPadX;
        int maxX = m_toolbarButtons.back().rect.GetRight() + 1 + barPadX;
        int minY = m_toolbarButtons.front().rect.y - barPadY;
        int maxY = m_toolbarButtons.front().rect.GetBottom() + 1 + barPadY;

        gc->SetBrush(gc->CreateBrush(wxBrush(wxColour(15, 23, 42, 232))));
        gc->SetPen(gc->CreatePen(wxPen(wxColour(255, 255, 255, 55), 1)));
        gc->DrawRoundedRectangle(minX, minY, maxX - minX, maxY - minY, 9.0_dip);

        for (const auto& btn : m_toolbarButtons) {
            bool hot = (btn.action == m_hoveredAction);
            wxColour pillBg = hot ? wxColour(59, 130, 246, 220) : wxColour(255, 255, 255, 24);
            gc->SetBrush(gc->CreateBrush(wxBrush(pillBg)));
            gc->SetPen(*wxTRANSPARENT_PEN);
            gc->DrawRoundedRectangle(btn.rect.x, btn.rect.y, btn.rect.width, btn.rect.height, 6.0_dip);

            wxColour fg = *wxWHITE;
            if (btn.action == ToolbarAction::FontDecrease || btn.action == ToolbarAction::FontIncrease ||
                btn.action == ToolbarAction::ToggleBilingual) {
                wxString label = (btn.action == ToolbarAction::FontDecrease) ? L"A-"
                               : (btn.action == ToolbarAction::FontIncrease) ? L"A+"
                               : (m_bilingual ? L"双" : L"单");
                wxFont f = ThemeFont::GetFont(FontRole::Caption, true);
                gc->SetFont(f, fg);
                double tw = 0, th = 0;
                gc->GetTextExtent(label, &tw, &th);
                gc->DrawText(label,
                             btn.rect.x + (btn.rect.width - tw) / 2.0,
                             btn.rect.y + (btn.rect.height - th) / 2.0);
            } else {
                const char* svg = SVG::CLOSE;
                if (btn.action == ToolbarAction::ToggleRun) {
                    svg = m_isRunning ? SVG::STOP : SVG::PLAY;
                    fg = m_isRunning ? wxColour(248, 113, 113) : wxColour(74, 222, 128);
                } else if (btn.action == ToolbarAction::LockClickThrough) {
                    svg = SVG::LOCK;
                }
                wxSize iconSz = dip(13, 13);
                wxBitmap bmp = IconManager::GetIconBitmap(this, svg, iconSz, fg);
                if (bmp.IsOk()) {
                    gc->DrawBitmap(bmp,
                                   btn.rect.x + (btn.rect.width - iconSz.x) / 2.0,
                                   btn.rect.y + (btn.rect.height - iconSz.y) / 2.0,
                                   iconSz.x, iconSz.y);
                }
            }
        }
    }
}

void SubtitleOverlayFrame::OnLeftDown(wxMouseEvent& event) {
    if (m_clickThrough) return;
    ToolbarAction act = HitTestToolbar(event.GetPosition());
    if (act != ToolbarAction::None) {
        switch (act) {
        case ToolbarAction::ToggleRun:
            if (m_onToggleListening) m_onToggleListening();
            break;
        case ToolbarAction::ToggleBilingual:
            m_bilingual = !m_bilingual;
            UpdateDynamicHeight();
            if (m_onConfigChanged) m_onConfigChanged(m_bilingual, m_fontSize, m_clickThrough);
            RequestRedraw();
            break;
        case ToolbarAction::FontDecrease:
            m_fontSize = std::max(12, m_fontSize - 2);
            ApplyDisplayConfig(m_bilingual, m_fontSize, m_opacityPercent, m_clickThrough);
            if (m_onConfigChanged) m_onConfigChanged(m_bilingual, m_fontSize, m_clickThrough);
            break;
        case ToolbarAction::FontIncrease:
            m_fontSize = std::min(36, m_fontSize + 2);
            ApplyDisplayConfig(m_bilingual, m_fontSize, m_opacityPercent, m_clickThrough);
            if (m_onConfigChanged) m_onConfigChanged(m_bilingual, m_fontSize, m_clickThrough);
            break;
        case ToolbarAction::LockClickThrough:
            SetClickThrough(true);
            if (m_onConfigChanged) m_onConfigChanged(m_bilingual, m_fontSize, true);
            break;
        case ToolbarAction::HideOverlay:
            Show(false);
            break;
        default:
            break;
        }
        return;
    }

    m_isDragging = true;
    m_dragOffset = wxGetMousePosition() - GetPosition();
    if (!HasCapture()) {
        CaptureMouse();
    }
}

void SubtitleOverlayFrame::OnLeftUp(wxMouseEvent& WXUNUSED(event)) {
    if (m_isDragging) {
        m_isDragging = false;
        if (HasCapture()) {
            ReleaseMouse();
        }
    }
}

void SubtitleOverlayFrame::OnMouseMove(wxMouseEvent& event) {
    if (m_isDragging && event.Dragging() && event.LeftIsDown()) {
        wxPoint targetPos = wxGetMousePosition() - m_dragOffset;
        SetPosition(targetPos);
        m_hasCustomPos = true;
        return;
    }

    ToolbarAction hit = HitTestToolbar(event.GetPosition());
    if (hit != m_hoveredAction) {
        m_hoveredAction = hit;
        SetCursor(hit != ToolbarAction::None ? wxCursor(wxCURSOR_HAND) : wxCursor(wxCURSOR_SIZING));
        RequestRedraw();
    }
}

void SubtitleOverlayFrame::OnMouseEnter(wxMouseEvent& WXUNUSED(event)) {
    if (m_clickThrough) return;
    if (!m_isHovered) {
        m_isHovered = true;
        RequestRedraw();
    }
}

void SubtitleOverlayFrame::OnMouseLeave(wxMouseEvent& WXUNUSED(event)) {
    if (m_isDragging) return;
    if (m_isHovered || m_hoveredAction != ToolbarAction::None) {
        m_isHovered = false;
        m_hoveredAction = ToolbarAction::None;
        SetCursor(wxCursor(wxCURSOR_DEFAULT));
        RequestRedraw();
    }
}

void SubtitleOverlayFrame::OnMouseCaptureLost(wxMouseCaptureLostEvent& WXUNUSED(event)) {
    m_isDragging = false;
}

void SubtitleOverlayFrame::OnSize(wxSizeEvent& event) {
    UpdateToolbarLayout();
    RequestRedraw();
    event.Skip();
}

} // namespace LinguaAlpaca::UI
