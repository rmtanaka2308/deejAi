#include "ProjectFolder.h"

#include <utility>

// Not written yet: the acceptance tests come first. For now the project never moves.
namespace deejai
{
struct ProjectFolder::Places
{
    std::filesystem::path directory;
};

ProjectFolder::ProjectFolder(std::filesystem::path directory)
    : places_(std::make_shared<Places>(Places{std::move(directory)}))
{
}

const std::filesystem::path &ProjectFolder::directory() const noexcept
{
    static const std::filesystem::path none;
    return places_ ? places_->directory : none;
}

std::filesystem::path ProjectFolder::find(const std::string &path) const
{
    return directory() / std::u8string(path.begin(), path.end());
}

void ProjectFolder::moveTo(std::filesystem::path)
{
}
} // namespace deejai
