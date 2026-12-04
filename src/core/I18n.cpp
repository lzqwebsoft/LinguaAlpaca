#pragma execution_character_set("utf-8")
#include "I18n.hpp"
#include "Logger.hpp"

#include <nlohmann/json.hpp>
#include <wx/filename.h>
#include <wx/intl.h>
#include <wx/stdpaths.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>

namespace LinguaAlpaca {

namespace {

void FlattenJsonObject(const nlohmann::json& obj, const std::string& prefix,
                       std::unordered_map<std::string, std::string>& outMap) {
    if (!obj.is_object()) {
        return;
    }
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const std::string& k = it.key();
        if (prefix.empty() && k == "_meta") {
            continue;
        }
        std::string fullKey = prefix.empty() ? k : (prefix + "." + k);
        if (it.value().is_object()) {
            FlattenJsonObject(it.value(), fullKey, outMap);
        } else if (it.value().is_string()) {
            outMap[fullKey] = it.value().get<std::string>();
        }
    }
}

std::string NormalizeLangCode(const std::string& raw) {
    std::string s = raw;
    std::replace(s.begin(), s.end(), '-', '_');
    return s;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

} // namespace

void I18nManager::SetResourceDir(const std::string& dir) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_customResourceDir = dir;
}

std::string I18nManager::ResolveResourceDirLocked() const {
    namespace fs = std::filesystem;
    std::error_code ec;

    if (!m_customResourceDir.empty() && fs::is_directory(fs::u8path(m_customResourceDir), ec)) {
        return m_customResourceDir;
    }

    std::vector<fs::path> candidates;

    auto toPath = [](const wxString& s) -> fs::path {
        auto utf8 = s.ToUTF8();
        return utf8 ? fs::u8path(std::string(utf8.data(), utf8.length())) : fs::path();
    };

    wxString resDir = wxStandardPaths::Get().GetResourcesDir();
    if (!resDir.IsEmpty()) {
        fs::path p = toPath(resDir);
        candidates.push_back(p / "resources" / "i18n");
        candidates.push_back(p / "i18n");
    }

    wxString exePath = wxStandardPaths::Get().GetExecutablePath();
    if (!exePath.IsEmpty()) {
        fs::path exeDir = toPath(exePath).parent_path();
        candidates.push_back(exeDir / "resources" / "i18n");
        candidates.push_back(exeDir / ".." / "Resources" / "resources" / "i18n");
        candidates.push_back(exeDir / ".." / "resources" / "i18n");
        candidates.push_back(exeDir / ".." / ".." / "resources" / "i18n");
        candidates.push_back(exeDir / ".." / ".." / ".." / "resources" / "i18n");
    }

    fs::path cwd = fs::current_path(ec);
    if (!ec && !cwd.empty()) {
        candidates.push_back(cwd / "resources" / "i18n");
        candidates.push_back(cwd / ".." / "resources" / "i18n");
    }

    for (const auto& dir : candidates) {
        if (fs::is_directory(dir, ec)) {
            fs::path canonical = fs::weakly_canonical(dir, ec);
            return (ec ? dir : canonical).u8string();
        }
    }

    return {};
}

void I18nManager::ScanAvailableLanguages() {
    namespace fs = std::filesystem;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_availableLanguages.clear();

    std::string i18nDir = ResolveResourceDirLocked();
    if (i18nDir.empty()) {
        LOG_WARN("I18n", "Could not locate resources/i18n directory.");
        return;
    }

    std::error_code ec;
    fs::directory_iterator it(fs::u8path(i18nDir), ec);
    if (ec) {
        LOG_WARN("I18n", "Failed to open i18n directory: " + i18nDir);
        return;
    }

    for (const auto& entry : it) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const fs::path& p = entry.path();
        if (p.extension() != ".json") {
            continue;
        }
        std::string filePath = p.u8string();

        try {
            std::ifstream ifs(p);
            if (ifs.is_open()) {
                nlohmann::json j = nlohmann::json::parse(ifs);
                LanguagePackMeta meta;
                meta.filePath = filePath;
                if (j.contains("_meta") && j["_meta"].is_object()) {
                    const auto& m = j["_meta"];
                    meta.code = m.value("code", "");
                    meta.name = m.value("name", "");
                    meta.fallback = m.value("fallback", "zh_CN");
                }
                if (meta.code.empty()) {
                    meta.code = p.stem().u8string();
                }
                if (meta.name.empty()) {
                    meta.name = meta.code;
                }
                if (!meta.code.empty()) {
                    m_availableLanguages.push_back(std::move(meta));
                }
            }
        } catch (const std::exception& e) {
            LOG_ERROR("I18n", "Failed to parse language pack metadata '" + filePath + "': " + e.what());
        }
    }

    // 固定排序：zh_CN 优先，其次 en_US，其余按 code 字典序
    std::sort(m_availableLanguages.begin(), m_availableLanguages.end(),
              [](const LanguagePackMeta& a, const LanguagePackMeta& b) {
                  auto rank = [](const std::string& c) -> int {
                      if (c == "zh_CN") return 0;
                      if (c == "en_US") return 1;
                      return 2;
                  };
                  int ra = rank(a.code);
                  int rb = rank(b.code);
                  if (ra != rb) return ra < rb;
                  return a.code < b.code;
              });

    LOG_INFO("I18n", "Discovered " + std::to_string(m_availableLanguages.size()) + " language packs in " + i18nDir);
}

