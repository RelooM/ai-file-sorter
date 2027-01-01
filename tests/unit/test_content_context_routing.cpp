#include "AnalysisCoordinator.hpp"
#include "CategorizationDialog.hpp"
#include "ImageMetadataTestFixtures.hpp"
#include "ChatCompletionTestServer.hpp"
#include "VisualModelCatalog.hpp"
#include "ContentAnalysisUnavailable.hpp"
#include "CategorizationService.hpp"
#include "DatabaseManager.hpp"
#include "FolderStructurePattern.hpp"
#include "FolderTreeRoutingPlan.hpp"
#include "FolderTreeSelectionContract.hpp"
#include "FolderPurposeMetadata.hpp"
#include "ILLMClient.hpp"
#include "LLMClient.hpp"
#include "LLMErrors.hpp"
#include "JohnnyDecimalValidator.hpp"
#include "LocalFsProvider.hpp"
#include "PdfTestFixtures.hpp"
#include "ResultsCoordinator.hpp"
#include "Settings.hpp"
#include "TestHelpers.hpp"
#include "Utils.hpp"

#include <algorithm>
#include <atomic>
#include <QBuffer>
#include <QImage>
#include <QString>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <limits>
#include <spdlog/sinks/null_sink.h>
#include <spdlog/spdlog.h>
#include <sqlite3.h>
#include <utility>
#include <vector>

namespace {
struct Request {
    std::string name;
    std::string path;
    std::string context;
    std::string schema;
};

class RoutingLLM : public ILLMClient {
public:
    RoutingLLM(std::shared_ptr<std::vector<Request>> requests,
               std::function<std::string(const Request&)> respond,
               std::function<std::string()> complete = {})
        : requests_(std::move(requests)), respond_(std::move(respond)), complete_(std::move(complete)) {}

    std::string categorize_file(const std::string& name, const std::string& path,
                                FileType, const std::string& context) override
    {
        requests_->push_back({name, path, context, {}});
        return respond_(requests_->back());
    }
    std::string categorize_file_constrained(const std::string& name, const std::string& path,
        FileType, const std::string& context, const LLMResponseConstraint& constraint) override
    {
        requests_->push_back({name, path, context, constraint.json_schema});
        return respond_(requests_->back());
    }
    std::string complete_prompt(const std::string&, int) override { return complete_ ? complete_() : std::string(); }
    void set_prompt_logging_enabled(bool) override {}

private:
    std::shared_ptr<std::vector<Request>> requests_;
    std::function<std::string(const Request&)> respond_;
    std::function<std::string()> complete_;
};

struct WorkflowResult {
    AnalysisRunResult result;
    std::vector<CategorizedFile> review;
};

struct WorkflowHooks {
    std::shared_ptr<std::atomic<int>> clients;
    std::function<std::string()> complete;
    std::function<void(AnalysisWorkflowContext&)> configure;
};

WorkflowResult run_cached_image_workflow(Settings& settings, DatabaseManager& database,
    const std::filesystem::path& source, const std::shared_ptr<std::vector<Request>>& requests,
    WorkflowHooks hooks = {})
{
    LocalFsProvider provider;
    ResultsCoordinator results(provider);
    CategorizationService service(settings, database, nullptr);
    bool local = true;
    std::vector<CategorizedFile> cached, categorized, review;
    std::vector<FileEntry> pending;
    std::atomic<bool> stop{false};
    std::optional<bool> fallback;
    auto logger = std::make_shared<spdlog::logger>("content-workflow-test",
        std::make_shared<spdlog::sinks::null_sink_mt>());
    AnalysisWorkflowContext context{settings, database, service, results, logger, local,
                                    cached, categorized, pending, review, stop, fallback};
    const auto ignore = [](auto&&...) {};
    context.get_folder_path = [&] { return source.string(); };
    context.tr = [](const char* text) { return QString::fromUtf8(text); };
    context.should_abort_analysis = [&] { return stop.load(); };
    context.append_progress = ignore;
    context.prune_empty_cached_entries_for = [&](const std::string& path) { database.remove_empty_categorizations(path); };
    context.log_cached_highlights = ignore;
    context.log_pending_queue = ignore;
    context.effective_scan_options = [] { return FileScanOptions::Files; };
    context.filter_file_entries = ignore;
    context.notify_review_preview_changed = ignore;
    context.suggest_johnny_decimal_plugin = [] { return false; };
    context.configure_progress_stages = ignore;
    context.set_progress_stage_items = ignore;
    context.set_progress_active_stage = ignore;
    context.mark_progress_stage_item_in_progress = ignore;
    context.mark_progress_stage_item_completed = ignore;
    context.mark_progress_stage_item_skipped = ignore;
    context.should_log_prompts = [] { return false; };
    context.localize_suggested_names = false;
    context.prompt_visual_cpu_fallback = [](const std::string&) { return false; };
    context.prompt_continue_without_visual_analysis = [](const std::string&) { return false; };
    context.notify_recategorization_reset = ignore;
    context.make_llm_client = [requests, hooks] {
        if (hooks.clients) ++*hooks.clients;
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
                ? std::string("Legal : Data Protection")
                : std::string(R"({"targetFolder":"Legal/Data Protection","createFolder":false})");
        }, hooks.complete);
    };
    if (hooks.configure) hooks.configure(context);
    const auto result = AnalysisCoordinator(std::move(context)).execute();
    return {result, std::move(review)};
}
} // namespace

TEST_CASE("AnalysisCoordinator revalidates destination depth before routing", "[destination-depth][content-routing]")
{
    TempDir config, source, destination;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_categorize_files(true);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_destination_folder(destination.path().string());
    DatabaseManager database(settings.get_config_dir());
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto clients = std::make_shared<std::atomic<int>>(0);
    REQUIRE(FolderTreeCatalog::validate_depth(destination.path()).status ==
            FolderTreeCatalog::DepthValidationStatus::Valid);
    std::filesystem::path relative;
    for (int i = 0; i <= FolderTreeCatalog::kDefaultMaxDepth; ++i) relative /= "Nested";
    std::filesystem::create_directories(destination.path() / relative);
    const auto run = run_cached_image_workflow(settings, database, source.path(), requests, {clients});
    CHECK(run.result.status == AnalysisRunStatus::Failed);
    CHECK(run.result.error_message.find(relative.generic_string()) != std::string::npos);
    CHECK(clients->load() == 0);
    CHECK(requests->empty());
    CHECK(run.review.empty());
}

TEST_CASE("AnalysisCoordinator reports a cut folder list once per run", "[folder-scan-limit][content-routing]")
{
    const bool cut = GENERATE(false, true);
    TempDir config, source, destination;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_categorize_files(true);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_destination_folder(destination.path().string());
    settings.set_max_scanned_folders(100);
    DatabaseManager database(settings.get_config_dir());
    const int folders = cut ? 101 : 100;
    for (int i = 0; i < folders; ++i) {
        std::filesystem::create_directory(destination.path() / ("Folder " + std::to_string(i)));
    }
    std::ofstream(source.path() / "one.dat") << "fixture";
    std::ofstream(source.path() / "two.dat") << "fixture";
    const auto requests = std::make_shared<std::vector<Request>>();
    std::vector<std::string> messages;
    WorkflowHooks hooks;
    hooks.configure = [&](AnalysisWorkflowContext& context) {
        context.append_progress = [&](const std::string& message) { messages.push_back(message); };
    };

    run_cached_image_workflow(settings, database, source.path(), requests, hooks);

    CHECK_FALSE(requests->empty());
    CHECK(std::count_if(messages.begin(), messages.end(), [](const std::string& message) {
        return message.find("[SCAN] Only 100 destination folders were read") != std::string::npos &&
               message.find("Maximum folders to read") != std::string::npos;
    }) == (cut ? 1 : 0));
}

TEST_CASE("Folder routing offers as many folders as the configured limit", "[folder-scan-limit][content-routing]")
{
    const bool raised = GENERATE(false, true);
    TempDir config, source, archive;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    settings.set_max_scanned_folders(raised ? 200 : 100);
    for (int i = 0; i < 120; ++i) {
        std::filesystem::create_directories(archive.path() / "Archive" / ("Item " + std::to_string(1000 + i)));
    }
    std::filesystem::create_directories(archive.path() / "Finanzen/Auto");
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            if (request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos) {
                return std::string("Finance : Car");
            }
            return std::string(request.context.find("\nFinanzen/Auto\n") == std::string::npos
                ? R"({"targetFolder":null,"createFolder":false})"
                : R"({"targetFolder":"Finanzen/Auto","createFolder":false})");
        });
    };
    std::atomic<bool> stop{false};
    const auto result = service.categorize_entries(
        {{(source.path() / "order.txt").string(), "order.txt", FileType::File}}, true, stop,
        {}, {}, {}, {}, factory);
    // "Item 1119" sorts last in its level, so only the raised limit reaches it.
    const auto offered = [&](const std::string& folder) {
        return std::any_of(requests->begin(), requests->end(), [&](const Request& request) {
            return request.context.find("\n" + folder + "\n") != std::string::npos;
        });
    };
    CHECK(offered("Archive/Item 1119") == raised);
    CHECK(offered("Finanzen/Auto") == raised);
    if (raised) {
        REQUIRE(result.size() == 1);
        CHECK(result.front().target_folder_relative_path == "Finanzen/Auto");
    }
}

TEST_CASE("Folder routing compares as many folders per request as configured", "[folders-per-request][content-routing]")
{
    TempDir config, source, archive;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    for (int i = 0; i < 40; ++i) {
        std::filesystem::create_directory(archive.path() / ("Item " + std::to_string(100 + i)));
    }
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            if (request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos) {
                return std::string("Finance : Car");
            }
            return std::string(request.context.find("\nItem 139\n") == std::string::npos
                ? R"({"targetFolder":null,"createFolder":false})"
                : R"({"targetFolder":"Item 139","createFolder":false})");
        });
    };
    const auto comparisons = [&] {
        return std::count_if(requests->begin(), requests->end(), [](const Request& request) {
            return request.context.find(FolderTreeCatalog::kPromptMarker) != std::string::npos;
        });
    };
    const auto sort = [&](const std::string& name) {
        std::atomic<bool> stop{false};
        const auto result = service.categorize_entries(
            {{(source.path() / name).string(), name, FileType::File}}, true, stop,
            {}, {}, {}, {}, factory);
        REQUIRE(result.size() == 1);
        CHECK(result.front().target_folder_relative_path == "Item 139");
    };
    settings.set_folders_per_request(16);
    sort("first.txt");
    const auto split = comparisons();
    CHECK(split > 1);
    settings.set_folders_per_request(40);
    requests->clear();
    sort("second.txt");
    CHECK(comparisons() == 1);
    // The saved route stays valid when only the group size changes.
    settings.set_folders_per_request(16);
    requests->clear();
    sort("second.txt");
    CHECK(comparisons() == 0);
}

TEST_CASE("Folder routing splits the folder list after a llama.cpp context overflow", "[folders-per-request][content-routing]")
{
    QtAppContext qt;
    TempDir config, source, archive;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    settings.set_folders_per_request(20000);
    for (int i = 0; i < 40; ++i) {
        std::filesystem::create_directory(archive.path() / ("Item " + std::to_string(100 + i)));
    }
    ChatCompletionTestServer server;
    CustomApiEndpoint endpoint{"llama", "llama.cpp server", "", server.url(), "", "test-model"};
    endpoint.id = settings.upsert_custom_api_endpoint(endpoint);
    settings.set_llm_choice(LLMChoice::Remote_Custom);
    settings.set_active_custom_api_id(endpoint.id);
    int overflows = 0;
    server.respond = [&](const ChatCompletionTestServer::Request& request) {
        const auto body = QJsonDocument(request.json).toJson(QJsonDocument::Compact);
        const auto has = [&](const char* text) { return body.contains(text); };
        if (!has("Item 1")) return ChatCompletionTestServer::answer(QStringLiteral("Finance : Car"));
        if (has("Item 100") && has("Item 139")) {
            ++overflows;
            return ChatCompletionTestServer::Reply{400,
                R"({"error":{"code":400,"message":"request (9000 tokens) exceeds the available context size (8192 tokens), try increasing it","type":"exceed_context_size_error","n_prompt_tokens":9000,"n_ctx":8192}})",
                {}};
        }
        return ChatCompletionTestServer::answer(has("Item 139")
            ? QStringLiteral(R"({"targetFolder":"Item 139","createFolder":false})")
            : QStringLiteral(R"({"targetFolder":null,"createFolder":false})"));
    };
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    const auto factory = [&] { return std::make_unique<LLMClient>(endpoint); };
    std::atomic<bool> stop{false};
    const auto result = server.run([&] {
        return service.categorize_entries(
            {{(source.path() / "order.txt").string(), "order.txt", FileType::File}}, true, stop,
            {}, {}, {}, {}, factory);
    });
    CHECK(overflows == 1);
    REQUIRE(result.size() == 1);
    CHECK(result.front().target_folder_relative_path == "Item 139");
}

TEST_CASE("Existing-folder sorting ignores saved category whitelists", "[content-routing][whitelist-mode]")
{
    const bool cached = GENERATE(false, true);
    const bool large = GENERATE(false, true);
    const std::string name = GENERATE("input.bin", "policy.pdf", "IMG_0001.png");
    CAPTURE(cached, large, name);
    TempDir config, source, destination;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    std::filesystem::create_directories(destination.path() / "Legal" / "Data Protection");
    std::ofstream(source.path() / name) << "Synthetic privacy policy";
    Settings settings;
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_destination_folder(destination.path().string());
    settings.set_suggest_new_folders(false);
    settings.set_use_consistency_hints(false);
    settings.set_use_whitelist(true);
    settings.set_active_whitelist("Saved category list");
    constexpr int kLargeWhitelistCategoryCount = 40;
    std::vector<std::string> allowed;
    for (int index = 0; index < (large ? kLargeWhitelistCategoryCount : 1); ++index) {
        allowed.push_back("WhitelistOnly" + std::to_string(index));
    }
    settings.set_allowed_categories(allowed);
    settings.set_allowed_subcategories({"WhitelistOnlyChild"});
    settings.set_allowed_subcategories_by_category({{allowed.front(), {"WhitelistOnlyChild"}}});
    REQUIRE(settings.save());
    REQUIRE(settings.load());
    DatabaseManager database(settings.get_config_dir());
    if (cached) {
        REQUIRE(database.insert_or_update_file_with_categorization(
            name, "F", source.path().string(), database.resolve_category("Legal", "Data Protection"), false));
    }
    const auto requests = std::make_shared<std::vector<Request>>();
    auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
                ? std::string("Legal : Data Protection")
                : std::string(R"({"targetFolder":"Legal/Data Protection","createFolder":false})");
        });
    };
    CategorizationService service(settings, database, nullptr);
    std::atomic<bool> stop{false};
    const auto result = service.categorize_entries(
        {{(source.path() / name).string(), name, FileType::File}}, true, stop, {}, {}, {}, {}, factory);
    REQUIRE(result.size() == 1);
    CHECK(result.front().category == "Legal");
    CHECK(result.front().subcategory == "Data Protection");
    CHECK(result.front().target_folder_relative_path == "Legal/Data Protection");
    CHECK(result.front().target_folder_exists);
    CHECK(requests->size() == (cached ? 1 : 2));
    for (const auto& request : *requests) {
        CHECK(request.context.find("WhitelistOnly") == std::string::npos);
    }
    CHECK(database.get_categorization_policy(source.path().string(), name, FileType::File).empty());
    CHECK(settings.get_use_whitelist());
    CHECK(settings.get_active_whitelist() == "Saved category list");
    CHECK(settings.get_allowed_categories() == allowed);

    settings.set_sorting_mode(SortingMode::GeneratedCategories);
    requests->clear();
    const std::string category_name = "WhitelistOnly0.bin";
    std::ofstream(source.path() / category_name) << "Synthetic privacy policy";
    const auto restricted = service.categorize_entries(
        {{(source.path() / category_name).string(), category_name, FileType::File}},
        true, stop, {}, {}, {}, {}, factory);
    REQUIRE(restricted.size() == 1);
    CHECK(restricted.front().category.empty());
    CHECK(restricted.front().subcategory.empty());
    REQUIRE_FALSE(requests->empty());
    CHECK(requests->front().context.find("WhitelistOnly") != std::string::npos);
    CHECK(settings.get_use_whitelist());
    CHECK(settings.get_allowed_categories() == allowed);
}

