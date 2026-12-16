#include <catch2/catch.hpp>
#include "core/markdown/EpubExporter.hpp"

#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/stdpaths.h>
#include <wx/wfstream.h>
#include <wx/zipstrm.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace LinguaAlpaca;

namespace {

struct ZipReadResult {
    std::vector<std::string> entryOrder;
    std::map<std::string, int> entryMethod;
    std::map<std::string, std::string> entryData;
};

ZipReadResult ReadAllZipEntries(const std::string& zipPath) {
    ZipReadResult res;
    wxFFileInputStream fileIn(wxString::FromUTF8(zipPath));
    REQUIRE(fileIn.IsOk());
    wxZipInputStream zipIn(fileIn);
    REQUIRE(zipIn.IsOk());

    std::unique_ptr<wxZipEntry> entry;
    while (entry.reset(zipIn.GetNextEntry()), entry != nullptr) {
        std::string name = std::string(entry->GetName().ToUTF8().data());
        res.entryOrder.push_back(name);
        res.entryMethod[name] = entry->GetMethod();

        std::string content;
        char buf[4096];
        while (!zipIn.Eof()) {
            zipIn.Read(buf, sizeof(buf));
            size_t n = zipIn.LastRead();
            if (n > 0) {
                content.append(buf, n);
            } else {
                break;
            }
        }
        res.entryData[name] = std::move(content);
    }
    return res;
}

std::string MakeTempDir(const std::string& suffix) {
    wxString dir = wxStandardPaths::Get().GetTempDir() + wxFileName::GetPathSeparator() + wxString::FromUTF8("LinguaAlpaca_epub_test_" + suffix);
    if (!wxDirExists(dir)) {
        wxFileName::Mkdir(dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);
    }
    return std::string(dir.ToUTF8().data());
}

} // namespace

TEST_CASE("EpubExporter creates valid EPUB 3 archive with chapter splitting and TOC", "[EpubExporter]") {
    std::string tempDir = MakeTempDir("basic");
    std::string epubPath = tempDir + "/basic_book.epub";

    std::string md =
        "# 第一章 引言\n\n"
        "这是**第一章**的正文内容，包含 `inline_code` 与特殊符号 A & B < C。\n\n"
        "- 要点一\n"
        "- 要点二\n\n"
        "# 第二章 方法论\n\n"
        "> 引用段落测试\n\n"
        "---\n\n"
        "结尾段落。\n";

    EpubExportOptions opts;
    opts.title = "测试电子书";
    opts.author = "LinguaAlpaca Test";
    opts.includeCover = false;

    REQUIRE(EpubExporter::ExportToEpub(md, tempDir, epubPath, opts));
    REQUIRE(wxFileExists(wxString::FromUTF8(epubPath)));

    auto zip = ReadAllZipEntries(epubPath);
    REQUIRE_FALSE(zip.entryOrder.empty());

    // 1. EPUB 规范：第一个条目必须是无压缩的 mimetype
    CHECK(zip.entryOrder[0] == "mimetype");
    CHECK(zip.entryMethod["mimetype"] == wxZIP_METHOD_STORE);
    CHECK(zip.entryData["mimetype"] == "application/epub+zip");

    // 2. 核心元数据文件存在
    REQUIRE(zip.entryData.count("META-INF/container.xml") == 1);
    REQUIRE(zip.entryData.count("OEBPS/content.opf") == 1);
    REQUIRE(zip.entryData.count("OEBPS/nav.xhtml") == 1);
    REQUIRE(zip.entryData.count("OEBPS/toc.ncx") == 1);
    REQUIRE(zip.entryData.count("OEBPS/styles/book.css") == 1);

    // 3. 自动按 H1 拆分为 2 个章节
    REQUIRE(zip.entryData.count("OEBPS/text/ch_001.xhtml") == 1);
    REQUIRE(zip.entryData.count("OEBPS/text/ch_002.xhtml") == 1);

    const std::string& opf = zip.entryData["OEBPS/content.opf"];
    CHECK(opf.find("<dc:title>测试电子书</dc:title>") != std::string::npos);
    CHECK(opf.find("<dc:language>zh-CN</dc:language>") != std::string::npos);
    CHECK(opf.find("idref=\"ch_001\"") != std::string::npos);
    CHECK(opf.find("idref=\"ch_002\"") != std::string::npos);

    const std::string& nav = zip.entryData["OEBPS/nav.xhtml"];
    CHECK(nav.find("第一章 引言") != std::string::npos);
    CHECK(nav.find("第二章 方法论") != std::string::npos);

    const std::string& ch1 = zip.entryData["OEBPS/text/ch_001.xhtml"];
    CHECK(ch1.find("A &amp; B &lt; C") != std::string::npos);
    CHECK(ch1.find("<strong>第一章</strong>") != std::string::npos);

    wxRemoveFile(wxString::FromUTF8(epubPath));
}