std::string I18nManager::FindFileForCodeLocked(const std::string& code) const {
    for (const auto& meta : m_availableLanguages) {
        if (meta.code == code) {
            return meta.filePath;
        }
    }
    return {};
}

bool I18nManager::LoadPackFileLocked(const std::string& filePath,
                                     std::unordered_map<std::string, std::string>& outMap) const {
    if (filePath.empty()) {
        return false;
    }
    try {
        std::ifstream ifs(filePath);
        if (!ifs.is_open()) {
            LOG_ERROR("I18n", "Cannot open language file: " + filePath);
            return false;
        }
        nlohmann::json j = nlohmann::json::parse(ifs);
        outMap.clear();
        FlattenJsonObject(j, "", outMap);
        return true;
    } catch (const std::exception& e) {
        LOG_ERROR("I18n", "JSON parse error in '" + filePath + "': " + e.what());
        return false;
    }
}

std::string I18nManager::DetectSystemLanguage() const {
    int sysLang = wxLocale::GetSystemLanguage();
    wxString canonical = wxLocale::GetLanguageCanonicalName(sysLang);
    auto utf8 = canonical.ToUTF8();
    std::string raw = utf8 ? std::string(utf8.data(), utf8.length()) : "";
    std::string norm = NormalizeLangCode(raw);
    std::string lower = ToLowerAscii(norm);

    std::lock_guard<std::mutex> lock(m_mutex);

    // 1. 精确匹配可用语言包
    for (const auto& meta : m_availableLanguages) {
        if (ToLowerAscii(meta.code) == lower) {
            return meta.code;
        }
    }

    // 2. 前缀匹配 (zh -> zh_CN, en -> en_US)
    std::string prefix = lower.substr(0, lower.find('_'));
    if (!prefix.empty()) {
        for (const auto& meta : m_availableLanguages) {
            std::string metaLower = ToLowerAscii(meta.code);
            if (metaLower.rfind(prefix, 0) == 0) {
                return meta.code;
            }
        }
    }

    // 3. 兜底
    if (prefix == "zh") return "zh_CN";
    if (!m_availableLanguages.empty()) {
        for (const auto& meta : m_availableLanguages) {
            if (meta.code == "en_US") return "en_US";
        }
        return m_availableLanguages.front().code;
    }
    return "zh_CN";
}

std::string I18nManager::ResolveLanguageCodeLocked(const std::string& preference) const {
    if (preference.empty() || preference == "auto") {
        // 避免锁重入，直接内联匹配逻辑
        int sysLang = wxLocale::GetSystemLanguage();
        wxString canonical = wxLocale::GetLanguageCanonicalName(sysLang);
        auto utf8 = canonical.ToUTF8();
        std::string raw = utf8 ? std::string(utf8.data(), utf8.length()) : "";
        std::string lower = ToLowerAscii(NormalizeLangCode(raw));
        for (const auto& meta : m_availableLanguages) {
            if (ToLowerAscii(meta.code) == lower) {
                return meta.code;
            }
        }
        std::string prefix = lower.substr(0, lower.find('_'));
        if (!prefix.empty()) {
            for (const auto& meta : m_availableLanguages) {
                if (ToLowerAscii(meta.code).rfind(prefix, 0) == 0) {
                    return meta.code;
                }
            }
        }
        if (prefix == "zh") return "zh_CN";
        for (const auto& meta : m_availableLanguages) {
            if (meta.code == "en_US") return "en_US";
        }
        return m_availableLanguages.empty() ? "zh_CN" : m_availableLanguages.front().code;
    }

    std::string norm = NormalizeLangCode(preference);
    for (const auto& meta : m_availableLanguages) {
        if (meta.code == norm) {
            return meta.code;
        }
    }

    // 尝试前缀匹配
    std::string prefix = ToLowerAscii(norm.substr(0, norm.find('_')));
    for (const auto& meta : m_availableLanguages) {
        if (ToLowerAscii(meta.code).rfind(prefix, 0) == 0) {
            return meta.code;
        }
    }

    return m_availableLanguages.empty() ? "zh_CN" : m_availableLanguages.front().code;
}

