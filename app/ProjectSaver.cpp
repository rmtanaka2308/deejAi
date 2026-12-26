#include "ProjectSaver.h"

#include "PathUtils.h"

#include <algorithm>
#include <memory>
#include <set>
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

std::string explainOpening(const StorageError &error)
{
    switch (error.code)
    {
    case StorageErrorCode::InvalidPath:
        return "Esta pasta não tem um projeto do deejAi.";
    case StorageErrorCode::UnsupportedFormatVersion:
        return "Este projeto é de uma versão mais nova. Atualize o deejAi.";
    case StorageErrorCode::AlreadyOpen:
        return "Este projeto já está aberto.";
    case StorageErrorCode::ProjectInUse:
        return "Este projeto está aberto em outra janela do deejAi.";
    case StorageErrorCode::IoError:
    case StorageErrorCode::BusyOrLocked:
        return "Não deu para ler esta pasta.";
    // Nothing is wrong with the folder. The session was busy with the open project.
    case StorageErrorCode::OperationPending:
    case StorageErrorCode::ReentrancyNotAllowed:
    case StorageErrorCode::SessionChanged:
        return "Não deu para abrir este projeto. Tente de novo.";
    default:
        return "O arquivo deste projeto está estragado.";
    }
}

std::string stem(const std::string &fileName)
{
    return storage::pathToUtf8(storage::utf8ToPath(fileName).stem());
}

// As the Sala shows it. The file in the project has an id for a name, so that one comes last.
std::string nameOf(const MediaItem &song, const std::vector<QueueEntry> &queue)
{
    if (!song.title.empty())
        return song.title;
    const auto entry = std::ranges::find(queue, song.id, &QueueEntry::mediaId);
    return stem(entry == queue.end() ? song.path : entry->fileName);
}

// The same for every cause, because the next steps are the same.
constexpr auto copyProblem = "A cópia automática falhou. Confira se há espaço no disco e se a pasta do projeto ainda "
                             "está no lugar, ou use Salvar como… para guardar o projeto em outra pasta.";
constexpr auto tooLong = "O caminho desta pasta é longo demais. Escolha um lugar mais curto.";
constexpr auto tooLongToOpen = "O caminho desta pasta é longo demais. Mova a pasta para um lugar mais curto.";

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
    session_.setAutosaveCallback([this, alive = std::weak_ptr(alive_)](const AutosaveEvent &copy) {
        // A save may have finished just before this copy, and then nothing is at risk.
        if (!alive.expired())
            copyFailed_ = !copy.ok && session_.hasUnsavedChanges();
    });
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
    // The session forgets the error when another project takes the place of this one, even if a copy of the old one
    // only fails later.
    if (copyFailed_ && session_.lastAutosaveError())
        now.copyProblem = copyProblem;
    now.missing = missing_;
    now.allMissing = allMissing_;
    return now;
}

void ProjectSaver::findMissing()
{
    dismissMissing();
    const auto &lost = session_.missingMedia();
    if (lost.empty())
        return;
    const auto project = session_.bus().snapshot();
    // A song that the person took out leaves its media in the project, and nobody hears that one.
    std::set<Id> used;
    for (const auto &entry : project.queue)
        if (entry.mediaId)
            used.insert(*entry.mediaId);
    for (const auto &track : project.tracks)
        for (const auto &clip : track.clips)
            used.insert(clip.mediaId);
    for (const auto &song : project.media)
        if (used.contains(song.id) && std::ranges::find(lost, song.id, &MissingMedia::mediaId) != lost.end())
            missing_.push_back(nameOf(song, project.queue));
    allMissing_ = !missing_.empty() && missing_.size() == used.size();
}

void ProjectSaver::dismissMissing()
{
    missing_.clear();
    allMissing_ = false;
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
    // The person already decided what to do with this project.
    if (replacing_)
        return done({Saved::Outcome::GaveUp, {}});
    if (!session_.projectDirectory())
        saveAs(std::move(done));
    else if (auto finish = start(done))
        session_.saveProjectAsync(std::move(finish));
}

