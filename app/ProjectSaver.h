#pragma once

#include "ProjectControl.h"
#include "ProjectSession.h"

#include <filesystem>
#include <functional>
#include <optional>

namespace deejai
{
// Saves the open project where the person wants it, and makes the automatic copies (RF-01, RNF-07). Message thread
// only. The session must outlive it, and the answers still due are dropped when it goes.
class ProjectSaver final : public ProjectControl
{
  public:
    // Asks the person for the name and the place of the project, in one path, and calls back once on the message
    // thread. Nullopt says that they gave up. The first argument is the name to suggest, in UTF-8.
    using ChooseFolder =
        std::function<void(const std::string &, std::function<void(std::optional<std::filesystem::path>)>)>;

    // `changed` says that state() is different. Only update() calls it, never the call that caused the change.
    ProjectSaver(ProjectSession &session, ChooseFolder chooseFolder, std::function<void()> changed);

    State state() const override;
    void save(Answer done) override;
    void saveAs(Answer done) override;

    // Notices what changed, and makes the automatic copy when its time comes. Call it a few times per second.
    void update();

  private:
    ProjectSession &session_;
    const ChooseFolder chooseFolder_;
    const std::function<void()> changed_;
};
} // namespace deejai
