#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "Settings.hpp"
#include "TestHelpers.hpp"
#include "LLMClient.hpp"
#include "ChatCompletionTransport.hpp"
#include "GeminiClient.hpp"
#include "CustomApiDialog.hpp"
#include "VisualModelCatalog.hpp"
#include <QCheckBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QAbstractButton>
#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QComboBox>
#include <QSpinBox>
#include <QTimer>

struct APICompletionTestAccess {
    static std::string payload(LLMClient& client, const std::string& prompt) {
        return client.make_completion_payload(prompt, 91);
    }
    static std::string payload(GeminiClient& client, const std::string& prompt) {
        return client.make_completion_payload(prompt, 91);
    }
    static std::string uncapped_payload(LLMClient& client, const std::string& prompt) {
        return client.make_completion_payload(prompt, 0);
    }
    static std::string categorization_payload(LLMClient& client) {
        return client.make_payload("report.pdf", "report.pdf", FileType::File, "");
    }
};

TEST_CASE("API completions preserve each task's response format without a JSON persona", "[prompt-contract]")
{
    LLMClient openai("unused-test-key", "test-model");
    GeminiClient gemini("unused-test-key", "test-model");
    for (const std::string task : {"Return only the translated filename stem; no JSON.",
                                  "Return JSON with summary and filename.",
                                  "Return one line per item, followed by END."}) {
        const auto first = QJsonDocument::fromJson(QByteArray::fromStdString(APICompletionTestAccess::payload(openai, task))).object();
        const auto messages = first.value("messages").toArray();
        REQUIRE(messages.size() == 2);
        CHECK(messages[0].toObject().value("content").toString().toStdString() == LLMPrompt::kCompletionSystemPrompt);
        CHECK(messages[1].toObject().value("content").toString().toStdString() == task);
        CHECK(first.value("max_tokens").toInt() == 91);
        const auto second = QJsonDocument::fromJson(QByteArray::fromStdString(APICompletionTestAccess::payload(gemini, task))).object();
        const auto merged = second.value("contents").toArray()[0].toObject().value("parts").toArray()[0]
            .toObject().value("text").toString().toStdString();
        CHECK(merged == std::string(LLMPrompt::kCompletionSystemPrompt) + "\n\n" + task);
        CHECK(second.value("generationConfig").toObject().value("maxOutputTokens").toInt() == 91);
    }
}

TEST_CASE("Custom API endpoints persist across Settings load/save") {
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());

    Settings settings;
    settings.load();

    CustomApiEndpoint endpoint;
    endpoint.name = "Local LM Studio";
    endpoint.description = "Local OpenAI-compatible endpoint";
    endpoint.base_url = "http://localhost:1234/v1";
    endpoint.api_key = "local-key";
    endpoint.model = "llama-3.1";
    endpoint.image_analysis_enabled = true;

    const std::string id = settings.upsert_custom_api_endpoint(endpoint);
    REQUIRE_FALSE(id.empty());
    settings.set_active_custom_api_id(id);
    settings.set_visual_model_id(http_visual_model_id(id));
    REQUIRE(settings.save());

    Settings reloaded;
    reloaded.load();
    const CustomApiEndpoint loaded = reloaded.find_custom_api_endpoint(id);

    REQUIRE(loaded.id == id);
    REQUIRE(loaded.name == endpoint.name);
    REQUIRE(loaded.description == endpoint.description);
    REQUIRE(loaded.base_url == endpoint.base_url);
    REQUIRE(loaded.api_key == endpoint.api_key);
    REQUIRE(loaded.model == endpoint.model);
    CHECK(loaded.image_analysis_enabled);
    CHECK(reloaded.get_visual_model_id() == http_visual_model_id(id));
    REQUIRE(reloaded.get_active_custom_api_id() == id);
}

