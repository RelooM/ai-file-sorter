#include "DocumentTextAnalyzer.hpp"
#include "ILLMClient.hpp"
#include "LlavaImageAnalyzer.hpp"
#include "MainApp.hpp"
#include "MainAppTestAccess.hpp"
#include "Settings.hpp"
#include "SortingRulesDialog.hpp"
#include "TestHelpers.hpp"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QVariant>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <algorithm>
#include <fstream>

namespace {
class FilenameReplyClient final : public ILLMClient {
public:
    std::string last_prompt;
    std::string categorize_file(const std::string&, const std::string&, FileType,
                                const std::string&) override { return {}; }
    std::string complete_prompt(const std::string& prompt, int) override
    {
        last_prompt = prompt;
        return R"({"summary":"Quarterly revenue forecast and budget planning.","filename":"quarterly_revenue_forecast_budget_planning_chart"})";
    }
    void set_prompt_logging_enabled(bool) override {}
};

class FixedAnalysisClient final : public ILLMClient {
public:
    explicit FixedAnalysisClient(std::string reply) : reply_(std::move(reply)) {}
    std::string last_prompt;
    std::string categorize_file(const std::string&, const std::string&, FileType,
                                const std::string&) override { return {}; }
    std::string complete_prompt(const std::string& prompt, int) override
    {
        last_prompt = prompt;
        return reply_;
    }
    void set_prompt_logging_enabled(bool) override {}

private:
    std::string reply_;
};
}

TEST_CASE("English document prompts are unchanged", "[sorting-rules][filename-language]")
{
    TempDir temp;
    const auto path = temp.path() / "rapport.txt";
    std::ofstream(path) << "Quarterly budget figures.";
    FixedAnalysisClient client(R"({"summary":"Budget figures.","filename":"budget_figures"})");
    const auto result = DocumentTextAnalyzer().analyze(path, client);
    CHECK(client.last_prompt ==
          "Summarize the document excerpt below in at most 120 words. "
          "Then propose a short descriptive filename (max 3 words). "
          "Use concise descriptive words that identify the document's subject. "
          "Use English descriptive words regardless of the document's language. "
          "Preserve proper nouns and identifiers without translating them. "
          "Use underscores between words, avoid generic words like 'document', 'file', or extensions. "
          "Return JSON only in the format: {\"summary\":\"...\",\"filename\":\"...\"}.\n\n"
          "Document filename: rapport.txt\n"
          "Document excerpt:\nQuarterly budget figures.\n\n"
          "JSON:");
    CHECK(result.suggested_name == "budget_figures.txt");
    CHECK(result.name_language.empty());
}

TEST_CASE("Document filenames are requested directly in the category language",
          "[sorting-rules][filename-language]")
{
    TempDir temp;
    const auto path = temp.path() / "rapport.txt";
    std::ofstream(path) << "Quarterly budget figures.";
    DocumentTextAnalyzer::Settings settings;
    settings.max_filename_words = 4;
    settings.filename_language = CategoryLanguage::German;
    DocumentTextAnalyzer analyzer(settings);

    SECTION("the model's filename keeps its letters and is marked as German") {
        FixedAnalysisClient client(
            "{\"summary\":\"Road inspection.\",\"filename\":\"Pr\xc3\xbc" "fbericht_f\xc3\xbcr_Stra\xc3\x9f" "e_2026.txt\"}");
        const auto result = analyzer.analyze(path, client);
        CHECK(client.last_prompt.find(
                  "Write the descriptive words of the filename in German, regardless of the document's language, "
                  "and keep that language's own letters and accents. This applies only to the filename. "
                  "Preserve proper nouns and identifiers without translating them. ") != std::string::npos);
        CHECK(client.last_prompt.find("English descriptive words") == std::string::npos);
        CHECK(client.last_prompt.find("max 4 words") != std::string::npos);
        CHECK(result.suggested_name == "pr\xc3\xbc" "fbericht_f\xc3\xbcr_stra\xc3\x9f" "e_2026.txt");
        CHECK(result.name_language == "German");
    }
    SECTION("a reserved device name falls back to the summary") {
        FixedAnalysisClient client(R"({"summary":"Road inspection results.","filename":"CON.txt"})");
        const auto result = analyzer.analyze(path, client);
        CHECK(result.suggested_name == "road_inspection_results.txt");
        CHECK(result.name_language.empty());
    }
    SECTION("a bare reserved device name falls back to the summary") {
        FixedAnalysisClient client(R"({"summary":"Road inspection results.","filename":"nul"})");
        const auto result = analyzer.analyze(path, client);
        CHECK(result.suggested_name == "road_inspection_results.txt");
        CHECK(result.name_language.empty());
    }
    SECTION("an empty filename falls back to the summary without claiming a language") {
        FixedAnalysisClient client(R"({"summary":"Road inspection results.","filename":""})");
        const auto result = analyzer.analyze(path, client);
        CHECK(result.suggested_name == "road_inspection_results.txt");
        CHECK(result.name_language.empty());
    }
}

