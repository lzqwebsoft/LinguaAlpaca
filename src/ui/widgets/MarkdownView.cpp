#include "MarkdownView.hpp"
#include "core/I18n.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <wx/stdpaths.h>
#include <wx/filename.h>
#include <wx/uri.h>
#include <wx/file.h>
#include <wx/wfstream.h>
#include <wx/filesys.h>
#include <wx/base64.h>

#include <nlohmann/json.hpp>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <cctype>
#include <vector>

#include "core/markdown/HtmlExporter.hpp"
#include "core/Logger.hpp"
#include "../theme/Theme.hpp"

namespace {


#ifdef _WIN32
void RemoveNativeWindowBorders(wxWindow* win) {
    if (!win) return;
    HWND hwnd = (HWND)win->GetHWND();
    if (!hwnd) return;

    auto strip = [](HWND h) {
        LONG_PTR style = ::GetWindowLongPtr(h, GWL_STYLE);
        if (style & (WS_BORDER | WS_THICKFRAME)) {
            ::SetWindowLongPtr(h, GWL_STYLE, style & ~(WS_BORDER | WS_THICKFRAME));
        }
        LONG_PTR exStyle = ::GetWindowLongPtr(h, GWL_EXSTYLE);
        if (exStyle & (WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE)) {
            ::SetWindowLongPtr(h, GWL_EXSTYLE, exStyle & ~(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE));
        }
        ::SetWindowPos(h, NULL, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    };

    strip(hwnd);
    ::EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL {
        LONG_PTR style = ::GetWindowLongPtr(child, GWL_STYLE);
        if (style & (WS_BORDER | WS_THICKFRAME)) {
            ::SetWindowLongPtr(child, GWL_STYLE, style & ~(WS_BORDER | WS_THICKFRAME));
        }
        LONG_PTR exStyle = ::GetWindowLongPtr(child, GWL_EXSTYLE);
        if (exStyle & (WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE)) {
            ::SetWindowLongPtr(child, GWL_EXSTYLE, exStyle & ~(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE));
        }
        ::SetWindowPos(child, NULL, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        return TRUE;
    }, 0);
}
#endif

wxString SafeJsStringLiteral(const wxString& ws) {
    if (ws.IsEmpty()) {
        return "\"\"";
    }

    wxString out = "\"";
    out.Alloc(ws.length() + 32);
    for (wxUniChar ch : ws) {
        switch (ch.GetValue()) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case 0x2028: out += "\\u2028"; break;
            case 0x2029: out += "\\u2029"; break;
            default:
                if (ch.GetValue() < 32) {
                    out += wxString::Format("\\u%04x", static_cast<unsigned int>(ch.GetValue()));
                } else {
                    out += ch;
                }
                break;
        }
    }
    out += "\"";
    return out;
}

} // namespace

namespace LinguaAlpaca::UI {

struct MarkdownView::AssetBaseState {
    std::mutex mutex;
    std::string baseDir;
};

namespace {

wxString ToFileUrl(const wxString& path) {
    wxString norm = path;
    norm.Replace("\\", "/");
    if (norm.StartsWith("/")) {
        return "file://" + norm;
    }
    return "file:///" + norm;
}

wxString GuessImageMimeType(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".png") return "image/png";
    if (ext == ".webp") return "image/webp";
    if (ext == ".gif") return "image/gif";
    if (ext == ".bmp") return "image/bmp";
    if (ext == ".svg") return "image/svg+xml";
    return "application/octet-stream";
}

#ifdef __APPLE__
/**
 * @brief 自定义本地资源协议处理器 (lingua-asset://doc-<ver>/...)
 *
 * 解决 macOS WKWebView 加载 file:// 模板时，因 allowingReadAccessToURL 同目录沙盒限制
 * 导致无法访问外部 OCR 输出目录 (imgs/...) 图片的问题；按需磁盘流式读取，零 Base64 膨胀。
 */
class LocalAssetWebViewHandler : public wxWebViewHandler {
public:
    explicit LocalAssetWebViewHandler(std::shared_ptr<MarkdownView::AssetBaseState> state)
        : wxWebViewHandler("lingua-asset")
        , m_state(std::move(state)) {}

