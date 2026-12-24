#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace deejai
{
// Where the files of the open project are. The folder changes when the person saves the project somewhere else, and all
// the copies of this object follow it. Message thread only.
class ProjectFolder
{
  public:
    ProjectFolder() = default;
    // Not explicit: a folder that never changes is just a path.
    ProjectFolder(std::filesystem::path directory);

    // Where new files go.
    const std::filesystem::path &directory() const noexcept;
    // Where a file of the project is, by its path in the model. The answer stays the same while the file is there, even
    // after the project moves, because a song that changes files while it plays is cut for a moment.
    std::filesystem::path find(const std::string &path) const;

    // The folders where the project was before stay as they are, and find() still looks in them.
    void moveTo(std::filesystem::path directory);

  private:
    struct Places;
    std::shared_ptr<Places> places_;
};
} // namespace deejai
