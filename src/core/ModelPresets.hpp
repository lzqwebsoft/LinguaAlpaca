#pragma once
#pragma execution_character_set("utf-8")

#include <string>
#include <vector>

namespace LinguaAlpaca::ModelPresets {

// ============================================================================
// 统一模型元数据与预设常量 (Single Source of Truth)
// 后续升级模型版本、名称、默认路径或下载链接时，仅需修改本文件即可全项目同步。
// ============================================================================

struct Translation {
    static constexpr const char* kShortName      = "Hy-MT3";
    static constexpr const char* kFamilyName     = "Tencent Hy-MT3 1.8B";
    static constexpr const char* kDisplayName    = "Tencent Hy-MT3-1.8B-GGUF";
    static constexpr const char* kDefaultName    = "Hy-MT3-1.8B-GGUF";
    static constexpr const char* kLinkLabel      = "Tencent Hy-MT3-1.8B-GGUF (HuggingFace)";
    static constexpr const char* kDownloadUrl    = "https://huggingface.co/tencent/Hy-MT3-1.8B-GGUF";
    static constexpr const char* kWelcomeSummary = "• 翻译模型推荐：Tencent Hy-MT3-1.8B-GGUF (支持 102 种语言的多语言翻译模型)";
};

struct Ocr {
    static constexpr const char* kShortName         = "PaddleOCR-VL";
    static constexpr const char* kDisplayName       = "PaddleOCR-VL-1.8-GGUF";
    static constexpr const char* kLinkLabel         = "PaddleOCR-VL-1.8-GGUF (HuggingFace)";
    static constexpr const char* kDownloadUrl       = "https://huggingface.co/PaddlePaddle/PaddleOCR-VL-1.8-GGUF";
    static constexpr const char* kDefaultModelName  = "PaddleOCR-VL-1.8.gguf";
    static constexpr const char* kDefaultModelPath  = "models/PaddleOCR-VL-1.8.gguf";
    static constexpr const char* kDefaultMmprojPath = "models/PaddleOCR-VL-1.8-mmproj.gguf";
    static constexpr const char* kWelcomeSummary    = "• 视觉识别推荐：PaddleOCR-VL-1.8-GGUF (配合 mmproj 视觉投影器)";
};

struct DocLayout {
    static constexpr const char* kShortName        = "PP-DocLayout";
    static constexpr const char* kDisplayName      = "PP-DocLayoutV4.onnx";
    static constexpr const char* kLinkLabel        = "PP-DocLayoutV4.onnx (HuggingFace)";
    static constexpr const char* kDownloadUrl      = "https://huggingface.co/PaddlePaddle/PP-DocLayoutV4_onnx";
    static constexpr const char* kDefaultModelName = "PP-DocLayoutV4.onnx";
    static constexpr const char* kDefaultModelPath = "models/PP-DocLayoutV4.onnx";
    static constexpr const char* kPathPlaceholder  = "选择 PP-DocLayoutV4 .onnx 模型文件路径";

    // 目录扫描优先顺序（从新到旧兼容用户本地已有权重，包含官方仓库默认文件名 inference.onnx）
    static const std::vector<std::string>& CandidateFileNames() {
        static const std::vector<std::string> kNames = {
            "PP-DocLayoutV4.onnx",
            "inference.onnx",
            "PP-DocLayoutV3.onnx",
            "PP-DocLayoutV2.onnx",
            "model.onnx"
        };
        return kNames;
    }

    // 默认相对路径兜底探测顺序
    static const std::vector<std::string>& DefaultCandidatePaths() {
        static const std::vector<std::string> kPaths = {
            "models/PP-DocLayoutV4.onnx",
            "models/PP-DocLayoutV3.onnx",
            "models/PP-DocLayoutV2.onnx"
        };
        return kPaths;
    }
};

} // namespace LinguaAlpaca::ModelPresets