void I18nManager::Initialize(const std::string& preference) {
    ScanAvailableLanguages();

    std::lock_guard<std::mutex> lock(m_mutex);
    m_preference = preference.empty() ? "auto" : preference;
    m_missingKeysLogged.clear();

    // 加载基准兜底语言包 (优先 zh_CN，其次首个可用语言)
    std::string fallbackPath = FindFileForCodeLocked("zh_CN");
    if (fallbackPath.empty() && !m_availableLanguages.empty()) {
        fallbackPath = m_availableLanguages.front().filePath;
    }
    LoadPackFileLocked(fallbackPath, m_fallbackStrings);

    // 加载目标语言包
    std::string resolved = ResolveLanguageCodeLocked(m_preference);
    m_currentLang = resolved;
    std::string targetPath = FindFileForCodeLocked(resolved);
    if (!LoadPackFileLocked(targetPath, m_currentStrings)) {
        m_currentStrings = m_fallbackStrings;
    }

    LOG_INFO("I18n", "Initialized UI language: preference=" + m_preference + ", active=" + m_currentLang +
             " (" + std::to_string(m_currentStrings.size()) + " keys)");
}

bool I18nManager::SetLanguage(const std::string& preference) {
    std::vector<LanguageChangedCallback> callbacksCopy;
    std::string activeLang;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_availableLanguages.empty()) {
            // 尝试懒加载扫描一次
            std::string i18nDir = ResolveResourceDirLocked();
            if (!i18nDir.empty()) {
                m_mutex.unlock();
                ScanAvailableLanguages();
                m_mutex.lock();
            }
        }

        m_preference = preference.empty() ? "auto" : preference;
        std::string resolved = ResolveLanguageCodeLocked(m_preference);

        std::unordered_map<std::string, std::string> loaded;
        std::string targetPath = FindFileForCodeLocked(resolved);
        if (!LoadPackFileLocked(targetPath, loaded)) {
            if (m_fallbackStrings.empty()) {
                return false;
            }
            loaded = m_fallbackStrings;
        }

        m_currentLang = resolved;
        m_currentStrings = std::move(loaded);
        m_missingKeysLogged.clear();
        activeLang = m_currentLang;

        callbacksCopy.reserve(m_callbacks.size());
        for (const auto& pair : m_callbacks) {
            if (pair.second) {
                callbacksCopy.push_back(pair.second);
            }
        }
    }

    LOG_INFO("I18n", "Switched UI language: preference=" + preference + ", active=" + activeLang);

    for (const auto& cb : callbacksCopy) {
        cb(activeLang);
    }
    return true;
}

std::string I18nManager::GetPreference() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_preference;
}

std::string I18nManager::GetCurrentLanguage() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_currentLang;
}

std::vector<LanguagePackMeta> I18nManager::GetAvailableLanguages() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_availableLanguages;
}

bool I18nManager::HasKey(const std::string& key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_currentStrings.find(key) != m_currentStrings.end() ||
           m_fallbackStrings.find(key) != m_fallbackStrings.end();
}

std::string I18nManager::GetString(const std::string& key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_currentStrings.find(key);
    if (it != m_currentStrings.end()) {
        return it->second;
    }
    auto fb = m_fallbackStrings.find(key);
    if (fb != m_fallbackStrings.end()) {
        return fb->second;
    }
    if (m_missingKeysLogged.insert(key).second) {
        LOG_WARN("I18n", "Missing translation key: " + key);
    }
    return key;
}

std::string I18nManager::GetLanguageDisplayName(LanguageCode code) const {
    std::string key = "lang." + LanguageHelper::GetCodeName(code);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_currentStrings.find(key);
        if (it != m_currentStrings.end()) {
            return it->second;
        }
        auto fb = m_fallbackStrings.find(key);
        if (fb != m_fallbackStrings.end()) {
            return fb->second;
        }
    }
    return LanguageHelper::GetDisplayName(code);
}

std::string I18nManager::FormatArgs(const std::string& key, const std::vector<std::string>& args) const {
    std::string tmpl = GetString(key);
    if (args.empty()) {
        return tmpl;
    }

    std::string result;
    result.reserve(tmpl.size() + args.size() * 8);

    for (size_t i = 0; i < tmpl.size(); ++i) {
        if (tmpl[i] == '{') {
            size_t closePos = tmpl.find('}', i + 1);
            if (closePos != std::string::npos && closePos > i + 1) {
                bool allDigits = true;
                for (size_t j = i + 1; j < closePos; ++j) {
                    if (!std::isdigit(static_cast<unsigned char>(tmpl[j]))) {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits) {
                    size_t idx = static_cast<size_t>(std::stoul(tmpl.substr(i + 1, closePos - i - 1)));
                    if (idx < args.size()) {
                        result += args[idx];
                        i = closePos;
                        continue;
                    }
                }
            }
        }
        result.push_back(tmpl[i]);
    }
    return result;
}

size_t I18nManager::AddLanguageChangedCallback(LanguageChangedCallback cb) {
    std::lock_guard<std::mutex> lock(m_mutex);
    size_t id = m_nextCallbackId++;
    m_callbacks.emplace_back(id, std::move(cb));
    return id;
}

void I18nManager::RemoveLanguageChangedCallback(size_t id) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_callbacks.erase(
        std::remove_if(m_callbacks.begin(), m_callbacks.end(),
                       [id](const auto& pair) { return pair.first == id; }),
        m_callbacks.end());
}

void I18nManager::ClearCallbacks() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_callbacks.clear();
}

} // namespace LinguaAlpaca
