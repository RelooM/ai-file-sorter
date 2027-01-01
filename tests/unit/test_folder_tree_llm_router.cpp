#include "FolderTreeLLMRouter.hpp"
#include "FolderStructurePattern.hpp"
#include "FolderTreeSelectionContract.hpp"
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include "LLMErrors.hpp"
#include "LocalLLMPromptBuilder.hpp"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <sstream>
#include <iomanip>
#include <algorithm>

namespace {
std::string selected(const std::string& path, bool create = false)
{
    return "{\"targetFolder\":\"" + path + "\",\"createFolder\":" + (create ? "true}" : "false}");
}
}

TEST_CASE("FolderTreeLLMRouter compares all folders without lexical exclusions", "[llm-routing]")
{
    const int folder_count = GENERATE(64, 200);
    std::vector<FolderTreeCatalog::Entry> entries;
    for (int i = 0; i < folder_count; ++i) {
        std::ostringstream name;
        name << "Department " << std::setw(3) << std::setfill('0') << i;
        entries.push_back({name.str(), 1});
    }
    const FolderTreeCatalog::Catalog catalog(entries);
    std::size_t calls = 0;
    std::vector<bool> seen(entries.size(), false);
    const auto result = FolderTreeLLMRouter::select(catalog, true, "Misleading", "Labels", {}, [&](const auto& context, const auto& constraint) {
        ++calls;
        const auto choices = QJsonDocument::fromJson(QByteArray::fromStdString(constraint.json_schema))
            .object()["properties"].toObject()["targetFolder"].toObject()["enum"].toArray();
        std::string first;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (context.find(entries[i].relative_path + "\n") == std::string::npos) continue;
            seen[i] = true;
            if (first.empty()) first = entries[i].relative_path;
            CHECK(choices.contains(QString::fromStdString(entries[i].relative_path)));
        }
        // The correct choice need not share any words with the file or preliminary labels.
        const auto& target = entries.back().relative_path;
        return selected(context.find(target + "\n") != std::string::npos ? target : first);
    });
    REQUIRE(result);
    CHECK(result->relative_path == entries.back().relative_path);
    if (folder_count == 64) CHECK(calls == 1);
    else CHECK(calls > 1);
    CHECK(std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }));
}

TEST_CASE("FolderTreeLLMRouter splits intact lists on token-budget errors", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"Alpha", 1}, {"Beta", 1}, {"Gamma", 1}, {"Delta", 1}});
    int budget_errors = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, false, "", "", {}, [&](const auto& context, const auto&) {
        if (context.find("Alpha\n") != std::string::npos && context.find("Beta\n") != std::string::npos &&
            context.find("Gamma\n") != std::string::npos) {
            ++budget_errors;
            throw PromptBudgetError("too many candidates");
        }
        return selected(context.find("Gamma\n") != std::string::npos ? "Gamma" : "Alpha");
    });
    REQUIRE(result);
    CHECK(result->relative_path == "Gamma");
    CHECK(budget_errors == 1);
    CHECK_THROWS_AS(FolderTreeLLMRouter::select(catalog, false, "", "", {}, [](const auto&, const auto&) -> std::string {
        throw PromptBudgetError("mandatory content cannot fit");
    }), PromptBudgetError);
}

TEST_CASE("FolderTreeLLMRouter retries invalid responses without inventing a destination", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance/Taxes", 2}});
    int calls = 0;
    CHECK_FALSE(FolderTreeLLMRouter::select(catalog, true, "Finance", "Taxes", {}, [&](const auto&, const auto&) {
        ++calls;
        return selected("../outside");
    }));
    CHECK(calls == 2);
    CHECK_FALSE(FolderTreeLLMRouter::select(catalog, false, "Finance", "Taxes", {}, [](const auto&, const auto&) {
        return selected("Finance/Budget", true);
    }));
}

TEST_CASE("FolderTreeLLMRouter proposes only after explicit existing-folder abstention", "[llm-routing][folder-response]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance", 1}, {"Finance/Invoices", 2}});
    for (const bool allow_new : {false, true}) {
        const std::string target = allow_new ? "Finance/Forecasts" : "Finance/Invoices";
        int calls = 0;
        const auto result = FolderTreeLLMRouter::select(catalog, allow_new, "Finance", "", {},
            [&](const auto& context, const auto& constraint) {
                ++calls;
                CHECK(constraint.json_schema.find("targetFolder") != std::string::npos);
                CHECK(constraint.json_schema.find("createFolder") != std::string::npos);
                if (allow_new && calls == 1) return std::string(R"({"targetFolder":null,"createFolder":false})");
                CHECK((context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) == allow_new);
                return selected(target, allow_new);
            });
        REQUIRE(result);
        CHECK(result->relative_path == target);
        CHECK(result->suggested_new == allow_new);
        CHECK(result->exists == !allow_new);
        CHECK(calls == (allow_new ? 2 : 1));
    }
}

