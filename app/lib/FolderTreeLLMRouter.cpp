#include "FolderTreeLLMRouter.hpp"
#include "FileCategoryPolicy.hpp"
#include "FolderStructurePattern.hpp"
#include "FolderTreeSelectionContract.hpp"
#include "LLMErrors.hpp"
#include "TextEncoding.hpp"

#include <array>
#include <algorithm>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <vector>

namespace {
constexpr int kResponseAttempts = 2;
using Decision = FolderTreeSelectionContract::Decision;
using Outcome = FolderTreeSelectionContract::Outcome;

struct Comparison {
    const FolderTreeCatalog::Catalog& catalog;
    const std::string& category;
    const std::string& subcategory;
    std::span<const FolderStructurePluginProfile> profiles;
    const FolderTreeLLMRouter::Request& request;
    const FolderTreeLLMRouter::ValidateSelection& validate;
    FolderTreeRoutingOptions options;

    FolderTreeCatalog::Entry entry_for(const std::string& path) const
    {
        const auto& entries = catalog.entries();
        const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
            return entry.relative_path == path;
        });
        return found == entries.end() ? FolderTreeCatalog::Entry{path} : *found;
    }

    Decision ask_existing(std::span<const FolderTreeCatalog::Entry> entries,
                          const std::string& reconsideration = {}) const
    {
        auto context = FolderTreeCatalog::build_candidate_prompt_context(
            catalog, entries, false, category, subcategory, profiles);
        if (options.compare_purpose) context += FolderTreeSelectionContract::purpose_comparison_instruction();
        context += reconsideration;
        const FolderTreeCatalog::Catalog candidates({entries.begin(), entries.end()});
        const auto constraint = FolderTreeSelectionContract::existing_constraint(entries);
        for (int attempt = 0; attempt < kResponseAttempts; ++attempt) {
            auto decision = FolderTreeSelectionContract::parse_existing(request(context, constraint), candidates);
            if (decision.outcome == Outcome::NoMatch) return decision;
            if (decision.selection) {
                if (validate) decision.selection = validate(*decision.selection);
                if (decision.selection) return decision;
            }
            context += "\nInvalid response: return exactly targetFolder and createFolder:false. "
                       "Copy one listed literal path exactly, including its numbers, or use JSON null "
                       "if no listed destination is suitable. Do not invent or alter a parent path.\n";
        }
        return {};
    }

    Decision compare(std::span<const FolderTreeCatalog::Entry> entries,
                     const std::string& reconsideration = {}) const
    {
        if (entries.empty()) return {Outcome::NoMatch, {}};
        // Bound each request by the configured group size (never below the two finalists);
        // measured token budgets split further only when needed.
        if (entries.size() <= static_cast<std::size_t>(std::max(options.folders_per_request, 2))) {
            try {
                return ask_existing(entries, reconsideration);
            } catch (const PromptBudgetError&) {
                // Two finalists must fit together; do not recurse forever on mandatory text.
                if (entries.size() <= 2) throw;
            }
        }
        const auto middle = entries.size() / 2;
        const auto left = compare(entries.first(middle), reconsideration);
        const auto right = compare(entries.subspan(middle), reconsideration);
        if (left.outcome == Outcome::Invalid || right.outcome == Outcome::Invalid) return {};
        if (left.outcome == Outcome::NoMatch) return right;
        if (right.outcome == Outcome::NoMatch) return left;
        const std::array<FolderTreeCatalog::Entry, 2> finalists =
            {{entry_for(left.selection->relative_path), entry_for(right.selection->relative_path)}};
        return ask_existing(finalists, reconsideration);
    }

    std::optional<FolderTreeCatalog::Selection> reconsider(const std::string& path) const
    {
        const auto data = QJsonDocument(QJsonObject{{"previouslyProposedExistingPath", QString::fromStdString(path)}})
            .toJson(QJsonDocument::Compact).toStdString();
        const auto context = "\n" + std::string(FolderTreeSelectionContract::kReconsiderationMarker) +
            "\nReview the listed destinations again using the original content evidence and folder purposes. "
            "The previous proposal below named an existing folder and is an optional clue, not an approved answer. "
            "Choose a suitable listed folder, or null if none is suitable.\n" + data + "\n";
        // One reconsideration traversal, with the same bounded comparison retries; never recurse into proposals.
        return compare(catalog.entries(), context).selection;
    }

    std::string new_folder_limit_instruction() const
    {
        const auto at_most = [](int words) {
            return "at most " + std::to_string(words) + (words == 1 ? " word." : " words.");
        };
        std::string instruction;
        if (options.word_limits.category > 0) {
            instruction += "Top-level NEW folder names: " + at_most(options.word_limits.category) + "\n";
        }
        if (options.word_limits.subcategory > 0) {
            instruction += "Deeper NEW folder names: " + at_most(options.word_limits.subcategory) + "\n";
        }
        if (instruction.empty()) return instruction;
        return "\nNew folder name limits:\n" + instruction +
               "Copy existing folder names and folder numbers unchanged.\n";
    }

    std::string shorten_segment(const std::string& segment, bool top_level) const
    {
        if (top_level && (FileCategoryPolicy::is_builtin_main_category(segment) ||
                          FileCategoryPolicy::is_builtin_main_category(
                              FolderStructurePattern::human_label_path(segment)))) {
            return segment;
        }
        const auto shorter = TextEncoding::limit_label_words(
            segment, top_level ? options.word_limits.category : options.word_limits.subcategory, options.word_language);
        // A shortened name can be unusable ("Aux" is reserved); keep the full one for that segment only.
        return FolderTreeCatalog::validate_relative_folder_path(shorter).valid ? shorter : segment;
    }

    /** Shorten only the segments of a proposal that no existing or pending folder already uses. */
    FolderTreeCatalog::Selection shorten_new_segments(FolderTreeCatalog::Selection selection) const
    {
        if (options.word_limits.category <= 0 && options.word_limits.subcategory <= 0) return selection;
        const auto same_name = [](const std::string& left, const std::string& right) {
            return QString::fromStdString(left).compare(QString::fromStdString(right), Qt::CaseInsensitive) == 0;
        };
        const std::string& proposed = selection.relative_path;
        std::string path;
        std::string parent;
        std::size_t depth = 0;
        for (std::size_t begin = 0; begin < proposed.size(); ++depth) {
            const auto end = std::min(proposed.find('/', begin), proposed.size());
            std::string segment = proposed.substr(begin, end - begin);
            begin = end + 1;
            const std::string prefix = path.empty() ? std::string() : path + "/";
            auto existing = catalog.find_existing(prefix + segment);
            if (!existing) {
                const auto shorter = shorten_segment(segment, depth == 0);
                if (shorter != segment) {
                    if (same_name(shorter, parent)) continue;
                    segment = shorter;
                    existing = catalog.find_existing(prefix + segment);
                }
            }
            path = existing ? *existing : prefix + segment;
            parent = path.substr(path.find_last_of('/') + 1);
        }
        if (path == proposed) return selection;
        return FolderTreeCatalog::resolve_target_path(path, catalog, true).value_or(selection);
    }

    std::string proposal_context(std::span<const FolderTreeCatalog::Entry> candidates) const
    {
        auto context = FolderTreeCatalog::build_candidate_prompt_context(
            catalog, candidates, true, category, subcategory, profiles);
        context += FolderTreeSelectionContract::proposal_instruction();
        if (!options.new_folder_language.empty()) {
            context += "\nNew folder language:\n"
                "Name every NEW folder segment in " + options.new_folder_language +
                ", translating English preliminary labels. Copy existing parent folder names exactly as listed, "
                "without translating them. Keep proper nouns, identifiers and folder numbers unchanged.\n";
        }
        context += new_folder_limit_instruction();
        if (options.compare_purpose) context += FolderTreeSelectionContract::purpose_comparison_instruction();
        return context;
    }

    std::optional<FolderTreeCatalog::Selection> propose() const
    {
        std::vector<FolderTreeCatalog::Entry> candidates = catalog.entries();
        auto context = proposal_context(candidates);
        std::string corrections;
        const auto constraint = FolderTreeSelectionContract::proposal_constraint();
        for (int attempt = 0; attempt < kResponseAttempts;) {
            std::string response;
            try {
                response = request(context + corrections, constraint);
            } catch (const PromptBudgetError&) {
                if (candidates.size() <= 2) throw;
                // Only the listing shrinks, deepest folders first; the reply is still read against the full catalog.
                std::stable_sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
                    return left.depth < right.depth;
                });
                candidates.resize(candidates.size() / 2);
                context = proposal_context(candidates);
                continue;
            }
            ++attempt;
            auto selected = FolderTreeSelectionContract::parse_proposal(response, catalog);
            if (selected && selected->exists && options.verify_existing_proposals) {
                return reconsider(selected->relative_path);
            }
            if (selected && !selected->exists) selected = shorten_new_segments(*selected);
            if (selected && validate) selected = validate(*selected);
            if (selected) return selected;
            corrections += "\nInvalid proposal: return exactly targetFolder as a nonempty new relative path "
                           "and createFolder:true. Follow the existing parent names and numbering conventions. "
                           "Do not return null, an existing folder, or an altered existing parent path.\n";
        }
        return std::nullopt;
    }
};
} // namespace

std::optional<FolderTreeCatalog::Selection> FolderTreeLLMRouter::select(
    const FolderTreeCatalog::Catalog& catalog, bool allow_new,
    const std::string& category, const std::string& subcategory,
    std::span<const FolderStructurePluginProfile> profiles, const Request& request,
    const ValidateSelection& validate, FolderTreeRoutingOptions options)
{
    const Comparison comparison{catalog, category, subcategory, profiles, request, validate, options};
    const auto decision = comparison.compare(catalog.entries());
    if (decision.outcome == Outcome::Selected) return decision.selection;
    if (decision.outcome == Outcome::NoMatch && allow_new) return comparison.propose();
    return std::nullopt;
}