void ProjectSaver::saveAs(Answer done)
{
    // The page still answers to clicks behind the window of the system. One window is enough.
    if (choosing_ || replacing_)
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
    if (choice == Choice::Cancel)
    {
        done({Saved::Outcome::GaveUp, {}});
        return stay();
    }
    done({});
    stay_ = {};
    std::exchange(go_, {})();
}

bool ProjectSaver::isBusy() const
{
    return choosing_ || changing_ || go_;
}

void ProjectSaver::newProject(Answer done)
{
    if (isBusy())
        return done({Saved::Outcome::GaveUp, {}});
    changing_ = true;
    changeTo([this] { return session_.startNewProject(); }, std::move(done));
}

void ProjectSaver::openProject(Answer done)
{
    if (isBusy())
        return done({Saved::Outcome::GaveUp, {}});
    choosing_ = changing_ = true;
    change_.chooseProject([this, alive = std::weak_ptr(alive_), done = std::move(done)](const auto &folder) {
        if (alive.expired())
            return;
        choosing_ = false;
        // Closing the app takes the place of this.
        if (!folder || go_)
        {
            changing_ = false;
            done({Saved::Outcome::GaveUp, {}});
            return settle();
        }
        session_.loadProjectAsync(*folder, [this, alive, folder = *folder, done](const auto &loaded) {
            if (alive.expired())
                return;
            const auto refuse = [&](const std::string &message) {
                changing_ = false;
                done({Saved::Outcome::Failed, message});
            };
            if (loaded.error)
                return refuse(explainOpening(*loaded.error));
            if (!fits(folder, ProjectSession::snapshotOf(*loaded.project)))
                return refuse(tooLongToOpen);
            changeTo([this, project = loaded.project] { return session_.replaceProject(*project); }, done);
        });
    });
}

// Nothing is offered yet (#241).
bool ProjectSaver::answerOffer(const std::string &, Version)
{
    return false;
}

void ProjectSaver::changeTo(std::function<OperationResult()> next, Answer done)
{
    const auto stayed = [this, done] {
        changing_ = false;
        done({Saved::Outcome::GaveUp, {}});
    };
    if (go_)
        return stayed();
    leave(
        [this, next = std::move(next), done] {
            replacing_ = true;
            const auto result = std::make_shared<OperationResult>();
            change_.replace(
                [this, next, result] {
                    *result = next();
                    if (*result)
                        findMissing();
                },
                [this, alive = std::weak_ptr(alive_), result, done] {
                    if (alive.expired())
                        return;
                    changing_ = replacing_ = false;
                    if (*result)
                        done({});
                    else
                        done({Saved::Outcome::Failed, explainOpening(*result->error)});
                    settle();
                });
        },
        stayed);
}

void ProjectSaver::saveEverything(Answer done)
{
    save([this, done = std::move(done)](const Saved &saved) {
        if (saved.outcome == Saved::Outcome::Done && state().unsaved)
            return saveEverything(done);
        // The person stays, to read why or to choose again.
        if (saved.outcome != Saved::Outcome::Done)
            stay();
        done(saved);
    });
}

void ProjectSaver::leave(std::function<void()> go, std::function<void()> stayed)
{
    stay();
    go_ = std::move(go);
    stay_ = std::move(stayed);
    settle();
}

void ProjectSaver::stay()
{
    go_ = {};
    if (const auto stayed = std::exchange(stay_, {}))
        stayed();
}

void ProjectSaver::settle()
{
    if (!go_ || choosing_ || saving_ || replacing_)
        return;
    asking_ = state().unsaved;
    if (asking_)
        return;
    stay_ = {};
    // The last thing here, because it may take this object along.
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
        {
            copyFailed_ = false;
            done({});
        }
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