TEST_CASE("EpubExporter packs local images, MathML property, and auto cover image", "[EpubExporter]") {
    std::string tempDir = MakeTempDir("media");
    std::string imgsDir = tempDir + "/imgs";
    wxFileName::Mkdir(wxString::FromUTF8(imgsDir), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);

    // 生成真实测试 PNG（既用作插图，也用作封面源图）
    std::string figPath = imgsDir + "/fig1.png";
    wxImage img(120, 80);
    img.SetRGB(wxRect(0, 0, 120, 80), 40, 110, 220);
    REQUIRE(img.SaveFile(wxString::FromUTF8(figPath), wxBITMAP_TYPE_PNG));

    std::string preRenderedXhtml =
        "<h1>Math &amp; Figures</h1>\n"
        "<p>Energy equation:&nbsp;<span class=\"katex\"><math xmlns=\"http://www.w3.org/1998/Math/MathML\"><mi>E</mi><mo>=</mo><mi>m</mi><msup><mi>c</mi><mn>2</mn></msup></math></span></p>\n"
        "<p><img src=\"imgs/fig1.png\" alt=\"Demo Figure\" loading=\"lazy\" /></p>\n";

    std::string epubPath = tempDir + "/media_book.epub";
    EpubExportOptions opts;
    opts.title = "Math Book";
    opts.language = "en";
    opts.coverSourcePath = figPath;
    opts.includeCover = true;

    REQUIRE(EpubExporter::ExportToEpub("", tempDir, epubPath, opts, preRenderedXhtml));

    auto zip = ReadAllZipEntries(epubPath);

    // 验证封面图与封面页
    REQUIRE(zip.entryData.count("OEBPS/images/cover.jpg") == 1);
    CHECK(zip.entryData["OEBPS/images/cover.jpg"].size() > 100);
    REQUIRE(zip.entryData.count("OEBPS/text/cover.xhtml") == 1);

    // 验证本地插图解包并重写路径
    REQUIRE(zip.entryData.count("OEBPS/images/img_001.png") == 1);
    CHECK(zip.entryData["OEBPS/images/img_001.png"].size() > 50);

    const std::string& ch1 = zip.entryData["OEBPS/text/ch_001.xhtml"];
    CHECK(ch1.find("src=\"../images/img_001.png\"") != std::string::npos);
    CHECK(ch1.find("loading=\"lazy\"") == std::string::npos);
    CHECK(ch1.find("&nbsp;") == std::string::npos);
    CHECK(ch1.find("&#160;") != std::string::npos);

    // 验证 OPF 声明了 mathml 与 cover-image 属性
    const std::string& opf = zip.entryData["OEBPS/content.opf"];
    CHECK(opf.find("properties=\"mathml\"") != std::string::npos);
    CHECK(opf.find("properties=\"cover-image\"") != std::string::npos);
    CHECK(opf.find("<meta name=\"cover\" content=\"cover-image\"/>") != std::string::npos);

    wxRemoveFile(wxString::FromUTF8(epubPath));
    wxRemoveFile(wxString::FromUTF8(figPath));
}