    wxFSFile* GetFile(const wxString& uri) override {
        if (!m_state) return nullptr;

        std::string baseDir;
        {
            std::lock_guard<std::mutex> lock(m_state->mutex);
            baseDir = m_state->baseDir;
        }
        if (baseDir.empty()) return nullptr;

        // 解析 lingua-asset://<host>/<relPath>
        wxString rest = uri;
        const wxString prefix = "lingua-asset://";
        if (!rest.StartsWith(prefix)) return nullptr;
        rest = rest.Mid(prefix.length());

        int slashPos = rest.Find('/');
        if (slashPos == wxNOT_FOUND) return nullptr;
        wxString rel = rest.Mid(slashPos + 1);

        // 剥离 query / fragment 并解码 URL 百分号转义（支持中文/空格文件名）
        int qPos = rel.Find('?');
        if (qPos != wxNOT_FOUND) rel = rel.Left(qPos);
        int hPos = rel.Find('#');
        if (hPos != wxNOT_FOUND) rel = rel.Left(hPos);
        rel = wxURI::Unescape(rel);
        if (rel.IsEmpty()) return nullptr;

        std::string relUtf8(rel.ToUTF8().data());
        std::filesystem::path relPath(relUtf8);
        if (relPath.is_absolute()) return nullptr;
        for (const auto& part : relPath) {
            if (part == "..") return nullptr;
        }

        std::error_code ec;
        std::filesystem::path basePath = std::filesystem::weakly_canonical(std::filesystem::path(baseDir), ec);
        if (ec) basePath = std::filesystem::path(baseDir);

        std::filesystem::path fullPath = std::filesystem::weakly_canonical(basePath / relPath, ec);
        if (ec) fullPath = basePath / relPath;

        if (!std::filesystem::is_regular_file(fullPath, ec)) {
            return nullptr;
        }

        wxString wxFullPath = wxString::FromUTF8(fullPath.string());
        auto* stream = new wxFileInputStream(wxFullPath);
        if (!stream->IsOk()) {
            delete stream;
            return nullptr;
        }

        return new wxFSFile(stream, uri, GuessImageMimeType(fullPath), wxEmptyString, wxDateTime::Now());
    }

private:
    std::shared_ptr<MarkdownView::AssetBaseState> m_state;
};
#endif

} // namespace

MarkdownView::MarkdownView(wxWindow* parent, wxWindowID id,
                           const wxPoint& pos, const wxSize& size)
    : wxPanel(parent, id, pos, size, wxBORDER_NONE)
    , m_assetState(std::make_shared<AssetBaseState>()) {
    InitUI();
}

void MarkdownView::InitUI() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.cardBg);

    m_sizer = new wxBoxSizer(wxVERTICAL);

    // 1. 初始化源码模式下的 TextCtrl
    m_textCtrl = new TextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE);
    m_textCtrl->SetHint(TR("markdown.source_hint"));
    m_textCtrl->GetInnerCtrl()->Bind(wxEVT_TEXT, [this](wxCommandEvent& e) {
        if (m_currentMode == MarkdownViewMode::Source) {
            m_rawMarkdown = m_textCtrl->GetValue().ToUTF8().data();
            if (m_onContentChangedCallback) {
                m_onContentChangedCallback(m_textCtrl->GetValue());
            }
        }
        e.Skip();
    });

    // 2. 初始化嵌入式 Web 引擎 (wxWebView)
    InitWebView();

    if (m_webView) {
        m_sizer->Add(m_webView, 1, wxEXPAND);
        m_sizer->Add(m_textCtrl, 1, wxEXPAND);
        m_textCtrl->Hide(); // 默认首选 Rendered 排版模式
    } else {
        // 若环境不支持 WebView，平滑退化为纯文本模式
        m_sizer->Add(m_textCtrl, 1, wxEXPAND);
        m_currentMode = MarkdownViewMode::Source;
    }

    SetSizer(m_sizer);
    Layout();
}