TEST_CASE("AnalysisCoordinator suppresses cached renames when content analysis is off", "[content-routing][cached-renames]")
{
    const bool image = GENERATE(false, true);
    const bool remembered_rename_only = GENERATE(false, true);
    CAPTURE(image, remembered_rename_only);
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_sorting_mode(SortingMode::GeneratedCategories);
    settings.set_categorize_files(true);
    settings.set_analyze_images_by_content(false);
    settings.set_analyze_documents_by_content(false);
    settings.set_offer_rename_images(true);
    settings.set_offer_rename_documents(true);
    settings.set_rename_images_only(remembered_rename_only);
    settings.set_rename_documents_only(remembered_rename_only);
    settings.set_add_audio_video_metadata_to_filename(false);
    settings.set_use_consistency_hints(false);
    const std::string extension = image ? ".png" : ".txt";
    const auto cached_name = "cached" + extension;
    const auto fresh_name = "fresh" + extension;
    const auto suggestion = "clearer_record" + extension;
    for (const auto& name : {cached_name, fresh_name}) {
        std::ofstream(source.path() / name) << "Synthetic content for filename-only sorting";
    }
    DatabaseManager database(settings.get_config_dir());
    REQUIRE(database.insert_or_update_file_with_categorization(
        cached_name, "F", source.path().string(), database.resolve_category("Legal", "Data Protection"),
        false, suggestion, remembered_rename_only));
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto run = run_cached_image_workflow(settings, database, source.path(), requests);
    INFO(run.result.error_message);
    REQUIRE(run.result.status == AnalysisRunStatus::Completed);
    REQUIRE(run.review.size() == 2);
    for (const auto& entry : run.review) {
        CAPTURE(entry.file_name);
        CHECK(entry.suggested_name.empty());
        CHECK_FALSE(entry.rename_only);
        CHECK_FALSE(entry.category.empty());
        CHECK(std::filesystem::exists(source.path() / entry.file_name));
    }
    REQUIRE(requests->size() == 1);
    CHECK(requests->front().name == fresh_name);
    const auto cached = database.get_categorized_file(source.path().string(), cached_name, FileType::File);
    REQUIRE(cached);
    CHECK(cached->suggested_name == suggestion);
    CHECK(cached->rename_only == remembered_rename_only);
}

TEST_CASE("Image date-only and disabled place settings never geocode or prefix filenames", "[geolocation][content-routing]")
{
    const bool date_category = GENERATE(false, true);
    const bool rename = GENERATE(false, true);
    const bool unavailable = GENERATE(false, true);
    QtAppContext qt;
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    ChatCompletionTestServer geocoder;
    EnvVarGuard endpoint("AI_FILE_SORTER_NOMINATIM_URL", geocoder.url());
    Settings settings;
    settings.set_sorting_mode(SortingMode::GeneratedCategories);
    settings.set_analyze_images_by_content(true);
    settings.set_analyze_documents_by_content(false);
    settings.set_offer_rename_images(rename);
    settings.set_add_image_date_place_to_filename(false);
    settings.set_add_image_date_to_category(date_category);
    settings.set_use_consistency_hints(false);
    settings.set_visual_model_id("custom:offline-photo-metadata-test");
    const auto photo = source.path() / "gps.png";
    ImageMetadataTestFixtures::write_gps_png(photo, 10.1234567, 20.7654321);
    DatabaseManager database(settings.get_config_dir());
    const auto key = ContentAnalysisCache::make_key(photo, "image-v2:" + settings.get_visual_model_id());
    REQUIRE(key);
    if (unavailable) {
        REQUIRE(database.content_analysis_cache().store_unavailable(*key, "Synthetic unavailable image"));
    } else {
        REQUIRE(database.content_analysis_cache().store(*key, {"privacy_photo.png", "A synthetic photo."}));
    }
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto result = geocoder.run([&] {
        return run_cached_image_workflow(settings, database, source.path(), requests);
    });
    INFO(result.result.error_message);
    REQUIRE(result.result.status == AnalysisRunStatus::Completed);
    REQUIRE(result.review.size() == 1);
    CHECK(geocoder.requests.empty());
    const auto& entry = result.review.front();
    CHECK(entry.suggested_name.find("2020-01-02") == std::string::npos);
    if (rename && !unavailable) CHECK(entry.suggested_name == "privacy_photo.png");
    CHECK((entry.category.find("2020-01-02") != std::string::npos) == date_category);
}

TEST_CASE("Shared image workflow uploads through the selected API and refreshes changed endpoint models", "[http-vision][content-routing]")
{
    QtAppContext qt;
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_analyze_images_by_content(true);
    settings.set_analyze_documents_by_content(false);
    settings.set_offer_rename_images(true);
    settings.set_use_consistency_hints(false);
    settings.set_sort_folder(source.path().string());
    ChatCompletionTestServer server;
    CustomApiEndpoint endpoint{"vision", "Image server", "", server.url(), "", "first-model", true};
    endpoint.id = settings.upsert_custom_api_endpoint(endpoint);
    settings.set_visual_model_id(http_visual_model_id(endpoint.id));
    const bool unicode_filename = GENERATE(false, true);
    const auto filename = unicode_filename
        ? QStringLiteral("IMG_0001_東京_été.png") : QStringLiteral("IMG_0001.png");
    const auto path = source.path() / Utils::utf8_to_path(filename.toUtf8().toStdString());
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::red);
    REQUIRE(image.save(QString::fromStdString(Utils::path_to_utf8(path))));
    server.respond = [](const auto& request) {
        const auto content = request.json.value("messages").toArray()[0].toObject().value("content");
        return ChatCompletionTestServer::answer(content.isArray()
            ? QStringLiteral("A red boat crosses a quiet lake.") : QStringLiteral("red_boat_lake"));
    };
    DatabaseManager database(settings.get_config_dir());
    auto requests = std::make_shared<std::vector<Request>>();
    const auto run = [&] { return server.run([&] { return run_cached_image_workflow(settings, database, source.path(), requests); }); };
    const auto first = run();
    INFO(first.result.error_message);
    REQUIRE(first.result.status == AnalysisRunStatus::Completed);
    REQUIRE(first.review.size() == 1);
    CHECK(first.review.front().suggested_name == "red_boat_lake.png");
    REQUIRE_FALSE(requests->empty());
    CHECK(requests->front().context.find("red boat") != std::string::npos);
    CHECK(server.requests.size() == 2);
    const auto resumed = run();
    REQUIRE(resumed.result.status == AnalysisRunStatus::Completed);
    CHECK(server.requests.size() == 2);
    endpoint.model = "replacement-model";
    settings.upsert_custom_api_endpoint(endpoint);
    const auto changed = run();
    INFO(changed.result.error_message);
    REQUIRE(changed.result.status == AnalysisRunStatus::Completed);
    REQUIRE(server.requests.size() == 4);
    CHECK(server.requests[2].json.value("model").toString() == QStringLiteral("replacement-model"));
    CHECK(std::filesystem::exists(path));
}

TEST_CASE("Content evidence reaches classification and routing independently of renaming", "[content-routing]")
{
    const bool allow_new = GENERATE(false, true);
    const bool image = GENERATE(false, true);
    const bool broad_category = GENERATE(false, true);
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_offer_rename_documents(false);
    settings.set_offer_rename_images(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(allow_new);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "80-89 Legal" / "82 Data Protection");
    std::filesystem::create_directories(archive.path() / "50-59 Engineering" / "51 Roadmaps");
    if (broad_category) {
        std::filesystem::create_directories(archive.path() / "Documents" / "Policies");
    }
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    const auto name = image ? "IMG_0001.png" : "Document1.pdf";
    const auto suggested = image ? "policy_changes.png" : "policy_changes.pdf";
    const auto path = source.path() / name;
    std::ofstream(path) << "Privacy policy and customer data deletion requirements";
    const auto key = ContentAnalysisCache::make_key(path, image ? "image:test-v1" : "document:test-v1");
    REQUIRE(key);
    REQUIRE(database.content_analysis_cache().store(*key, {suggested, "Customer data protection and privacy obligations."}));
    const auto evidence = database.content_analysis_cache().find(*key);
    REQUIRE(evidence);
    const auto prompt_path = image
        ? AnalysisCoordinator::build_image_prompt_path(path.string(), evidence->suggested_name, evidence->description)
        : AnalysisCoordinator::build_document_prompt_path(path.string(), evidence->suggested_name, evidence->description);
    auto requests = std::make_shared<std::vector<Request>>();
    auto factory = [requests, broad_category]() {
        return std::make_unique<RoutingLLM>(requests, [broad_category](const Request& request) {
            if (request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos) {
                return broad_category ? std::string("Documents : Policies") : std::string("Legal : Data Protection");
            }
            return std::string(R"({"targetFolder":"80-89 Legal/82 Data Protection","createFolder":false})");
        });
    };
    CategorizationService service(settings, database, nullptr);
    std::atomic<bool> stop{false};
    const auto result = service.categorize_entries(
        {{path.string(), name, FileType::File}}, true, stop, {}, {}, {}, {}, factory,
        [&](const FileEntry&) { return CategorizationService::PromptOverride{suggested, prompt_path}; });
    REQUIRE(result.size() == 1);
    CHECK(result.front().target_folder_relative_path == "80-89 Legal/82 Data Protection");
    CHECK(result.front().target_folder_exists);
    CHECK_FALSE(result.front().target_folder_suggested_new);
    CHECK(result.front().suggested_name.empty());
    REQUIRE(requests->size() == 2);
    CHECK(requests->front().schema.empty());
    CHECK_FALSE(requests->back().schema.empty());
    CHECK(requests->back().schema.find("80-89 Legal/82 Data Protection") != std::string::npos);
    for (const auto& request : *requests) {
        CHECK(request.context.find(evidence->description) != std::string::npos);
        CHECK(request.context.find("Content evidence (primary") != std::string::npos);
        CHECK(request.path.find('\n') == std::string::npos);
        CHECK(request.path == suggested);
        CHECK(request.path.find(source.path().string()) == std::string::npos);
        CHECK(request.context.find(source.path().string()) == std::string::npos);
    }
}

TEST_CASE("Source directories do not affect classification or routing requests", "[content-routing][source-independent]")
{
    const bool image = GENERATE(false, true);
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(false);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Legal" / "Data Protection");
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            return request.schema.empty() ? std::string("Legal : Data Protection")
                : std::string(R"({"targetFolder":"Legal/Data Protection","createFolder":false})");
        });
    };
    const std::string name = image ? "policy.png" : "policy.pdf";
    const std::string evidence = "Customer data protection and privacy obligations.";
    for (const auto* folder : {"Travel downloads", "Accounting archive"}) {
        const auto parent = source.path() / folder;
        std::filesystem::create_directories(parent);
        const auto path = parent / name;
        std::ofstream(path) << "identical file content";
        settings.set_sort_folder(parent.string());
        const auto payload = image
            ? AnalysisCoordinator::build_image_prompt_path(path.string(), name, evidence)
            : AnalysisCoordinator::build_document_prompt_path(path.string(), name, evidence);
        std::atomic<bool> stop{false};
        const auto result = service.categorize_entries(
            {{path.string(), name, FileType::File}}, true, stop, {}, {}, {}, {}, factory,
            [&](const FileEntry&) { return CategorizationService::PromptOverride{name, payload}; });
        REQUIRE(result.size() == 1);
        CHECK_FALSE(result.front().from_cache);
        CHECK(result.front().file_path == parent.string());
        CHECK(result.front().target_folder_relative_path == "Legal/Data Protection");
    }
    REQUIRE(requests->size() == 4);
    for (size_t index = 0; index < 2; ++index) {
        const auto& first = (*requests)[index];
        const auto& second = (*requests)[index + 2];
        CHECK(first.name == second.name);
        CHECK(first.path == name);
        CHECK(second.path == first.path);
        CHECK(second.context == first.context);
        CHECK(second.schema == first.schema);
        CHECK(first.context.find(evidence) != std::string::npos);
        CHECK(first.context.find(source.path().string()) == std::string::npos);
        CHECK(first.context.find("source directory") == std::string::npos);
    }
}

TEST_CASE("Review plan reserves new numbers across batches and reuses proposed destinations", "[content-routing]")
{
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(true);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "10-19 Finance" / "11 Invoices");
    std::filesystem::create_directories(archive.path() / "10-19 Finance" / "12 Banking");
    std::filesystem::create_directories(archive.path() / "20-29 Work" / "21 Projects");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    FolderTreeRoutingPlan plan;
    auto requests = std::make_shared<std::vector<Request>>();
    auto factory = [requests]() {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            if (request.context.find(FolderTreeCatalog::kPromptMarker) != std::string::npos) {
                if (request.context.find(FolderTreeSelectionContract::kProposalMarker) == std::string::npos) {
                    if (request.name.find("budget") != std::string::npos &&
                        request.context.find("10-19 Finance/13 Budgets\n") != std::string::npos) {
                        return std::string(R"({"targetFolder":"10-19 Finance/13 Budgets","createFolder":false})");
                    }
                    return std::string(R"({"targetFolder":null,"createFolder":false})");
                }
                return request.name.find("forecast") != std::string::npos
                    ? std::string(R"({"targetFolder":"10-19 Finance/13 Forecasts","createFolder":true})")
                    : std::string(R"({"targetFolder":"10-19 Finance/13 Budgets","createFolder":true})");
            }
            return request.name.find("forecast") != std::string::npos
                ? std::string("Finance : Forecasts") : std::string("Finance : Budgets");
        });
    };
    std::vector<std::string> targets;
    std::atomic<bool> stop{false};
    for (const auto* name : {"budget.pdf", "forecast.pdf", "budget_update.pdf"}) {
        const auto result = service.categorize_entries(
            {{(source.path() / name).string(), name, FileType::File}},
            true, stop, {}, {}, {}, {}, factory, {}, {}, {}, &plan);
        REQUIRE(result.size() == 1);
        CHECK(result.front().target_folder_suggested_new);
        CHECK_FALSE(result.front().target_folder_exists);
        targets.push_back(result.front().target_folder_relative_path);
    }
    CHECK(targets == std::vector<std::string>{"10-19 Finance/13 Budgets", "10-19 Finance/14 Forecasts",
                                            "10-19 Finance/13 Budgets"});
    CHECK_FALSE(std::filesystem::exists(archive.path() / "10-19 Finance" / "13 Budgets"));
    CHECK_FALSE(plan.reserve(archive.path().string(), "../outside"));
    CHECK(plan.planning_catalog("another-root", FolderTreeCatalog::Catalog{}).empty());
}