TEST_CASE("Existing API connections require explicit opt-in for image uploads", "[http-vision]")
{
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());
    Settings settings;
    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << "[CustomApis]\nCustomApiIds=old\n"
        "[CustomApi_old]\nName=Old connection\nBaseUrl=http://127.0.0.1:1234/v1\nModel=old-model\n";
    settings.load();
    const auto endpoint = settings.find_custom_api_endpoint("old");
    REQUIRE(endpoint.id == "old");
    CHECK_FALSE(endpoint.image_analysis_enabled);
}

TEST_CASE("Custom API dialog edits vision capability explicitly", "[http-vision]")
{
    QtAppContext qt;
    CustomApiEndpoint endpoint{"vision", "My server", "", "http://127.0.0.1:1234/v1", "", "vision-model", true};
    CustomApiDialog editor(nullptr, endpoint);
    auto* checkbox = editor.findChild<QCheckBox*>(QStringLiteral("apiVisionCapability"));
    REQUIRE(checkbox);
    CHECK(checkbox->isChecked());
    CHECK(editor.result().image_analysis_enabled);
    checkbox->setChecked(false);
    CHECK_FALSE(editor.result().image_analysis_enabled);
    CustomApiDialog fresh;
    CHECK_FALSE(fresh.result().image_analysis_enabled);
}

TEST_CASE("Enabling API vision asks for upload confirmation and honors OK and Cancel", "[http-vision][image-upload-confirmation]")
{
    QtAppContext qt;
    CustomApiDialog editor;
    auto* checkbox = editor.findChild<QCheckBox*>(QStringLiteral("apiVisionCapability"));
    REQUIRE(checkbox);
    const bool accept = GENERATE(false, true);
    int confirmations = 0;
    QTimer dismiss;
    QObject::connect(&dismiss, &QTimer::timeout, &editor, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box) return;
        dismiss.stop();
        ++confirmations;
        CHECK(box->parentWidget() == &editor);
        CHECK(box->objectName() == QStringLiteral("imageUploadConfirmation"));
        CHECK(box->icon() == QMessageBox::Information);
        CHECK(box->text().contains(QStringLiteral("scanned images will be sent")));
        CHECK(box->text().contains(QStringLiteral("configured API server")));
        CHECK(box->standardButtons() == (QMessageBox::Ok | QMessageBox::Cancel));
        CHECK(box->defaultButton() == box->button(QMessageBox::Cancel));
        box->button(accept ? QMessageBox::Ok : QMessageBox::Cancel)->click();
    });
    dismiss.start(0);
    checkbox->click();
    CHECK(confirmations == 1);
    CHECK(checkbox->isChecked() == accept);
    CHECK(editor.result().image_analysis_enabled == accept);
    if (accept) {
        checkbox->click();
        CHECK_FALSE(checkbox->isChecked());
        CHECK(confirmations == 1);
    }
    dismiss.start(0);
    checkbox->click();
    CHECK(confirmations == 2);
    CHECK(editor.result().image_analysis_enabled == accept);
}

TEST_CASE("Custom API thinking budget and request timeout persist and can be cleared", "[thinking-budget]")
{
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());

    Settings settings;
    settings.load();
    CustomApiEndpoint endpoint;
    endpoint.name = "Thinking server";
    endpoint.base_url = "http://localhost:1234/v1";
    endpoint.model = "thinking-model";
    endpoint.thinking_budget_tokens = 4096;
    endpoint.request_timeout_seconds = 300;
    endpoint.id = settings.upsert_custom_api_endpoint(endpoint);
    REQUIRE(settings.save());

    Settings reloaded;
    reloaded.load();
    auto loaded = reloaded.find_custom_api_endpoint(endpoint.id);
    CHECK(loaded.thinking_budget_tokens == 4096);
    CHECK(loaded.request_timeout_seconds == 300);

    loaded.thinking_budget_tokens = 0;
    loaded.request_timeout_seconds = 0;
    reloaded.upsert_custom_api_endpoint(loaded);
    REQUIRE(reloaded.save());

    Settings cleared;
    cleared.load();
    const auto result = cleared.find_custom_api_endpoint(endpoint.id);
    REQUIRE(result.id == endpoint.id);
    CHECK(result.thinking_budget_tokens == 0);
    CHECK(result.request_timeout_seconds == 0);
}

