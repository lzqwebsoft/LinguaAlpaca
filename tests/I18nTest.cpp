#pragma execution_character_set("utf-8")
#include <catch2/catch.hpp>
#include "core/I18n.hpp"
#include "core/Config.hpp"
#include <string>

using namespace LinguaAlpaca;

TEST_CASE("I18nManager loads language packs, formats args, and hot-switches", "[I18n]") {
    auto& i18n = I18nManager::GetInstance();
    i18n.Initialize("zh_CN");

    SECTION("Discovers zh_CN and en_US packs") {
        auto langs = i18n.GetAvailableLanguages();
        REQUIRE(langs.size() >= 2);

        bool hasZh = false;
        bool hasEn = false;
        for (const auto& m : langs) {
            if (m.code == "zh_CN") hasZh = true;
            if (m.code == "en_US") hasEn = true;
        }
        REQUIRE(hasZh);
        REQUIRE(hasEn);
    }

    SECTION("Translates and formats in zh_CN and en_US with hot-switch callback") {
        std::string notifiedLang;
        size_t cbId = i18n.AddLanguageChangedCallback([&](const std::string& lang) {
            notifiedLang = lang;
        });

        REQUIRE(i18n.SetLanguage("zh_CN"));
        REQUIRE(i18n.GetCurrentLanguage() == "zh_CN");
        REQUIRE(notifiedLang == "zh_CN");
        REQUIRE(TR_STD("nav.settings") == "设置");
        REQUIRE(TR_FMT_STD("card.char_count", 42) == "42 字符");
        REQUIRE(i18n.GetLanguageDisplayName(LanguageCode::English) == "英语");

        REQUIRE(i18n.SetLanguage("en_US"));
        REQUIRE(i18n.GetCurrentLanguage() == "en_US");
        REQUIRE(notifiedLang == "en_US");
        REQUIRE(TR_STD("nav.settings") == "Settings");
        REQUIRE(TR_FMT_STD("card.char_count", 42) == "42 chars");
        REQUIRE(i18n.GetLanguageDisplayName(LanguageCode::English) == "English");

        // Prompt canonical display name remains untouched for Hy-MT3 alignment
        REQUIRE(LanguageHelper::GetDisplayName(LanguageCode::English) == "英语");

        i18n.RemoveLanguageChangedCallback(cbId);
    }

    SECTION("Missing keys fall back gracefully to key string") {
        REQUIRE(TR_STD("nonexistent.test.key") == "nonexistent.test.key");
    }

    SECTION("Positional placeholder substitution does not double-substitute") {
        REQUIRE(i18n.SetLanguage("en_US"));
        std::string formatted = TR_FMT_STD("ocr.pdf.page_indicator", "{1}", 10);
        REQUIRE(formatted == "Page {1} / 10");
    }

    // Restore zh_CN after test
    i18n.SetLanguage("zh_CN");
}
