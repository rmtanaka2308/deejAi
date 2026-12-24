#include "ProjectFolder.h"

#include <system_error>
#include <utility>

namespace deejai
{
ProjectFolder::ProjectFolder() : places_(std::make_shared<std::vector<std::filesystem::path>>())
{
}

ProjectFolder::ProjectFolder(std::filesystem::path directory) : ProjectFolder()
{
    moveTo(std::move(directory));
}

const std::filesystem::path &ProjectFolder::directory() const noexcept
{
    static const std::filesystem::path nowhere;
    return places_->empty() ? nowhere : places_->back();
}

std::filesystem::path ProjectFolder::find(const std::string &path) const
{
    const std::filesystem::path name(std::u8string(path.begin(), path.end()));
    // From the oldest, so a new folder never changes the answer for a file that was already there. The last one needs
    // no look at the disk: whatever is nowhere else is there, or is missing.
    for (std::size_t i = 0; i + 1 < places_->size(); ++i)
        if (std::error_code error; std::filesystem::is_regular_file((*places_)[i] / name, error))
            return (*places_)[i] / name;
    return directory() / name;
}

const std::vector<std::filesystem::path> &ProjectFolder::places() const noexcept
{
    return *places_;
}

void ProjectFolder::moveTo(std::filesystem::path directory)
{
    places_->push_back(std::move(directory));
}
} // namespace deejai
