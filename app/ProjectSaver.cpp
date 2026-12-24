#include "ProjectSaver.h"

#include <utility>

// Not written yet: the acceptance tests come first.
namespace deejai
{
ProjectSaver::ProjectSaver(ProjectSession &session, ChooseFolder chooseFolder, std::function<void()> changed)
    : session_(session), chooseFolder_(std::move(chooseFolder)), changed_(std::move(changed))
{
}

ProjectControl::State ProjectSaver::state() const
{
    return {};
}

void ProjectSaver::save(Answer done)
{
    done({Saved::Outcome::Failed, "Ainda não dá para salvar."});
}

void ProjectSaver::saveAs(Answer done)
{
    done({Saved::Outcome::Failed, "Ainda não dá para salvar."});
}

void ProjectSaver::update()
{
}
} // namespace deejai