TEST_CASE("Filename word limits default independently and persist within bounds", "[sorting-rules]")
{
    TempDir temp;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", temp.path().string());
    Settings settings;
    CHECK(settings.get_image_filename_words() == 3);
    CHECK(settings.get_document_filename_words() == 3);
    settings.set_image_filename_words(6);
    settings.set_document_filename_words(4);
    REQUIRE(settings.save());
    Settings reloaded;
    REQUIRE(reloaded.load());
    CHECK(reloaded.get_image_filename_words() == 6);
    CHECK(reloaded.get_document_filename_words() == 4);
    reloaded.set_image_filename_words(-1);
    reloaded.set_document_filename_words(99);
    CHECK(reloaded.get_image_filename_words() == 3);
    CHECK(reloaded.get_document_filename_words() == 6);

    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    QSettings config(QString::fromStdString(path.string()), QSettings::IniFormat);
    config.setValue(QStringLiteral("Settings/ImageFilenameWords"), QStringLiteral("not-a-number"));
    config.setValue(QStringLiteral("Settings/DocumentFilenameWords"), 99);
    config.sync();
    Settings invalid;
    REQUIRE(invalid.load());
    CHECK(invalid.get_image_filename_words() == 3);
    CHECK(invalid.get_document_filename_words() == 6);
}

TEST_CASE("Folder scan limit defaults to 5000 and persists within bounds", "[sorting-rules][folder-scan-limit]")
{
    TempDir temp;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", temp.path().string());
    Settings settings;
    CHECK(settings.get_max_scanned_folders() == 5000);
    settings.set_max_scanned_folders(750);
    REQUIRE(settings.save());
    Settings reloaded;
    REQUIRE(reloaded.load());
    CHECK(reloaded.get_max_scanned_folders() == 750);
    reloaded.set_max_scanned_folders(-1);
    CHECK(reloaded.get_max_scanned_folders() == 100);
    reloaded.set_max_scanned_folders(1000000);
    CHECK(reloaded.get_max_scanned_folders() == 20000);

    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    const auto load_stored = [&](const QVariant& value) {
        QSettings config(QString::fromStdString(path.string()), QSettings::IniFormat);
        if (value.isValid()) config.setValue(QStringLiteral("Settings/MaxScannedFolders"), value);
        else config.remove(QStringLiteral("Settings/MaxScannedFolders"));
        config.sync();
        Settings loaded;
        REQUIRE(loaded.load());
        return loaded.get_max_scanned_folders();
    };
    CHECK(load_stored(QStringLiteral("not-a-number")) == 5000);
    CHECK(load_stored(QVariant()) == 5000);
    CHECK(load_stored(5) == 100);
    CHECK(load_stored(99999) == 20000);
    CHECK(load_stored(1200) == 1200);
}

