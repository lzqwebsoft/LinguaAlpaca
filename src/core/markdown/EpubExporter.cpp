#pragma execution_character_set("utf-8")
#include "EpubExporter.hpp"

#include "core/Logger.hpp"
#include "core/pdf/PdfHelper.hpp"

#include <wx/base64.h>
#include <wx/datetime.h>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/mstream.h>
#include <wx/uri.h>
#include <wx/wfstream.h>
#include <wx/zipstrm.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <memory>
#include <random>
#include <regex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace LinguaAlpaca {

namespace {

constexpr int kCoverMaxWidth = 900;
constexpr int kCoverJpegQuality = 88;
constexpr size_t kMaxImageBytes = 30 * 1024 * 1024; // 30MB 安全上限

struct ImageResource {
    std::string id;        // manifest id, e.g. "img_001"
    std::string href;      // relative to OEBPS/, e.g. "images/img_001.jpg"
    std::string mediaType; // e.g. "image/jpeg"
    std::vector<uint8_t> data;
};

struct ChapterItem {
    std::string id;        // e.g. "ch_001"
    std::string href;      // e.g. "text/ch_001.xhtml"
    std::string title;     // plain-text chapter title
    std::string bodyXhtml; // inner XHTML content
    bool hasMathMl{false};
};

// 严格 XML 文本转义，并过滤 XML 1.0 非法控制字符
std::string EscapeXml(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 16);
    for (unsigned char c : input) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
            continue;
        }
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += static_cast<char>(c); break;
        }
    }
    return out;
}

std::string StripXmlControlChars(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input) {
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') {
            continue;
        }
        out += static_cast<char>(c);
    }
    return out;
}