TEST_CASE("FolderTreeLLMRouter retries keep the JSON response contract", "[llm-routing][folder-response]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance/Invoices", 2}});
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, false, "", "", {}, [&](const auto& context, const auto&) {
        ++calls;
        if (calls == 1) return std::string("../outside");
        CHECK(context.find("return exactly targetFolder") != std::string::npos);
        CHECK(context.find("return exactly targetFolder and createFolder:false") != std::string::npos);
        CHECK(context.find("createFolder:true") == std::string::npos);
        return selected("Finance/Invoices");
    });
    REQUIRE(result);
    CHECK(result->relative_path == "Finance/Invoices");
    CHECK(calls == 2);
}

TEST_CASE("Folder proposal allocation preserves model labels and parents while reserving numbers", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"10-19 Finance", 1}, {"10-19 Finance/11 Invoices", 2},
        {"10-19 Finance/12 Banking", 2}, {"20-29 Work", 1}, {"20-29 Work/21 Projects", 2},
        {"20-29 Work/21 Projects/21.01 Launch", 3}});
    CHECK(FolderStructurePattern::allocate_proposed_path(catalog, "10-19 Finance/12 Forecasts") == "10-19 Finance/13 Forecasts");
    CHECK(FolderStructurePattern::allocate_proposed_path(catalog, "20-29 Work/21 Projects/21.01 Research") ==
          "20-29 Work/21 Projects/21.02 Research");
    CHECK(FolderStructurePattern::allocate_proposed_path(catalog, "30-39 Media/31 Landscapes") == "30-39 Media/31 Landscapes");
    CHECK_FALSE(FolderStructurePattern::allocate_proposed_path(catalog, "../outside"));
    const FolderTreeCatalog::Catalog literal({{"Reports", 1}});
    CHECK(FolderStructurePattern::allocate_proposed_path(literal, "Reports/2024 Taxes") == "Reports/2024 Taxes");
}

TEST_CASE("FolderTreeLLMRouter corrects nonexistent existing targets when creation is allowed", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"70-79 Media & Design", 1},
        {"70-79 Media & Design/74 Presentations", 2}});
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {}, [&](const auto& context, const auto&) {
        if (++calls == 1) return selected("40-79 Media & Design/74 Presentations");
        CHECK(context.find("Copy one listed literal path exactly") != std::string::npos);
        return selected("70-79 Media & Design/74 Presentations");
    });
    REQUIRE(result);
    CHECK(calls == 2);
    CHECK(result->relative_path == "70-79 Media & Design/74 Presentations");
}

TEST_CASE("FolderTreeLLMRouter retries structural rejection before accepting a proposal", "[llm-routing]")
{
    std::vector<FolderTreeCatalog::Entry> entries;
    for (int start = 0; start <= 90; start += 10) {
        std::ostringstream area;
        area << std::setw(2) << std::setfill('0') << start << '-'
             << std::setw(2) << start + 9 << (start == 10 ? " Finance" : " Area");
        entries.push_back({area.str(), 1});
    }
    entries.push_back({"10-19 Finance/11 Invoices", 2});
    const FolderTreeCatalog::Catalog catalog(entries);
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {}, [&](const auto&, const auto&) {
        if (++calls == 1) return std::string(R"({"targetFolder":null,"createFolder":false})");
        return calls == 2 ? selected("00-09 Finance/96 Forecasts", true)
                            : selected("10-19 Finance/12 Forecasts", true);
    }, [&](auto candidate) -> std::optional<FolderTreeCatalog::Selection> {
        const auto allocated = FolderStructurePattern::allocate_proposed_path(catalog, candidate.relative_path);
        return allocated ? FolderTreeCatalog::resolve_target_path(*allocated, catalog, true) : std::nullopt;
    });
    REQUIRE(result);
    CHECK(calls == 3);
    CHECK(result->relative_path == "10-19 Finance/12 Forecasts");
}