TEST_CASE("Folders per request defaults to 128 and persists within bounds", "[sorting-rules][folders-per-request]")
{
    TempDir temp;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", temp.path().string());
    Settings settings;
    CHECK(settings.get_folders_per_request() == 128);
    settings.set_folders_per_request(750);
    REQUIRE(settings.save());
    Settings reloaded;
    REQUIRE(reloaded.load());
    CHECK(reloaded.get_folders_per_request() == 750);
    reloaded.set_folders_per_request(-1);
    CHECK(reloaded.get_folders_per_request() == 16);
    reloaded.set_folders_per_request(1000000);
    CHECK(reloaded.get_folders_per_request() == 20000);

    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    const auto load_stored = [&](const QVariant& value) {
        QSettings config(QString::fromStdString(path.string()), QSettings::IniFormat);
        if (value.isValid()) config.setValue(QStringLiteral("Settings/FoldersPerRequest"), value);
        else config.remove(QStringLiteral("Settings/FoldersPerRequest"));
        config.sync();
        Settings loaded;
        REQUIRE(loaded.load());
        return loaded.get_folders_per_request();
    };
    CHECK(load_stored(QStringLiteral("not-a-number")) == 128);
    CHECK(load_stored(QVariant()) == 128);
    CHECK(load_stored(5) == 16);
    CHECK(load_stored(99999) == 20000);
    CHECK(load_stored(718) == 718);
}

TEST_CASE("Image filename prompts and cleanup honor three through six words", "[sorting-rules]")
{
    const int words = GENERATE(3, 4, 5, 6);
    const auto policy = GENERATE(VisualPromptPolicy::LegacyLlava,
                                 VisualPromptPolicy::StructuredVisionInstruct);
    const std::string description = "Un graphique des revenus trimestriels pour Acme Q4-2026";
    const auto prompt = LlavaImageAnalyzerTestAccess::filename_user_prompt(policy, description, words);
    const std::string marker = policy == VisualPromptPolicy::LegacyLlava ? "maximum of " : "maximum ";
    CHECK(prompt.find(marker + std::to_string(words) + " words") != std::string::npos);
    CHECK(prompt.find("English descriptive words regardless of the description's language") != std::string::npos);
    CHECK(prompt.find("proper nouns and identifiers without translating them") != std::string::npos);
    CHECK(prompt.find("letters and numbers") != std::string::npos);
    CHECK(prompt.find(description) != std::string::npos);
    const std::vector<std::string> expected{
        "quarterly_revenue_forecast", "quarterly_revenue_forecast_budget",
        "quarterly_revenue_forecast_budget_planning", "quarterly_revenue_forecast_budget_planning_notes"};
    CHECK(LlavaImageAnalyzerTestAccess::sanitize_filename(
        "quarterly_revenue_forecast_budget_planning_notes", words) == expected.at(words - 3));
    CHECK(LlavaImageAnalyzerTestAccess::sanitize_filename("test_chart_001290", words) == "test_chart_001290");
}

TEST_CASE("Document filename prompts and cleanup honor three through six words", "[sorting-rules]")
{
    const int words = GENERATE(3, 4, 5, 6);
    TempDir temp;
    const auto path = temp.path() / "rapport.txt";
    const std::string excerpt = "Previsions des revenus trimestriels et budget pour Acme Q4-2026.";
    std::ofstream(path) << excerpt;
    DocumentTextAnalyzer::Settings settings;
    settings.max_filename_words = words;
    DocumentTextAnalyzer analyzer(settings);
    FilenameReplyClient client;
    const auto result = analyzer.analyze(path, client);
    CHECK(client.last_prompt.find("max " + std::to_string(words) + " words") != std::string::npos);
    CHECK(client.last_prompt.find("English descriptive words regardless of the document's language") != std::string::npos);
    CHECK(client.last_prompt.find("proper nouns and identifiers without translating them") != std::string::npos);
    CHECK(client.last_prompt.find("rapport.txt") != std::string::npos);
    CHECK(client.last_prompt.find(excerpt) != std::string::npos);
    const std::vector<std::string> expected{
        "quarterly_revenue_forecast.txt", "quarterly_revenue_forecast_budget.txt",
        "quarterly_revenue_forecast_budget_planning.txt", "quarterly_revenue_forecast_budget_planning_chart.txt"};
    CHECK(result.suggested_name == expected.at(words - 3));
    CHECK(result.summary == "Quarterly revenue forecast and budget planning.");
}