TEST_CASE("Custom API limits default to off and reject unusable stored values", "[thinking-budget]")
{
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());
    Settings settings;
    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << "[CustomApis]\nCustomApiIds=legacy,negative,garbage,oversized\n"
        "[CustomApi_legacy]\nName=Legacy\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\n"
        "[CustomApi_negative]\nName=Negative\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\n"
        "ThinkingBudgetTokens=-5\nRequestTimeoutSeconds=-1\n"
        "[CustomApi_garbage]\nName=Garbage\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\n"
        "ThinkingBudgetTokens=lots\nRequestTimeoutSeconds=99999999999999999999\n"
        "[CustomApi_oversized]\nName=Oversized\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\n"
        "ThinkingBudgetTokens=999999999\nRequestTimeoutSeconds=999999999\n";
    settings.load();

    for (const std::string id : {"legacy", "negative", "garbage"}) {
        INFO(id);
        const auto endpoint = settings.find_custom_api_endpoint(id);
        REQUIRE(endpoint.id == id);
        CHECK(endpoint.thinking_budget_tokens == 0);
        CHECK(endpoint.request_timeout_seconds == 0);
    }
    const auto oversized = settings.find_custom_api_endpoint("oversized");
    CHECK(oversized.thinking_budget_tokens == kMaxThinkingBudgetTokens);
    CHECK(oversized.request_timeout_seconds == kMaxApiRequestTimeoutSeconds);
}

TEST_CASE("Custom API dialog keeps the thinking budget and request timeout", "[thinking-budget]")
{
    QtAppContext qt;
    const CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "model",
                                     false, 2048, 300};
    CustomApiDialog editor(nullptr, endpoint);
    auto* budget = editor.findChild<QSpinBox*>(QStringLiteral("apiThinkingBudget"));
    auto* timeout = editor.findChild<QSpinBox*>(QStringLiteral("apiRequestTimeout"));
    REQUIRE(budget);
    REQUIRE(timeout);
    CHECK(budget->value() == 2048);
    CHECK(timeout->value() == 300);
    CHECK(budget->minimum() == 0);
    CHECK(budget->maximum() == kMaxThinkingBudgetTokens);
    CHECK(budget->singleStep() == 1024);
    CHECK(timeout->minimum() == 0);
    CHECK(timeout->maximum() == kMaxApiRequestTimeoutSeconds);
    CHECK(timeout->singleStep() == 30);
    CHECK(editor.result().thinking_budget_tokens == 2048);
    CHECK(editor.result().request_timeout_seconds == 300);

    budget->setValue(0);
    timeout->setValue(0);
    CHECK(budget->text() == QStringLiteral("Off"));
    CHECK(timeout->text() == QStringLiteral("Default"));
    CHECK(editor.result().thinking_budget_tokens == 0);
    CHECK(editor.result().request_timeout_seconds == 0);

    CustomApiDialog fresh;
    CHECK(fresh.result().thinking_budget_tokens == 0);
    CHECK(fresh.result().request_timeout_seconds == 0);
}

TEST_CASE("Only a saved connection with a request timeout reports one", "[thinking-budget]")
{
    CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "test-model"};
    CHECK_FALSE(LLMClient("", "test-model", endpoint.base_url).configured_request_timeout().has_value());
    CHECK_FALSE(LLMClient(endpoint).configured_request_timeout().has_value());

    endpoint.request_timeout_seconds = 300;
    const auto configured = LLMClient(endpoint).configured_request_timeout();
    REQUIRE(configured.has_value());
    CHECK(*configured == std::chrono::seconds(300));
}

