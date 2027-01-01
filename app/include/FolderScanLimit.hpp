#pragma once

#include <algorithm>

inline constexpr int kMinimumScannedFolders = 100;
inline constexpr int kDefaultScannedFolders = 5000;
inline constexpr int kMaximumScannedFolders = 20000;

inline constexpr int kMinimumFoldersPerRequest = 16;
inline constexpr int kDefaultFoldersPerRequest = 128;
inline constexpr int kMaximumFoldersPerRequest = kMaximumScannedFolders;

/**
 * @brief Constrains the number of destination folders read for existing-folder sorting.
 * @param folders Requested limit.
 * @return A limit within the supported range.
 */
inline constexpr int clamp_scanned_folders(int folders)
{
    return std::clamp(folders, kMinimumScannedFolders, kMaximumScannedFolders);
}

/**
 * @brief Constrains how many existing folders are compared in one model request.
 * @param folders Requested group size.
 * @return A group size within the supported range.
 */
inline constexpr int clamp_folders_per_request(int folders)
{
    return std::clamp(folders, kMinimumFoldersPerRequest, kMaximumFoldersPerRequest);
}
