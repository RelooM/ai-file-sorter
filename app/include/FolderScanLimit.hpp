#pragma once

#include <algorithm>

inline constexpr int kMinimumScannedFolders = 100;
inline constexpr int kDefaultScannedFolders = 5000;
inline constexpr int kMaximumScannedFolders = 20000;

/**
 * @brief Constrains the number of destination folders read for existing-folder sorting.
 * @param folders Requested limit.
 * @return A limit within the supported range.
 */
inline constexpr int clamp_scanned_folders(int folders)
{
    return std::clamp(folders, kMinimumScannedFolders, kMaximumScannedFolders);
}