TEST_CASE("Sorting rules opens from both entry points and retains existing controls", "[sorting-rules]")
{
    EnvVarGuard platform_guard("QT_QPA_PLATFORM", preferred_qt_test_platform());
    QtAppContext qt;
    TempDir temp;
    EnvVarGuard home_guard("HOME", temp.path().string());
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", temp.path().string());
    Settings stored;
    stored.set_image_filename_words(5);
    stored.set_document_filename_words(4);
    stored.set_folder_words(2);
    stored.set_max_scanned_folders(700);
    stored.set_folders_per_request(300);
    REQUIRE(stored.save());
    Settings settings;
    MainApp window(settings, false);
    auto* button = window.findChild<QPushButton*>(QStringLiteral("sortingRulesButton"));
    auto* action = window.findChild<QAction*>(QStringLiteral("sortingRulesAction"));
    auto* dialog = window.findChild<QDialog*>(QStringLiteral("sortingRulesDialog"));
    REQUIRE(button);
    REQUIRE(action);
    REQUIRE(dialog);
    CHECK(MainAppTestAccess::settings_menu(window)->actions().front() == action);
    window.show();
    QApplication::processEvents();
    auto* categorize = MainAppTestAccess::categorize_files_checkbox(window);
    REQUIRE(categorize);
    CHECK_FALSE(categorize->isVisible());
    button->click();
    QApplication::processEvents();
    CHECK(dialog->isVisible());
    CHECK(categorize->isVisible());
    CHECK(dialog->isAncestorOf(categorize));
    auto* images = dialog->findChild<QSlider*>(QStringLiteral("imageFilenameWordsSlider"));
    auto* documents = dialog->findChild<QSlider*>(QStringLiteral("documentFilenameWordsSlider"));
    REQUIRE(images);
    REQUIRE(documents);
    CHECK(images->value() == 5);
    CHECK(documents->value() == 4);
    CHECK(images->minimum() == 3);
    CHECK(images->maximum() == 6);
    CHECK(documents->minimum() == 3);
    CHECK(documents->maximum() == 6);
    auto* folders = dialog->findChild<QSlider*>(QStringLiteral("folderWordsSlider"));
    auto* subfolders = dialog->findChild<QSlider*>(QStringLiteral("subfolderWordsSlider"));
    REQUIRE(folders);
    REQUIRE(subfolders);
    CHECK(folders->minimum() == 0);
    CHECK(folders->maximum() == 5);
    CHECK(subfolders->minimum() == 0);
    CHECK(subfolders->maximum() == 5);
    CHECK(folders->value() == 2);
    CHECK(subfolders->value() == 0);
    const auto shows = [dialog](const QString& text) {
        const auto labels = dialog->findChildren<QLabel*>();
        return std::any_of(labels.begin(), labels.end(), [&text](const QLabel* label) { return label->text() == text; });
    };
    CHECK(shows(QStringLiteral("No limit")));
    CHECK(shows(QStringLiteral("2 words")));
    folders->setValue(1);
    subfolders->setValue(5);
    CHECK(settings.get_folder_words() == 1);
    CHECK(settings.get_subfolder_words() == 5);
    CHECK(shows(QStringLiteral("1 word")));
    CHECK_FALSE(shows(QStringLiteral("No limit")));
    images->setValue(6);
    documents->setValue(4);
    CHECK(settings.get_image_filename_words() == 6);
    CHECK(settings.get_document_filename_words() == 4);
    auto* scan_limit = dialog->findChild<QSpinBox*>(QStringLiteral("maxScannedFoldersSpinBox"));
    REQUIRE(scan_limit);
    CHECK(scan_limit->minimum() == 100);
    CHECK(scan_limit->maximum() == 20000);
    CHECK(scan_limit->value() == 700);
    CHECK(shows(QStringLiteral("Maximum folders to read")));
    CHECK(scan_limit->toolTip().contains(QStringLiteral("Use existing folder structure")));
    scan_limit->setValue(900);
    CHECK(settings.get_max_scanned_folders() == 900);
    auto* per_request = dialog->findChild<QSpinBox*>(QStringLiteral("foldersPerRequestSpinBox"));
    REQUIRE(per_request);
    CHECK(per_request->minimum() == 16);
    CHECK(per_request->maximum() == 20000);
    CHECK(per_request->value() == 300);
    CHECK(shows(QStringLiteral("Folders per request")));
    CHECK(per_request->toolTip().contains(QStringLiteral("one request")));
    per_request->setValue(718);
    CHECK(settings.get_folders_per_request() == 718);
    dialog->close();
    Settings reloaded;
    REQUIRE(reloaded.load());
    CHECK(reloaded.get_image_filename_words() == 6);
    CHECK(reloaded.get_document_filename_words() == 4);
    CHECK(reloaded.get_folder_words() == 1);
    CHECK(reloaded.get_subfolder_words() == 5);
    CHECK(reloaded.get_max_scanned_folders() == 900);
    CHECK(reloaded.get_folders_per_request() == 718);
    settings.set_max_scanned_folders(1100);
    settings.set_folders_per_request(64);
    settings.set_document_filename_words(5);
    settings.set_folder_words(0);
    settings.set_subfolder_words(3);
    action->trigger();
    QApplication::processEvents();
    CHECK(dialog->isVisible());
    CHECK(images->value() == 6);
    CHECK(documents->value() == 5);
    CHECK(folders->value() == 0);
    CHECK(subfolders->value() == 3);
    CHECK(scan_limit->value() == 1100);
    CHECK(per_request->value() == 64);
    CHECK(shows(QStringLiteral("No limit")));
    CHECK(shows(QStringLiteral("3 words")));
    dialog->close();
    MainAppTestAccess::set_analysis_in_progress(window, true);
    CHECK_FALSE(button->isEnabled());
    CHECK_FALSE(action->isEnabled());
    MainAppTestAccess::set_analysis_in_progress(window, false);
    CHECK(button->isEnabled());
    CHECK(action->isEnabled());
}