TEST_CASE("FolderTreeLLMRouter keeps abstention distinct from invalid replies", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance", 1}});
    const bool allow_new = GENERATE(false, true);
    const auto response = GENERATE(std::string("Finance"), std::string(R"({"targetFolder":null,"createFolder":false})"));
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, allow_new, "", "", {},
        [&](const auto& context, const auto&) {
            ++calls;
            if (context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) {
                return selected("Research", true);
            }
            return response;
        });
    CHECK(static_cast<bool>(result) == (allow_new && response != "Finance"));
    CHECK(calls == (response == "Finance" || allow_new ? 2 : 1));
}

TEST_CASE("FolderTreeLLMRouter handles empty catalogs and group abstentions", "[llm-routing]")
{
    std::vector<FolderTreeCatalog::Entry> entries;
    const int count = GENERATE(0, 200);
    for (int i = 0; i < count; ++i) entries.push_back({"Folder " + std::to_string(i), 1});
    const FolderTreeCatalog::Catalog catalog(entries);
    int proposals = 0;
    int comparisons = 0;
    const bool one_match = count > 0 && GENERATE(false, true);
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto& context, const auto&) {
            if (context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) {
                ++proposals;
                return selected("Research", true);
            }
            ++comparisons;
            return one_match && context.find("Folder 199\n") != std::string::npos
                ? selected("Folder 199") : std::string(R"({"targetFolder":null,"createFolder":false})");
        });
    REQUIRE(result);
    CHECK(result->relative_path == (one_match ? "Folder 199" : "Research"));
    CHECK(proposals == (one_match ? 0 : 1));
    CHECK(comparisons == (count == 0 ? 0 : 2));
}

TEST_CASE("FolderTreeLLMRouter never proposes after one comparison group fails validation", "[llm-routing]")
{
    std::vector<FolderTreeCatalog::Entry> entries;
    for (int i = 0; i < 200; ++i) entries.push_back({"Folder " + std::to_string(i), 1});
    const FolderTreeCatalog::Catalog catalog(entries);
    int proposals = 0;
    const auto selection = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto& context, const auto&) {
            if (context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) ++proposals;
            return context.find("Folder 0\n") != std::string::npos
                ? std::string("malformed reply") : std::string(R"({"targetFolder":null,"createFolder":false})");
        });
    CHECK_FALSE(selection);
    CHECK(proposals == 0);
}

TEST_CASE("FolderTreeLLMRouter reconsiders an existing path named during proposal", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"70-79 Media & Design/74 Presentations", 2}});
    int calls = 0;
    const auto selection = FolderTreeLLMRouter::select(catalog, true, "Documents", "Presentations", {},
        [&](const auto& context, const auto&) {
            if (++calls == 1) return std::string(R"({"targetFolder":null,"createFolder":false})");
            CHECK((context.find(FolderTreeSelectionContract::kReconsiderationMarker) != std::string::npos) == (calls == 3));
            return selected("70-79 Media & Design/74 Presentations", calls == 2);
        }, {}, {false, true});
    REQUIRE(selection);
    CHECK(selection->relative_path == "70-79 Media & Design/74 Presentations");
    CHECK(selection->exists);
    CHECK_FALSE(selection->suggested_new);
    CHECK(calls == 3);
}

TEST_CASE("FolderTreeLLMRouter does not approve a contradictory proposal without a supported selection", "[llm-routing]")
{
    const std::string response = GENERATE(std::string("invalid"), std::string(R"({"targetFolder":null,"createFolder":false})"));
    const FolderTreeCatalog::Catalog catalog({{"Reports", 1, "Board reports"}, {"Presentations", 1, "Talks and slide decks"}});
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "Marketing", "Launch", {},
        [&](const auto& context, const auto&) {
            if (++calls == 1) return std::string(R"({"targetFolder":null,"createFolder":false})");
            if (calls == 2) return selected("Reports", true);
            CHECK(context.find(FolderTreeSelectionContract::kReconsiderationMarker) != std::string::npos);
            CHECK(context.find("Board reports") != std::string::npos);
            CHECK(context.find("Talks and slide decks") != std::string::npos);
            return response;
        }, {}, {false, true});
    CHECK_FALSE(result);
    CHECK(calls == (response == "invalid" ? 4 : 3));
}