TEST_CASE("Thinking budget leaves separate room for the answer", "[thinking-budget]")
{
    CHECK(ChatCompletionTransport::output_token_limit(91, 0) == 91);
    CHECK(ChatCompletionTransport::output_token_limit(0, 2048) == 0);
    CHECK(ChatCompletionTransport::output_token_limit(128, 2048) == 2731);
    CHECK(ChatCompletionTransport::output_token_limit(256, 4096) == 5462);
    CHECK(ChatCompletionTransport::output_token_limit(91, 1000) == 1512);
}

TEST_CASE("Custom API requests change only when a thinking budget is set", "[thinking-budget]")
{
    CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "test-model"};
    LLMClient original("", "test-model", endpoint.base_url);
    LLMClient off(endpoint);
    const auto completion = APICompletionTestAccess::payload(off, "task");
    const auto categorization = APICompletionTestAccess::categorization_payload(off);
    CHECK(completion == APICompletionTestAccess::payload(original, "task"));
    CHECK(categorization == APICompletionTestAccess::categorization_payload(original));
    CHECK(completion.find("reasoning_budget_tokens") == std::string::npos);
    CHECK(categorization.find("reasoning_budget_tokens") == std::string::npos);

    endpoint.thinking_budget_tokens = 2048;
    LLMClient thinking(endpoint);
    const auto parse = [](const std::string& payload) {
        return QJsonDocument::fromJson(QByteArray::fromStdString(payload)).object();
    };
    const auto capped = parse(APICompletionTestAccess::payload(thinking, "task"));
    CHECK(capped.value("max_tokens").toInt() == 2731);
    CHECK(capped.value("reasoning_budget_tokens").toInt() == 2048);
    const auto uncapped = parse(APICompletionTestAccess::uncapped_payload(thinking, "task"));
    CHECK_FALSE(uncapped.contains("max_tokens"));
    CHECK(uncapped.value("reasoning_budget_tokens").toInt() == 2048);
    const auto categorize = parse(APICompletionTestAccess::categorization_payload(thinking));
    CHECK(categorize.value("model").toString() == QStringLiteral("test-model"));
    CHECK_FALSE(categorize.contains("max_tokens"));
    CHECK(categorize.value("reasoning_budget_tokens").toInt() == 2048);
}

TEST_CASE("Custom API thinking level persists and can be reset to Default", "[thinking-level]")
{
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());

    Settings settings;
    settings.load();
    CustomApiEndpoint endpoint;
    endpoint.name = "Thinking server";
    endpoint.base_url = "http://localhost:1234/v1";
    endpoint.model = "thinking-model";
    const std::string level = GENERATE("none", "low", "medium", "high");
    endpoint.thinking_level = level;
    endpoint.id = settings.upsert_custom_api_endpoint(endpoint);
    REQUIRE(settings.save());

    Settings reloaded;
    reloaded.load();
    auto loaded = reloaded.find_custom_api_endpoint(endpoint.id);
    CHECK(loaded.thinking_level == level);

    loaded.thinking_level.clear();
    reloaded.upsert_custom_api_endpoint(loaded);
    REQUIRE(reloaded.save());

    Settings cleared;
    cleared.load();
    const auto result = cleared.find_custom_api_endpoint(endpoint.id);
    REQUIRE(result.id == endpoint.id);
    CHECK(result.thinking_level.empty());
}

TEST_CASE("Unknown stored thinking levels load as Default", "[thinking-level]")
{
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());
    Settings settings;
    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << "[CustomApis]\nCustomApiIds=legacy,unknown\n"
        "[CustomApi_legacy]\nName=Legacy\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\n"
        "[CustomApi_unknown]\nName=Unknown\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\n"
        "ThinkingLevel=maximum\n";
    settings.load();

    for (const std::string id : {"legacy", "unknown"}) {
        INFO(id);
        const auto endpoint = settings.find_custom_api_endpoint(id);
        REQUIRE(endpoint.id == id);
        CHECK(endpoint.thinking_level.empty());
    }
}