void MarkdownView::InitWebView() {
    wxString templatePath = FindHtmlTemplatePath();
    if (templatePath.IsEmpty() || !wxFileExists(templatePath)) {
        m_webView = nullptr;
        return;
    }

    wxString fileUrl = ToFileUrl(templatePath);

    try {
        // 使用两段式创建，确保在 WKWebView 构造前完成自定义协议处理器注册 (macOS 必须先于 Create 注册)
        m_webView = wxWebView::New(wxWebViewBackendDefault);
        if (m_webView) {
#ifdef __APPLE__
            m_webView->RegisterHandler(wxSharedPtr<wxWebViewHandler>(new LocalAssetWebViewHandler(m_assetState)));
#endif
            if (!m_webView->Create(this, wxID_ANY, fileUrl, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)) {
                delete m_webView;
                m_webView = nullptr;
            }
        }
    } catch (...) {
        m_webView = nullptr;
        return;
    }

    if (!m_webView)
        return;

    // 禁用 WebView 弹出菜单与快捷键，防止触发后焦点陷入底层浏览器无法回到主界面
    m_webView->EnableContextMenu(false);
    m_webView->EnableBrowserAcceleratorKeys(false);
    m_webView->EnableAccessToDevTools(false);

    m_webView->Bind(wxEVT_CONTEXT_MENU, [](wxContextMenuEvent&) {
        // 显式拦截并阻止 wxWidgets 层的右键菜单事件
    });

    wxString antiFocusTrapScript =
        "window.addEventListener('contextmenu', function(e) { e.preventDefault(); e.stopPropagation(); return false; }, true);\n"
        "window.addEventListener('keydown', function(e) {\n"
        "    if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey) {\n"
        "        if (e.key === 'c' || e.key === 'C' || e.key === 'a' || e.key === 'A') return;\n"
        "    }\n"
        "    if (e.key && e.key.startsWith('F') && e.key.length > 1) { e.preventDefault(); e.stopPropagation(); return false; }\n"
        "    if (e.ctrlKey || e.metaKey || e.altKey) { e.preventDefault(); e.stopPropagation(); return false; }\n"
        "}, true);";
    m_webView->AddUserScript(antiFocusTrapScript);

#ifdef _WIN32
    RemoveNativeWindowBorders(m_webView);
#endif

    // 页面完全载入后触发主题同步与待渲染任务
    m_webView->Bind(wxEVT_WEBVIEW_LOADED, [this](wxWebViewEvent& event) {
        m_isWebViewReady = true;
#ifdef _WIN32
        RemoveNativeWindowBorders(m_webView);
#endif
        ApplyThemeToWebView();

        if (m_hasPendingRender) {
            DoRenderMarkdown(m_pendingPreserveScroll);
            m_hasPendingRender = false;
        }
    });

    // 拦截网页内链接与图片点击协议，禁止 WebView 内部跳转外部网页，统统调用系统默认浏览器打开
    m_webView->Bind(wxEVT_WEBVIEW_NAVIGATING, [this](wxWebViewEvent& event) {
        wxString url = event.GetURL();

        // 1. 拦截图片点击预览协议: lingua-img-preview://<encoded_src>
        if (url.StartsWith("lingua-img-preview://")) {
            event.Veto();
            wxString encoded = url.Mid(21);
            wxString decoded = wxURI::Unescape(encoded);
            if (m_onImageClickCallback) {
                wxTheApp->CallAfter([this, decoded]() {
                    if (m_onImageClickCallback) {
                        m_onImageClickCallback(decoded);
                    }
                });
            }
            return;
        }

        // 2. 拦截自定义外部链接协议: lingua-external-link://<encoded_url>
        if (url.StartsWith("lingua-external-link://")) {
            event.Veto();
            wxString encoded = url.Mid(23);
            wxString decoded = wxURI::Unescape(encoded);
            wxTheApp->CallAfter([decoded]() {
                wxLaunchDefaultBrowser(decoded);
            });
            return;
        }

        // 3. 兜底拦截直接通过原生机制触发的外网链接 (http/https/mailto/ftp)
        if (url.StartsWith("http://") || url.StartsWith("https://") ||
            url.StartsWith("mailto:") || url.StartsWith("ftp://")) {
            event.Veto();
            wxTheApp->CallAfter([url]() {
                wxLaunchDefaultBrowser(url);
            });
            return;
        }

        // 4. 允许初始模版页面 file:// 载入，严格拦截其它外部 file:// 页面跳转
        if (url.StartsWith("file://")) {
            wxString templatePath = FindHtmlTemplatePath();
            wxString normTemplate = ToFileUrl(templatePath);
            if (url != normTemplate && !url.StartsWith(normTemplate + "?") && !url.StartsWith(normTemplate + "#")) {
                event.Veto();
                wxTheApp->CallAfter([url]() {
                    wxLaunchDefaultBrowser(url);
                });
                return;
            }
        }
    });

    // 拦截并阻止任何新建窗口事件 (如 target="_blank" 或 window.open)，强制由系统默认浏览器打开
    m_webView->Bind(wxEVT_WEBVIEW_NEWWINDOW, [](wxWebViewEvent& event) {
        event.Veto();
        wxString url = event.GetURL();
        if (!url.IsEmpty() && !url.StartsWith("about:") && !url.StartsWith("javascript:")) {
            wxTheApp->CallAfter([url]() {
                wxLaunchDefaultBrowser(url);
            });
        }
    });
}