TEST_CASE("Automatic folder allocation checks occupied IDs beyond the routing catalog", "[content-routing][folder-plan][folder-allocation]")
{
    const bool cached_routes = GENERATE(false, true);
    const bool item_ids = GENERATE(false, true);
    TempDir config, source, archive;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(true);
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    constexpr int kScanLimit = 100;
    settings.set_max_scanned_folders(kScanLimit);
    std::filesystem::create_directories(archive.path() / "00-09 System/01 Index");
    std::filesystem::create_directories(archive.path() / "00-09 System/02 Inbox");
    std::filesystem::create_directories(archive.path() / "10-19 Admin/11 Finance");
    std::filesystem::create_directories(archive.path() / "20-29 Work/21 Projects/21.01 Current");
    // This early branch fills the scan limit, so nothing below "20-29 Work" reaches the routing catalog.
    for (int i = 0; i < kScanLimit; ++i) {
        std::filesystem::create_directory(archive.path() / "00-09 System" / ("Notes " + std::to_string(i)));
    }
    std::filesystem::create_directories(archive.path() / "20-29 Work/22 Existing");
    std::filesystem::create_directories(archive.path() / "20-29 Work/21 Projects/21.02 Existing");
    const std::string parent = item_ids ? "20-29 Work/21 Projects" : "20-29 Work";
    const std::string first_id = item_ids ? "21.03" : "23";
    const std::string second_id = item_ids ? "21.04" : "24";
    const std::string stale_id = item_ids ? "21.02" : "22";
    const auto catalog = FolderTreeCatalog::Catalog::scan(
        archive.path(), FolderTreeCatalog::kDefaultMaxDepth, kScanLimit);
    REQUIRE(catalog.truncated());
    REQUIRE_FALSE(catalog.find_existing(parent + "/" + stale_id + " Existing").has_value());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    FolderTreeRoutingPlan plan;
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests, parent] {
        return std::make_unique<RoutingLLM>(requests, [parent](const Request& request) {
            const std::string label = request.name == "contracts.txt" ? "Contracts" : "Proposals";
            if (request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos) {
                return std::string("Work : ") + label;
            }
            if (request.context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) {
                return std::string("{\"targetFolder\":\"") + parent + "/" + label + "\",\"createFolder\":true}";
            }
            return std::string(R"({"targetFolder":null,"createFolder":false})");
        });
    };
    std::atomic<bool> stop{false};
    std::vector<std::string> targets;
    for (const auto* name : {"proposal.txt", "contracts.txt", "proposal_update.txt"}) {
        const std::string label = std::string(name) == "contracts.txt" ? "Contracts" : "Proposals";
        if (cached_routes) {
            REQUIRE(database.insert_or_update_file_with_categorization(
                name, "F", source.path().string(), {0, "Work", label}, false, ""));
            DatabaseManager::FolderTreeRoutingRecord route;
            route.destination_root = archive.path().string();
            route.tree_fingerprint = catalog.fingerprint();
            route.allow_new_folders = true;
            route.semantic_category = "Work";
            route.semantic_subcategory = label;
            route.target_folder_relative_path = parent + "/" + stale_id + " " + label;
            route.target_folder_suggested_new = true;
            REQUIRE(database.insert_or_update_folder_tree_routing(name, "F", source.path().string(), route));
        }
        const auto result = service.categorize_entries(
            {{(source.path() / name).string(), name, FileType::File}}, true, stop,
            {}, {}, {}, {}, factory, {}, {}, {}, &plan);
        REQUIRE(result.size() == 1);
        CHECK(result.front().target_folder_suggested_new);
        CHECK_FALSE(result.front().target_folder_exists);
        targets.push_back(result.front().target_folder_relative_path);
    }
    CHECK(targets == std::vector<std::string>{parent + "/" + first_id + " Proposals",
        parent + "/" + second_id + " Contracts", parent + "/" + first_id + " Proposals"});
    CHECK_FALSE(std::filesystem::exists(archive.path() / parent / (first_id + " Proposals")));
    for (const auto& target : targets) std::filesystem::create_directories(archive.path() / target);
    const auto validation = JohnnyDecimalValidator::validate_archive(archive.path(),
        JohnnyDecimalValidator::Scope::Items, FolderTreeCatalog::kDefaultMaxDepth,
        std::numeric_limits<std::size_t>::max());
    INFO(JohnnyDecimalValidator::format_report(validation));
    CHECK_FALSE(validation.has_errors());
    const auto existing = service.categorize_entries(
        {{(source.path() / "proposal.txt").string(), "proposal.txt", FileType::File}}, true, stop,
        {}, {}, {}, {}, factory, {}, {}, {}, &plan);
    REQUIRE(existing.size() == 1);
    CHECK(existing.front().target_folder_relative_path == parent + "/" + first_id + " Proposals");
    CHECK(existing.front().target_folder_exists);
    CHECK_FALSE(existing.front().target_folder_suggested_new);
}

TEST_CASE("Review plan matches pending labels only within the same literal parent", "[content-routing][folder-plan]")
{
    FolderTreeRoutingPlan plan;
    const std::string root = "archive";
    const std::string first = "70-79 Media & Design/75 Landscape";
    REQUIRE(plan.reserve(root, first));
    CHECK(plan.find_equivalent_proposal(root, "70-79 Media & Design/76   LANDSCAPE", true) == first);
    CHECK(plan.find_proposed_child(root, "70-79 Media & Design", "landscape", true) == first);
    CHECK_FALSE(plan.find_equivalent_proposal("another-archive", first, true));
    CHECK_FALSE(plan.find_equivalent_proposal(root, "60-69 Research/65 Landscape", true));
    CHECK_FALSE(plan.find_equivalent_proposal(root, "70-79 Media & Design/76 Landscape Paintings", true));
    CHECK_FALSE(plan.find_equivalent_proposal(root, "../75 Landscape", true));
    CHECK_FALSE(plan.find_proposed_child(root, "70-79 Media & Design", "../Landscape", true));
    CHECK_FALSE(plan.find_proposed_child(root, "70-79 Media & Design", "", true));

    REQUIRE(plan.reserve(root, "Projects/21 Alpha/21.01 Notes"));
    CHECK(plan.find_equivalent_proposal(root, "Projects/21 Alpha/21.02 Notes", true) ==
          "Projects/21 Alpha/21.01 Notes");
    CHECK_FALSE(plan.find_equivalent_proposal(root, "Projects/22 Alpha/22.02 Notes", true));
    REQUIRE(plan.reserve(root, "Media/75 Caf\xc3\xa9"));
    CHECK(plan.find_proposed_child(root, "Media", "cafe\xcc\x81", true) == "Media/75 Caf\xc3\xa9");
}

TEST_CASE("Content evidence and response constraints survive abstention and proposal retries", "[content-routing]")
{
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(true);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Finance/Payroll");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [attempt = 0](const Request& request) mutable {
            if (request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos) {
                return std::string("Photography : Landscapes");
            }
            if (request.context.find(FolderTreeSelectionContract::kProposalMarker) == std::string::npos) {
                return std::string(R"({"targetFolder":null,"createFolder":false})");
            }
            return ++attempt == 1 ? std::string(R"({"targetFolder":"../outside","createFolder":true})")
                                  : std::string(R"({"targetFolder":"Photography/Landscapes","createFolder":true})");
        });
    };
    const std::string evidence = "Mountain landscape photography collection.\nCopyright notes: https://example.org/photos?q=mountain";
    const auto path = (source.path() / "unhelpful-name.pdf").string();
    const auto prompt_path = AnalysisCoordinator::build_document_prompt_path(path, "mountain_landscape.pdf", evidence);
    std::atomic<bool> stop{false};
    const auto result = service.categorize_entries({{path, "unhelpful-name.pdf", FileType::File}},
        true, stop, {}, {}, {}, {}, factory,
        [&](const FileEntry&) { return CategorizationService::PromptOverride{"mountain_landscape.pdf", prompt_path}; });
    REQUIRE(result.size() == 1);
    CHECK(result.front().target_folder_relative_path == "Photography/Landscapes");
    CHECK(result.front().target_folder_suggested_new);
    CHECK_FALSE(std::filesystem::exists(archive.path() / "Photography"));
    REQUIRE(requests->size() == 4);
    for (std::size_t i = 0; i < requests->size(); ++i) {
        const auto& request = requests->at(i);
        CHECK(request.context.find(evidence) != std::string::npos);
        CHECK(request.path.find('\n') == std::string::npos);
        CHECK(request.schema.empty() == (i == 0));
        CHECK((request.context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) == (i >= 2));
    }
    CHECK(requests->at(1).schema.find("enum") != std::string::npos);
    CHECK(requests->at(2).schema == requests->at(3).schema);
    CHECK(requests->at(3).context.find("Invalid proposal") != std::string::npos);
}

TEST_CASE("Review plan preserves meaningful numbers in literal and human labels", "[content-routing][folder-plan]")
{
    FolderTreeRoutingPlan plan;
    REQUIRE(plan.reserve("archive", "Reports/2024 Taxes"));
    CHECK(plan.find_equivalent_proposal("archive", "Reports/2024 taxes", false) == "Reports/2024 Taxes");
    CHECK_FALSE(plan.find_equivalent_proposal("archive", "Reports/2025 Taxes", false));
    REQUIRE(plan.reserve("archive", "Projects/75"));
    CHECK_FALSE(plan.find_equivalent_proposal("archive", "Projects/76", true));
    REQUIRE(plan.reserve("archive", "Finance/15 2024 Taxes"));
    CHECK(plan.find_proposed_child("archive", "Finance", "2024 Taxes", true) == "Finance/15 2024 Taxes");
    CHECK_FALSE(plan.find_proposed_child("archive", "Finance", "2025 Taxes", true));
}

TEST_CASE("CategorizationService reuses weak Landscape proposals even when the range fills", "[content-routing][folder-plan]")
{
    const bool cached_routes = GENERATE(false, true);
    const bool last_slot = GENERATE(false, true);
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(true);
    TempDir source;
    TempDir archive;
    const std::string parent = "70-79 Media & Design";
    const int first_available = last_slot ? 79 : 75;
    for (int number = 71; number < first_available; ++number) {
        std::filesystem::create_directories(archive.path() / parent / (std::to_string(number) + " Existing"));
    }
    std::filesystem::create_directories(archive.path() / "60-69 Research & Knowledge" / "64 Notes");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    const auto catalog = FolderTreeCatalog::Catalog::scan(archive.path());
    const auto expected = parent + "/" + std::to_string(first_available) + " Landscape";
    CHECK_FALSE(FolderTreeCatalog::is_strong_semantic_match(
        FolderTreeCatalog::semantic_match_score(expected, "Images", "Landscape")));
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    FolderTreeRoutingPlan plan;
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests, parent, expected, &settings] {
        return std::make_unique<RoutingLLM>(requests, [parent, expected, &settings](const Request& request) {
            if (!settings.get_suggest_new_folders() &&
                request.context.find(FolderTreeCatalog::kPromptMarker) != std::string::npos) {
                return "{\"targetFolder\":\"" + parent + "\",\"createFolder\":false}";
            }
            if (request.context.find(FolderTreeCatalog::kPromptMarker) != std::string::npos &&
                request.context.find(FolderTreeSelectionContract::kProposalMarker) == std::string::npos) {
                if (request.context.find(expected + "\n") != std::string::npos) {
                    return "{\"targetFolder\":\"" + expected + "\",\"createFolder\":false}";
                }
                return std::string(R"({"targetFolder":null,"createFolder":false})");
            }
            return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
                ? std::string("Images : Landscape")
                : "{\"targetFolder\":\"" + parent + "/75 Landscape\",\"createFolder\":true}";
        });
    };
    std::atomic<bool> stop{false};
    int index = 0;
    for (const auto* name : {"first.tiff", "second.heic", "third.avif"}) {
        if (cached_routes) {
            REQUIRE(database.insert_or_update_file_with_categorization(
                name, "F", source.path().string(), {0, "Images", "Landscape"}, false, ""));
            DatabaseManager::FolderTreeRoutingRecord route;
            route.destination_root = archive.path().string();
            route.tree_fingerprint = catalog.fingerprint();
            route.allow_new_folders = true;
            route.semantic_category = "Images";
            route.semantic_subcategory = "Landscape";
            route.target_folder_relative_path = parent + "/" + std::to_string(first_available + index) + " Landscape";
            route.target_folder_suggested_new = true;
            REQUIRE(database.insert_or_update_folder_tree_routing(name, "F", source.path().string(), route));
        }
        const auto result = service.categorize_entries(
            {{(source.path() / name).string(), name, FileType::File}},
            true, stop, {}, {}, {}, {}, factory, {}, {}, {}, &plan);
        REQUIRE(result.size() == 1);
        CHECK(result.front().target_folder_relative_path == expected);
        CHECK(result.front().target_folder_suggested_new);
        CHECK_FALSE(result.front().target_folder_exists);
        const auto stored = database.get_folder_tree_routing(name, FileType::File, source.path().string(),
            archive.path().string(), catalog.fingerprint(), true, "Images", "Landscape");
        REQUIRE(stored);
        CHECK(stored->target_folder_relative_path == expected);
        ++index;
    }
    CHECK(plan.planning_catalog(archive.path().string(), catalog).entries().size() == catalog.entries().size() + 1);
    CHECK_FALSE(std::filesystem::exists(archive.path() / expected));
    if (cached_routes) {
        CHECK(requests->empty());
    }

    settings.set_suggest_new_folders(false);
    const auto existing_only = service.categorize_entries(
        {{(source.path() / "first.tiff").string(), "first.tiff", FileType::File}},
        true, stop, {}, {}, {}, {}, factory, {}, {}, {}, &plan);
    REQUIRE(existing_only.size() == 1);
    CHECK(existing_only.front().target_folder_exists);
    CHECK_FALSE(existing_only.front().target_folder_suggested_new);
    CHECK(existing_only.front().target_folder_relative_path != expected);
}

TEST_CASE("CategorizationService preserves model destinations over preliminary lexical matches", "[content-routing][llm-routing]")
{
    const bool allow_new = GENERATE(false, true);
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(allow_new);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Documents" / "Reports");
    std::filesystem::create_directories(archive.path() / "Clients" / "Delivery");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    auto requests = std::make_shared<std::vector<Request>>();
    auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
                ? std::string("Documents : Reports")
                : std::string(R"({"targetFolder":"Clients/Delivery","createFolder":false})");
        });
    };
    std::atomic<bool> stop{false};
    for (int repeat = 0; repeat < 2; ++repeat) {
        const auto result = service.categorize_entries({{(source.path() / "monthly.pdf").string(), "monthly.pdf", FileType::File}},
            true, stop, {}, {}, {}, {}, factory);
        REQUIRE(result.size() == 1);
        CHECK(result.front().target_folder_relative_path == "Clients/Delivery");
    }
    // The second review uses the model-owned route cache without a lexical override.
    CHECK(requests->size() == 2);
}

TEST_CASE("CategorizationService leaves failed model routing unresolved instead of guessing", "[content-routing][llm-routing]")
{
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(false);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Documents" / "Reports");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    auto requests = std::make_shared<std::vector<Request>>();
    auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
                ? std::string("Documents : Reports") : std::string("invalid response");
        });
    };
    std::atomic<bool> stop{false};
    const auto result = service.categorize_entries({{(source.path() / "monthly.pdf").string(), "monthly.pdf", FileType::File}},
        true, stop, {}, {}, {}, {}, factory);
    CHECK(std::all_of(result.begin(), result.end(), [](const auto& entry) {
        return entry.target_folder_relative_path.empty() && entry.category.empty();
    }));
    CHECK(requests->size() == 3);
}

