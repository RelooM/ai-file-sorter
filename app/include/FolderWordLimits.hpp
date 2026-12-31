#pragma once

#include <algorithm>

inline constexpr int kNoFolderWordLimit = 0;
inline constexpr int kMaximumFolderWords = 5;

/**
 * @brief Constrains a new-folder word limit to the supported range.
 * @param words Requested maximum word count.
 * @return Zero (no limit) or a maximum between one and five words.
 */
inline constexpr int clamp_folder_words(int words)
{
    return std::clamp(words, kNoFolderWordLimit, kMaximumFolderWords);
}

/** @brief Word limits for new category and subcategory names; zero means unlimited or exempt. */
struct FolderWordLimits {
    int category{kNoFolderWordLimit};
    int subcategory{kNoFolderWordLimit};
};