wxString MarkdownView::FindHtmlTemplatePath() const {
    // 1. 优先从运行可执行程序同级的 resources/web/ 查找
    wxFileName execFn(wxStandardPaths::Get().GetExecutablePath());
    wxString dir = execFn.GetPath();

    wxString candidate = dir + "/resources/web/index.html";
    if (wxFileExists(candidate))
        return candidate;

#ifdef __APPLE__
    // 2. macOS App Bundle 资源目录查找
    candidate = wxStandardPaths::Get().GetResourcesDir() + "/resources/web/index.html";
    if (wxFileExists(candidate))
        return candidate;
#endif

    // 3. 开发环境源码树相对路径查找
    candidate = "resources/web/index.html";
    if (wxFileExists(candidate))
        return candidate;

    candidate = "../resources/web/index.html";
    if (wxFileExists(candidate))
        return candidate;

    return wxEmptyString;
}

void MarkdownView::SetMarkdown(const std::string& markdown, const std::string& baseDir, bool preserveScroll) {
    if (m_rawMarkdown == markdown && m_baseDir == baseDir) {
        return;
    }
    if (m_baseDir != baseDir) {
        m_baseDir = baseDir;
        ++m_baseDirVersion;
        if (m_assetState) {
            std::lock_guard<std::mutex> lock(m_assetState->mutex);
            m_assetState->baseDir = m_baseDir;
        }
    }
    m_rawMarkdown = markdown;

    // 仅在源码编辑模式下才同步给 TextCtrl，在排版模式下标记脏位延迟同步，彻底避免大量文本卡死 Win32 RichEdit
    if (m_currentMode == MarkdownViewMode::Source) {
        if (m_textCtrl) {
            wxString ws = wxString::FromUTF8(m_rawMarkdown);
            if (ws.IsEmpty() && !m_rawMarkdown.empty()) {
                ws = wxString(m_rawMarkdown.c_str(), wxConvLocal);
            }
            m_textCtrl->SetValue(ws, preserveScroll);
        }
        m_isTextCtrlDirty = false;
    } else {
        m_isTextCtrlDirty = true;
    }

    // 若处于排版模式，派发给 WebView 异步渲染
    if (m_webView) {
        if (m_isWebViewReady) {
            DoRenderMarkdown(preserveScroll);
        } else {
            m_hasPendingRender = true;
            m_pendingPreserveScroll = preserveScroll;
        }
    }
}

void MarkdownView::SetMarkdown(const wxString& markdown, const wxString& baseDir, bool preserveScroll) {
    SetMarkdown(std::string(markdown.ToUTF8().data()),
                std::string(baseDir.ToUTF8().data()),
                preserveScroll);
}

void MarkdownView::DoRenderMarkdown(bool preserveScroll) {
    if (!m_webView || !m_isWebViewReady)
        return;

    try {
        // 桌面端预览基于 <base id="baseTag"> 直接从本地磁盘懒加载 imgs/ 图片，
        // macOS 通过 lingua-asset:// 自定义协议绕开 WKWebView file:// 跨目录沙盒限制，彻底避免 Base64 膨胀
        std::string effectiveBase = m_baseDir;
#ifdef __APPLE__
        if (!m_baseDir.empty()) {
            effectiveBase = "lingua-asset://doc-" + std::to_string(m_baseDirVersion) + "/";
        }
#endif
        std::string jsonMd = nlohmann::json(m_rawMarkdown).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        std::string jsonBase = nlohmann::json(effectiveBase).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);

        wxString jsCall = "renderMarkdown(" + wxString::FromUTF8(jsonMd) + ", "
                        + wxString::FromUTF8(jsonBase) + ", "
                        + (preserveScroll ? "true" : "false") + ");";

        m_webView->RunScriptAsync(jsCall);
    } catch (const std::exception& ex) {
        LOG_WARN("MarkdownView", std::string("DoRenderMarkdown exception: ") + ex.what());
    } catch (...) {
        LOG_WARN("MarkdownView", "Unknown exception in DoRenderMarkdown");
    }
}