TEST_CASE("Folder route cache excludes legacy lexical-policy decisions", "[content-routing][llm-routing]")
{
    const std::string old_fingerprint = GENERATE("tree-hash", "content-llm-v2:tree-hash", "staged-constrained-llm-v3:tree-hash", "purpose-aware-llm-v4:tree-hash", "described-path-llm-v5:tree-hash", "stage-specific-llm-v6:tree-hash", "compact-production-llm-v7:tree-hash");
    TempDir config;
    DatabaseManager database(config.path().string());
    DatabaseManager::FolderTreeRoutingRecord route;
    route.destination_root = "archive";
    route.tree_fingerprint = "tree-hash";
    route.semantic_category = "Documents";
    route.semantic_subcategory = "Reports";
    route.target_folder_relative_path = "Clients/Delivery";
    route.target_folder_exists = true;
    REQUIRE(database.insert_or_update_folder_tree_routing("monthly.pdf", "F", "inbox", route));
    const auto lookup = [&] {
        return database.get_folder_tree_routing("monthly.pdf", FileType::File, "inbox", "archive",
            "tree-hash", false, "Documents", "Reports");
    };
    REQUIRE(lookup());
    CHECK(lookup()->tree_fingerprint == "tree-hash");
    sqlite3* raw = nullptr;
    const auto file = (config.path() / "categorization_results.db").string();
    REQUIRE(sqlite3_open(file.c_str(), &raw) == SQLITE_OK);
    sqlite3_stmt* statement = nullptr;
    REQUIRE(sqlite3_prepare_v2(raw, "UPDATE folder_tree_routing SET tree_fingerprint = ?", -1, &statement, nullptr) == SQLITE_OK);
    REQUIRE(sqlite3_bind_text(statement, 1, old_fingerprint.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK);
    const auto updated = sqlite3_step(statement);
    sqlite3_finalize(statement);
    sqlite3_close(raw);
    REQUIRE(updated == SQLITE_DONE);
    CHECK_FALSE(lookup());
    REQUIRE(database.insert_or_update_folder_tree_routing("monthly.pdf", "F", "inbox", route));
    REQUIRE(lookup());
    CHECK(lookup()->target_folder_relative_path == "Clients/Delivery");
}

TEST_CASE("Folder-purpose edits invalidate cached semantic routes without losing evidence", "[content-routing][folder-purpose]")
{
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Reports");
    std::filesystem::create_directories(archive.path() / "Presentations");
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(true);
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            if (request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos) return std::string("Business : Launch");
            if (request.context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) {
                return std::string(R"({"targetFolder":"Presentations","createFolder":true})");
            }
            return request.context.find("Launch talks and slide decks") == std::string::npos
                ? std::string(R"({"targetFolder":"Reports","createFolder":false})")
                : std::string(R"({"targetFolder":null,"createFolder":false})");
        });
    };
    const auto path = (source.path() / "launch.pptx").string();
    const std::string evidence = "A launch presentation with demo screenshots and presenter notes.";
    const auto prompt = AnalysisCoordinator::build_document_prompt_path(path, "launch.pptx", evidence);
    std::atomic<bool> stop{false};
    const auto run = [&] {
        return service.categorize_entries({{path, "launch.pptx", FileType::File}}, true, stop, {}, {}, {}, {}, factory,
            [&](const FileEntry&) { return CategorizationService::PromptOverride{"launch.pptx", prompt}; });
    };
    const auto first = run();
    REQUIRE(first.size() == 1);
    CHECK(first.front().target_folder_relative_path == "Reports");
    const auto cached = run();
    REQUIRE(cached.size() == 1);
    CHECK(cached.front().target_folder_relative_path == "Reports");
    CHECK(requests->size() == 2);
    {
        std::ofstream file(archive.path() / FolderPurposeMetadata::kFileName);
        file << R"({"version":1,"folders":{"Reports":"Board reports","Presentations":"Launch talks and slide decks"}})";
    }
    const auto reconsidered = run();
    REQUIRE(reconsidered.size() == 1);
    CHECK(reconsidered.front().target_folder_relative_path == "Presentations");
    CHECK(reconsidered.front().target_folder_exists);
    CHECK_FALSE(reconsidered.front().target_folder_suggested_new);
    REQUIRE(requests->size() == 4);
    for (const auto& request : *requests) {
        CHECK(request.context.find(evidence) != std::string::npos);
        CHECK(request.context.find(FolderTreeSelectionContract::kReconsiderationMarker) == std::string::npos);
        CHECK(request.context.find("Purpose-aware comparison") == std::string::npos);
    }
    CHECK(requests->back().context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos);
    CHECK_FALSE(requests->back().schema.empty());
}

TEST_CASE("CategorizationService reuses literal proposals without overriding existing targets", "[content-routing][folder-plan]")
{
    const bool cached_routes = GENERATE(false, true);
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(true);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Media" / "Reference");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    const auto catalog = FolderTreeCatalog::Catalog::scan(archive.path());
    REQUIRE_FALSE(FolderStructurePattern::infer_profile(catalog).has_recognized_conventions);
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    FolderTreeRoutingPlan plan;
    auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests] {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            if (request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos) {
                return std::string("Images : Landscape");
            }
            if (request.context.find(FolderTreeSelectionContract::kProposalMarker) == std::string::npos) {
                if (request.context.find("Media/LANDSCAPE\n") != std::string::npos) {
                    return std::string(R"({"targetFolder":"Media/LANDSCAPE","createFolder":false})");
                }
                if (request.context.find("Media/Landscape\n") != std::string::npos) {
                    return std::string(R"({"targetFolder":"Media/Landscape","createFolder":false})");
                }
                return std::string(R"({"targetFolder":null,"createFolder":false})");
            }
            const auto target = request.name == "first.jpg" ? "Media/Landscape" : "Media/LANDSCAPE";
            return std::string("{\"targetFolder\":\"") + target + "\",\"createFolder\":true}";
        });
    };
    std::atomic<bool> stop{false};
    for (const auto* name : {"first.jpg", "second.jpg"}) {
        if (cached_routes) {
            REQUIRE(database.insert_or_update_file_with_categorization(
                name, "F", source.path().string(), {0, "Images", "Landscape"}, false, ""));
            DatabaseManager::FolderTreeRoutingRecord route;
            route.destination_root = archive.path().string();
            route.tree_fingerprint = catalog.fingerprint();
            route.allow_new_folders = true;
            route.semantic_category = "Images";
            route.semantic_subcategory = "Landscape";
            route.target_folder_relative_path = std::string(name) == "first.jpg" ? "Media/Landscape" : "Media/LANDSCAPE";
            route.target_folder_suggested_new = true;
            REQUIRE(database.insert_or_update_folder_tree_routing(name, "F", source.path().string(), route));
        }
        const auto result = service.categorize_entries(
            {{(source.path() / name).string(), name, FileType::File}},
            true, stop, {}, {}, {}, {}, factory, {}, {}, {}, &plan);
        REQUIRE(result.size() == 1);
        CHECK(result.front().target_folder_relative_path == "Media/Landscape");
        CHECK(result.front().target_folder_suggested_new);
        CHECK_FALSE(result.front().target_folder_exists);
        const auto stored = database.get_folder_tree_routing(name, FileType::File, source.path().string(),
            archive.path().string(), catalog.fingerprint(), true, "Images", "Landscape");
        REQUIRE(stored);
        CHECK(stored->target_folder_relative_path == "Media/Landscape");
    }
    CHECK(plan.planning_catalog(archive.path().string(), catalog).entries().size() == catalog.entries().size() + 1);
    CHECK_FALSE(std::filesystem::exists(archive.path() / "Media/Landscape"));
    if (cached_routes) {
        CHECK(requests->empty());
    }

    std::filesystem::create_directories(archive.path() / "Media/LANDSCAPE");
    const auto existing = service.categorize_entries(
        {{(source.path() / "third.jpg").string(), "third.jpg", FileType::File}},
        true, stop, {}, {}, {}, {}, factory, {}, {}, {}, &plan);
    REQUIRE(existing.size() == 1);
    CHECK(existing.front().target_folder_relative_path == "Media/LANDSCAPE");
    CHECK(existing.front().target_folder_exists);
    CHECK_FALSE(existing.front().target_folder_suggested_new);
}

TEST_CASE("AnalysisCoordinator reuses complete image evidence without a visual backend", "[content-routing]")
{
    enum class EvidenceState { Missing, Legacy, Current };
    const auto state = GENERATE(EvidenceState::Missing, EvidenceState::Legacy, EvidenceState::Current);
    const bool complete = state != EvidenceState::Missing;
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_analyze_images_by_content(true);
    settings.set_analyze_documents_by_content(false);
    settings.set_offer_rename_images(false);
    settings.set_use_consistency_hints(false);
    settings.set_visual_model_id("custom:missing-cache-test-model");
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(false);
    TempDir source;
    TempDir archive;
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    std::filesystem::create_directories(archive.path() / "Legal" / "Data Protection");
    const auto image_path = source.path() / "IMG_0001.png";
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::white);
    REQUIRE(image.save(QString::fromStdString(image_path.string())));
    DatabaseManager database(settings.get_config_dir());
    REQUIRE(database.insert_or_update_file_with_categorization(
        "IMG_0001.png", "F", source.path().string(), {0, "", ""}, false, "policy_changes.png"));
    const auto version = state == EvidenceState::Current ? "image-v2:" : "image-v1:";
    const auto key = ContentAnalysisCache::make_key(image_path, version + settings.get_visual_model_id());
    REQUIRE(key);
    if (complete) {
        REQUIRE(database.content_analysis_cache().store(
            *key, {"policy_changes.png", "Customer data protection and privacy obligations."}));
    }
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto run = run_cached_image_workflow(settings, database, source.path(), requests);
    INFO(run.result.error_message);
    if (state != EvidenceState::Current) {
        CHECK(run.result.status == AnalysisRunStatus::Failed);
        CHECK(requests->empty());
        REQUIRE(database.get_categorized_file(source.path().string(), "IMG_0001.png", FileType::File));
        CHECK(database.get_categorized_file(source.path().string(), "IMG_0001.png", FileType::File)->suggested_name == "policy_changes.png");
        return;
    }
    REQUIRE(run.result.status == AnalysisRunStatus::Completed);
    REQUIRE(run.review.size() == 1);
    CHECK(run.review.front().target_folder_relative_path == "Legal/Data Protection");
    REQUIRE(requests->size() == 2);
    for (const auto& request : *requests) {
        CHECK(request.context.find("Customer data protection and privacy obligations.") != std::string::npos);
    }
    const auto resumed = run_cached_image_workflow(settings, database, source.path(), requests);
    REQUIRE(resumed.result.status == AnalysisRunStatus::Completed);
    REQUIRE(resumed.review.size() == 1);
    CHECK(resumed.review.front().learning_context.find("privacy obligations") != std::string::npos);
    CHECK(requests->size() == 2);
    settings.set_image_filename_words(6);
    const auto different_word_limit = run_cached_image_workflow(settings, database, source.path(), requests);
    CHECK(different_word_limit.result.status == AnalysisRunStatus::Failed);
    CHECK(requests->size() == 2);
    settings.set_image_filename_words(3);
    image.fill(Qt::black);
    REQUIRE(image.save(QString::fromStdString(image_path.string())));
    const auto changed = run_cached_image_workflow(settings, database, source.path(), requests);
    CHECK(changed.result.status == AnalysisRunStatus::Failed);
    CHECK(requests->size() == 2);
    CHECK(std::filesystem::exists(image_path));
}

TEST_CASE("Unreadable documents keep their categorization across scans and retry changed sources", "[content-routing][content-fallback]")
{
    const bool previously_categorized = GENERATE(false, true);
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_sorting_mode(SortingMode::GeneratedCategories);
    settings.set_analyze_documents_by_content(true);
    settings.set_analyze_images_by_content(false);
    settings.set_offer_rename_documents(previously_categorized);
    settings.set_use_consistency_hints(false);
    const auto path = source.path() / "empty.txt";
    std::ofstream(path).close();
    auto database = std::make_unique<DatabaseManager>(settings.get_config_dir());
    if (previously_categorized) {
        const auto resolved = database->resolve_category("Finance", "Receipts");
        REQUIRE(database->insert_or_update_file_with_categorization(
            "empty.txt", "F", source.path().string(), resolved, false, "saved_name.txt"));
    }
    auto requests = std::make_shared<std::vector<Request>>();
    auto clients = std::make_shared<std::atomic<int>>(0);
    int completions = 0;
    WorkflowHooks hooks{clients, [&] {
        ++completions;
        return std::string(R"({"summary":"Customer privacy and data retention requirements.","filename":"privacy_policy"})");
    }, {}};
    const auto first = run_cached_image_workflow(settings, *database, source.path(), requests, hooks);
    INFO(first.result.error_message);
    REQUIRE(first.result.status == AnalysisRunStatus::Completed);
    REQUIRE(first.review.size() == 1);
    const auto category = first.review.front().category;
    if (previously_categorized) {
        CHECK(category == "Finance");
        CHECK(first.review.front().suggested_name == "saved_name.txt");
        CHECK(requests->empty());
    } else CHECK_FALSE(category.empty());
    CHECK(completions == 0);
    const auto initial_clients = clients->load();
    const auto initial_requests = requests->size();
    database.reset();
    database = std::make_unique<DatabaseManager>(settings.get_config_dir());
    const auto repeated = run_cached_image_workflow(settings, *database, source.path(), requests, hooks);
    REQUIRE(repeated.result.status == AnalysisRunStatus::Completed);
    REQUIRE(repeated.review.size() == 1);
    CHECK(repeated.review.front().category == category);
    CHECK(clients->load() == initial_clients);
    CHECK(requests->size() == initial_requests);
    settings.set_document_filename_words(6);
    const auto changed_settings = run_cached_image_workflow(settings, *database, source.path(), requests, hooks);
    REQUIRE(changed_settings.result.status == AnalysisRunStatus::Completed);
    CHECK(changed_settings.review.front().category == category);
    CHECK(clients->load() > initial_clients);
    CHECK(requests->size() == initial_requests);
    std::ofstream(path) << "Customer privacy and data retention requirements.";
    const auto repaired = run_cached_image_workflow(settings, *database, source.path(), requests, hooks);
    REQUIRE(repaired.result.status == AnalysisRunStatus::Completed);
    REQUIRE(repaired.review.size() == 1);
    CHECK(repaired.review.front().category == "Legal");
    CHECK(completions == 1);
    CHECK(requests->size() == initial_requests + 1);
}

TEST_CASE("Recorded image decoding failures reuse existing categories without loading vision", "[content-routing][content-fallback]")
{
    const bool rename = GENERATE(false, true);
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_sorting_mode(SortingMode::GeneratedCategories);
    settings.set_analyze_images_by_content(true);
    settings.set_analyze_documents_by_content(false);
    settings.set_offer_rename_images(rename);
    settings.set_use_consistency_hints(false);
    settings.set_visual_model_id("custom:missing-failed-image-test");
    const auto path = source.path() / "broken.png";
    std::ofstream(path) << "Invalid image data";
    DatabaseManager database(settings.get_config_dir());
    REQUIRE(database.insert_or_update_file_with_categorization("broken.png", "F", source.path().string(),
        database.resolve_category("Finance", "Receipts"), false));
    const auto key = *ContentAnalysisCache::make_key(path, "image-v2:" + settings.get_visual_model_id());
    REQUIRE(database.content_analysis_cache().store_unavailable(key, "Image cannot be decoded"));
    auto requests = std::make_shared<std::vector<Request>>();
    for (int pass = 0; pass < 2; ++pass) {
        const auto result = run_cached_image_workflow(settings, database, source.path(), requests);
        INFO(result.result.error_message);
        REQUIRE(result.result.status == AnalysisRunStatus::Completed);
        REQUIRE(result.review.size() == 1);
        CHECK(result.review.front().category == "Finance");
        CHECK(requests->empty());
    }
}

TEST_CASE("Transient document failures preserve prior categories and remain retryable", "[content-routing][content-fallback]")
{
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_sorting_mode(SortingMode::GeneratedCategories);
    settings.set_analyze_documents_by_content(true);
    settings.set_offer_rename_documents(false);
    settings.set_use_consistency_hints(false);
    std::ofstream(source.path() / "policy.txt") << "Customer privacy and retention requirements.";
    DatabaseManager database(settings.get_config_dir());
    REQUIRE(database.insert_or_update_file_with_categorization("policy.txt", "F", source.path().string(),
        database.resolve_category("Finance", "Receipts"), false));
    auto requests = std::make_shared<std::vector<Request>>();
    int completions = 0;
    WorkflowHooks hooks{{}, [&] {
        if (++completions == 1) throw std::runtime_error("Temporary API failure");
        return std::string(R"({"summary":"Customer privacy and data retention requirements.","filename":"privacy_policy"})");
    }, {}};
    const auto failed = run_cached_image_workflow(settings, database, source.path(), requests, hooks);
    REQUIRE(failed.result.status == AnalysisRunStatus::Completed);
    REQUIRE(failed.review.size() == 1);
    CHECK(failed.review.front().category == "Finance");
    CHECK(requests->empty());
    const auto retried = run_cached_image_workflow(settings, database, source.path(), requests, hooks);
    REQUIRE(retried.result.status == AnalysisRunStatus::Completed);
    REQUIRE(retried.review.size() == 1);
    CHECK(retried.review.front().category == "Legal");
    CHECK(completions == 2);
    CHECK(requests->size() == 1);
}

