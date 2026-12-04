#pragma once
#pragma execution_character_set("utf-8")

#include "Types.hpp"
#include <wx/string.h>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace LinguaAlpaca {

struct LanguagePackMeta {
    std::string code;     // e.g. "zh_CN", "en_US"
    std::string name;     // Native display name, e.g. "简体中文", "English"
    std::string fallback; // Fallback language code, e.g. "zh_CN"
    std::string filePath; // Full path to JSON file
};

using LanguageChangedCallback = std::function<void(const std::string& langCode)>;

namespace detail {
inline std::string ToI18nArg(const std::string& v) { return v; }
inline std::string ToI18nArg(const char* v) { return v ? std::string(v) : std::string(); }
inline std::string ToI18nArg(std::string_view v) { return std::string(v); }
inline std::string ToI18nArg(const wxString& v) {
    auto utf8 = v.ToUTF8();
    return utf8 ? std::string(utf8.data(), utf8.length()) : std::string();
}
template <typename T, typename std::enable_if<std::is_arithmetic<T>::value, int>::type = 0>
inline std::string ToI18nArg(T v) {
    return std::to_string(v);
}
} // namespace detail

/**
 * @brief 全局国际化与多语言资源管理器
 *
 * 从 resources/i18n/<lang>.json 动态发现并加载语言包，支持：
 * - 扁平化 O(1) 查找与三级兜底（当前语言 -> 基准语言 -> Key 本身）
 * - 位置占位符格式化 ({0}, {1}, ...)
 * - 跟随系统语言 ("auto") 与运行时热切换广播
 */
class I18nManager {
public:
    static I18nManager& GetInstance() {
        static I18nManager instance;
        return instance;
    }

    /// 初始化：扫描语言包目录并加载指定偏好语言 ("auto", "zh_CN", "en_US", ...)
    void Initialize(const std::string& preference = "auto");

    /// 指定自定义语言包目录（主要用于单元测试或外部覆盖）
    void SetResourceDir(const std::string& dir);

    /// 重新扫描语言包目录
    void ScanAvailableLanguages();

    /// 切换界面语言偏好 ("auto" 或语言代码如 "zh_CN" / "en_US")，成功时广播通知
    bool SetLanguage(const std::string& preference);

    /// 探测操作系统默认语言，并映射到可用语言包代码
    std::string DetectSystemLanguage() const;

    /// 获取用户配置偏好 ("auto" / "zh_CN" / "en_US")
    std::string GetPreference() const;

    /// 获取当前实际生效的语言代码 ("zh_CN" / "en_US")
    std::string GetCurrentLanguage() const;

    /// 获取所有已发现的可用语言包列表
    std::vector<LanguagePackMeta> GetAvailableLanguages() const;

    /// 是否存在指定 Key（检查当前语言包与兜底语言包）
    bool HasKey(const std::string& key) const;

    /// 获取 UTF-8 std::string 文本
    std::string GetString(const std::string& key) const;

    /// 获取 wxString 文本
    wxString GetWxString(const std::string& key) const {
        return wxString::FromUTF8(GetString(key));
    }

    /// 获取翻译语种的本地化 UI 显示名（不影响发送给模型的 Prompt 语言名）
    std::string GetLanguageDisplayName(LanguageCode code) const;
    wxString GetLanguageDisplayNameWx(LanguageCode code) const {
        return wxString::FromUTF8(GetLanguageDisplayName(code));
    }

    /// 使用位置参数 {0}, {1}, ... 格式化文本
    std::string FormatArgs(const std::string& key, const std::vector<std::string>& args) const;

    template <typename... Args>
    std::string FormatStd(const std::string& key, Args&&... args) const {
        std::vector<std::string> argList{ detail::ToI18nArg(std::forward<Args>(args))... };
        return FormatArgs(key, argList);
    }

    template <typename... Args>
    wxString FormatWx(const std::string& key, Args&&... args) const {
        return wxString::FromUTF8(FormatStd(key, std::forward<Args>(args)...));
    }

    /// 注册语言变更回调，返回可用于注销的 ID
    size_t AddLanguageChangedCallback(LanguageChangedCallback cb);
    void RemoveLanguageChangedCallback(size_t id);
    void ClearCallbacks();

private:
    I18nManager() = default;
    ~I18nManager() = default;
    I18nManager(const I18nManager&) = delete;
    I18nManager& operator=(const I18nManager&) = delete;

    std::string ResolveResourceDirLocked() const;
    std::string ResolveLanguageCodeLocked(const std::string& preference) const;
    bool LoadPackFileLocked(const std::string& filePath, std::unordered_map<std::string, std::string>& outMap) const;
    std::string FindFileForCodeLocked(const std::string& code) const;

    mutable std::mutex m_mutex;
    std::string m_customResourceDir;
    std::string m_preference{"auto"};
    std::string m_currentLang{"zh_CN"};
    std::vector<LanguagePackMeta> m_availableLanguages;
    std::unordered_map<std::string, std::string> m_currentStrings;
    std::unordered_map<std::string, std::string> m_fallbackStrings;
    mutable std::unordered_set<std::string> m_missingKeysLogged;

    size_t m_nextCallbackId{1};
    std::vector<std::pair<size_t, LanguageChangedCallback>> m_callbacks;
};

// ============================================================================
// 简洁全局翻译辅助函数
// ============================================================================

inline wxString TR(const std::string& key) {
    return I18nManager::GetInstance().GetWxString(key);
}

inline std::string TR_STD(const std::string& key) {
    return I18nManager::GetInstance().GetString(key);
}

template <typename... Args>
inline wxString TR_FMT(const std::string& key, Args&&... args) {
    return I18nManager::GetInstance().FormatWx(key, std::forward<Args>(args)...);
}

template <typename... Args>
inline std::string TR_FMT_STD(const std::string& key, Args&&... args) {
    return I18nManager::GetInstance().FormatStd(key, std::forward<Args>(args)...);
}

inline wxString TR_LANG(LanguageCode code) {
    return I18nManager::GetInstance().GetLanguageDisplayNameWx(code);
}

} // namespace LinguaAlpaca