TEST_CASE("FolderTreeLLMRouter can revise a contradictory choice using folder purposes", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"Reports", 1, "Board reports"}, {"Presentations", 1, "Talks and slide decks"}});
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "Business", "Launch", {},
        [&](const auto& context, const auto&) {
            ++calls;
            CHECK(context.find("Purpose-aware comparison") != std::string::npos);
            if (calls == 1) return std::string(R"({"targetFolder":null,"createFolder":false})");
            return calls == 2 ? selected("Reports", true) : selected("Presentations");
        }, {}, {true, true});
    REQUIRE(result);
    CHECK(result->relative_path == "Presentations");
    CHECK(calls == 3);
}

TEST_CASE("FolderTreeLLMRouter preserves purpose descriptions in tournament finalists", "[llm-routing][folder-purpose]")
{
    std::vector<FolderTreeCatalog::Entry> entries;
    for (int i = 0; i < 200; ++i) entries.push_back({"Folder " + std::to_string(i), 1, "Purpose " + std::to_string(i)});
    const FolderTreeCatalog::Catalog catalog(entries);
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, false, "", "", {}, [&](const auto& context, const auto& constraint) {
        ++calls;
        const auto schema = QJsonDocument::fromJson(QByteArray::fromStdString(constraint.json_schema)).object();
        const auto choices = schema["properties"].toObject()["targetFolder"].toObject()["enum"].toArray();
        for (const auto& choice : choices) {
            if (choice.isString()) CHECK(context.find("Purpose " + choice.toString().mid(QString("Folder ").size()).toStdString()) != std::string::npos);
        }
        return selected(choices.first().toString().toStdString());
    });
    REQUIRE(result);
    CHECK(calls == 3);
}

TEST_CASE("FolderTreeLLMRouter defaults retain descriptions and reuse a validated existing proposal", "[llm-routing]")
{
    const FolderTreeCatalog::Catalog catalog({{"Reports", 1, "Board reports"}});
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto& context, const auto&) {
            CHECK(context.find("Purpose-aware comparison") == std::string::npos);
            CHECK(context.find("Board reports") != std::string::npos);
            return ++calls == 1 ? std::string(R"({"targetFolder":null,"createFolder":false})") : selected("Reports", true);
        }, [](auto selection) -> std::optional<FolderTreeCatalog::Selection> {
            CHECK(selection.relative_path == "Reports");
            CHECK(selection.exists);
            CHECK_FALSE(selection.suggested_new);
            return selection;
        });
    REQUIRE(result);
    CHECK(result->exists);
    CHECK(calls == 2);
}

TEST_CASE("FolderTreeLLMRouter comparison controls allow isolated ablations", "[llm-routing]")
{
    const bool purpose = GENERATE(false, true);
    const bool reconsider = GENERATE(false, true);
    const FolderTreeCatalog::Catalog catalog({{"Reports", 1, "Board reports"}});
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto& context, const auto&) {
            ++calls;
            CHECK((context.find("Purpose-aware comparison") != std::string::npos) == purpose);
            CHECK(context.find("Board reports") != std::string::npos);
            CHECK((context.find(FolderTreeSelectionContract::kReconsiderationMarker) != std::string::npos) == (calls == 3));
            return calls == 2 ? selected("Reports", true)
                             : std::string(R"({"targetFolder":null,"createFolder":false})");
        }, {}, {purpose, reconsider});
    CHECK(static_cast<bool>(result) == !reconsider);
    CHECK(calls == (reconsider ? 3 : 2));
}

TEST_CASE("FolderTreeLLMRouter names new folders in the requested category language", "[llm-routing][folder-language]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance", 1}, {"Finance/Invoices", 2}});
    const auto run = [&](const std::string& language) {
        std::vector<std::string> contexts;
        FolderTreeRoutingOptions options;
        options.new_folder_language = language;
        const auto result = FolderTreeLLMRouter::select(catalog, true, "Finance", "Forecasts", {},
            [&](const auto& context, const auto&) {
                contexts.push_back(context);
                return contexts.size() == 1 ? std::string(R"({"targetFolder":null,"createFolder":false})")
                                            : selected("Finance/Prognosen", true);
            }, {}, options);
        REQUIRE(result);
        REQUIRE(contexts.size() == 2);
        return contexts;
    };

    const auto english = run("");
    const auto german = run("German");
    // Existing-folder comparisons and English requests are unchanged; only the proposal gains a block.
    CHECK(german[0] == english[0]);
    REQUIRE(german[1].size() > english[1].size());
    CHECK(german[1].compare(0, english[1].size(), english[1]) == 0);
    const auto instruction = german[1].substr(english[1].size());
    CHECK(instruction.find("German") != std::string::npos);
    CHECK(instruction.find("NEW folder") != std::string::npos);
    CHECK(instruction.find("existing parent folder names exactly as listed") != std::string::npos);
    CHECK(LocalLLMPromptBuilder::build_user_prompt("report.pdf", "report.pdf", FileType::File, german[1])
              .find(instruction) != std::string::npos);
}