TEST_CASE("Failed document extraction preserves an existing-folder route", "[content-routing][content-fallback]")
{
    TempDir config, source, destination;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(false);
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(destination.path().string());
    settings.set_analyze_documents_by_content(false);
    settings.set_offer_rename_documents(false);
    settings.set_use_consistency_hints(false);
    std::filesystem::create_directories(destination.path() / "Legal" / "Data Protection");
    std::ofstream(source.path() / "policy.txt").close();
    DatabaseManager database(settings.get_config_dir());
    auto requests = std::make_shared<std::vector<Request>>();
    auto clients = std::make_shared<std::atomic<int>>(0);
    WorkflowHooks hooks{clients, {}, {}};
    const auto original = run_cached_image_workflow(settings, database, source.path(), requests, hooks);
    REQUIRE(original.result.status == AnalysisRunStatus::Completed);
    REQUIRE(original.review.size() == 1);
    REQUIRE(original.review.front().target_folder_relative_path == "Legal/Data Protection");
    REQUIRE(requests->size() == 2);
    settings.set_analyze_documents_by_content(true);
    for (int pass = 0; pass < 2; ++pass) {
        const auto repeated = run_cached_image_workflow(settings, database, source.path(), requests, hooks);
        INFO(repeated.result.error_message);
        REQUIRE(repeated.result.status == AnalysisRunStatus::Completed);
        REQUIRE(repeated.review.size() == 1);
        CHECK(repeated.review.front().target_folder_relative_path == "Legal/Data Protection");
        CHECK(requests->size() == 2);
    }
    CHECK(clients->load() == 2); // Initial categorization client and one extraction attempt.
}

TEST_CASE("Cancelled content analysis does not persist an unavailable outcome", "[content-routing][content-fallback]")
{
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_sorting_mode(SortingMode::GeneratedCategories);
    settings.set_analyze_documents_by_content(true);
    settings.set_offer_rename_documents(false);
    settings.set_use_consistency_hints(false);
    std::ofstream(source.path() / "policy.txt") << "Customer privacy and retention requirements.";
    DatabaseManager database(settings.get_config_dir());
    REQUIRE(database.insert_or_update_file_with_categorization("policy.txt", "F", source.path().string(),
        database.resolve_category("Finance", "Receipts"), false));
    auto requests = std::make_shared<std::vector<Request>>();
    std::atomic<bool>* stop = nullptr;
    int completions = 0;
    WorkflowHooks hooks{{}, [&] {
        if (++completions == 1) {
            stop->store(true);
            throw ContentAnalysisUnavailable("No extractable text");
        }
        return std::string(R"({"summary":"Customer privacy and data retention requirements.","filename":"privacy_policy"})");
    }, [&](AnalysisWorkflowContext& context) { stop = &context.stop_analysis; }};
    run_cached_image_workflow(settings, database, source.path(), requests, hooks);
    REQUIRE(database.get_categorized_file(source.path().string(), "policy.txt", FileType::File));
    CHECK(database.get_categorized_file(source.path().string(), "policy.txt", FileType::File)->category == "Finance");
    const auto retried = run_cached_image_workflow(settings, database, source.path(), requests, hooks);
    REQUIRE(retried.result.status == AnalysisRunStatus::Completed);
    REQUIRE(retried.review.size() == 1);
    CHECK(retried.review.front().category == "Legal");
    CHECK(completions == 2);
}

namespace {
/** @brief A folder holding one text document whose content is analyzed in repeated runs. */
struct DocumentFixture {
    QtAppContext qt;
    TempDir config, source;
    EnvVarGuard config_guard{"AI_FILE_SORTER_CONFIG_DIR", config.path().string()};
    Settings settings;
    std::shared_ptr<std::vector<Request>> requests = std::make_shared<std::vector<Request>>();
    std::function<void(AnalysisWorkflowContext&)> configure;
    std::function<std::string()> summarize = [] {
        return std::string(R"({"summary":"Customer data retention agreement.","filename":"privacy_policy"})");
    };
    int summaries = 0;
    std::unique_ptr<DatabaseManager> database;

    explicit DocumentFixture(bool rename_only)
    {
        settings.set_sorting_mode(SortingMode::GeneratedCategories);
        settings.set_categorize_files(true);
        settings.set_analyze_documents_by_content(true);
        settings.set_analyze_images_by_content(false);
        settings.set_offer_rename_documents(true);
        settings.set_rename_documents_only(rename_only);
        settings.set_use_consistency_hints(false);
        std::ofstream(source.path() / "note.txt") << "Customer privacy and retention requirements.";
        database = std::make_unique<DatabaseManager>(settings.get_config_dir());
    }

    WorkflowResult run()
    {
        WorkflowHooks hooks{{}, [this] {
            ++summaries;
            return summarize();
        }, configure};
        return run_cached_image_workflow(settings, *database, source.path(), requests, hooks);
    }

    /** @brief Save a row the way the review dialog does. */
    void save(const std::string& suggested_name, const std::string& file = "note.txt")
    {
        REQUIRE(database->insert_or_update_file_with_categorization(file, "F", source.path().string(),
            database->resolve_category("Finance", "Receipts"), false, suggested_name));
    }

    std::optional<CategorizedFile> saved(const std::string& file = "note.txt")
    {
        return database->get_categorized_file(source.path().string(), file, FileType::File);
    }

    /** @brief Sort into an existing folder tree where every proposed folder is still missing. */
    void propose_new_folders(const std::filesystem::path& destination)
    {
        std::filesystem::create_directories(destination / "Archive");
        settings.set_sorting_mode(SortingMode::ExistingFolderTree);
        settings.set_suggest_new_folders(true);
        settings.set_destination_folder(destination.string());
        configure = [this](AnalysisWorkflowContext& context) {
            context.make_llm_client = [this] {
                return std::make_unique<RoutingLLM>(requests, [](const Request& request) -> std::string {
                    const bool read = request.context.find("Customer data retention agreement.") != std::string::npos;
                    if (request.context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) {
                        return read ? R"({"targetFolder":"Legal/Data Protection","createFolder":true})"
                                    : R"({"targetFolder":"Finance/Receipts","createFolder":true})";
                    }
                    if (request.context.find(FolderTreeCatalog::kPromptMarker) != std::string::npos)
                        return R"({"targetFolder":null,"createFolder":false})";
                    return read ? "Legal : Data Protection" : "Finance : Receipts";
                }, [this] { ++summaries; return summarize(); });
            };
        };
    }
};
} // namespace

TEST_CASE("A file waiting for a new folder keeps the name the user saved", "[content-routing]")
{
    const bool analyze = GENERATE(true, false);
    CAPTURE(analyze);
    DocumentFixture fixture(false);
    TempDir destination;
    fixture.propose_new_folders(destination.path());
    REQUIRE(fixture.run().result.status == AnalysisRunStatus::Completed);
    fixture.save("my_chosen_name.txt");
    if (!analyze) fixture.settings.set_offer_rename_documents(false);
    REQUIRE(fixture.run().result.status == AnalysisRunStatus::Completed);
    REQUIRE(fixture.saved());
    CHECK(fixture.saved()->category == "Finance");
    CHECK(fixture.saved()->suggested_name == "my_chosen_name.txt");
}

TEST_CASE("Rename-only runs never erase a saved category", "[content-routing]")
{
    const bool folder_tree = GENERATE(false, true);
    CAPTURE(folder_tree);
    DocumentFixture fixture(true);
    TempDir destination;
    if (folder_tree) fixture.propose_new_folders(destination.path());
    fixture.save({});
    const auto result = fixture.run();
    INFO(result.result.error_message);
    REQUIRE(result.result.status == AnalysisRunStatus::Completed);
    REQUIRE(result.review.size() == 1);
    REQUIRE(fixture.saved());
    CHECK(fixture.saved()->category == "Finance");
    CHECK(fixture.saved()->suggested_name == "privacy_policy.txt");
}

TEST_CASE("A failed categorization keeps the category it was going to replace", "[content-routing]")
{
    const bool unusable_answer = GENERATE(false, true);
    CAPTURE(unusable_answer);
    DocumentFixture fixture(false);
    fixture.save({});
    fixture.configure = [&](AnalysisWorkflowContext& context) {
        context.make_llm_client = [&] {
            return std::make_unique<RoutingLLM>(fixture.requests, [&](const Request&) -> std::string {
                if (unusable_answer) return "Utilities : Utilities";
                throw std::runtime_error("Network Error: offline");
            }, [&] { ++fixture.summaries; return fixture.summarize(); });
        };
    };
    fixture.run();
    REQUIRE(fixture.summaries == 1);
    REQUIRE(fixture.saved());
    CHECK(fixture.saved()->category == "Finance");
    CHECK(fixture.saved()->subcategory == "Receipts");

    fixture.configure = {};
    const auto retried = fixture.run();
    REQUIRE(retried.result.status == AnalysisRunStatus::Completed);
    CHECK(fixture.summaries == 1);
    CHECK(fixture.saved()->category == "Legal");
}

namespace {
/** @brief Text-model requests of runs that localize suggested names. */
struct LanguageLog {
    std::vector<std::string> prompts;
    std::string filename{"Datenschutz_Richtlinie"};
    std::string translation{"uebersetzte_richtlinie"};

    std::size_t count(const std::string& start) const
    {
        return std::count_if(prompts.begin(), prompts.end(), [&](const std::string& prompt) {
            return prompt.rfind(start, 0) == 0;
        });
    }
    std::size_t translations() const { return count("Translate the following filename stem"); }
    std::size_t summaries() const { return count("Summarize the document excerpt"); }
};

class LanguageLLM : public ILLMClient {
public:
    explicit LanguageLLM(std::shared_ptr<LanguageLog> log) : log_(std::move(log)) {}
    std::string categorize_file(const std::string&, const std::string&, FileType, const std::string&) override
    {
        return "Legal : Data Protection";
    }
    std::string complete_prompt(const std::string& prompt, int) override
    {
        log_->prompts.push_back(prompt);
        if (prompt.rfind("Summarize the document excerpt", 0) == 0) {
            return R"({"summary":"Customer data retention agreement.","filename":")" + log_->filename + R"("})";
        }
        if (prompt.rfind("Translate the following filename stem", 0) == 0) return log_->translation;
        return {};
    }
    void set_prompt_logging_enabled(bool) override {}

private:
    std::shared_ptr<LanguageLog> log_;
};

std::function<void(AnalysisWorkflowContext&)> localize_with(std::shared_ptr<LanguageLog> log)
{
    return [log](AnalysisWorkflowContext& context) {
        context.localize_suggested_names = true;
        context.make_llm_client = [log] { return std::make_unique<LanguageLLM>(log); };
    };
}

std::string name_language(DocumentFixture& fixture, const std::string& file = "note.txt")
{
    return fixture.database->get_suggested_name_language(fixture.source.path().string(), file, FileType::File);
}

void require_completed(const WorkflowResult& run)
{
    INFO(run.result.error_message);
    REQUIRE(run.result.status == AnalysisRunStatus::Completed);
}
} // namespace

TEST_CASE("German document names are generated directly and never translated", "[content-routing][filename-language]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    DocumentFixture fixture(rename_only);
    fixture.settings.set_category_language(CategoryLanguage::German);
    const auto log = std::make_shared<LanguageLog>();
    fixture.configure = localize_with(log);

    for (int run = 0; run < 2; ++run) {
        CAPTURE(run);
        const auto result = fixture.run();
        require_completed(result);
        REQUIRE(result.review.size() == 1);
        CHECK(result.review.front().suggested_name == "datenschutz_richtlinie.txt");
        REQUIRE(fixture.saved());
        CHECK(fixture.saved()->suggested_name == "datenschutz_richtlinie.txt");
        CHECK(name_language(fixture) == "German");
        CHECK(log->translations() == 0);
        CHECK(log->summaries() == 1);
    }
    // Cached evidence carries the language when the saved row is gone.
    REQUIRE(fixture.database->remove_file_categorization(fixture.source.path().string(), "note.txt", FileType::File));
    require_completed(fixture.run());
    CHECK(fixture.saved()->suggested_name == "datenschutz_richtlinie.txt");
    CHECK(name_language(fixture) == "German");
    CHECK(log->translations() == 0);
    CHECK(log->summaries() == 1);

    fixture.settings.set_category_language(CategoryLanguage::French);
    require_completed(fixture.run());
    CHECK(log->summaries() == 1);
}

TEST_CASE("Names from earlier English evidence are translated once", "[content-routing][filename-language]")
{
    const bool rename_only = GENERATE(false, true);
    const bool saved_row = GENERATE(false, true);
    CAPTURE(rename_only, saved_row);
    DocumentFixture fixture(rename_only);
    const auto log = std::make_shared<LanguageLog>();
    log->filename = "privacy_policy";
    fixture.configure = localize_with(log);
    require_completed(fixture.run());
    CHECK(name_language(fixture).empty());
    if (!saved_row) {
        REQUIRE(fixture.database->remove_file_categorization(fixture.source.path().string(), "note.txt", FileType::File));
    }

    fixture.settings.set_category_language(CategoryLanguage::German);
    for (int run = 0; run < 2; ++run) {
        CAPTURE(run);
        require_completed(fixture.run());
        CHECK(fixture.saved()->suggested_name == "uebersetzte_richtlinie.txt");
        CHECK(name_language(fixture) == "German");
        CHECK(log->translations() == 1);
        CHECK(log->summaries() == 1);
    }
}

TEST_CASE("Closing the review keeps a translated rename-only name with its language",
          "[content-routing][filename-language]")
{
    EnvVarGuard platform_guard("QT_QPA_PLATFORM", preferred_qt_test_platform());
    const bool typed = GENERATE(false, true);
    CAPTURE(typed);
    DocumentFixture fixture(true);
    fixture.settings.set_category_language(CategoryLanguage::German);
    const auto log = std::make_shared<LanguageLog>();
    fixture.configure = localize_with(log);
    require_completed(fixture.run());
    if (typed) {
        REQUIRE(fixture.database->set_suggested_name_language(fixture.source.path().string(), "note.txt",
                                                              FileType::File, "*"));
    }

    const auto review_and_close = [&](CategoryLanguage language, const std::string& expected) {
        fixture.settings.set_category_language(language);
        const auto result = fixture.run();
        require_completed(result);
        REQUIRE(result.review.size() == 1);
        CHECK(result.review.front().suggested_name == expected);
        TempDir undo;
        CategorizationDialog dialog(fixture.database.get(), true, undo.path().string(), language);
        dialog.test_set_entries(result.review);
        dialog.close();
        REQUIRE(fixture.saved());
        CHECK(fixture.saved()->suggested_name == expected);
        CHECK(fixture.saved()->category.empty());
    };

    log->translation = "politique_confidentialite";
    const std::string french = typed ? "datenschutz_richtlinie.txt" : "politique_confidentialite.txt";
    for (int run = 0; run < 2; ++run) {
        CAPTURE(run);
        review_and_close(CategoryLanguage::French, french);
        CHECK(name_language(fixture) == (typed ? "*" : "French"));
        CHECK(log->translations() == (typed ? 0 : 1));
    }

    log->translation = "datenschutz_richtlinie";
    review_and_close(CategoryLanguage::German, "datenschutz_richtlinie.txt");
    CHECK(name_language(fixture) == (typed ? "*" : "German"));
    CHECK(log->translations() == (typed ? 0 : 2));
}

TEST_CASE("A saved name the translation leaves unchanged is not asked about again",
          "[content-routing][filename-language]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    DocumentFixture fixture(rename_only);
    const auto log = std::make_shared<LanguageLog>();
    log->filename = "datenschutz";
    log->translation = "datenschutz";
    fixture.configure = localize_with(log);
    require_completed(fixture.run());

    fixture.settings.set_category_language(CategoryLanguage::German);
    for (int run = 0; run < 2; ++run) {
        require_completed(fixture.run());
        CHECK(fixture.saved()->suggested_name == "datenschutz.txt");
        CHECK(name_language(fixture) == "German");
        CHECK(log->translations() == 1);
    }
}

TEST_CASE("A failed name translation is tried again", "[content-routing][filename-language]")
{
    DocumentFixture fixture(false);
    const auto log = std::make_shared<LanguageLog>();
    log->filename = "privacy_policy";
    fixture.configure = localize_with(log);
    require_completed(fixture.run());

    fixture.settings.set_category_language(CategoryLanguage::German);
    log->translation = "!!!";
    require_completed(fixture.run());
    CHECK(log->translations() == 1);
    CHECK(fixture.saved()->suggested_name == "privacy_policy.txt");
    CHECK(name_language(fixture).empty());

    log->translation = "datenschutz";
    for (int run = 0; run < 2; ++run) {
        require_completed(fixture.run());
        CHECK(log->translations() == 2);
        CHECK(fixture.saved()->suggested_name == "datenschutz.txt");
        CHECK(name_language(fixture) == "German");
    }
}

