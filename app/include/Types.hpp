#ifndef TYPES_HPP
#define TYPES_HPP

#include <string>

enum class LLMChoice {
    Unset,
    Remote_OpenAI,
    Remote_Gemini,
    Remote_Custom, ///< Custom OpenAI-compatible endpoint.
    Local_4b_Gemma,
    Local_3b_legacy,
    Local_7b,
    Local_7b_Gemma,
    Custom,
    Local_4b_Qwen35
};

inline bool is_remote_choice(LLMChoice choice) {
    return choice == LLMChoice::Remote_OpenAI
        || choice == LLMChoice::Remote_Gemini
        || choice == LLMChoice::Remote_Custom;
}

inline bool is_recommended_for_existing_folder_sorting(LLMChoice choice) {
    return choice == LLMChoice::Local_4b_Qwen35
        || choice == LLMChoice::Local_7b_Gemma
        || is_remote_choice(choice);
}

enum class FileType {File, Directory};

/**
 * @brief Selects how categorization results map to destination folders.
 */
enum class SortingMode {
    GeneratedCategories,
    ExistingFolderTree
};

struct CategorizedFile {
    std::string file_path;
    std::string file_name;
    FileType type;
    std::string category;
    std::string subcategory;
    int taxonomy_id{0};
    bool from_cache{false};
    bool used_consistency_hints{false};
    std::string suggested_name;
    bool rename_only{false};
    bool rename_applied{false};
    std::string canonical_category;
    std::string canonical_subcategory;
    std::string learning_context;
    std::string target_folder_relative_path;
    std::string folder_tree_routing_explanation;
    bool folder_tree_mode{false};
    bool target_folder_suggested_new{false};
    bool target_folder_exists{false};
    bool folder_tree_allow_new_folders{false};
};

inline std::string to_string(FileType type) {
    switch (type) {
        case FileType::File: return "File";
        case FileType::Directory: return "Directory";
        default: return "Unknown";
    }
}

struct FileEntry {
    std::string full_path;
    std::string file_name;
    FileType type;
};

struct CustomLLM {
    std::string id;
    std::string name;
    std::string description;
    std::string path;
    std::string mmproj_path;
};

inline bool is_valid_custom_llm(const CustomLLM& entry) {
    return !entry.id.empty() && !entry.name.empty() && !entry.path.empty();
}

/**
 * @brief Returns true when a custom LLM has the files required for visual analysis.
 */
inline bool is_visual_custom_llm(const CustomLLM& entry) {
    return is_valid_custom_llm(entry) && !entry.mmproj_path.empty();
}

/** @brief Largest thinking budget accepted for a custom API connection. */
inline constexpr int kMaxThinkingBudgetTokens = 131072;
/** @brief Longest per-request timeout accepted for a custom API connection. */
inline constexpr int kMaxApiRequestTimeoutSeconds = 3600;

/**
 * @brief Defines a custom OpenAI-compatible API endpoint.
 */
struct CustomApiEndpoint {
    std::string id;
    std::string name;
    std::string description;
    std::string base_url;
    std::string api_key;
    std::string model;
    /** @brief Allow this connection to be selected for image-content analysis. */
    bool image_analysis_enabled{false};
    /** @brief Tokens a thinking model may spend reasoning per request; 0 leaves requests unchanged. */
    int thinking_budget_tokens{0};
    /** @brief Seconds to wait for each reply; 0 uses the environment or built-in default. */
    int request_timeout_seconds{0};
    /**
     * @brief Sent as reasoning_effort: "none", "low", "medium" or "high"; empty sends nothing.
     * "custom" is never sent: each kind of request then uses its own level below.
     */
    std::string thinking_level;
    /** @brief Level for reading documents, images and scanned pages while thinking_level is "custom". */
    std::string thinking_level_read_content;
    /** @brief Level for categories, translations and filenames while thinking_level is "custom". */
    std::string thinking_level_name;
    /** @brief Level for choosing destination folders while thinking_level is "custom". */
    std::string thinking_level_choose_folder;
    /** @brief True once Custom was chosen, so the group levels are kept instead of taken from thinking_level. */
    bool thinking_groups_set{false};
};

/** @brief Kinds of requests that can use their own thinking level. */
enum class ThinkingGroup { ReadContent, Name, ChooseFolder };

/** @brief Thinking level and budget to send with one request. */
struct ThinkingSettings {
    std::string level;
    int budget_tokens{0};
};

/**
 * @brief Resolve the thinking settings of a connection for one kind of request.
 * @param endpoint Custom API connection.
 * @param group Kind of request.
 * @return The group's level for a "custom" connection, else the connection's, and the connection's
 *         budget unless that level is Off.
 */
inline ThinkingSettings thinking_for(const CustomApiEndpoint& endpoint, ThinkingGroup group) {
    const std::string& group_level =
        group == ThinkingGroup::ReadContent ? endpoint.thinking_level_read_content
        : group == ThinkingGroup::Name      ? endpoint.thinking_level_name
                                            : endpoint.thinking_level_choose_folder;
    const std::string& level = endpoint.thinking_level == "custom" ? group_level : endpoint.thinking_level;
    return {level, level == "none" ? 0 : endpoint.thinking_budget_tokens};
}

/**
 * @brief Returns true when the custom endpoint has the required fields.
 */
inline bool is_valid_custom_api_endpoint(const CustomApiEndpoint& entry) {
    return !entry.id.empty()
        && !entry.name.empty()
        && !entry.base_url.empty()
        && !entry.model.empty();
}

enum class FileScanOptions {
    None        = 0,
    Files       = 1 << 0,   // 0001
    Directories = 1 << 1,   // 0010
    HiddenFiles = 1 << 2,   // 0100
    Recursive   = 1 << 3    // 1000
};

inline bool has_flag(FileScanOptions value, FileScanOptions flag) {
    return (static_cast<int>(value) & static_cast<int>(flag)) != 0;
}

inline FileScanOptions operator|(FileScanOptions a, FileScanOptions b) {
    return static_cast<FileScanOptions>(static_cast<int>(a) | static_cast<int>(b));
}

inline FileScanOptions operator&(FileScanOptions a, FileScanOptions b) {
    return static_cast<FileScanOptions>(static_cast<int>(a) & static_cast<int>(b));
}

inline FileScanOptions operator~(FileScanOptions a) {
    return static_cast<FileScanOptions>(~static_cast<int>(a));
}

struct cudaDeviceProp {
    size_t totalGlobalMem;
};

#endif
