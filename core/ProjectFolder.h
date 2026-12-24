#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace deejai
{
// Where the files of the open project are. The folder changes when the person saves the project somewhere else, and all
// the copies of this object follow it. Message thread only.
class ProjectFolder
{
  public:
    // Nowhere, until moveTo().
    ProjectFolder();
    // Not explicit: a folder that never changes is just a path.
    ProjectFolder(std::filesystem::path directory);

    // Where new files go. Empty while the project is nowhere.
    const std::filesystem::path &directory() const noexcept;
    // Where a file of the project is, by its path in the model. The answer stays the same while the file is there, even
    // after the project moves, because a song that changes files while it plays is cut for a moment.
    std::filesystem::path find(const std::string &path) const;
    // Every folder where the project was, from the first to the one of now.
    const std::vector<std::filesystem::path> &places() const noexcept;

    // The folders where the project was before stay as they are, and find() still looks in them.
    void moveTo(std::filesystem::path directory);

  private:
    std::shared_ptr<std::vector<std::filesystem::path>> places_;
};
} // namespace deejai