TEST_CASE("A typed name survives reruns and language changes", "[content-routing][filename-language]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    DocumentFixture fixture(rename_only);
    fixture.settings.set_category_language(CategoryLanguage::German);
    const auto log = std::make_shared<LanguageLog>();
    fixture.configure = localize_with(log);
    require_completed(fixture.run());
    fixture.save("mein_eigener_name.txt");
    REQUIRE(fixture.database->set_suggested_name_language(
        fixture.source.path().string(), "note.txt", FileType::File, "*"));

    for (const auto language : {CategoryLanguage::German, CategoryLanguage::French, CategoryLanguage::English}) {
        fixture.settings.set_category_language(language);
        const auto result = fixture.run();
        require_completed(result);
        REQUIRE(result.review.size() == 1);
        CHECK(result.review.front().suggested_name == "mein_eigener_name.txt");
        CHECK(fixture.saved()->suggested_name == "mein_eigener_name.txt");
        CHECK(name_language(fixture) == "*");
        CHECK(log->translations() == 0);
    }
}

TEST_CASE("Switching back to English keeps saved names", "[content-routing][filename-language]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    DocumentFixture fixture(rename_only);
    fixture.settings.set_category_language(CategoryLanguage::German);
    const auto log = std::make_shared<LanguageLog>();
    fixture.configure = localize_with(log);
    require_completed(fixture.run());

    fixture.settings.set_category_language(CategoryLanguage::English);
    const auto result = fixture.run();
    require_completed(result);
    REQUIRE(result.review.size() == 1);
    CHECK(result.review.front().suggested_name == "datenschutz_richtlinie.txt");
    CHECK(fixture.saved()->suggested_name == "datenschutz_richtlinie.txt");
    CHECK(log->translations() == 0);

    // Without a saved row only the German evidence is left, which English needs translated.
    REQUIRE(fixture.database->remove_file_categorization(fixture.source.path().string(), "note.txt", FileType::File));
    log->translation = "data_protection";
    require_completed(fixture.run());
    CHECK(log->translations() == 1);
    CHECK(log->prompts.back().find("into English") != std::string::npos);
    CHECK(fixture.saved()->suggested_name == "data_protection.txt");
}

TEST_CASE("English runs send the same requests as before", "[content-routing][filename-language]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    DocumentFixture fixture(rename_only);
    const auto log = std::make_shared<LanguageLog>();
    log->filename = "privacy_policy";
    fixture.configure = localize_with(log);
    require_completed(fixture.run());
    REQUIRE(log->prompts.size() == 1);
    CHECK(log->prompts.front().find("Use English descriptive words regardless of the document's language. ") !=
          std::string::npos);
    require_completed(fixture.run());
    CHECK(log->prompts.size() == 1);
    CHECK(fixture.saved()->suggested_name == "privacy_policy.txt");
    CHECK(name_language(fixture).empty());
}

namespace {
/** @brief Write a decodable JPEG whose EXIF carries a capture date and no coordinates. */
void write_dated_jpeg(const std::filesystem::path& path)
{
    using namespace ImageMetadataTestFixtures;
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::red);
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    REQUIRE(buffer.open(QIODevice::WriteOnly));
    REQUIRE(image.save(&buffer, "JPEG"));

    const std::string date = std::string("2020:01:02 03:04:05") + '\0';
    std::vector<std::uint8_t> tiff{'I', 'I'};
    append_u16(tiff, 42);
    append_u32(tiff, 8);
    append_u16(tiff, 1);
    constexpr std::uint32_t kDateOffset = 8 + 2 + 12 + 4;
    entry(tiff, 0x0132, 2, static_cast<std::uint32_t>(date.size()), kDateOffset);
    append_u32(tiff, 0);
    tiff.insert(tiff.end(), date.begin(), date.end());

    const auto length = static_cast<std::uint16_t>(2 + 6 + tiff.size());
    std::vector<std::uint8_t> bytes{0xFF, 0xD8, 0xFF, 0xE1, static_cast<std::uint8_t>(length >> 8),
                                    static_cast<std::uint8_t>(length & 0xff), 'E', 'x', 'i', 'f', 0, 0};
    bytes.insert(bytes.end(), tiff.begin(), tiff.end());
    bytes.insert(bytes.end(), jpeg.begin() + 2, jpeg.end());
    write_bytes(path, bytes);
}
} // namespace

TEST_CASE("API picture names are generated directly in German", "[http-vision][content-routing][filename-language]")
{
    const bool dated = GENERATE(false, true);
    const bool rename_only = GENERATE(false, true);
    CAPTURE(dated, rename_only);
    QtAppContext qt;
    TempDir config, source;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    // The fixture has no coordinates; this only makes sure that no test can reach a real geocoder.
    EnvVarGuard geocoder("AI_FILE_SORTER_NOMINATIM_URL", "http://127.0.0.1:9");
    Settings settings;
    settings.set_analyze_images_by_content(true);
    settings.set_analyze_documents_by_content(false);
    settings.set_offer_rename_images(true);
    settings.set_rename_images_only(rename_only);
    settings.set_add_image_date_place_to_filename(dated);
    settings.set_use_consistency_hints(false);
    settings.set_sort_folder(source.path().string());
    settings.set_category_language(CategoryLanguage::German);
    ChatCompletionTestServer server;
    CustomApiEndpoint endpoint{"vision", "Image server", "", server.url(), "", "vision-model", true};
    endpoint.id = settings.upsert_custom_api_endpoint(endpoint);
    settings.set_visual_model_id(http_visual_model_id(endpoint.id));
    write_dated_jpeg(source.path() / "IMG_0001.jpg");
    server.respond = [](const auto& request) {
        const auto content = request.json.value("messages").toArray()[0].toObject().value("content");
        return ChatCompletionTestServer::answer(content.isArray()
            ? QStringLiteral("A red boat crosses a quiet lake.") : QStringLiteral("Rotes_Boot_See"));
    };
    DatabaseManager database(settings.get_config_dir());
    const auto requests = std::make_shared<std::vector<Request>>();
    const auto log = std::make_shared<LanguageLog>();
    const auto run = [&] {
        return server.run([&] {
            return run_cached_image_workflow(settings, database, source.path(), requests,
                                             {{}, {}, localize_with(log)});
        });
    };
    const std::string expected = dated ? "2020-01-02_rotes_boot_see.jpg" : "rotes_boot_see.jpg";
    const auto check_run = [&] {
        const auto result = run();
        require_completed(result);
        REQUIRE(result.review.size() == 1);
        CHECK(result.review.front().suggested_name == expected);
        const auto saved = database.get_categorized_file(source.path().string(), "IMG_0001.jpg", FileType::File);
        REQUIRE(saved);
        CHECK(saved->suggested_name == expected);
        CHECK(database.get_suggested_name_language(source.path().string(), "IMG_0001.jpg", FileType::File) == "German");
        CHECK(log->translations() == 0);
    };
    check_run();
    check_run();
    REQUIRE(server.requests.size() == 2);
    CHECK(server.requests[1].json.value("messages").toArray()[0].toObject().value("content").toString()
              .startsWith(QStringLiteral("Create a short German filename stem")));
    // Cached evidence carries the language when the saved row is gone.
    REQUIRE(database.remove_file_categorization(source.path().string(), "IMG_0001.jpg", FileType::File));
    check_run();
    CHECK(server.requests.size() == 2);

    settings.set_category_language(CategoryLanguage::French);
    require_completed(run());
    CHECK(server.requests.size() == 2);
}

#if defined(AI_FILE_SORTER_USE_PDFIUM)
namespace {
/** @brief A folder holding one two-page scan, with a document workflow that can use an API vision model. */
struct ScanFixture : DocumentFixture {
    ChatCompletionTestServer server;
    std::vector<std::string> progress;
    std::string endpoint_id;

    explicit ScanFixture(bool rename_only) : DocumentFixture(rename_only)
    {
        endpoint_id = settings.upsert_custom_api_endpoint(
            {"", "Vision server", "", server.url(), "", "vision-model", true});
        use_local_visual_model();
        std::filesystem::remove(source.path() / "note.txt");
        PdfTestFixtures::write_scanned_pdf(source.path() / "scan.pdf", 2);
    }

    void use_local_visual_model() { settings.set_visual_model_id("custom:missing-local-vision-model"); }
    void use_api_visual_model() { settings.set_visual_model_id(http_visual_model_id(endpoint_id)); }

    void answer_pages(const QString& text)
    {
        server.respond = [text](const auto&) { return ChatCompletionTestServer::answer(text); };
    }

    WorkflowResult run()
    {
        progress.clear();
        WorkflowHooks hooks{{}, [this] {
            ++summaries;
            return summarize();
        }, [this](AnalysisWorkflowContext& context) {
            context.append_progress = [this](const std::string& line) { progress.push_back(line); };
            if (configure) configure(context);
        }};
        return server.run([&] {
            return run_cached_image_workflow(settings, *database, source.path(), requests, hooks);
        });
    }

    void save(const std::string& suggested_name, const std::string& file = "scan.pdf")
    {
        DocumentFixture::save(suggested_name, file);
    }

    std::optional<CategorizedFile> saved(const std::string& file = "scan.pdf")
    {
        return DocumentFixture::saved(file);
    }

    /** @brief Categorize as Legal from page text, and as Finance from the filename alone. */
    void categorize_by_evidence()
    {
        configure = [this](AnalysisWorkflowContext& context) {
            context.make_llm_client = [this] {
                return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
                    return request.context.find("Customer data retention agreement.") == std::string::npos
                        ? std::string("Finance : Receipts") : std::string("Legal : Data Protection");
                }, [this] { ++summaries; return summarize(); });
            };
        };
    }

    bool reported(const std::string& text) const
    {
        return std::any_of(progress.begin(), progress.end(), [&](const std::string& line) {
            return line.find(text) != std::string::npos;
        });
    }
};
} // namespace

TEST_CASE("A scan that failed before is read once a vision connection is selected", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    const bool previously_categorized = GENERATE(false, true);
    CAPTURE(rename_only, previously_categorized);
    ScanFixture scan(rename_only);
    if (previously_categorized) {
        REQUIRE(scan.database->insert_or_update_file_with_categorization("scan.pdf", "F", scan.source.path().string(),
            scan.database->resolve_category("Finance", "Receipts"), false));
    }
    const auto failed = scan.run();
    INFO(failed.result.error_message);
    REQUIRE(failed.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.empty());
    CHECK(scan.summaries == 0);

    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement between two companies"));
    const auto read = scan.run();
    INFO(read.result.error_message);
    REQUIRE(read.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 2);
    CHECK(scan.reported("[DOC] Reading scanned page 2 of 2 with the image model"));
    CHECK(scan.summaries == 1);
    REQUIRE(read.review.size() == 1);
    CHECK(read.review.front().suggested_name == "privacy_policy.pdf");
    if (previously_categorized) {
        CHECK(scan.saved()->category == "Finance");
    } else if (!rename_only) {
        CHECK(read.review.front().category == "Legal");
        REQUIRE_FALSE(scan.requests->empty());
        CHECK(scan.requests->back().context.find("Customer data retention agreement.") != std::string::npos);
    }

    const auto resumed = scan.run();
    REQUIRE(resumed.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 2);
}

TEST_CASE("A scan without readable text is not uploaded again", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("NO_TEXT"));
    const auto first = scan.run();
    INFO(first.result.error_message);
    REQUIRE(first.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 2);
    const auto second = scan.run();
    REQUIRE(second.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 2);
    CHECK(scan.summaries == 0);
}

