#pragma once

#include <QString>
#include <QStringList>

#include <cstddef>
#include <filesystem>
#include <string>

/** @brief Shared filename rules for local and HTTP image analyzers. */
namespace ImageFilenamePolicy {
inline constexpr size_t kMaxFilenameLength = 50;
/** @brief Maximum UTF-16 length of a stem written directly in the category language. */
inline constexpr size_t kMaxLocalizedFilenameLength = 74;

/**
 * @brief Split text of any script into lowercase words.
 * @param value NFC-normalized text.
 * @return Words of letters and numbers with their combining marks; joiners are dropped.
 */
QStringList localized_words(const QString& value);

/**
 * @brief Clean a filename the model wrote in the category language.
 *
 * Unlike sanitize_filename() this keeps every word: English stopwords and
 * repeats can be meaningful in other languages.
 * @param value Model response.
 * @param max_words Maximum number of words.
 * @param original Source file, whose extension is removed if the model repeated it.
 * @return Lowercase underscore-separated stem, or empty if no usable words remain.
 */
std::string sanitize_localized_filename(const std::string& value, size_t max_words,
                                        const std::filesystem::path& original);

/**
 * @brief Whether Windows reserves this filename stem for a device, such as "con" or "com1".
 */
bool is_reserved_device_name(const std::string& stem);

/**
 * @brief Convert model output to a safe Unicode filename stem.
 * @param value Model response or fallback description.
 * @param max_words Maximum number of distinct meaningful words.
 * @param max_length Maximum stem length in UTF-16 code units.
 * @return Lowercase underscore-separated stem, or empty if no usable words remain.
 */
std::string sanitize_filename(const std::string& value, size_t max_words,
                              size_t max_length = kMaxFilenameLength);

/**
 * @brief Convert an original filename stem to a fallback slug.
 * @param value Original stem.
 * @return Safe nonempty slug.
 */
std::string slugify(const std::string& value);

/**
 * @brief Append the original extension to a suggested stem.
 * @param base Suggested stem.
 * @param original_path Original image path.
 * @return Suggested filename preserving the original extension.
 */
std::string normalize_filename(const std::string& base, const std::filesystem::path& original_path);
} // namespace ImageFilenamePolicy