TEST_CASE("Folder proposals accept non-ASCII folder names", "[llm-routing][folder-language]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance", 1}});
    const std::string name = GENERATE(std::string("Finance/Pr\xC3\xBC" "fberichte \xC3\x9C" "bersee"),
                                      std::string("Finance/\xE8\xAB\x8B\xE6\xB1\x82\xE6\x9B\xB8"),
                                      std::string("\xD0\x9E\xD1\x82\xD1\x87\xD1\x91\xD1\x82\xD1\x8B"));
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto& context, const auto&) {
            return context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos
                ? selected(name, true) : std::string(R"({"targetFolder":null,"createFolder":false})");
        }, [&](auto candidate) -> std::optional<FolderTreeCatalog::Selection> {
            const auto allocated = FolderStructurePattern::allocate_proposed_path(catalog, candidate.relative_path);
            return allocated ? FolderTreeCatalog::resolve_target_path(*allocated, catalog, true) : std::nullopt;
        });
    REQUIRE(result);
    CHECK(result->relative_path == name);
    CHECK(result->suggested_new);
}

TEST_CASE("Folder word limits change only the new folder proposal request", "[llm-routing][folder-words]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance", 1}, {"Finance/Invoices", 2}});
    const auto run = [&](FolderWordLimits limits) {
        std::vector<std::string> contexts;
        FolderTreeRoutingOptions options;
        options.word_limits = limits;
        const auto result = FolderTreeLLMRouter::select(catalog, true, "Finance", "Forecasts", {},
            [&](const auto& context, const auto&) {
                contexts.push_back(context);
                return contexts.size() == 1 ? std::string(R"({"targetFolder":null,"createFolder":false})")
                                            : selected("Finance/Forecasts", true);
            }, {}, options);
        REQUIRE(result);
        REQUIRE(contexts.size() == 2);
        return contexts;
    };

    const auto unlimited = run({});
    const auto limited = run({2, 1});
    CHECK(limited[0] == unlimited[0]);
    REQUIRE(limited[1].size() > unlimited[1].size());
    CHECK(limited[1].compare(0, unlimited[1].size(), unlimited[1]) == 0);
    const auto instruction = limited[1].substr(unlimited[1].size());
    CHECK(instruction.find("NEW folder") != std::string::npos);
    CHECK(instruction.find("at most 2 words") != std::string::npos);
    CHECK(instruction.find("at most 1 word.") != std::string::npos);
    CHECK(instruction.find("existing folder names and folder numbers unchanged") != std::string::npos);
    CHECK(LocalLLMPromptBuilder::build_user_prompt("report.pdf", "report.pdf", FileType::File, limited[1])
              .find(instruction) != std::string::npos);

    const auto top_only = run({3, 0})[1].substr(unlimited[1].size());
    CHECK(top_only.find("at most 3 words") != std::string::npos);
    CHECK(top_only.find("Deeper") == std::string::npos);
    const auto deeper_only = run({0, 3})[1].substr(unlimited[1].size());
    CHECK(deeper_only.find("at most 3 words") != std::string::npos);
    CHECK(deeper_only.find("Top-level") == std::string::npos);
}