TEST_CASE("A scan is retried after the vision server fails", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.server.respond = [](const auto&) -> ChatCompletionTestServer::Reply {
        return {503, R"({"error":{"message":"temporarily unavailable"}})"};
    };
    const auto failed = scan.run();
    INFO(failed.result.error_message);
    REQUIRE(failed.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 1);

    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto retried = scan.run();
    INFO(retried.result.error_message);
    REQUIRE(retried.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 3);
    REQUIRE(retried.review.size() == 1);
    CHECK(retried.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("A local visual model never reads scans and the failure is not repeated", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    ScanFixture scan(rename_only);
    const auto first = scan.run();
    INFO(first.result.error_message);
    REQUIRE(first.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.reported("[DOC] Analyzing scan.pdf"));
    const auto second = scan.run();
    REQUIRE(second.result.status == AnalysisRunStatus::Completed);
    CHECK_FALSE(scan.reported("[DOC] Analyzing scan.pdf"));
    CHECK(scan.server.requests.empty());
    CHECK(scan.summaries == 0);
}

TEST_CASE("Stopping during a page request cancels the run and keeps the scan pending", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    std::atomic<bool>* stop = nullptr;
    scan.configure = [&](AnalysisWorkflowContext& context) { stop = &context.stop_analysis; };
    scan.server.respond = [&](const auto&) -> std::optional<ChatCompletionTestServer::Reply> {
        stop->store(true);
        return std::nullopt;
    };
    const auto cancelled = scan.run();
    CHECK(cancelled.result.status == AnalysisRunStatus::Cancelled);
    CHECK(scan.server.requests.size() == 1);
    CHECK_FALSE(scan.database->get_categorized_file(scan.source.path().string(), "scan.pdf", FileType::File));

    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto retried = scan.run();
    INFO(retried.result.error_message);
    REQUIRE(retried.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 3);
    REQUIRE(retried.review.size() == 1);
    CHECK(retried.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("A scan is retried after the text model fails", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    const bool no_client = GENERATE(false, true);
    CAPTURE(rename_only, no_client);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto working = scan.summarize;
    if (no_client) {
        scan.configure = [&](AnalysisWorkflowContext& context) {
            // Only document analysis fails; the later filename categorization still gets a client.
            context.make_llm_client = [make = context.make_llm_client, first = true]() mutable {
                return std::exchange(first, false) ? std::unique_ptr<ILLMClient>() : make();
            };
        };
    } else {
        scan.summarize = []() -> std::string { throw std::runtime_error("Network Error: text model offline"); };
    }
    const auto failed = scan.run();
    INFO(failed.result.error_message);
    REQUIRE(failed.result.status == AnalysisRunStatus::Completed);

    scan.summarize = working;
    scan.configure = {};
    const auto retried = scan.run();
    INFO(retried.result.error_message);
    REQUIRE(retried.result.status == AnalysisRunStatus::Completed);
    REQUIRE(retried.review.size() == 1);
    CHECK(retried.review.front().suggested_name == "privacy_policy.pdf");
    if (!rename_only) CHECK(retried.review.front().category == "Legal");
    const auto uploads = scan.server.requests.size();
    const auto resumed = scan.run();
    CHECK(scan.server.requests.size() == uploads);
    REQUIRE(resumed.review.size() == 1);
    CHECK(resumed.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("A scan saved under its own name without a recorded failure is read", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    const bool has_text = GENERATE(false, true);
    CAPTURE(rename_only, has_text);
    ScanFixture scan(rename_only);
    if (has_text) PdfTestFixtures::write_text_pdf(scan.source.path() / "scan.pdf", "Data retention agreement");
    const auto label = rename_only ? DatabaseManager::ResolvedCategory{0, "", ""}
                                   : scan.database->resolve_category("Finance", "Receipts");
    REQUIRE(scan.database->insert_or_update_file_with_categorization("scan.pdf", "F", scan.source.path().string(),
        label, false, "scan.pdf", rename_only));
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto read = scan.run();
    INFO(read.result.error_message);
    REQUIRE(read.result.status == AnalysisRunStatus::Completed);
    if (has_text) { // Documents with text still count as renamed.
        CHECK(scan.server.requests.empty());
        CHECK((read.review.empty() || read.review.front().suggested_name.empty()));
    } else {
        REQUIRE(read.review.size() == 1);
        CHECK(read.review.front().suggested_name == "privacy_policy.pdf");
    }
}

TEST_CASE("Stopping during a page request keeps the scans that were already read", "[content-routing][scanned-pdf]")
{
    ScanFixture scan(false);
    PdfTestFixtures::write_scanned_pdf(scan.source.path() / "scan2.pdf", 2);
    scan.save({});
    scan.save({}, "scan2.pdf");
    scan.use_api_visual_model();
    std::atomic<bool>* stop = nullptr;
    scan.configure = [&](AnalysisWorkflowContext& context) { stop = &context.stop_analysis; };
    scan.server.respond = [&](const auto&) -> std::optional<ChatCompletionTestServer::Reply> {
        if (scan.server.requests.size() < 3) {
            return ChatCompletionTestServer::answer(QStringLiteral("Data retention agreement"));
        }
        stop->store(true);
        return std::nullopt;
    };
    const auto stopped = scan.run();
    INFO(stopped.result.error_message);
    CHECK(stopped.result.status == AnalysisRunStatus::Completed);
    REQUIRE(stopped.review.size() == 2);
    const bool first_was_read = !stopped.review[0].suggested_name.empty();
    const auto& read = stopped.review[first_was_read ? 0 : 1];
    const auto& pending = stopped.review[first_was_read ? 1 : 0];
    CHECK(read.category == "Finance");
    CHECK(read.suggested_name == "privacy_policy.pdf");
    CHECK(pending.category == "Finance");
    CHECK(pending.suggested_name.empty());
    REQUIRE(scan.saved(read.file_name));
    CHECK(scan.saved(read.file_name)->category == "Finance");
    CHECK(scan.saved(read.file_name)->suggested_name == "privacy_policy.pdf");
    REQUIRE(scan.saved(pending.file_name));
    CHECK(scan.saved(pending.file_name)->category == "Finance");
    CHECK(scan.saved(pending.file_name)->suggested_name.empty());

    scan.configure = {};
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto resumed = scan.run();
    REQUIRE(resumed.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 5);
    REQUIRE(resumed.review.size() == 2);
    for (const auto& entry : resumed.review) {
        CHECK(entry.category == "Finance");
        CHECK(entry.suggested_name == "privacy_policy.pdf");
    }
}

TEST_CASE("Stopping while a transcribed scan is summarized keeps it pending", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    std::atomic<bool>* stop = nullptr;
    scan.configure = [&](AnalysisWorkflowContext& context) { stop = &context.stop_analysis; };
    const auto working = scan.summarize;
    scan.summarize = [&] { stop->store(true); return working(); };
    CHECK(scan.run().result.status == AnalysisRunStatus::Cancelled);
    CHECK_FALSE(scan.saved());

    scan.configure = {};
    scan.summarize = working;
    const auto retried = scan.run();
    REQUIRE(retried.review.size() == 1);
    CHECK(retried.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("Retrying a scan never replaces what the user saved", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    const std::string name = GENERATE("my_chosen_name.pdf", "", "scan.pdf");
    const bool other_text_model = GENERATE(false, true); // Failures are recorded per text model.
    CAPTURE(rename_only, name, other_text_model);
    ScanFixture scan(rename_only);
    REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
    scan.save(name);
    if (other_text_model) scan.settings.set_openai_model("another-text-model");
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const bool named = name == "my_chosen_name.pdf";
    for (int pass = 0; pass < 2; ++pass) {
        const auto result = scan.run();
        INFO(result.result.error_message);
        REQUIRE(result.result.status == AnalysisRunStatus::Completed);
        CHECK(scan.server.requests.size() == (named ? 0 : 2));
        const auto expected = named ? name : std::string("privacy_policy.pdf");
        REQUIRE(result.review.size() == 1);
        CHECK(result.review.front().category == "Finance");
        CHECK(result.review.front().suggested_name == expected);
        REQUIRE(scan.saved());
        CHECK(scan.saved()->category == "Finance");
        CHECK(scan.saved()->subcategory == "Receipts");
        CHECK(scan.saved()->suggested_name == expected);
    }
}

TEST_CASE("Reading scans in rename-only mode keeps saved categories", "[content-routing][scanned-pdf]")
{
    ScanFixture scan(true);
    scan.save({});
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto read = scan.run();
    REQUIRE(read.result.status == AnalysisRunStatus::Completed);
    REQUIRE(read.review.size() == 1);
    CHECK(read.review.front().suggested_name == "privacy_policy.pdf");
    REQUIRE(scan.saved());
    CHECK(scan.saved()->category == "Finance");
    CHECK(scan.saved()->suggested_name == "privacy_policy.pdf");
}

TEST_CASE("A failed retry leaves the saved row unchanged", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
    scan.save({});
    scan.use_api_visual_model();
    scan.server.respond = [](const auto&) -> ChatCompletionTestServer::Reply {
        return {503, R"({"error":{"message":"temporarily unavailable"}})"};
    };
    REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 1);
    REQUIRE(scan.saved());
    CHECK(scan.saved()->category == "Finance");
    CHECK(scan.saved()->suggested_name.empty());
}

TEST_CASE("A category guessed from a scan's filename is replaced once the scan is read", "[content-routing][scanned-pdf]")
{
    const bool offer_renames = GENERATE(false, true);
    const bool confirmed = GENERATE(false, true);
    const bool other_text_model = GENERATE(false, true);
    CAPTURE(offer_renames, confirmed, other_text_model);
    ScanFixture scan(false);
    scan.settings.set_offer_rename_documents(offer_renames);
    scan.categorize_by_evidence();
    REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
    REQUIRE(scan.saved());
    REQUIRE(scan.saved()->category == "Finance");
    if (confirmed) scan.save({});
    if (other_text_model) scan.settings.set_openai_model("another-text-model");
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto read = scan.run();
    INFO(read.result.error_message);
    REQUIRE(read.result.status == AnalysisRunStatus::Completed);
    REQUIRE(read.review.size() == 1);
    CHECK(read.review.front().category == (confirmed ? "Finance" : "Legal"));
    CHECK(read.review.front().suggested_name == (offer_renames ? "privacy_policy.pdf" : ""));
    // Nothing could change for a kept category without renames, so nothing is uploaded.
    CHECK(scan.server.requests.size() == (confirmed && !offer_renames ? 0 : 2));
}

TEST_CASE("Rejected scans are uploaded again only after the connection changes", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    const auto reply = GENERATE(
        ChatCompletionTestServer::Reply{400, R"({"error":{"message":"image input is not supported"}})", {}},
        ChatCompletionTestServer::Reply{413, R"({"error":{"message":"payload too large"}})", {}},
        ChatCompletionTestServer::Reply{500, R"({"error":{"message":"the reply reached max tokens while still thinking, so it has no answer"}})", {}},
        ChatCompletionTestServer::Reply{200, R"({"choices":[{"message":{"content":""}}]})", {}});
    CAPTURE(rename_only, reply.status);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.server.respond = [&](const auto&) { return reply; };
    for (int pass = 0; pass < 3; ++pass) {
        const auto rejected = scan.run();
        INFO(rejected.result.error_message);
        REQUIRE(rejected.result.status == AnalysisRunStatus::Completed);
        CHECK(scan.server.requests.size() == 1);
    }

    auto endpoint = scan.settings.find_custom_api_endpoint(scan.endpoint_id);
    endpoint.thinking_budget_tokens = 2048;
    scan.settings.upsert_custom_api_endpoint(endpoint);
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto read = scan.run();
    REQUIRE(read.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 3);
    REQUIRE(read.review.size() == 1);
    CHECK(read.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("Rejected scans are uploaded again only when the level for reading content changes",
          "[content-routing][scanned-pdf][thinking-level]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.server.respond = [](const auto&) -> ChatCompletionTestServer::Reply {
        return {400, R"({"error":{"message":"image input is not supported"}})"};
    };
    const auto run_after = [&](auto change) {
        auto endpoint = scan.settings.find_custom_api_endpoint(scan.endpoint_id);
        change(endpoint);
        scan.settings.upsert_custom_api_endpoint(endpoint);
        const auto result = scan.run();
        INFO(result.result.error_message);
        REQUIRE(result.result.status == AnalysisRunStatus::Completed);
        return result;
    };
    run_after([](CustomApiEndpoint&) {});
    REQUIRE(scan.server.requests.size() == 1);

    run_after([](CustomApiEndpoint& endpoint) {
        endpoint.thinking_level = "custom";
        endpoint.thinking_level_name = "low";
        endpoint.thinking_level_choose_folder = "high";
    });
    CHECK(scan.server.requests.size() == 1);

    run_after([](CustomApiEndpoint& endpoint) { endpoint.thinking_level_read_content = "low"; });
    CHECK(scan.server.requests.size() == 2);

    // A general level overrides the group levels; the same level for reading content is no change.
    run_after([](CustomApiEndpoint& endpoint) { endpoint.thinking_level = "low"; });
    CHECK(scan.server.requests.size() == 2);

    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto read = run_after([](CustomApiEndpoint& endpoint) { endpoint.thinking_level = "medium"; });
    CHECK(scan.server.requests.size() == 4);
    REQUIRE(read.review.size() == 1);
    CHECK(read.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("Rate limits and request timeouts keep a scan retryable", "[content-routing][scanned-pdf]")
{
    const int status = GENERATE(408, 429);
    CAPTURE(status);
    ScanFixture scan(true);
    scan.use_api_visual_model();
    scan.server.respond = [&](const auto&) -> ChatCompletionTestServer::Reply {
        return {status, R"({"error":{"message":"try again"}})"};
    };
    scan.run();
    scan.run();
    CHECK(scan.server.requests.size() == 2);
}

TEST_CASE("A scan without readable text is read again by another vision model", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("NO_TEXT"));
    REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
    auto endpoint = scan.settings.find_custom_api_endpoint(scan.endpoint_id);
    endpoint.model = "better-vision-model";
    scan.settings.upsert_custom_api_endpoint(endpoint);
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto read = scan.run();
    REQUIRE(read.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 4);
    REQUIRE(read.review.size() == 1);
    CHECK(read.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("Scans waiting for a new folder follow the rules for saved scans", "[content-routing][scanned-pdf]")
{
    const std::string name = GENERATE("my_chosen_name.pdf", "", "guess");
    const bool other_text_model = GENERATE(false, true);
    CAPTURE(name, other_text_model);
    ScanFixture scan(false);
    TempDir destination;
    scan.propose_new_folders(destination.path());
    REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
    REQUIRE(scan.saved());
    REQUIRE(scan.saved()->category == "Finance");
    const bool guessed = name == "guess";
    if (!guessed) scan.save(name);
    if (other_text_model) scan.settings.set_openai_model("another-text-model");
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const bool named = name == "my_chosen_name.pdf";
    for (int pass = 0; pass < 2; ++pass) {
        const auto result = scan.run();
        INFO(result.result.error_message);
        REQUIRE(result.result.status == AnalysisRunStatus::Completed);
        CHECK(scan.server.requests.size() == (named ? 0 : 2));
        REQUIRE(result.review.size() == 1);
        CHECK(result.review.front().category == (guessed ? "Legal" : "Finance"));
        CHECK(result.review.front().suggested_name == (named ? name : "privacy_policy.pdf"));
        CHECK(result.review.front().target_folder_relative_path ==
              (guessed ? "Legal/Data Protection" : "Finance/Receipts"));
        REQUIRE(scan.saved());
        CHECK(scan.saved()->category == (guessed ? "Legal" : "Finance"));
        CHECK(scan.saved()->suggested_name == (named ? name : "privacy_policy.pdf"));
    }
}

TEST_CASE("Rename-only runs never erase the saved category of a scan", "[content-routing][scanned-pdf]")
{
    const bool folder_tree = GENERATE(false, true);
    CAPTURE(folder_tree);
    ScanFixture scan(true);
    TempDir destination;
    if (folder_tree) scan.propose_new_folders(destination.path());
    scan.save({});
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto result = scan.run();
    INFO(result.result.error_message);
    REQUIRE(result.result.status == AnalysisRunStatus::Completed);
    REQUIRE(result.review.size() == 1);
    REQUIRE(scan.saved());
    CHECK(scan.saved()->category == "Finance");
    CHECK(scan.saved()->suggested_name == "privacy_policy.pdf");
}

TEST_CASE("Stopping on a scan still categorizes the documents that were read", "[content-routing][scanned-pdf]")
{
    const bool with_image = GENERATE(false, true);
    CAPTURE(with_image);
    ScanFixture scan(false);
    scan.save({}); // Rows saved later are analyzed first.
    const std::vector<std::string> notes{"note0.txt", "note1.txt", "note2.txt"};
    for (const auto& note : notes) {
        std::ofstream(scan.source.path() / note) << "Customer privacy requirements of " << note;
        scan.save({}, note);
    }
    if (with_image) {
        QImage image(16, 16, QImage::Format_RGB32);
        image.fill(Qt::red);
        REQUIRE(image.save(QString::fromStdString((scan.source.path() / "picture.png").string())));
    }
    scan.settings.set_analyze_images_by_content(true);
    scan.use_api_visual_model();
    std::atomic<bool>* stop = nullptr;
    scan.configure = [&](AnalysisWorkflowContext& context) { stop = &context.stop_analysis; };
    scan.server.respond = [&](const auto&) -> std::optional<ChatCompletionTestServer::Reply> {
        if (!scan.reported("[DOC] Reading scanned page")) {
            return ChatCompletionTestServer::answer(QStringLiteral("A red picture."));
        }
        stop->store(true);
        return std::nullopt;
    };
    const auto stopped = scan.run();
    INFO(stopped.result.error_message);
    REQUIRE(scan.summaries > 0);
    REQUIRE(scan.saved());
    CHECK(scan.saved()->category == "Finance");
    int refreshed = 0;
    for (const auto& note : notes) {
        CAPTURE(note);
        REQUIRE(scan.saved(note));
        CHECK_FALSE(scan.saved(note)->category.empty());
        refreshed += scan.saved(note)->category == "Legal";
    }
    CHECK(refreshed == scan.summaries);
}

TEST_CASE("Pages are uploaded again only after a refusing text model changes", "[content-routing][scanned-pdf]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    const auto working = scan.summarize;
    scan.summarize = []() -> std::string { throw RejectedRequestError("Client Error: Remote LLM returned HTTP 400"); };
    for (int pass = 0; pass < 3; ++pass) {
        REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
        CHECK(scan.server.requests.size() == 2);
    }

    scan.settings.set_openai_api_key("another-key");
    scan.summarize = working;
    const auto read = scan.run();
    REQUIRE(read.result.status == AnalysisRunStatus::Completed);
    CHECK(scan.server.requests.size() == 4);
    REQUIRE(read.review.size() == 1);
    CHECK(read.review.front().suggested_name == "privacy_policy.pdf");
}

TEST_CASE("Saving the review confirms a category guessed from a scan's filename", "[content-routing][scanned-pdf]")
{
    EnvVarGuard platform_guard("QT_QPA_PLATFORM", preferred_qt_test_platform());
    const bool offer_renames = GENERATE(false, true);
    CAPTURE(offer_renames);
    ScanFixture scan(false);
    scan.settings.set_offer_rename_documents(offer_renames);
    scan.categorize_by_evidence();
    const auto guessed = scan.run();
    REQUIRE(guessed.review.size() == 1);
    REQUIRE(guessed.review.front().category == "Finance");
    {
        TempDir undo;
        CategorizationDialog dialog(scan.database.get(), true, undo.path().string(), CategoryLanguage::English);
        dialog.test_set_entries(guessed.review);
        dialog.close();
    }
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Data retention agreement"));
    REQUIRE(scan.run().result.status == AnalysisRunStatus::Completed);
    REQUIRE(scan.saved());
    CHECK(scan.saved()->category == "Finance");
}
TEST_CASE("A German name for a scan is generated directly", "[content-routing][scanned-pdf][filename-language]")
{
    const bool rename_only = GENERATE(false, true);
    CAPTURE(rename_only);
    ScanFixture scan(rename_only);
    scan.settings.set_category_language(CategoryLanguage::German);
    const auto log = std::make_shared<LanguageLog>();
    scan.configure = localize_with(log);
    scan.use_api_visual_model();
    scan.answer_pages(QStringLiteral("Customer data retention agreement."));

    for (int run = 0; run < 2; ++run) {
        CAPTURE(run);
        require_completed(scan.run());
        REQUIRE(scan.saved());
        CHECK(scan.saved()->suggested_name == "datenschutz_richtlinie.pdf");
        CHECK(name_language(scan, "scan.pdf") == "German");
        CHECK(log->translations() == 0);
        CHECK(log->summaries() == 1);
        CHECK(scan.server.requests.size() == 2);
    }
}

#endif

TEST_CASE("Numbered folder allocation stays within exhausted ranges", "[content-routing]")
{
    std::vector<FolderTreeCatalog::Entry> entries;
    for (int start = 10; start <= 90; start += 10) {
        entries.push_back({std::to_string(start) + "-" + std::to_string(start + 9) + " Area", 1});
    }
    entries.push_back({"10-19 Area/11 Existing", 2});
    entries.push_back({"30-39 Area/31 Existing", 2});
    CHECK(FolderStructurePattern::infer_profile(FolderTreeCatalog::Catalog(entries)).has_johnny_decimal_like_ranges);
    CHECK_FALSE(FolderStructurePattern::suggest_new_folder(FolderTreeCatalog::Catalog(entries), "Music", "Albums"));
    entries.erase(entries.begin() + 1);
    const auto gap = FolderStructurePattern::suggest_new_folder(FolderTreeCatalog::Catalog(entries), "Music", "Albums");
    REQUIRE(gap);
    CHECK(gap->relative_path == "20-29 Music/21 Albums");
    entries = {{"10-19 Finance", 1}, {"20-29 Work", 1}};
    for (int number = 11; number <= 19; ++number) {
        entries.push_back({"10-19 Finance/" + std::to_string(number) + " Existing", 2});
    }
    CHECK_FALSE(FolderStructurePattern::suggest_new_folder(FolderTreeCatalog::Catalog(entries), "Finance", "Budgets"));
}

TEST_CASE("Content evidence preserves multiline text URLs and literal paths end to end", "[content-routing]")
{
    const bool image = GENERATE(false, true);
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Research" / "Notes");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    const std::string evidence = "Subject: parser validation\nURL: https://example.org/files//sample?q=1\n"
                                 "Network: \\\\server\\share\nDetails:  two  spaces; ../literal/reference";
    const auto path = source.path() / (image ? "image.png" : "notes.txt");
    const auto prompt = image ? AnalysisCoordinator::build_image_prompt_path(path.string(), path.filename().string(), evidence)
                              : AnalysisCoordinator::build_document_prompt_path(path.string(), path.filename().string(), evidence);
    auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests]() {
        return std::make_unique<RoutingLLM>(requests, [](const Request& request) {
            return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
                ? std::string("Research : Notes")
                : std::string(R"({"targetFolder":"Research/Notes","createFolder":false})");
        });
    };
    std::atomic<bool> stop{false};
    const auto result = service.categorize_entries({{path.string(), path.filename().string(), FileType::File}},
        true, stop, {}, {}, {}, {}, factory,
        [&](const FileEntry&) { return CategorizationService::PromptOverride{path.filename().string(), prompt}; });
    REQUIRE(result.size() == 1);
    REQUIRE(requests->size() == 2);
    CHECK(result.front().target_folder_relative_path == "Research/Notes");
    for (const auto& request : *requests) {
        CHECK(request.path.find('\n') == std::string::npos);
        CHECK(request.context.find(evidence) != std::string::npos);
    }
}

TEST_CASE("Folder destination selection survives invalid preliminary categories", "[content-routing]")
{
    const std::string preliminary = GENERATE(std::string(), std::string("Utilities : Utilities"), std::string("invalid"));
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(false);
    TempDir source;
    TempDir archive;
    std::filesystem::create_directories(archive.path() / "Engineering" / "Software");
    settings.set_sort_folder(source.path().string());
    settings.set_destination_folder(archive.path().string());
    DatabaseManager database(settings.get_config_dir());
    CategorizationService service(settings, database, nullptr);
    auto requests = std::make_shared<std::vector<Request>>();
    const auto factory = [requests, preliminary]() {
        return std::make_unique<RoutingLLM>(requests, [preliminary](const Request& request) {
            return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
                ? preliminary : std::string(R"({"targetFolder":"Engineering/Software","createFolder":false})");
        });
    };
    std::atomic<bool> stop{false};
    const std::string name = "application-linux.zip";
    const auto result = service.categorize_entries({{(source.path() / name).string(), name, FileType::File}},
        true, stop, {}, {}, {}, {}, factory);
    REQUIRE(result.size() == 1);
    REQUIRE(requests->size() == 2);
    CHECK(result.front().target_folder_relative_path == "Engineering/Software");
    CHECK(result.front().folder_tree_mode);
    CHECK(result.front().canonical_category == "Engineering");
    CHECK(result.front().canonical_subcategory == "Software");
    CHECK_FALSE(result.front().target_folder_suggested_new);
    CHECK_FALSE(std::filesystem::exists(archive.path() / "Utilities"));
}

TEST_CASE("Stored new-folder routes are reused only in the category language that named them",
          "[content-routing][folder-language]")
{
    TempDir config;
    EnvVarGuard config_guard("AI_FILE_SORTER_CONFIG_DIR", config.path().string());
    Settings settings;
    settings.set_use_consistency_hints(false);
    settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    settings.set_suggest_new_folders(true);
    TempDir data;
    const auto dir = Utils::path_to_utf8(data.path());
    std::filesystem::create_directories(data.path() / "Documents");
    settings.set_sort_folder(dir);
    DatabaseManager database(settings.get_config_dir());
    const std::string name = "invoice.pdf";
    const auto resolved = database.resolve_category("Documents", "Invoices");
    REQUIRE(database.insert_or_update_file_with_categorization(name, "F", dir, resolved, false, {}, false));
    database.upsert_category_translation(resolved.taxonomy_id, CategoryLanguage::German, "Dokumente", "Rechnungen");

    // A route written before languages were recorded.
    const auto seed = [&](const std::string& target, bool suggested_new) {
        DatabaseManager::FolderTreeRoutingRecord route;
        route.destination_root = dir;
        route.tree_fingerprint = FolderTreeCatalog::Catalog::scan(data.path()).fingerprint();
        route.allow_new_folders = true;
        route.semantic_category = "Documents";
        route.semantic_subcategory = "Invoices";
        route.target_folder_relative_path = target;
        route.target_folder_suggested_new = suggested_new;
        route.target_folder_exists = !suggested_new;
        REQUIRE(database.insert_or_update_folder_tree_routing(name, "F", dir, route));
    };
    auto requests = std::make_shared<std::vector<Request>>();
    std::string proposal = "Documents/Rechnungen";
    const auto run = [&](CategoryLanguage language) {
        settings.set_category_language(language);
        requests->clear();
        CategorizationService service(settings, database, nullptr);
        std::atomic<bool> stop{false};
        const auto result = service.categorize_entries(
            {{Utils::path_to_utf8(data.path() / name), name, FileType::File}}, true, stop, {}, {}, {}, {},
            [&] {
                return std::make_unique<RoutingLLM>(requests, [&](const Request& request) {
                    return request.context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos
                        ? R"({"targetFolder":")" + proposal + R"(","createFolder":true})"
                        : std::string(R"({"targetFolder":null,"createFolder":false})");
                });
            });
        REQUIRE(result.size() == 1);
        return result.front().target_folder_relative_path;
    };

    SECTION("legacy new-folder routes are regenerated once for another language") {
        seed("Documents/Invoices", true);
        CHECK(run(CategoryLanguage::German) == "Documents/Rechnungen");
        REQUIRE(requests->size() == 2);
        CHECK(requests->back().context.find("German") != std::string::npos);
        CHECK(run(CategoryLanguage::German) == "Documents/Rechnungen");
        CHECK(requests->empty());
    }
    SECTION("legacy routes keep working for English") {
        seed("Documents/Invoices", true);
        CHECK(run(CategoryLanguage::English) == "Documents/Invoices");
        CHECK(requests->empty());
    }
    SECTION("routes to folders on disk are reused in every language") {
        std::filesystem::create_directories(data.path() / "Documents" / "Invoices");
        seed("Documents/Invoices", false);
        CHECK(run(CategoryLanguage::German) == "Documents/Invoices");
        CHECK(requests->empty());
    }
    SECTION("switching the language renames proposals") {
        CHECK(run(CategoryLanguage::German) == "Documents/Rechnungen");
        proposal = "Documents/Invoices";
        CHECK(run(CategoryLanguage::English) == "Documents/Invoices");
        REQUIRE(requests->size() == 2);
        CHECK(requests->back().context.find("New folder language") == std::string::npos);
    }
}

namespace {
/** @brief A saved Documents/Invoices file whose folder is chosen again by a model that may fail. */
struct SavedRouteFixture {
    TempDir config, data;
    EnvVarGuard config_guard{"AI_FILE_SORTER_CONFIG_DIR", config.path().string()};
    Settings settings;
    std::string dir = Utils::path_to_utf8(data.path());
    std::string name = "invoice.pdf";
    std::string fingerprint;
    std::unique_ptr<DatabaseManager> database;
    std::atomic<bool> stop{false};

    explicit SavedRouteFixture(CategoryLanguage language)
    {
        settings.set_use_consistency_hints(false);
        settings.set_sorting_mode(SortingMode::ExistingFolderTree);
        settings.set_suggest_new_folders(true);
        settings.set_category_language(language);
        settings.set_sort_folder(dir);
        std::filesystem::create_directories(data.path() / "Documents");
        fingerprint = FolderTreeCatalog::Catalog::scan(data.path()).fingerprint();
        database = std::make_unique<DatabaseManager>(settings.get_config_dir());
    }

    /** @brief Save the category and a proposed folder from before languages were recorded. */
    void save()
    {
        const auto resolved = database->resolve_category("Documents", "Invoices");
        REQUIRE(database->insert_or_update_file_with_categorization(name, "F", dir, resolved, false));
        database->upsert_category_translation(resolved.taxonomy_id, CategoryLanguage::German, "Dokumente", "Rechnungen");
        DatabaseManager::FolderTreeRoutingRecord route;
        route.destination_root = dir;
        route.tree_fingerprint = fingerprint;
        route.allow_new_folders = true;
        route.semantic_category = "Documents";
        route.semantic_subcategory = "Invoices";
        route.target_folder_relative_path = "Documents/Invoices";
        route.target_folder_suggested_new = true;
        REQUIRE(database->insert_or_update_folder_tree_routing(name, "F", dir, route));
    }

    CategorizedFile run(const std::function<std::string(const Request&)>& respond)
    {
        stop = false;
        CategorizationService service(settings, *database, nullptr);
        const auto result = service.categorize_entries(
            {{Utils::path_to_utf8(data.path() / name), name, FileType::File}}, true, stop, {}, {}, {}, {},
            [&] { return std::make_unique<RoutingLLM>(std::make_shared<std::vector<Request>>(), respond); });
        REQUIRE(result.size() == 1);
        return result.front();
    }

    std::string fail(const std::string& failure)
    {
        if (failure == "no folder") return R"({"targetFolder":null,"createFolder":false})";
        if (failure == "stopped") stop = true;
        throw std::runtime_error("Network Error: " + failure);
    }

    std::optional<CategorizedFile> saved() { return database->get_categorized_file(dir, name, FileType::File); }
    std::optional<DatabaseManager::FolderTreeRoutingRecord> saved_route()
    {
        return database->get_folder_tree_routing(name, FileType::File, dir, dir, fingerprint, true,
                                                 "Documents", "Invoices");
    }
};
} // namespace

TEST_CASE("A saved folder proposal is kept until another language replaces it", "[content-routing][folder-language]")
{
    const std::string failure = GENERATE("offline", "no folder", "stopped");
    CAPTURE(failure);
    SavedRouteFixture fixture(CategoryLanguage::German);
    fixture.save();

    const auto kept = fixture.run([&](const Request&) { return fixture.fail(failure); });
    CHECK(kept.target_folder_relative_path == "Documents/Invoices");
    CHECK(kept.canonical_category == "Documents");
    REQUIRE(fixture.saved());
    CHECK(fixture.saved()->category == "Documents");
    CHECK(fixture.saved()->subcategory == "Invoices");
    REQUIRE(fixture.saved_route());
    CHECK(fixture.saved_route()->target_folder_relative_path == "Documents/Invoices");
    CHECK(fixture.saved_route()->folder_language.empty());

    const auto replaced = fixture.run([](const Request& request) {
        return request.context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos
            ? std::string(R"({"targetFolder":"Documents/Rechnungen","createFolder":true})")
            : std::string(R"({"targetFolder":null,"createFolder":false})");
    });
    CHECK(replaced.target_folder_relative_path == "Documents/Rechnungen");
    REQUIRE(fixture.saved_route());
    CHECK(fixture.saved_route()->folder_language == "German");
}

TEST_CASE("A failed folder choice after the folder tree changes keeps the saved category and route",
          "[content-routing][folder-language]")
{
    const std::string failure = GENERATE("offline", "no folder", "stopped");
    CAPTURE(failure);
    SavedRouteFixture fixture(CategoryLanguage::English);
    fixture.save();
    std::filesystem::create_directories(fixture.data.path() / "Other");

    const auto result = fixture.run([&](const Request&) { return fixture.fail(failure); });
    CHECK(result.canonical_category == "Documents");
    CHECK(result.canonical_subcategory == "Invoices");
    CHECK(result.target_folder_relative_path.empty());
    CHECK(result.folder_tree_mode); // Never sorted into a category folder instead.
    REQUIRE(fixture.saved());
    CHECK(fixture.saved()->category == "Documents");
    CHECK(fixture.saved()->subcategory == "Invoices");
    CHECK(fixture.saved_route());
}

TEST_CASE("A failed folder choice leaves a file without a saved category unassigned", "[content-routing]")
{
    SavedRouteFixture fixture(CategoryLanguage::English);
    const auto result = fixture.run([&](const Request& request) {
        return request.context.find(FolderTreeCatalog::kPromptMarker) == std::string::npos
            ? std::string("Documents : Invoices") : fixture.fail("offline");
    });
    CHECK(result.category.empty());
    CHECK(result.taxonomy_id == -1);
    CHECK_FALSE(result.folder_tree_mode);
    CHECK_FALSE(fixture.saved());
}

TEST_CASE("An analysis run without the text model keeps saved categories and names", "[content-routing][folder-language]")
{
    const auto language = GENERATE(CategoryLanguage::English, CategoryLanguage::German);
    CAPTURE(categoryLanguageDisplay(language));
    DocumentFixture fixture(false);
    TempDir destination;
    std::filesystem::create_directories(destination.path() / "Archive");
    fixture.settings.set_sorting_mode(SortingMode::ExistingFolderTree);
    fixture.settings.set_suggest_new_folders(true);
    fixture.settings.set_destination_folder(destination.path().string());
    bool offline = false;
    fixture.configure = [&](AnalysisWorkflowContext& context) {
        context.make_llm_client = [&] {
            return std::make_unique<RoutingLLM>(fixture.requests, [&](const Request& request) -> std::string {
                if (offline) throw std::runtime_error("Network Error: offline");
                if (request.context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos)
                    return R"({"targetFolder":"Finance/Receipts","createFolder":true})";
                if (request.context.find(FolderTreeCatalog::kPromptMarker) != std::string::npos)
                    return R"({"targetFolder":null,"createFolder":false})";
                return "Finance : Receipts";
            }, [&] { return fixture.summarize(); });
        };
    };
    REQUIRE(fixture.run().result.status == AnalysisRunStatus::Completed);
    const auto before = fixture.saved();
    REQUIRE(before);
    REQUIRE(before->category == "Finance");
    REQUIRE_FALSE(before->suggested_name.empty());

    fixture.settings.set_category_language(language);
    if (language == CategoryLanguage::English) std::filesystem::create_directories(destination.path() / "Other");
    offline = true;
    const auto rerun = fixture.run();
    REQUIRE(rerun.result.status == AnalysisRunStatus::Completed);
    REQUIRE(fixture.saved());
    CHECK(fixture.saved()->category == "Finance");
    CHECK(fixture.saved()->subcategory == "Receipts");
    CHECK(fixture.saved()->suggested_name == before->suggested_name);
    REQUIRE(rerun.review.size() == 1);
    CHECK(rerun.review.front().target_folder_relative_path ==
          (language == CategoryLanguage::English ? "" : "Finance/Receipts"));
}
