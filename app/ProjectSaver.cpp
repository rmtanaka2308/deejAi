#include "ProjectSaver.h"

#include "PathUtils.h"

#include <utility>

namespace deejai
{
namespace
{
// What the person reads. The text of the storage is for whoever writes code, except for the folder in use.
std::string explain(const StorageError &error)
{
    switch (error.code)
    {
    case StorageErrorCode::TargetNotEmpty:
    case StorageErrorCode::DestinationInsideSource:
        return "Esta pasta já tem arquivos. Escolha outro nome ou outro lugar.";
    case StorageErrorCode::ProjectInUse:
        return error.message;
    case StorageErrorCode::ProjectChangedOnDisk:
        return "O arquivo deste projeto foi mudado por outro programa ou em outro computador. Para não apagar essa "
               "mudança, nada foi salvo. Use Salvar como… para guardar a sua versão em outra pasta.";
    case StorageErrorCode::OperationPending:
        return "O projeto ainda está sendo salvo. Espere terminar.";
    default:
        return "Não deu para salvar nesta pasta. Confira se há espaço no disco e se você pode gravar nela, ou escolha "
               "outro lugar.";
    }
}
} // namespace

ProjectSaver::ProjectSaver(ProjectSession &session, ChooseFolder chooseFolder, std::function<void()> changed)
    : session_(session), chooseFolder_(std::move(chooseFolder)), changed_(std::move(changed))
{
}

ProjectControl::State ProjectSaver::state() const
{
    State now;
    if (const auto &folder = session_.projectDirectory())
    {
        now.name = storage::pathToUtf8(folder->filename());
        now.unsaved = session_.hasUnsavedChanges();
    }
    else
        now.unsaved = session_.bus().revision() > 0;
    now.saving = saving_;
    return now;
}

void ProjectSaver::save(Answer done)
{
    if (!session_.projectDirectory())
        saveAs(std::move(done));
    else if (auto finish = start(done))
        session_.saveProjectAsync(std::move(finish));
}

void ProjectSaver::saveAs(Answer done)
{
    // The page still answers to clicks behind the window of the system. One window is enough.
    if (choosing_)
        return done({Saved::Outcome::GaveUp, {}});
    if (saving_)
        return refuse(done);
    choosing_ = true;
    chooseFolder_(state().name.value_or("Minha mixagem"),
                  [this, alive = std::weak_ptr(alive_), done = std::move(done)](const auto &folder) {
                      if (alive.expired())
                          return;
                      choosing_ = false;
                      if (!folder)
                          done({Saved::Outcome::GaveUp, {}});
                      else if (auto finish = start(done))
                          session_.saveProjectAsAsync(*folder, std::move(finish));
                  });
}

void ProjectSaver::answerQuestion(Choice, Answer done)
{
    done({Saved::Outcome::GaveUp, {}});
}

void ProjectSaver::leave(std::function<void()> go)
{
    go();
}

ProjectSession::OperationCallback ProjectSaver::start(const Answer &done)
{
    if (saving_)
    {
        refuse(done);
        return {};
    }
    saving_ = true;
    return [this, alive = std::weak_ptr(alive_), done](const OperationResult &result) {
        if (alive.expired())
            return;
        saving_ = false;
        if (result)
            done({});
        else
            done({Saved::Outcome::Failed, explain(result.error.value_or(StorageError{}))});
    };
}

void ProjectSaver::refuse(const Answer &done)
{
    done({Saved::Outcome::Failed, explain({StorageErrorCode::OperationPending, {}, {}})});
}

void ProjectSaver::update()
{
    session_.pollAutosave();
    if (auto now = state(); now != told_)
    {
        told_ = std::move(now);
        changed_();
    }
}
} // namespace deejai