TEST_CASE("Folder word limits shorten only new folder segments", "[llm-routing][folder-words]")
{
    struct Row { std::string proposal; std::string expected; bool exists; };
    const auto row = GENERATE(
        Row{"Personal Finance Records/Yearly Tax Returns", "Personal Finance Records/Yearly", false},
        Row{"personal finance records/Yearly Tax Returns", "Personal Finance Records/Yearly", false},
        Row{"Travel Plans/Summer Trip", "Travel/Summer", false},
        Row{"Garden Tools/Garden Supplies", "Garden", false},
        Row{"Operating Systems/Linux", "Operating Systems/Linux", false},
        Row{"Operating Systems/Linux Install Images", "Operating Systems/Linux", false},
        Row{"01 Operating Systems/Linux", "01 Operating Systems/Linux", false},
        Row{"Travel Plans/Operating Systems", "Travel/Operating", false},
        Row{"Cable Kits/Aux Adapters", "Cable/Aux Adapters", false},
        Row{"Aux Cables/Adapter Kits", "Aux Cables/Adapter", false},
        Row{"Finance/Tax Return Forms", "Finance/Tax", true});
    CAPTURE(row.proposal);
    const FolderTreeCatalog::Catalog catalog(
        {{"Personal Finance Records", 1}, {"Finance", 1}, {"Finance/Tax", 2}});
    FolderTreeRoutingOptions options;
    options.word_limits = {1, 1};
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto&, const auto&) {
            return ++calls == 1 ? std::string(R"({"targetFolder":null,"createFolder":false})")
                                : selected(row.proposal, true);
        }, {}, options);
    REQUIRE(result);
    CHECK(result->relative_path == row.expected);
    CHECK(result->exists == row.exists);
    CHECK(result->suggested_new == !row.exists);
}

TEST_CASE("Folder word limits use the connectors of the new folder language", "[llm-routing][folder-words]")
{
    struct Row { CategoryLanguage language; std::string proposal; std::string expected; };
    const auto row = GENERATE(
        Row{CategoryLanguage::English, "Camper Van Conversions/Tool and Die Making", "Camper Van/Tool and Die"},
        Row{CategoryLanguage::German, "Gesundheit und Fitness/Anleitungen f\xC3\xBCr den Garten",
            "Gesundheit/Anleitungen"});
    CAPTURE(row.proposal);
    const FolderTreeCatalog::Catalog catalog({{"Finance", 1}});
    FolderTreeRoutingOptions options;
    options.word_limits = {2, 3};
    options.word_language = row.language;
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto&, const auto&) {
            return ++calls == 1 ? std::string(R"({"targetFolder":null,"createFolder":false})")
                                : selected(row.proposal, true);
        }, {}, options);
    REQUIRE(result);
    CHECK(result->relative_path == row.expected);
}

TEST_CASE("Folder word limits keep long folders picked by comparison", "[llm-routing][folder-words]")
{
    const std::string pending = "Personal Finance Records/Yearly Tax Return Documents";
    const FolderTreeCatalog::Catalog catalog({{"Personal Finance Records", 1}, {pending, 2}});
    FolderTreeRoutingOptions options;
    options.word_limits = {1, 1};
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto&, const auto&) { return selected(pending); }, {}, options);
    REQUIRE(result);
    CHECK(result->relative_path == pending);
}

TEST_CASE("Folder proposals are untouched without word limits", "[llm-routing][folder-words]")
{
    const FolderTreeCatalog::Catalog catalog({{"Finance", 1}});
    const std::string proposal = "finance/Yearly Tax Return Forms";
    int calls = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto&, const auto&) {
            return ++calls == 1 ? std::string(R"({"targetFolder":null,"createFolder":false})")
                                : selected(proposal, true);
        });
    REQUIRE(result);
    CHECK(result->relative_path == proposal);
}

namespace {
std::vector<FolderTreeCatalog::Entry> numbered_folders(int count)
{
    std::vector<FolderTreeCatalog::Entry> entries;
    for (int i = 0; i < count; ++i) {
        std::ostringstream name;
        name << "Department " << std::setw(3) << std::setfill('0') << i;
        entries.push_back({name.str(), 1});
    }
    return entries;
}

std::size_t listed_folders(const std::string& context, std::span<const FolderTreeCatalog::Entry> entries)
{
    return static_cast<std::size_t>(std::count_if(entries.begin(), entries.end(), [&](const auto& entry) {
        return context.find("\n" + entry.relative_path + "\n") != std::string::npos;
    }));
}
}

TEST_CASE("FolderTreeLLMRouter compares as many folders per request as configured", "[llm-routing][folders-per-request]")
{
    const int per_request = GENERATE(0, 16, 1000);
    CAPTURE(per_request);
    const auto entries = numbered_folders(200);
    const FolderTreeCatalog::Catalog catalog(entries);
    FolderTreeRoutingOptions options;
    options.folders_per_request = per_request;
    std::size_t calls = 0;
    std::size_t largest = 0;
    const auto& target = entries.back().relative_path;
    const auto result = FolderTreeLLMRouter::select(catalog, false, "", "", {},
        [&](const auto& context, const auto&) {
            ++calls;
            largest = std::max(largest, listed_folders(context, entries));
            if (context.find("\n" + target + "\n") != std::string::npos) return selected(target);
            return std::string(R"({"targetFolder":null,"createFolder":false})");
        }, {}, options);
    REQUIRE(result);
    CHECK(result->relative_path == target);
    if (per_request == 1000) {
        CHECK(calls == 1);
        CHECK(largest == entries.size());
    } else {
        CHECK(calls > 1);
        // A limit too small to compare two finalists is raised to two.
        CHECK(largest <= static_cast<std::size_t>(std::max(per_request, 2)));
    }
}

