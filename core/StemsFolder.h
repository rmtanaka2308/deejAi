#pragma once

#include "SampleRange.h"

#include <cstddef>
#include <optional>
#include <regex>
#include <string>

namespace deejai
{
// What a folder in the stems/ of a project has of a song.
struct StemsFolder
{
    std::optional<SampleRange> part; // Nothing for the whole song.
};

// The name of such a folder is the one of the song and, for a part of it, -<startSample>-<endSample>. One more number,
// from 2 on, is only there when an old folder cannot be deleted and holds the name. Empty for any other name, even one
// that looks like these, such as with a date at the end, because the person may keep folders of their own there.
inline std::optional<StemsFolder> readStemsFolderName(const std::string &name, const std::string &song)
{
    // Longer samples would not fit, and no song has so many. The last number never gets near a thousand.
    static const std::regex numbers("(?:-(0|[1-9][0-9]{0,17})-([1-9][0-9]{0,17}))?(?:-(?:[2-9]|[1-9][0-9]{1,2}))?");
    std::smatch found;
    if (!name.starts_with(song) ||
        !std::regex_match(name.begin() + static_cast<std::ptrdiff_t>(song.size()), name.end(), found, numbers))
        return {};
    if (!found[1].matched)
        return StemsFolder{};
    const SampleRange part{std::stoll(found[1]), std::stoll(found[2])};
    return part.length() > 0 ? std::optional(StemsFolder{part}) : std::nullopt;
}
} // namespace deejai
