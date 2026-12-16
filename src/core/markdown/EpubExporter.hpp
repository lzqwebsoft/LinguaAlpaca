#pragma once
#pragma execution_character_set("utf-8")

#include <string>

namespace LinguaAlpaca {

struct EpubExportOptions {
    std::string title;           // 电子书标题（为空时默认取文件名）
    std::string author;          // 作者名（为空时默认 "LinguaAlpaca"）
    std::string language;        // BCP-47 语言标签（如 "zh-CN" / "en"，为空时自动检测）
    std::string coverSourcePath; // 封面来源文件路径（支持 PDF 首页或任意图片，自动渲染压缩为封面）
    bool includeCover{true};     // 是否自动生成书架封面
};

/**
 * @brief 标准 EPUB 3（兼容 EPUB 2 目录）电子书导出器
 *
 * 特性：
 * - 零第三方库依赖，使用 wxWidgets 内置 wxZipOutputStream 构建严格合规的 EPUB 3 ZIP 容器
 * - mimetype 作为首条目无压缩存储 (STORE)，满足 EPUBCheck 规范
 * - 支持 WebView 预渲染的严格 XHTML + 原生 MathML 数学公式，并内置 C++ Markdown→XHTML 兜底转换器
 * - 自动将本地图片与 Base64 图片解包为独立 OEBPS/images/ 资源并重写相对引用
 * - 自动按标题层级切分章节并生成 EPUB 3 (nav.xhtml) 与 EPUB 2 (toc.ncx) 双目录
 * - 自动渲染 PDF/图片首页作为书架封面 (cover-image)
 */
class EpubExporter {
public:
    /**
     * @brief 导出文档为标准 EPUB 3 电子书文件
     * @param markdown 原始 Markdown 文本
     * @param baseDir 本地相对图片资源的基准目录（如解析输出目录）
     * @param outputPath 输出的 .epub 文件路径
     * @param options 书名、作者、语言及封面等元数据选项
     * @param preRenderedXhtml 可选的预渲染严格 XHTML 片段（由 MarkdownView::GetEpubXhtml 生成）
     * @return 成功返回 true，失败返回 false
     */
    static bool ExportToEpub(
        const std::string& markdown,
        const std::string& baseDir,
        const std::string& outputPath,
        const EpubExportOptions& options = {},
        const std::string& preRenderedXhtml = ""
    );

    /**
     * @brief 纯 C++ 兜底 Markdown → 严格 XHTML 片段转换器（无 WebView 环境或单元测试使用）
     */
    static std::string ConvertMarkdownToFallbackXhtml(const std::string& markdown);
};

} // namespace LinguaAlpaca