TEST_CASE("FolderTreeLLMRouter default folder groups keep the previous requests", "[llm-routing][folders-per-request]")
{
    const auto entries = numbered_folders(200);
    const FolderTreeCatalog::Catalog catalog(entries);
    const std::span<const FolderTreeCatalog::Entry> all(catalog.entries());
    std::vector<std::string> contexts;
    const auto result = FolderTreeLLMRouter::select(catalog, false, "Finance", "Car", {},
        [&](const auto& context, const auto&) {
            contexts.push_back(context);
            return selected(context.find("\n" + all[0].relative_path + "\n") != std::string::npos
                ? all[0].relative_path : all[100].relative_path);
        });
    REQUIRE(result);
    CHECK(FolderTreeRoutingOptions{}.folders_per_request == 128);
    REQUIRE(contexts.size() == 3);
    const auto expected = [&](std::span<const FolderTreeCatalog::Entry> group) {
        return FolderTreeCatalog::build_candidate_prompt_context(catalog, group, false, "Finance", "Car", {});
    };
    CHECK(contexts[0] == expected(all.first(100)));
    CHECK(contexts[1] == expected(all.subspan(100)));
    const std::vector<FolderTreeCatalog::Entry> finalists{all[0], all[100]};
    CHECK(contexts[2] == expected(finalists));
}

TEST_CASE("FolderTreeLLMRouter shortens an oversized new folder proposal", "[llm-routing][folders-per-request]")
{
    std::vector<FolderTreeCatalog::Entry> entries;
    // Deeper folders come first, so only ordering by depth keeps the shallow ones.
    for (int i = 0; i < 12; ++i) entries.push_back({"Archive/Box/Item " + std::to_string(10 + i), 3});
    for (const auto* name : {"Finance", "Travel", "Health"}) entries.push_back({name, 1});
    entries.push_back({"Archive", 1});
    entries.push_back({"Archive/Box", 2});
    const FolderTreeCatalog::Catalog catalog(entries);
    constexpr std::size_t kFits = 5;
    std::vector<std::string> proposals;
    int overflows = 0;
    const auto result = FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [&](const auto& context, const auto&) {
            if (context.find(FolderTreeSelectionContract::kProposalMarker) == std::string::npos) {
                return std::string(R"({"targetFolder":null,"createFolder":false})");
            }
            if (listed_folders(context, entries) > kFits) {
                ++overflows;
                throw PromptBudgetError("too many folders");
            }
            proposals.push_back(context);
            // The first fitting reply is invalid: shortening must not use up the corrective retry.
            // "Archive/Box/Item 10" is no longer listed, but parsing still knows it.
            return proposals.size() == 1 ? selected("../outside", true)
                                         : selected("Archive/Box/Item 10", true);
        });
    REQUIRE(result);
    CHECK(result->relative_path == "Archive/Box/Item 10");
    CHECK(result->exists);
    CHECK_FALSE(result->suggested_new);
    CHECK(overflows == 2);
    REQUIRE(proposals.size() == 2);
    CHECK(listed_folders(proposals.front(), entries) == 4);
    for (const auto* shallow : {"Finance", "Travel", "Health", "Archive"}) {
        CHECK(proposals.front().find("\n" + std::string(shallow) + "\n") != std::string::npos);
    }
    CHECK(proposals.back().compare(0, proposals.front().size(), proposals.front()) == 0);
    CHECK(proposals.back().find("Invalid proposal") != std::string::npos);

    CHECK_THROWS_AS(FolderTreeLLMRouter::select(catalog, true, "", "", {},
        [](const auto& context, const auto&) {
            if (context.find(FolderTreeSelectionContract::kProposalMarker) != std::string::npos) {
                throw PromptBudgetError("mandatory content cannot fit");
            }
            return std::string(R"({"targetFolder":null,"createFolder":false})");
        }), PromptBudgetError);
}