void MarkdownView::SetViewMode(MarkdownViewMode mode) {
    m_currentMode = mode;

    if (!m_webView) {
        m_currentMode = MarkdownViewMode::Source;
        if (m_textCtrl) m_textCtrl->Show();
        Layout();
        return;
    }

    if (mode == MarkdownViewMode::Rendered) {
        // 从源码切回渲染时，将最新的编辑文本更新至渲染视图
        if (m_textCtrl) {
            std::string updated = m_textCtrl->GetValue().ToUTF8().data();
            if (updated != m_rawMarkdown) {
                m_rawMarkdown = updated;
                DoRenderMarkdown(true);
            }
        }
        m_webView->Show();
        m_textCtrl->Hide();
    } else {
        // 切换为源码模式，按需把最新 markdown 文本同步给 TextCtrl
        if (m_textCtrl) {
            if (m_isTextCtrlDirty) {
                wxString ws = wxString::FromUTF8(m_rawMarkdown);
                if (ws.IsEmpty() && !m_rawMarkdown.empty()) {
                    ws = wxString(m_rawMarkdown.c_str(), wxConvLocal);
                }
                m_textCtrl->SetValue(ws, true);
                m_isTextCtrlDirty = false;
            }
            m_textCtrl->Show();
        }
        m_webView->Hide();
    }

    Layout();
}

void MarkdownView::Clear() {
    m_rawMarkdown.clear();
    m_baseDir.clear();
    if (m_assetState) {
        std::lock_guard<std::mutex> lock(m_assetState->mutex);
        m_assetState->baseDir.clear();
    }
    m_isTextCtrlDirty = false;

    if (m_textCtrl) {
        m_textCtrl->Clear();
    }
    if (m_webView && m_isWebViewReady) {
        m_webView->RunScriptAsync("renderMarkdown('', '', false);");
    }
}

wxString MarkdownView::GetPlainText() const {
    if (m_textCtrl) {
        return m_textCtrl->GetValue();
    }
    return wxString::FromUTF8(m_rawMarkdown);
}

wxString MarkdownView::GetRenderedHtml() const {
    if (!m_webView || !m_isWebViewReady) {
        return wxEmptyString;
    }
    wxString html;
    if (m_webView->RunScript(
            "(function(){ if (typeof flushPendingRender === 'function') flushPendingRender(); "
            "var el = document.getElementById('content'); return el ? el.innerHTML : ''; })();",
            &html)) {
        return html;
    }
    return wxEmptyString;
}

wxString MarkdownView::GetEpubXhtml(const std::string& markdownOverride) const {
    if (!m_webView || !m_isWebViewReady) {
        return wxEmptyString;
    }
    const std::string& srcMd = markdownOverride.empty() ? m_rawMarkdown : markdownOverride;
    if (srcMd.empty()) {
        return wxEmptyString;
    }
    try {
        std::string jsonMd = nlohmann::json(srcMd).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        std::string script =
            "(function(){ if (typeof renderMarkdownForEpub === 'function') { return renderMarkdownForEpub(" +
            jsonMd + "); } return ''; })();";
        wxString xhtml;
        if (m_webView->RunScript(wxString::FromUTF8(script), &xhtml)) {
            return xhtml;
        }
    } catch (...) {
    }
    return wxEmptyString;
}

void MarkdownView::UpdateTheme() {
    auto palette = ThemeColors::GetCurrentPalette();
    SetBackgroundColour(palette.cardBg);

    if (m_textCtrl) {
        m_textCtrl->SetBackgroundColour(palette.cardBg);
        m_textCtrl->SetForegroundColour(palette.textPrimary);
        m_textCtrl->Refresh();
    }

    ApplyThemeToWebView();
    Refresh();
}

void MarkdownView::ApplyThemeToWebView() {
    if (!m_webView || !m_isWebViewReady)
        return;

    try {
        bool isDark = (ThemeManager::GetInstance().GetCurrentTheme() == ThemeMode::Dark);
        auto palette = ThemeColors::GetCurrentPalette();

        nlohmann::json palObj;
        palObj["windowBg"] = palette.cardBg.GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        palObj["textPrimary"] = palette.textPrimary.GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        palObj["textSecondary"] = palette.textSecondary.GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        palObj["accentPrimary"] = palette.accentPrimary.GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        palObj["cardBg"] = palette.windowBg.GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
        palObj["cardBorder"] = palette.cardBorder.GetAsString(wxC2S_HTML_SYNTAX).ToStdString();

        std::string palStr = palObj.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);

        wxString jsCall = "setTheme(" + wxString(isDark ? "true" : "false") + ", "
                        + wxString::FromUTF8(palStr) + ");";

        m_webView->RunScriptAsync(jsCall);
    } catch (const std::exception& ex) {
        LOG_WARN("MarkdownView", std::string("ApplyThemeToWebView exception: ") + ex.what());
    } catch (...) {
        LOG_WARN("MarkdownView", "Unknown exception in ApplyThemeToWebView");
    }
}

} // namespace LinguaAlpaca::UI
