#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "CategoryLanguage.hpp"
#include "FilenameLocalizationService.hpp"
#include "ILLMClient.hpp"

#include <string>

namespace {

class FixedResponseLLM : public ILLMClient {
public:
    explicit FixedResponseLLM(std::string response)
        : response_(std::move(response))
    {
    }

    std::string categorize_file(const std::string&,
                                const std::string&,
                                FileType,
                                const std::string&) override
    {
        return std::string();
    }

    std::string complete_prompt(const std::string& prompt, int) override
    {
        last_prompt = prompt;
        return response_;
    }

    void set_prompt_logging_enabled(bool) override
    {
    }

    std::string last_prompt;

private:
    std::string response_;
};

} // namespace

TEST_CASE("FilenameLocalizationService localizes filename stems and preserves extensions")
{
    FilenameLocalizationService service;
    FixedResponseLLM llm("lac_d_hiver");

    const std::string localized =
        service.localize_filename("winter_lake_scene.jpg", CategoryLanguage::French, llm);

    CHECK(localized == "lac_d_hiver.jpg");
    CHECK(llm.last_prompt.find("French") != std::string::npos);
    CHECK(llm.last_prompt.find("winter_lake_scene") != std::string::npos);
    CHECK(llm.last_prompt.find("no more than 3 words") != std::string::npos);
}

TEST_CASE("FilenameLocalizationService keeps the original suggestion when localization is unusable")
{
    FilenameLocalizationService service;
    FixedResponseLLM llm("!!!");

    const std::string localized =
        service.localize_filename("receipt_summary.pdf", CategoryLanguage::German, llm);

    CHECK(localized == "receipt_summary.pdf");
}

TEST_CASE("FilenameLocalizationService skips localization when English is selected")
{
    FilenameLocalizationService service;
    FixedResponseLLM llm("should_not_be_used");

    const std::string localized =
        service.localize_filename("project_notes.txt", CategoryLanguage::English, llm);

    CHECK(localized == "project_notes.txt");
    CHECK(llm.last_prompt.empty());
}

TEST_CASE("Filename translation reports failure apart from an unchanged name", "[filename-language]")
{
    FilenameLocalizationService service;
    for (const std::string response : {"!!!", "", "{invalid", "[]", R"({"filename":42})", "```json"}) {
        CAPTURE(response);
        FixedResponseLLM llm(response);
        CHECK_FALSE(service.translate_filename("winter_lake.jpg", CategoryLanguage::French, llm).has_value());
    }
    FixedResponseLLM unchanged("winter_lake");
    const auto same = service.translate_filename("winter_lake.jpg", CategoryLanguage::French, unchanged);
    REQUIRE(same.has_value());
    CHECK(*same == "winter_lake.jpg");

    FixedResponseLLM english("winter_lake");
    const auto translated = service.translate_filename("winter_see.jpg", CategoryLanguage::English, english);
    REQUIRE(translated.has_value());
    CHECK(*translated == "winter_lake.jpg");
    CHECK(english.last_prompt.find("into English") != std::string::npos);
}

TEST_CASE("Filename translation keeps words of scripts with combining marks whole", "[filename-language]")
{
    FilenameLocalizationService service;
    const std::string hindi =
        "\xe0\xa4\xb9\xe0\xa4\xbf\xe0\xa4\xa8\xe0\xa5\x8d\xe0\xa4\xa6\xe0\xa5\x80_\xe0\xa4\xb8\xe0\xa4\x82\xe0\xa4\x97\xe0\xa5\x80\xe0\xa4\xa4";
    FixedResponseLLM llm(hindi);
    CHECK(service.localize_filename("hindi_music.mp3", CategoryLanguage::Hindi, llm) == hindi + ".mp3");
    // A cut never leaves half of a surrogate pair.
    FixedResponseLLM long_name(std::string(25, 'a') + "\xf0\xa0\x80\x8b");
    CHECK(service.localize_filename("ab.txt", CategoryLanguage::Japanese, long_name) == std::string(25, 'a') + ".txt");
}

TEST_CASE("Filename localization unwraps a legacy JSON filename without using its key", "[prompt-contract]")
{
    FilenameLocalizationService service;
    for (const std::string response : {R"({"filename":"lac_hiver"})",
                                      "```json\n{\"filename\":\"lac_hiver\"}\n```"}) {
        FixedResponseLLM llm(response);
        CHECK(service.localize_filename("winter_lake_scene.jpg", CategoryLanguage::French, llm) == "lac_hiver.jpg");
    }
    for (const std::string response : {R"({"explanation":"here is a filename"})", "{invalid", "[]",
                                      R"({"filename":42})", R"({"filename":"lac_hiver","explanation":"extra"})"}) {
        FixedResponseLLM llm(response);
        CHECK(service.localize_filename("winter_lake_scene.jpg", CategoryLanguage::French, llm) == "winter_lake_scene.jpg");
    }
}