TEST_CASE("Folder word limits default to no limit and persist within bounds", "[sorting-rules][folder-words]")
{
    TempDir temp;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", temp.path().string());
    Settings settings;
    CHECK(settings.get_folder_words() == 0);
    CHECK(settings.get_subfolder_words() == 0);
    settings.set_folder_words(2);
    CHECK(settings.get_folder_words() == 2);
    CHECK(settings.get_subfolder_words() == 0);
    settings.set_subfolder_words(4);
    REQUIRE(settings.save());
    Settings reloaded;
    REQUIRE(reloaded.load());
    CHECK(reloaded.get_folder_words() == 2);
    CHECK(reloaded.get_subfolder_words() == 4);
    reloaded.set_folder_words(-1);
    reloaded.set_subfolder_words(99);
    CHECK(reloaded.get_folder_words() == 0);
    CHECK(reloaded.get_subfolder_words() == 5);

    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    QSettings config(QString::fromStdString(path.string()), QSettings::IniFormat);
    config.setValue(QStringLiteral("Settings/FolderWords"), QStringLiteral("not-a-number"));
    config.setValue(QStringLiteral("Settings/SubfolderWords"), 99);
    config.sync();
    Settings invalid;
    REQUIRE(invalid.load());
    CHECK(invalid.get_folder_words() == 0);
    CHECK(invalid.get_subfolder_words() == 5);
}