TEST_CASE("Custom API dialog keeps the thinking level and greys out the budget when Off", "[thinking-level]")
{
    QtAppContext qt;
    const CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "model",
                                     false, 2048, 300, "none"};
    CustomApiDialog editor(nullptr, endpoint);
    auto* level = editor.findChild<QComboBox*>(QStringLiteral("apiThinkingLevel"));
    auto* budget = editor.findChild<QSpinBox*>(QStringLiteral("apiThinkingBudget"));
    REQUIRE(level);
    REQUIRE(budget);
    REQUIRE(level->count() == 5);
    CHECK(level->currentText() == QStringLiteral("Off"));
    CHECK_FALSE(budget->isEnabled());
    CHECK(budget->value() == 2048);
    CHECK(editor.result().thinking_level == "none");
    CHECK(editor.result().thinking_budget_tokens == 2048);

    const std::vector<std::pair<QString, std::string>> choices{
        {QStringLiteral("Default"), ""}, {QStringLiteral("Off"), "none"},
        {QStringLiteral("Low"), "low"}, {QStringLiteral("Medium"), "medium"},
        {QStringLiteral("High"), "high"}};
    for (int i = 0; i < level->count(); ++i) {
        level->setCurrentIndex(i);
        INFO(choices[i].second);
        CHECK(level->currentText() == choices[i].first);
        CHECK(editor.result().thinking_level == choices[i].second);
        CHECK(budget->isEnabled() == (choices[i].second != "none"));
        CHECK(budget->value() == 2048);
    }

    CustomApiDialog fresh;
    CHECK(fresh.result().thinking_level.empty());
    CHECK(fresh.findChild<QSpinBox*>(QStringLiteral("apiThinkingBudget"))->isEnabled());
}

TEST_CASE("Custom API text requests carry the thinking level", "[thinking-level]")
{
    CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "test-model"};
    endpoint.thinking_budget_tokens = 2048;
    const std::string level = GENERATE("", "none", "low", "medium", "high");
    INFO(level);
    endpoint.thinking_level = level;
    LLMClient client(endpoint);
    const bool off = level == "none";
    const auto parse = [](const std::string& payload) {
        return QJsonDocument::fromJson(QByteArray::fromStdString(payload)).object();
    };
    const auto capped = parse(APICompletionTestAccess::payload(client, "task"));
    const auto uncapped = parse(APICompletionTestAccess::uncapped_payload(client, "task"));
    const auto categorize = parse(APICompletionTestAccess::categorization_payload(client));
    CHECK(capped.value("max_tokens").toInt() == (off ? 91 : 2731));
    CHECK_FALSE(uncapped.contains("max_tokens"));
    CHECK_FALSE(categorize.contains("max_tokens"));
    for (const auto& request : {capped, uncapped, categorize}) {
        CHECK(request.value("model").toString() == QStringLiteral("test-model"));
        CHECK(request.contains("reasoning_effort") == !level.empty());
        CHECK(request.value("reasoning_effort").toString() == QString::fromStdString(level));
        CHECK(request.contains("reasoning_budget_tokens") == !off);
    }
}

