#include "ProjectSaver.h"

#include "PathUtils.h"

#include <algorithm>
#include <string_view>
#include <system_error>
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

constexpr auto tooLong = "O caminho desta pasta é longo demais. Escolha um lugar mais curto.";

#if defined(_WIN32)
// The longest path that a project makes in its folder: a song at another speed, named in media/StretchCache.cpp. The
// number at the end is only there when that name is taken. The [longPath] tests fail when the two no longer match.
constexpr std::string_view longestFile = "/cache/velocidade/deejai-stretch-00000000000000000000000000000000-"
                                         "00000000000000000000000000000000-99.wav";

// Whether all that the project makes in this folder can be played. The storage goes beyond what Windows takes in an
// ordinary path, but the sound engine does not, and the songs would be silent (#218).
bool fits(const std::filesystem::path &folder, const ProjectSnapshot &project)
{
    constexpr std::size_t longestPath = 259; // MAX_PATH without the zero at the end. In UTF-16 units, as in native().
    auto longest = longestFile.size();
    // The app gives short names to the songs, but another program may have given longer ones.
    for (const auto &song : project.media)
        if (!storage::isStoredPathAbsolute(song.path))
            longest = std::max(longest, 1 + storage::utf8ToPath(song.path).native().size());
    std::error_code error; // The storage says what is wrong with a folder that has no absolute path.
    const auto whole = storage::resolveAbsolutePath(folder, error);
    return !whole || whole->native().size() + longest <= longestPath;
}
#else
bool fits(const std::filesystem::path &, const ProjectSnapshot &)
{
    return true;
}
#endif
} // namespace

ProjectSaver::ProjectSaver(ProjectSession &session, ChooseFolder chooseFolder, std::function<void()> changed,
                           Change change)
    : session_(session), chooseFolder_(std::move(chooseFolder)), changed_(std::move(changed)),
      change_(std::move(change))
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
        now.unsaved = hasSongs();
    now.saving = saving_;
    now.asking = asking_;
    return now;
}

bool ProjectSaver::hasSongs() const
{
    // Every edit changes the revision, and so do undo and redo.
    if (const auto revision = session_.bus().revision(); songsAt_ != revision)
    {
        const auto project = session_.bus().snapshot();
        hasSongs_ = !project.media.empty() || !project.tracks.empty() || !project.queue.empty();
        songsAt_ = revision;
    }
    return hasSongs_;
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
                      {
                          done({Saved::Outcome::GaveUp, {}});
                          settle();
                      }
                      else if (!fits(*folder, session_.bus().snapshot()))
                      {
                          done({Saved::Outcome::Failed, tooLong});
                          settle();
                      }
                      else if (auto finish = start(done))
                          session_.saveProjectAsAsync(*folder, std::move(finish));
                  });
}

void ProjectSaver::answerQuestion(Choice choice, Answer done)
{
    if (!std::exchange(asking_, false))
        return done({Saved::Outcome::GaveUp, {}});
    if (choice == Choice::Save)
        return saveEverything(std::move(done));
    const auto go = std::exchange(go_, {});
    if (choice == Choice::Cancel)
        return done({Saved::Outcome::GaveUp, {}});
    done({});
    go();
}

// To do (#117).
void ProjectSaver::newProject(Answer done)
{
    done({Saved::Outcome::Failed, "Ainda não dá para trocar de projeto."});
}

void ProjectSaver::openProject(Answer done)
{
    done({Saved::Outcome::Failed, "Ainda não dá para trocar de projeto."});
}

void ProjectSaver::saveEverything(Answer done)
{
    save([this, done = std::move(done)](const Saved &saved) {
        if (saved.outcome == Saved::Outcome::Done && state().unsaved)
            return saveEverything(done);
        // The person stays, to read why or to choose again.
        if (saved.outcome != Saved::Outcome::Done)
            go_ = {};
        done(saved);
    });
}

void ProjectSaver::leave(std::function<void()> go)
{
    go_ = std::move(go);
    settle();
}

void ProjectSaver::settle()
{
    if (!go_ || choosing_ || saving_)
        return;
    asking_ = state().unsaved;
    // The last thing here, because it may take this object along.
    if (!asking_)
        std::exchange(go_, {})();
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
        settle();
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
