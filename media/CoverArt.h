#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace deejai::media
{
struct CoverArt
{
    std::vector<std::byte> bytes;
    std::string mimeType;
};

// Reads the first embedded cover image (attached picture) from an audio or video container.
// Returns std::nullopt on missing art, unsupported format, excessive size, or I/O error. Never throws.
std::optional<CoverArt> readCoverArt(const std::filesystem::path &path);

// Reads a previously extracted cover image file (JPEG, PNG, or WebP). Returns std::nullopt on any error. Never throws.
std::optional<CoverArt> readCoverArtFile(const std::filesystem::path &path);
} // namespace deejai::media