TEST_CASE("Custom API thinking overrides persist and can be reset to the connection level", "[thinking-level]")
{
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());

    Settings settings;
    settings.load();
    CustomApiEndpoint endpoint;
    endpoint.name = "Thinking server";
    endpoint.base_url = "http://localhost:1234/v1";
    endpoint.model = "thinking-model";
    endpoint.thinking_level = "low";
    // Different values per group, so that mixed-up keys cannot pass.
    const auto [read_content, name, choose_folder] = GENERATE(table<std::string, std::string, std::string>({
        {"none", "low", "medium"}, {"low", "medium", "high"}, {"medium", "high", "none"}, {"high", "none", "low"}}));
    endpoint.thinking_level_read_content = read_content;
    endpoint.thinking_level_name = name;
    endpoint.thinking_level_choose_folder = choose_folder;
    endpoint.id = settings.upsert_custom_api_endpoint(endpoint);
    REQUIRE(settings.save());

    Settings reloaded;
    reloaded.load();
    auto loaded = reloaded.find_custom_api_endpoint(endpoint.id);
    CHECK(loaded.thinking_level == "low");
    CHECK(loaded.thinking_level_read_content == read_content);
    CHECK(loaded.thinking_level_name == name);
    CHECK(loaded.thinking_level_choose_folder == choose_folder);

    loaded.thinking_level_read_content.clear();
    loaded.thinking_level_name.clear();
    loaded.thinking_level_choose_folder.clear();
    reloaded.upsert_custom_api_endpoint(loaded);
    REQUIRE(reloaded.save());

    Settings cleared;
    cleared.load();
    const auto result = cleared.find_custom_api_endpoint(endpoint.id);
    REQUIRE(result.id == endpoint.id);
    CHECK(result.thinking_level == "low");
    CHECK(result.thinking_level_read_content.empty());
    CHECK(result.thinking_level_name.empty());
    CHECK(result.thinking_level_choose_folder.empty());
}

TEST_CASE("Missing and unknown stored thinking overrides follow the connection", "[thinking-level]")
{
    TempDir config_dir;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config_dir.path().string());
    Settings settings;
    const auto path = std::filesystem::path(settings.get_config_dir()) / "config.ini";
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << "[CustomApis]\nCustomApiIds=legacy,unknown\n"
        "[CustomApi_legacy]\nName=Legacy\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\nThinkingLevel=low\n"
        "[CustomApi_unknown]\nName=Unknown\nBaseUrl=http://127.0.0.1:1/v1\nModel=m\nThinkingLevel=low\n"
        "ThinkingLevelReadContent=maximum\nThinkingLevelName=Low\nThinkingLevelChooseFolder=default\n";
    settings.load();

    for (const std::string id : {"legacy", "unknown"}) {
        INFO(id);
        const auto endpoint = settings.find_custom_api_endpoint(id);
        REQUIRE(endpoint.id == id);
        CHECK(endpoint.thinking_level == "low");
        CHECK(endpoint.thinking_level_read_content.empty());
        CHECK(endpoint.thinking_level_name.empty());
        CHECK(endpoint.thinking_level_choose_folder.empty());
    }
}

TEST_CASE("Custom API dialog keeps the thinking override of each request group", "[thinking-level]")
{
    QtAppContext qt;
    const CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "model",
                                     false, 2048, 300, "low", "none", "medium", "high"};
    CustomApiDialog editor(nullptr, endpoint);
    CHECK(editor.result().thinking_level == "low");
    CHECK(editor.result().thinking_level_read_content == "none");
    CHECK(editor.result().thinking_level_name == "medium");
    CHECK(editor.result().thinking_level_choose_folder == "high");

    const std::vector<std::pair<QString, std::string>> choices{
        {QStringLiteral("Same as connection"), ""}, {QStringLiteral("Off"), "none"},
        {QStringLiteral("Low"), "low"}, {QStringLiteral("Medium"), "medium"},
        {QStringLiteral("High"), "high"}};
    const std::vector<std::pair<QString, std::string CustomApiEndpoint::*>> combos{
        {QStringLiteral("apiThinkingReadContent"), &CustomApiEndpoint::thinking_level_read_content},
        {QStringLiteral("apiThinkingName"), &CustomApiEndpoint::thinking_level_name},
        {QStringLiteral("apiThinkingChooseFolder"), &CustomApiEndpoint::thinking_level_choose_folder}};
    CustomApiDialog fresh;
    for (const auto& [object_name, member] : combos) {
        INFO(object_name.toStdString());
        auto* combo = editor.findChild<QComboBox*>(object_name);
        REQUIRE(combo);
        REQUIRE(combo->count() == 5);
        CHECK(combo->itemData(0).toString().isEmpty());
        for (int i = 0; i < combo->count(); ++i) {
            combo->setCurrentIndex(i);
            CHECK(combo->currentText() == choices[i].first);
            CHECK(editor.result().*member == choices[i].second);
        }
        CHECK((fresh.result().*member).empty());
    }
}

