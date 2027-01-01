#pragma once

#include "CategoryLanguage.hpp"
#include "FilenameWordLimits.hpp"
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

class ILLMClient;
class QImage;

/** @brief Failure reason for a document without extractable text; reasons that are always retryable start with it. */
inline constexpr std::string_view kNoExtractableTextReason = "No extractable text";
/** @brief Failure reason when the page reader found nothing; retryable with another reader. */
inline constexpr std::string_view kNoReadableTextReason = "No readable text found on the scanned pages";
/** @brief Start of the failure reason when the page reader refused a page; retryable with another reader. */
inline constexpr std::string_view kPagesRejectedReason = "The image model could not read the scanned pages";
/** @brief Start of the failure reason when the text model refused the pages' text; retryable with another text model. */
inline constexpr std::string_view kSummaryRejectedReason = "The text model could not summarize the scanned pages";

inline constexpr std::size_t kDefaultDocumentAnalyzerMaxCharacters = 8000;
inline constexpr std::size_t kDefaultDocumentAnalyzerMaxFilenameWords = kDefaultFilenameWords;
inline constexpr std::size_t kDefaultDocumentAnalyzerMaxFilenameLength = 50;
inline constexpr int kDefaultDocumentAnalyzerMaxTokens = 256;

struct DocumentAnalysisResult {
    /**
     * @brief Short summary extracted from the document text.
     */
    std::string summary;
    /**
     * @brief Suggested filename based on the analyzed content (including extension).
     */
    std::string suggested_name;
    /** @brief Language the model wrote the name in; empty means English or unknown. */
    std::string name_language;
    /** @brief Completion attempts, including intermediate summaries and budget rejections. */
    std::size_t summary_requests{0};
    /** @brief Number of source chunks summarized (one for an unsplit document). */
    std::size_t summarized_chunks{0};
    /** @brief True when bounded extractive evidence was needed instead of a model summary. */
    bool used_extractive_fallback{false};
};

/**
 * @brief Extracts document text and produces LLM-based summaries and rename suggestions.
 */
class DocumentTextAnalyzer {
public:
    /**
     * @brief Tuning knobs for document excerpting and filename cleanup.
     */
    struct Settings {
        /**
         * @brief Maximum useful UTF-8 text bytes to extract and summarize across all chunks.
         */
        size_t max_characters = kDefaultDocumentAnalyzerMaxCharacters;
        /**
         * @brief Maximum number of words to keep in the suggested filename.
         */
        size_t max_filename_words = kDefaultDocumentAnalyzerMaxFilenameWords;
        /**
         * @brief Maximum length of the suggested filename stem.
         */
        size_t max_filename_length = kDefaultDocumentAnalyzerMaxFilenameLength;
        /**
         * @brief Language the model is asked to write the filename in.
         */
        CategoryLanguage filename_language = CategoryLanguage::English;
        /**
         * @brief Maximum number of tokens to generate for the response.
         */
        int max_tokens = kDefaultDocumentAnalyzerMaxTokens;
        /** @brief Optional cooperative cancellation check between extraction/chunk steps. */
        std::function<bool()> should_stop;
        /**
         * @brief Optional reader for scanned PDF pages; empty disables transcription.
         *
         * Receives a rendered page, its 1-based number and the page count, and returns the page text.
         */
        std::function<std::string(const QImage& page, int number, int total)> transcribe_page;
    };

    /**
     * @brief Construct with default settings.
     */
    DocumentTextAnalyzer();
    /**
     * @brief Construct with custom settings.
     */
    explicit DocumentTextAnalyzer(Settings settings);

    /**
     * @brief Analyze the document and return a summary + suggested filename.
     * @param document_path Path to the document to analyze.
     * @param llm LLM client used to generate the summary and filename.
     * @return Analysis result containing summary and suggested filename.
     */
    DocumentAnalysisResult analyze(const std::filesystem::path& document_path,
                                   ILLMClient& llm) const;

    /**
     * @brief Returns true if the file extension is supported for document analysis.
     * @param path Document path to inspect.
     * @return True when the document extension is supported.
     */
    static bool is_supported_document(const std::filesystem::path& path);
    /**
     * @brief Attempts to read a creation date from supported document metadata.
     * @param path Document path to inspect.
     * @return Creation date formatted as YYYY-MM when available.
     */
    static std::optional<std::string> extract_creation_date(const std::filesystem::path& path);
    /** @brief Returns true for a PDF in a build that can render its pages. */
    static bool can_transcribe(const std::filesystem::path& path);
    /** @brief Returns true for a PDF without embedded text whose pages this build can render. */
    bool is_scan(const std::filesystem::path& path) const;
    /**
     * @brief Text to record for a failed scan, naming the model whose settings decide about a retry.
     * @param reason Failure reason.
     * @param reader_id Identity of the page reader and its settings; empty when there was none.
     * @param text_model_id Identity of the text model and its settings.
     */
    static std::string scan_failure_record(const std::string& reason, const std::string& reader_id,
                                           const std::string& text_model_id = {});
    /**
     * @brief Returns true if a recorded failure may succeed with the current page reader.
     *
     * Unread scans and temporary failures always qualify. Pages that were refused or had no
     * readable text qualify only when the recorded reader differs from the current one, and
     * text that was refused only when the recorded text model differs.
     * @param path Document that failed.
     * @param record Recorded failure, from scan_failure_record().
     * @param reader_id Identity of the current page reader; empty when there is none.
     * @param text_model_id Identity of the current text model and its settings.
     */
    static bool can_retry_by_transcription(const std::filesystem::path& path, const std::string& record,
                                           const std::string& reader_id, const std::string& text_model_id = {});

private:
    std::string extract_text(const std::filesystem::path& path) const;
    std::string transcribe_scanned_pdf(const std::filesystem::path& path) const;
    std::string build_prompt(const std::string& excerpt,
                             const std::string& file_name, bool merging = false) const;
    std::string sanitize_filename(const std::string& value,
                                  size_t max_words,
                                  size_t max_length) const;

    static std::string normalize_filename(const std::string& base,
                                          const std::filesystem::path& original_path);
    static std::string trim(std::string value);
    static std::string slugify(const std::string& value);

    Settings settings_;
};