inline bool IsAsciiSpace(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::string TrimWhitespace(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && IsAsciiSpace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && IsAsciiSpace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string StripHtmlTags(const std::string& html) {
    std::string out;
    out.reserve(html.size());
    bool inTag = false;
    for (char c : html) {
        if (c == '<') {
            inTag = true;
        } else if (c == '>') {
            inTag = false;
        } else if (!inTag) {
            out += c;
        }
    }
    // 简单解码常见 XML 实体，保证目录标题为纯文本
    auto replaceAll = [](std::string& str, const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = str.find(from, pos)) != std::string::npos) {
            str.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replaceAll(out, "&amp;", "&");
    replaceAll(out, "&lt;", "<");
    replaceAll(out, "&gt;", ">");
    replaceAll(out, "&quot;", "\"");
    replaceAll(out, "&#39;", "'");
    replaceAll(out, "&#160;", " ");
    replaceAll(out, "&nbsp;", " ");

    // 折叠连续空白字符（仅匹配 ASCII 空白，避免 macOS UTF-8 locale 下 0xA0 字节被误判为空白破坏中文）
    std::string collapsed;
    collapsed.reserve(out.size());
    bool prevSpace = false;
    for (unsigned char c : out) {
        if (IsAsciiSpace(c)) {
            if (!prevSpace) {
                collapsed += ' ';
                prevSpace = true;
            }
        } else {
            collapsed += static_cast<char>(c);
            prevSpace = false;
        }
    }
    return TrimWhitespace(collapsed);
}

std::string GenerateUuidV4() {
    std::random_device rd;
    std::mt19937_64 gen(rd());
    std::uniform_int_distribution<uint64_t> dis;
    uint64_t a = dis(gen);
    uint64_t b = dis(gen);
    a = (a & 0xFFFFFFFFFFFF0FFFULL) | 0x0000000000004000ULL;
    b = (b & 0x3FFFFFFFFFFFFFFFULL) | 0x8000000000000000ULL;

    std::ostringstream oss;
    oss << std::hex << std::setfill('0')
        << std::setw(8) << ((a >> 32) & 0xFFFFFFFFULL) << '-'
        << std::setw(4) << ((a >> 16) & 0xFFFFULL) << '-'
        << std::setw(4) << (a & 0xFFFFULL) << '-'
        << std::setw(4) << ((b >> 48) & 0xFFFFULL) << '-'
        << std::setw(12) << (b & 0xFFFFFFFFFFFFULL);
    return oss.str();
}

std::string CurrentUtcIso8601() {
    wxDateTime now = wxDateTime::UNow();
    return std::string(now.Format("%Y-%m-%dT%H:%M:%SZ", wxDateTime::UTC).ToUTF8().data());
}

std::string DetectLanguageTag(const std::string& text) {
    size_t cjkCount = 0;
    const size_t scanLen = (std::min)(text.size(), static_cast<size_t>(4096));
    for (size_t i = 0; i + 2 < scanLen; ++i) {
        unsigned char b0 = static_cast<unsigned char>(text[i]);
        unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
        unsigned char b2 = static_cast<unsigned char>(text[i + 2]);
        if (b0 >= 0xE4 && b0 <= 0xE9 && (b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            ++cjkCount;
            i += 2;
        }
    }
    return cjkCount >= 6 ? "zh-CN" : "en";
}

std::string GetMimeFromExt(const std::string& extLower) {
    if (extLower == "png") return "image/png";
    if (extLower == "jpg" || extLower == "jpeg") return "image/jpeg";
    if (extLower == "webp") return "image/webp";
    if (extLower == "gif") return "image/gif";
    if (extLower == "svg") return "image/svg+xml";
    return "image/jpeg";
}

std::string GetExtFromMime(const std::string& mime) {
    if (mime == "image/png") return "png";
    if (mime == "image/webp") return "webp";
    if (mime == "image/gif") return "gif";
    if (mime == "image/svg+xml") return "svg";
    return "jpg";
}

std::string ResolveLocalImagePath(const std::string& rawPath, const std::string& baseDir) {
    if (rawPath.empty()) return "";
    if (rawPath.rfind("data:", 0) == 0 ||
        rawPath.rfind("http://", 0) == 0 ||
        rawPath.rfind("https://", 0) == 0) {
        return "";
    }

    auto tryCandidate = [](const wxString& pathCandidate) -> std::string {
        wxFileName fn(pathCandidate);
        fn.Normalize(wxPATH_NORM_ALL);
        if (wxFileExists(fn.GetFullPath())) {
            return std::string(fn.GetFullPath().ToUTF8().data());
        }
        return "";
    };

    std::string path = rawPath;
    if (path.rfind("file:///", 0) == 0) {
        path = path.substr(8);
#ifdef _WIN32
        if (path.size() >= 3 && path[0] == '/' && path[2] == ':') {
            path = path.substr(1);
        }
#endif
    } else if (path.rfind("file://", 0) == 0) {
        path = path.substr(7);
    }

    wxString unescaped = wxURI::Unescape(wxString::FromUTF8(path));

    std::string found = tryCandidate(wxString::FromUTF8(path));
    if (!found.empty()) return found;
    found = tryCandidate(unescaped);
    if (!found.empty()) return found;

    if (!baseDir.empty()) {
        wxString wxBase = wxString::FromUTF8(baseDir);
        const wxChar sep = wxFileName::GetPathSeparator();
        found = tryCandidate(wxBase + sep + wxString::FromUTF8(path));
        if (!found.empty()) return found;
        found = tryCandidate(wxBase + sep + unescaped);
        if (!found.empty()) return found;

        if (wxFileExists(wxBase)) {
            wxFileName docFn(wxBase);
            wxString subBase = docFn.GetPath() + sep + docFn.GetName() + sep;
            found = tryCandidate(subBase + wxString::FromUTF8(path));
            if (!found.empty()) return found;
            found = tryCandidate(subBase + unescaped);
            if (!found.empty()) return found;
        }
    }
    return "";
}

bool ReadBinaryFile(const std::string& path, std::vector<uint8_t>& outBytes) {
    wxFile f(wxString::FromUTF8(path), wxFile::read);
    if (!f.IsOpened()) return false;
    wxFileOffset len = f.Length();
    if (len <= 0 || static_cast<size_t>(len) > kMaxImageBytes) return false;
    outBytes.resize(static_cast<size_t>(len));
    return f.Read(outBytes.data(), len) == len;
}

bool DecodeDataUrlImage(const std::string& dataUrl, std::string& outMime, std::vector<uint8_t>& outBytes) {
    if (dataUrl.rfind("data:", 0) != 0) return false;
    size_t commaPos = dataUrl.find(',');
    if (commaPos == std::string::npos) return false;

    std::string header = dataUrl.substr(5, commaPos - 5);
    size_t semiPos = header.find(';');
    if (semiPos == std::string::npos) return false;
    if (header.find("base64") == std::string::npos) return false;

    outMime = header.substr(0, semiPos);
    if (outMime.rfind("image/", 0) != 0) return false;

    std::string b64 = dataUrl.substr(commaPos + 1);
    wxMemoryBuffer buf = wxBase64Decode(b64.data(), b64.size(), wxBase64DecodeMode_SkipWS);
    if (buf.IsEmpty()) return false;

    const auto* ptr = static_cast<const uint8_t*>(buf.GetData());
    outBytes.assign(ptr, ptr + buf.GetDataLen());
    return true;
}

bool GenerateCoverJpeg(const std::string& coverSourcePath, std::vector<uint8_t>& outJpeg) {
    if (coverSourcePath.empty() || !wxFileExists(wxString::FromUTF8(coverSourcePath))) {
        return false;
    }

    wxImage img;
    if (!PdfHelper::RenderPage(coverSourcePath, 0, img, kCoverMaxWidth) || !img.IsOk()) {
        return false;
    }

    // 限制过高图片，避免超长拼接图导致书架封面比例异常
    if (img.GetWidth() > kCoverMaxWidth) {
        int newH = static_cast<int>(static_cast<double>(img.GetHeight()) * kCoverMaxWidth / img.GetWidth());
        if (newH > 0) {
            img = img.Scale(kCoverMaxWidth, newH, wxIMAGE_QUALITY_HIGH);
        }
    }

    img.SetOption(wxIMAGE_OPTION_QUALITY, kCoverJpegQuality);
    wxMemoryOutputStream memOut;
    if (!img.SaveFile(memOut, wxBITMAP_TYPE_JPEG)) {
        return false;
    }

    const size_t size = memOut.GetLength();
    if (size == 0) return false;
    outJpeg.resize(size);
    memOut.CopyTo(outJpeg.data(), size);
    return true;
}

// 替换 HTML 命名实体为 XML 合法数字实体，保证 XHTML 解析器不报错
std::string SanitizeHtmlEntitiesForXml(const std::string& xhtml) {
    static const std::pair<const char*, const char*> kEntityMap[] = {
        {"&nbsp;", "&#160;"},
        {"&copy;", "&#169;"},
        {"&reg;", "&#174;"},
        {"&trade;", "&#8482;"},
        {"&mdash;", "&#8212;"},
        {"&ndash;", "&#8211;"},
        {"&hellip;", "&#8230;"},
        {"&laquo;", "&#171;"},
        {"&raquo;", "&#187;"},
        {"&times;", "&#215;"},
        {"&divide;", "&#247;"},
        {"&plusmn;", "&#177;"},
        {"&deg;", "&#176;"},
        {"&middot;", "&#183;"},
        {"&bull;", "&#8226;"}
    };

    std::string out = StripXmlControlChars(xhtml);
    for (const auto& [from, to] : kEntityMap) {
        size_t pos = 0;
        const size_t fromLen = std::char_traits<char>::length(from);
        const size_t toLen = std::char_traits<char>::length(to);
        while ((pos = out.find(from, pos)) != std::string::npos) {
            out.replace(pos, fromLen, to);
            pos += toLen;
        }
    }
    return out;
}

// 从 <img ...> 标签中提取指定属性值（大小写不敏感）
std::string ExtractAttrValue(const std::string& tag, const std::string& attrNameLower) {
    std::string lowerTag = tag;
    std::transform(lowerTag.begin(), lowerTag.end(), lowerTag.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    size_t pos = 0;
    while ((pos = lowerTag.find(attrNameLower, pos)) != std::string::npos) {
        bool validBoundary = (pos > 0 && IsAsciiSpace(static_cast<unsigned char>(lowerTag[pos - 1])));
        size_t afterName = pos + attrNameLower.size();
        if (validBoundary && afterName < lowerTag.size()) {
            size_t eqPos = afterName;
            while (eqPos < lowerTag.size() && IsAsciiSpace(static_cast<unsigned char>(lowerTag[eqPos]))) {
                ++eqPos;
            }
            if (eqPos < lowerTag.size() && lowerTag[eqPos] == '=') {
                size_t valStart = eqPos + 1;
                while (valStart < lowerTag.size() && IsAsciiSpace(static_cast<unsigned char>(lowerTag[valStart]))) {
                    ++valStart;
                }
                if (valStart < tag.size() && (tag[valStart] == '"' || tag[valStart] == '\'')) {
                    char quote = tag[valStart];
                    size_t valEnd = tag.find(quote, valStart + 1);
                    if (valEnd != std::string::npos) {
                        return tag.substr(valStart + 1, valEnd - valStart - 1);
                    }
                }
            }
        }
        pos += attrNameLower.size();
    }
    return "";
}

// 扫描 XHTML 中的 <img>，将本地图片或 Base64 图片提取为独立 EPUB 资源并重写 src
std::string ExtractAndRewriteImages(
    const std::string& xhtml,
    const std::string& baseDir,
    std::vector<ImageResource>& outImages
) {
    std::unordered_map<std::string, std::string> keyToHref;
    std::string result;
    result.reserve(xhtml.size());

    size_t i = 0;
    const size_t n = xhtml.size();
    while (i < n) {
        if (xhtml[i] == '<' && i + 4 < n &&
            (xhtml[i + 1] == 'i' || xhtml[i + 1] == 'I') &&
            (xhtml[i + 2] == 'm' || xhtml[i + 2] == 'M') &&
            (xhtml[i + 3] == 'g' || xhtml[i + 3] == 'G') &&
            (IsAsciiSpace(static_cast<unsigned char>(xhtml[i + 4])) || xhtml[i + 4] == '/')) {

            size_t tagEnd = xhtml.find('>', i + 4);
            if (tagEnd != std::string::npos) {
                std::string tag = xhtml.substr(i, tagEnd - i + 1);
                std::string src = ExtractAttrValue(tag, "src");
                std::string origSrc = ExtractAttrValue(tag, "data-original-src");
                std::string alt = ExtractAttrValue(tag, "alt");
                std::string width = ExtractAttrValue(tag, "width");
                std::string style = ExtractAttrValue(tag, "style");

                std::string resolvedHref;
                auto registerImage = [&](const std::string& dedupKey, const std::string& mime, std::vector<uint8_t>&& bytes) {
                    auto it = keyToHref.find(dedupKey);
                    if (it != keyToHref.end()) {
                        resolvedHref = it->second;
                        return;
                    }
                    std::ostringstream idxStr;
                    idxStr << std::setw(3) << std::setfill('0') << (outImages.size() + 1);
                    ImageResource res;
                    res.id = "img_" + idxStr.str();
                    res.mediaType = mime;
                    res.href = "images/" + res.id + "." + GetExtFromMime(mime);
                    res.data = std::move(bytes);
                    resolvedHref = res.href;
                    keyToHref[dedupKey] = resolvedHref;
                    outImages.push_back(std::move(res));
                };

                // 优先尝试解析本地文件路径（或 data-original-src），其次解析 Base64 Data URL
                std::string localPath = ResolveLocalImagePath(src, baseDir);
                if (localPath.empty() && !origSrc.empty()) {
                    localPath = ResolveLocalImagePath(origSrc, baseDir);
                }

                if (!localPath.empty()) {
                    auto it = keyToHref.find(localPath);
                    if (it != keyToHref.end()) {
                        resolvedHref = it->second;
                    } else {
                        std::vector<uint8_t> bytes;
                        if (ReadBinaryFile(localPath, bytes)) {
                            wxFileName fn(wxString::FromUTF8(localPath));
                            std::string extLower = std::string(fn.GetExt().Lower().ToUTF8().data());
                            // BMP 在主流 EPUB 阅读器中支持不佳，自动转码为 PNG
                            if (extLower == "bmp") {
                                wxImage bmpImg;
                                wxMemoryInputStream inStream(bytes.data(), bytes.size());
                                if (bmpImg.LoadFile(inStream, wxBITMAP_TYPE_BMP) && bmpImg.IsOk()) {
                                    wxMemoryOutputStream pngOut;
                                    if (bmpImg.SaveFile(pngOut, wxBITMAP_TYPE_PNG) && pngOut.GetLength() > 0) {
                                        bytes.resize(pngOut.GetLength());
                                        pngOut.CopyTo(bytes.data(), bytes.size());
                                        extLower = "png";
                                    }
                                }
                            }
                            registerImage(localPath, GetMimeFromExt(extLower), std::move(bytes));
                        }
                    }
                } else if (src.rfind("data:image/", 0) == 0) {
                    auto it = keyToHref.find(src);
                    if (it != keyToHref.end()) {
                        resolvedHref = it->second;
                    } else {
                        std::string mime;
                        std::vector<uint8_t> bytes;
                        if (DecodeDataUrlImage(src, mime, bytes)) {
                            registerImage(src, mime, std::move(bytes));
                        }
                    }
                }

                if (!resolvedHref.empty()) {
                    // 构建符合 EPUB 3 规范的自闭合 <img ... />
                    std::string rebuilt = "<img src=\"../" + resolvedHref + "\" alt=\"" + EscapeXml(alt) + "\"";
                    if (!width.empty()) {
                        rebuilt += " width=\"" + EscapeXml(width) + "\"";
                    }
                    if (!style.empty()) {
                        rebuilt += " style=\"" + EscapeXml(style) + "\"";
                    }
                    rebuilt += " />";
                    result += rebuilt;
                } else if (!src.empty()) {
                    // 未能解析为本地资源时，确保语法合法（自闭合且含 alt）
                    std::string rebuilt = "<img src=\"" + EscapeXml(src) + "\" alt=\"" + EscapeXml(alt) + "\" />";
                    result += rebuilt;
                }

                i = tagEnd + 1;
                continue;
            }
        }
        result += xhtml[i];
        ++i;
    }

    return result;
}

// 按 <h1> 或 <h2> 自动拆分章节并提取目录标题
std::vector<ChapterItem> SplitIntoChapters(const std::string& bodyXhtml, const std::string& fallbackTitle) {
    auto splitByTag = [&](const std::string& tagName) -> std::vector<ChapterItem> {
        std::regex headingRe("<" + tagName + "\\b[^>]*>([\\s\\S]*?)</" + tagName + ">", std::regex::icase);
        std::vector<std::pair<size_t, std::string>> splits;

        for (std::sregex_iterator it(bodyXhtml.begin(), bodyXhtml.end(), headingRe), end; it != end; ++it) {
            size_t pos = static_cast<size_t>(it->position());
            std::string title = StripHtmlTags((*it)[1].str());
            if (title.empty()) {
                title = fallbackTitle;
            }
            splits.emplace_back(pos, title);
        }

        if (splits.empty()) {
            return {};
        }

        std::vector<ChapterItem> chapters;
        // 若首个标题前存在实质内容，将其作为前言章节或并入首章
        std::string preamble = TrimWhitespace(bodyXhtml.substr(0, splits[0].first));
        if (!preamble.empty() && !StripHtmlTags(preamble).empty()) {
            ChapterItem pre;
            pre.title = fallbackTitle;
            pre.bodyXhtml = preamble;
            chapters.push_back(std::move(pre));
        }

        for (size_t idx = 0; idx < splits.size(); ++idx) {
            size_t startPos = splits[idx].first;
            size_t endPos = (idx + 1 < splits.size()) ? splits[idx + 1].first : bodyXhtml.size();
            std::string chunk = TrimWhitespace(bodyXhtml.substr(startPos, endPos - startPos));
            if (chunk.empty()) continue;

            ChapterItem ch;
            ch.title = splits[idx].second;
            ch.bodyXhtml = std::move(chunk);
            chapters.push_back(std::move(ch));
        }
        return chapters;
    };

    std::vector<ChapterItem> chapters = splitByTag("h1");
    if (chapters.size() < 2) {
        auto h2Chapters = splitByTag("h2");
        if (h2Chapters.size() >= 2) {
            chapters = std::move(h2Chapters);
        }
    }

    if (chapters.empty()) {
        ChapterItem single;
        single.title = fallbackTitle;
        single.bodyXhtml = bodyXhtml;
        chapters.push_back(std::move(single));
    }

    for (size_t i = 0; i < chapters.size(); ++i) {
        std::ostringstream idxStr;
        idxStr << std::setw(3) << std::setfill('0') << (i + 1);
        chapters[i].id = "ch_" + idxStr.str();
        chapters[i].href = "text/" + chapters[i].id + ".xhtml";
        chapters[i].hasMathMl = (chapters[i].bodyXhtml.find("<math") != std::string::npos);
    }

    return chapters;
}

std::string BuildBookCss() {
    return R"(/* LinguaAlpaca EPUB 3 Adaptive Stylesheet */
body {
    font-family: -apple-system, BlinkMacSystemFont, "PingFang SC", "Hiragino Sans GB", "Microsoft YaHei", "Noto Serif CJK SC", Georgia, serif;
    line-height: 1.75;
    margin: 1.2em 1.4em;
    word-wrap: break-word;
    overflow-wrap: break-word;
}
h1, h2, h3, h4, h5, h6 {
    line-height: 1.35;
    margin-top: 1.4em;
    margin-bottom: 0.6em;
    page-break-after: avoid;
    break-after: avoid;
}
h1 { font-size: 1.65em; border-bottom: 1px solid rgba(128, 128, 128, 0.25); padding-bottom: 0.25em; }
h2 { font-size: 1.35em; }
h3 { font-size: 1.15em; }
p { margin: 0.65em 0; }
img {
    max-width: 100%;
    height: auto;
    display: block;
    margin: 0.9em auto;
}
blockquote {
    margin: 0.9em 0;
    padding: 0.35em 1em;
    border-left: 3px solid rgba(128, 128, 128, 0.45);
    opacity: 0.9;
}
pre {
    padding: 0.8em 1em;
    border: 1px solid rgba(128, 128, 128, 0.25);
    border-radius: 4px;
    overflow-x: auto;
    white-space: pre-wrap;
    font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
    font-size: 0.88em;
    line-height: 1.5;
}
code {
    font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
    font-size: 0.9em;
}
.table-wrapper {
    width: 100%;
    overflow-x: auto;
    margin: 1em 0;
}
table {
    width: 100%;
    border-collapse: collapse;
    margin: 0.8em 0;
    font-size: 0.92em;
}
th, td {
    border: 1px solid rgba(128, 128, 128, 0.35);
    padding: 0.45em 0.65em;
    text-align: left;
    vertical-align: top;
}
th {
    font-weight: bold;
    background-color: rgba(128, 128, 128, 0.12);
}
hr {
    border: none;
    border-top: 1px solid rgba(128, 128, 128, 0.28);
    margin: 1.6em 0;
}
.math-block {
    text-align: center;
    margin: 1em 0;
    overflow-x: auto;
}
.cover-page {
    margin: 0;
    padding: 0;
    text-align: center;
}
.cover-page img {
    max-width: 100%;
    max-height: 95vh;
    margin: 0 auto;
}
)";
}

std::string BuildContainerXml() {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
           "  <rootfiles>\n"
           "    <rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>\n"
           "  </rootfiles>\n"
           "</container>\n";
}

std::string BuildCoverXhtml(const std::string& title, const std::string& lang) {
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE html>\n"
        << "<html xmlns=\"http://www.w3.org/1999/xhtml\" xml:lang=\"" << EscapeXml(lang) << "\" lang=\"" << EscapeXml(lang) << "\">\n"
        << "<head>\n"
        << "  <meta charset=\"UTF-8\" />\n"
        << "  <title>" << EscapeXml(title) << "</title>\n"
        << "  <link rel=\"stylesheet\" type=\"text/css\" href=\"../styles/book.css\" />\n"
        << "</head>\n"
        << "<body class=\"cover-page\">\n"
        << "  <div><img src=\"../images/cover.jpg\" alt=\"" << EscapeXml(title) << "\" /></div>\n"
        << "</body>\n"
        << "</html>\n";
    return oss.str();
}

std::string BuildChapterXhtml(const ChapterItem& ch, const std::string& lang) {
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE html>\n"
        << "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\" "
        << "xml:lang=\"" << EscapeXml(lang) << "\" lang=\"" << EscapeXml(lang) << "\">\n"
        << "<head>\n"
        << "  <meta charset=\"UTF-8\" />\n"
        << "  <title>" << EscapeXml(ch.title) << "</title>\n"
        << "  <link rel=\"stylesheet\" type=\"text/css\" href=\"../styles/book.css\" />\n"
        << "</head>\n"
        << "<body>\n"
        << ch.bodyXhtml << "\n"
        << "</body>\n"
        << "</html>\n";
    return oss.str();
}

std::string BuildNavXhtml(const std::string& bookTitle, const std::string& lang, const std::vector<ChapterItem>& chapters) {
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<!DOCTYPE html>\n"
        << "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\" "
        << "xml:lang=\"" << EscapeXml(lang) << "\" lang=\"" << EscapeXml(lang) << "\">\n"
        << "<head>\n"
        << "  <meta charset=\"UTF-8\" />\n"
        << "  <title>" << EscapeXml(bookTitle) << "</title>\n"
        << "  <link rel=\"stylesheet\" type=\"text/css\" href=\"styles/book.css\" />\n"
        << "</head>\n"
        << "<body>\n"
        << "  <nav epub:type=\"toc\" id=\"toc\">\n"
        << "    <h1>" << EscapeXml(bookTitle) << "</h1>\n"
        << "    <ol>\n";
    for (const auto& ch : chapters) {
        oss << "      <li><a href=\"" << ch.href << "\">" << EscapeXml(ch.title) << "</a></li>\n";
    }
    oss << "    </ol>\n"
        << "  </nav>\n"
        << "</body>\n"
        << "</html>\n";
    return oss.str();
}

std::string BuildTocNcx(const std::string& bookUid, const std::string& bookTitle, const std::vector<ChapterItem>& chapters) {
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\">\n"
        << "  <head>\n"
        << "    <meta name=\"dtb:uid\" content=\"urn:uuid:" << bookUid << "\"/>\n"
        << "    <meta name=\"dtb:depth\" content=\"1\"/>\n"
        << "    <meta name=\"dtb:totalPageCount\" content=\"0\"/>\n"
        << "    <meta name=\"dtb:maxPageNumber\" content=\"0\"/>\n"
        << "  </head>\n"
        << "  <docTitle><text>" << EscapeXml(bookTitle) << "</text></docTitle>\n"
        << "  <navMap>\n";
    for (size_t i = 0; i < chapters.size(); ++i) {
        oss << "    <navPoint id=\"navPoint-" << (i + 1) << "\" playOrder=\"" << (i + 1) << "\">\n"
            << "      <navLabel><text>" << EscapeXml(chapters[i].title) << "</text></navLabel>\n"
            << "      <content src=\"" << chapters[i].href << "\"/>\n"
            << "    </navPoint>\n";
    }
    oss << "  </navMap>\n"
        << "</ncx>\n";
    return oss.str();
}

std::string BuildContentOpf(
    const std::string& bookUid,
    const std::string& bookTitle,
    const std::string& author,
    const std::string& lang,
    bool hasCover,
    const std::vector<ChapterItem>& chapters,
    const std::vector<ImageResource>& images
) {
    std::ostringstream oss;
    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"bookid\">\n"
        << "  <metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
        << "    <dc:identifier id=\"bookid\">urn:uuid:" << bookUid << "</dc:identifier>\n"
        << "    <dc:title>" << EscapeXml(bookTitle) << "</dc:title>\n"
        << "    <dc:creator>" << EscapeXml(author) << "</dc:creator>\n"
        << "    <dc:language>" << EscapeXml(lang) << "</dc:language>\n"
        << "    <meta property=\"dcterms:modified\">" << CurrentUtcIso8601() << "</meta>\n";
    if (hasCover) {
        oss << "    <meta name=\"cover\" content=\"cover-image\"/>\n";
    }
    oss << "  </metadata>\n"
        << "  <manifest>\n"
        << "    <item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n"
        << "    <item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n"
        << "    <item id=\"css\" href=\"styles/book.css\" media-type=\"text/css\"/>\n";
    if (hasCover) {
        oss << "    <item id=\"cover-image\" href=\"images/cover.jpg\" media-type=\"image/jpeg\" properties=\"cover-image\"/>\n"
            << "    <item id=\"cover\" href=\"text/cover.xhtml\" media-type=\"application/xhtml+xml\"/>\n";
    }
    for (const auto& img : images) {
        oss << "    <item id=\"" << img.id << "\" href=\"" << img.href << "\" media-type=\"" << img.mediaType << "\"/>\n";
    }
    for (const auto& ch : chapters) {
        oss << "    <item id=\"" << ch.id << "\" href=\"" << ch.href << "\" media-type=\"application/xhtml+xml\"";
        if (ch.hasMathMl) {
            oss << " properties=\"mathml\"";
        }
        oss << "/>\n";
    }
    oss << "  </manifest>\n"
        << "  <spine toc=\"ncx\">\n";
    if (hasCover) {
        oss << "    <itemref idref=\"cover\"/>\n";
    }
    for (const auto& ch : chapters) {
        oss << "    <itemref idref=\"" << ch.id << "\"/>\n";
    }
    oss << "  </spine>\n"
        << "</package>\n";
    return oss.str();
}

bool WriteZipTextEntry(wxZipOutputStream& zip, const std::string& entryPath, const std::string& content, bool storeUncompressed = false) {
    auto* entry = new wxZipEntry(wxString::FromUTF8(entryPath));
    entry->SetIsText(true);
    if (storeUncompressed) {
        entry->SetMethod(wxZIP_METHOD_STORE);
    }
    if (!zip.PutNextEntry(entry)) {
        return false;
    }
    if (!content.empty()) {
        zip.Write(content.data(), content.size());
    }
    return zip.IsOk();
}

bool WriteZipBinaryEntry(wxZipOutputStream& zip, const std::string& entryPath, const std::vector<uint8_t>& bytes) {
    auto* entry = new wxZipEntry(wxString::FromUTF8(entryPath));
    entry->SetIsText(false);
    if (!zip.PutNextEntry(entry)) {
        return false;
    }
    if (!bytes.empty()) {
        zip.Write(bytes.data(), bytes.size());
    }
    return zip.IsOk();
}

// 轻量行内 Markdown 转义（供无 WebView 兜底模式使用）
std::string ConvertInlineMarkdown(const std::string& line) {
    // 处理 Markdown 图片 ![alt](src)
    std::string out;
    size_t i = 0;
    const size_t n = line.size();
    while (i < n) {
        if (line[i] == '!' && i + 1 < n && line[i + 1] == '[') {
            size_t altEnd = line.find(']', i + 2);
            if (altEnd != std::string::npos && altEnd + 1 < n && line[altEnd + 1] == '(') {
                size_t urlEnd = line.find(')', altEnd + 2);
                if (urlEnd != std::string::npos) {
                    std::string alt = line.substr(i + 2, altEnd - (i + 2));
                    std::string url = TrimWhitespace(line.substr(altEnd + 2, urlEnd - (altEnd + 2)));
                    out += "<img src=\"" + EscapeXml(url) + "\" alt=\"" + EscapeXml(alt) + "\" />";
                    i = urlEnd + 1;
                    continue;
                }
            }
        }
        // 保留已有的内联 <img ...> 标签，供后续图片提取器处理
        if (line[i] == '<' && i + 4 < n &&
            (line[i + 1] == 'i' || line[i + 1] == 'I') &&
            (line[i + 2] == 'm' || line[i + 2] == 'M') &&
            (line[i + 3] == 'g' || line[i + 3] == 'G') &&
            IsAsciiSpace(static_cast<unsigned char>(line[i + 4]))) {
            size_t tagEnd = line.find('>', i + 4);
            if (tagEnd != std::string::npos) {
                out += line.substr(i, tagEnd - i + 1);
                i = tagEnd + 1;
                continue;
            }
        }
        // 行内代码 `code`
        if (line[i] == '`') {
            size_t endTick = line.find('`', i + 1);
            if (endTick != std::string::npos) {
                out += "<code>" + EscapeXml(line.substr(i + 1, endTick - i - 1)) + "</code>";
                i = endTick + 1;
                continue;
            }
        }
        // 粗体 **text**
        if (i + 1 < n && line[i] == '*' && line[i + 1] == '*') {
            size_t endBold = line.find("**", i + 2);
            if (endBold != std::string::npos) {
                out += "<strong>" + EscapeXml(line.substr(i + 2, endBold - i - 2)) + "</strong>";
                i = endBold + 2;
                continue;
            }
        }
        out += EscapeXml(std::string(1, line[i]));
        ++i;
    }
    return out;
}

} // namespace

std::string EpubExporter::ConvertMarkdownToFallbackXhtml(const std::string& markdown) {
    std::istringstream iss(markdown);
    std::ostringstream oss;
    std::string line;
    bool inCodeBlock = false;
    bool inUl = false;
    std::string codeBuffer;

    auto closeUlIfNeeded = [&]() {
        if (inUl) {
            oss << "</ul>\n";
            inUl = false;
        }
    };

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::string trimmed = TrimWhitespace(line);

        if (trimmed.rfind("```", 0) == 0 || trimmed.rfind("~~~", 0) == 0) {
            closeUlIfNeeded();
            if (!inCodeBlock) {
                inCodeBlock = true;
                codeBuffer.clear();
            } else {
                oss << "<pre><code>" << EscapeXml(codeBuffer) << "</code></pre>\n";
                inCodeBlock = false;
            }
            continue;
        }

        if (inCodeBlock) {
            if (!codeBuffer.empty()) codeBuffer += '\n';
            codeBuffer += line;
            continue;
        }

        if (trimmed.empty()) {
            closeUlIfNeeded();
            continue;
        }

        if (trimmed == "---" || trimmed == "***" || trimmed == "___") {
            closeUlIfNeeded();
            oss << "<hr />\n";
            continue;
        }

        // 标题 #..######
        size_t hashCount = 0;
        while (hashCount < trimmed.size() && hashCount < 6 && trimmed[hashCount] == '#') {
            ++hashCount;
        }
        if (hashCount > 0 && hashCount < trimmed.size() && trimmed[hashCount] == ' ') {
            closeUlIfNeeded();
            std::string headingText = TrimWhitespace(trimmed.substr(hashCount + 1));
            oss << "<h" << hashCount << ">" << ConvertInlineMarkdown(headingText) << "</h" << hashCount << ">\n";
            continue;
        }

        // 无序列表
        if (trimmed.size() >= 2 && (trimmed[0] == '-' || trimmed[0] == '*') && trimmed[1] == ' ') {
            if (!inUl) {
                oss << "<ul>\n";
                inUl = true;
            }
            oss << "  <li>" << ConvertInlineMarkdown(TrimWhitespace(trimmed.substr(2))) << "</li>\n";
            continue;
        }

        closeUlIfNeeded();

        // 引用块
        if (trimmed[0] == '>') {
            std::string quoteText = TrimWhitespace(trimmed.substr(1));
            oss << "<blockquote><p>" << ConvertInlineMarkdown(quoteText) << "</p></blockquote>\n";
            continue;
        }

        oss << "<p>" << ConvertInlineMarkdown(trimmed) << "</p>\n";
    }

    if (inCodeBlock) {
        oss << "<pre><code>" << EscapeXml(codeBuffer) << "</code></pre>\n";
    }
    closeUlIfNeeded();
    return oss.str();
}

bool EpubExporter::ExportToEpub(
    const std::string& markdown,
    const std::string& baseDir,
    const std::string& outputPath,
    const EpubExportOptions& options,
    const std::string& preRenderedXhtml
) {
    if (outputPath.empty()) {
        return false;
    }

    std::string bodyXhtml = TrimWhitespace(preRenderedXhtml);
    if (bodyXhtml.empty()) {
        bodyXhtml = ConvertMarkdownToFallbackXhtml(markdown);
    }
    if (bodyXhtml.empty()) {
        bodyXhtml = "<p></p>";
    }

    bodyXhtml = SanitizeHtmlEntitiesForXml(bodyXhtml);

    std::vector<ImageResource> images;
    bodyXhtml = ExtractAndRewriteImages(bodyXhtml, baseDir, images);

    std::string bookTitle = options.title;
    if (bookTitle.empty()) {
        wxFileName outFn(wxString::FromUTF8(outputPath));
        bookTitle = std::string(outFn.GetName().ToUTF8().data());
    }
    if (bookTitle.empty()) {
        bookTitle = "OCR Document";
    }

    std::string author = options.author.empty() ? "LinguaAlpaca" : options.author;
    std::string lang = options.language.empty() ? DetectLanguageTag(markdown.empty() ? bodyXhtml : markdown) : options.language;
    std::string bookUid = GenerateUuidV4();

    std::vector<uint8_t> coverJpeg;
    bool hasCover = false;
    if (options.includeCover && !options.coverSourcePath.empty()) {
        hasCover = GenerateCoverJpeg(options.coverSourcePath, coverJpeg);
    }

    std::vector<ChapterItem> chapters = SplitIntoChapters(bodyXhtml, bookTitle);

    // 确保输出目录存在
    wxFileName outFileName(wxString::FromUTF8(outputPath));
    wxString outDir = outFileName.GetPath();
    if (!outDir.IsEmpty() && !wxDirExists(outDir)) {
        wxFileName::Mkdir(outDir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);
    }

    wxFFileOutputStream fileOut(wxString::FromUTF8(outputPath));
    if (!fileOut.IsOk()) {
        LOG_ERROR("EpubExporter", "Failed to open EPUB output file for writing: " + outputPath);
        return false;
    }

    wxZipOutputStream zipOut(fileOut);
    if (!zipOut.IsOk()) {
        LOG_ERROR("EpubExporter", "Failed to initialize wxZipOutputStream for: " + outputPath);
        return false;
    }

    // 1. EPUB 规范强制要求：mimetype 必须是 ZIP 第一个条目，无压缩且不含换行符
    if (!WriteZipTextEntry(zipOut, "mimetype", "application/epub+zip", true)) {
        return false;
    }

    // 2. META-INF/container.xml
    if (!WriteZipTextEntry(zipOut, "META-INF/container.xml", BuildContainerXml())) {
        return false;
    }

    // 3. OEBPS 核心包文件与样式
    if (!WriteZipTextEntry(zipOut, "OEBPS/content.opf", BuildContentOpf(bookUid, bookTitle, author, lang, hasCover, chapters, images))) {
        return false;
    }
    if (!WriteZipTextEntry(zipOut, "OEBPS/nav.xhtml", BuildNavXhtml(bookTitle, lang, chapters))) {
        return false;
    }
    if (!WriteZipTextEntry(zipOut, "OEBPS/toc.ncx", BuildTocNcx(bookUid, bookTitle, chapters))) {
        return false;
    }
    if (!WriteZipTextEntry(zipOut, "OEBPS/styles/book.css", BuildBookCss())) {
        return false;
    }

    // 4. 自动封面页与封面图
    if (hasCover) {
        if (!WriteZipBinaryEntry(zipOut, "OEBPS/images/cover.jpg", coverJpeg)) {
            return false;
        }
        if (!WriteZipTextEntry(zipOut, "OEBPS/text/cover.xhtml", BuildCoverXhtml(bookTitle, lang))) {
            return false;
        }
    }

    // 5. 正文图片资源
    for (const auto& img : images) {
        if (!WriteZipBinaryEntry(zipOut, "OEBPS/" + img.href, img.data)) {
            return false;
        }
    }

    // 6. 章节 XHTML
    for (const auto& ch : chapters) {
        if (!WriteZipTextEntry(zipOut, "OEBPS/" + ch.href, BuildChapterXhtml(ch, lang))) {
            return false;
        }
    }

    if (!zipOut.Close() || !fileOut.Close()) {
        LOG_ERROR("EpubExporter", "Failed to finalize EPUB archive: " + outputPath);
        return false;
    }

    LOG_INFO("EpubExporter", "Exported EPUB successfully: " + outputPath +
                                 " (chapters=" + std::to_string(chapters.size()) +
                                 ", images=" + std::to_string(images.size()) +
                                 ", cover=" + std::string(hasCover ? "yes" : "no") + ")");
    return true;
}

} // namespace LinguaAlpaca
