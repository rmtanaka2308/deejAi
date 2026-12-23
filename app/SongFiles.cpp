#include "SongFiles.h"

#include <utility>

// Not written yet: the acceptance tests come first.
namespace deejai
{
FoundSongs findSongs(const std::vector<juce::File> &, std::size_t, const std::function<bool()> &)
{
    return {};
}

SongFiles::SongFiles(juce::Component &target) : SongFiles(target, System{})
{
}

SongFiles::SongFiles(juce::Component &target, System replaced) : page(&target), system(std::move(replaced))
{
}

SongFiles::~SongFiles() = default;

void SongFiles::chooseFiles(std::size_t, Answer)
{
}

void SongFiles::chooseFolder(std::size_t, Answer)
{
}

void SongFiles::dragEntered(std::size_t, Answer)
{
}
} // namespace deejai