TEST_CASE("Custom API dialog greys out the budget only when every request group is Off", "[thinking-level]")
{
    QtAppContext qt;
    const auto find_budget = [](CustomApiDialog& editor) {
        return editor.findChild<QSpinBox*>(QStringLiteral("apiThinkingBudget"));
    };
    CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "model",
                               false, 2048, 300, "none"};
    CustomApiDialog off(nullptr, endpoint);
    REQUIRE(find_budget(off));
    CHECK_FALSE(find_budget(off)->isEnabled());

    for (const QString object_name : {QStringLiteral("apiThinkingReadContent"), QStringLiteral("apiThinkingName"),
                                      QStringLiteral("apiThinkingChooseFolder")}) {
        INFO(object_name.toStdString());
        auto* combo = off.findChild<QComboBox*>(object_name);
        REQUIRE(combo);
        combo->setCurrentIndex(combo->findData(QStringLiteral("low")));
        CHECK(find_budget(off)->isEnabled());
        combo->setCurrentIndex(0);
        CHECK_FALSE(find_budget(off)->isEnabled());
    }
    CHECK(find_budget(off)->value() == 2048);

    endpoint.thinking_level_name = "low";
    CustomApiDialog one_group_on(nullptr, endpoint);
    CHECK(find_budget(one_group_on)->isEnabled());

    endpoint.thinking_level = "low";
    endpoint.thinking_level_read_content = "none";
    endpoint.thinking_level_name = "none";
    endpoint.thinking_level_choose_folder = "none";
    CustomApiDialog every_group_off(nullptr, endpoint);
    CHECK_FALSE(find_budget(every_group_off)->isEnabled());
    CHECK(every_group_off.result().thinking_budget_tokens == 2048);
}

TEST_CASE("A thinking override replaces only the level of its request group", "[thinking-level]")
{
    CustomApiEndpoint endpoint{"id", "My server", "", "http://127.0.0.1:1234/v1", "", "model"};
    endpoint.thinking_level = "low";
    endpoint.thinking_budget_tokens = 2048;

    for (const auto group : {ThinkingGroup::ReadContent, ThinkingGroup::Name, ThinkingGroup::ChooseFolder}) {
        CHECK(thinking_for(endpoint, group).level == "low");
        CHECK(thinking_for(endpoint, group).budget_tokens == 2048);
    }

    endpoint.thinking_level_read_content = "none";
    endpoint.thinking_level_choose_folder = "high";
    CHECK(thinking_for(endpoint, ThinkingGroup::ReadContent).level == "none");
    CHECK(thinking_for(endpoint, ThinkingGroup::ReadContent).budget_tokens == 0);
    CHECK(thinking_for(endpoint, ThinkingGroup::Name).level == "low");
    CHECK(thinking_for(endpoint, ThinkingGroup::Name).budget_tokens == 2048);
    CHECK(thinking_for(endpoint, ThinkingGroup::ChooseFolder).level == "high");
    CHECK(thinking_for(endpoint, ThinkingGroup::ChooseFolder).budget_tokens == 2048);

    // The connection's budget applies to a group that thinks although the connection is Off.
    endpoint.thinking_level = "none";
    CHECK(thinking_for(endpoint, ThinkingGroup::Name).budget_tokens == 0);
    CHECK(thinking_for(endpoint, ThinkingGroup::ChooseFolder).budget_tokens == 2048);
}
