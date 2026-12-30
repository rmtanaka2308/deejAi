#include "ProjectSaver.h"

#include "PathUtils.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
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
    case StorageErrorCode::UnfinishedSave:
        return "Esta mixagem não terminou de ser salva: falta o arquivo que guarda os nomes e a ordem das músicas. "
               "Abra a mixagem original e salve de novo em outra pasta. Se o deejAi fechou no meio, abra o programa de "
               "novo e aceite recuperar a mixagem.";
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

// In ISO 8601 and UTC, down to the second. The two clocks are compared now, because not every compiler converts them.
std::string timeOf(std::filesystem::file_time_type written)
{
    using namespace std::chrono;
    const auto age = std::filesystem::file_time_type::clock::now() - written;
    const auto time = floor<seconds>(system_clock::now() - duration_cast<system_clock::duration>(age));
    const auto day = floor<days>(time);
    const year_month_day date(day);
    const hh_mm_ss clock(time - day);
    char text[40];
    std::snprintf(text, sizeof(text), "%04d-%02u-%02uT%02d:%02d:%02dZ", int(date.year()), unsigned(date.month()),
                  unsigned(date.day()), int(clock.hours().count()), int(clock.minutes().count()),
                  int(clock.seconds().count()));
    return text;
}

// Parses `autosave-YYYYMMDD-HHMMSS-mmm.json` into ISO 8601 UTC (`YYYY-MM-DDTHH:MM:SSZ`) so the displayed time
// never relies solely on filesystem modification times. Falls back to `lastWriteTime` if needed.
std::string recoveryTimeOf(const BackupInfo &backup)
{
    if (storage::isAutosaveFileName(backup.fileName))
    {
        const auto &n = backup.fileName;
        return n.substr(9, 4) + "-" + n.substr(13, 2) + "-" + n.substr(15, 2) + "T" + n.substr(18, 2) + ":" +
               n.substr(20, 2) + ":" + n.substr(22, 2) + "Z";
    }
    return timeOf(backup.lastWriteTime);
}

// The same for every cause, because the next steps are the same.
constexpr auto copyProblem = "A cópia automática falhou. Confira se há espaço no disco e se a pasta do projeto ainda "
                             "está no lugar, ou use Salvar como… para guardar o projeto em outra pasta.";
constexpr auto tooLong = "O caminho desta pasta é longo demais. Escolha um lugar mais curto.";
constexpr auto tooLongToOpen = "O caminho desta pasta é longo demais. Mova a pasta para um lugar mais curto.";
constexpr auto recoveryFailed = "Não deu para recuperar esta mixagem. Ela continua guardada.";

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
    // One dialog at a time: "Salvar a mixagem?" takes precedence over any offer.
    if (!asking_)
        now.offer = offer_;
    return now;
}

void ProjectSaver::findMissing()
{
    missingIds_.clear();
    dismissedIds_.clear();
    for (const auto &item : session_.missingMedia())
        missingIds_.insert(item.mediaId);
    rebuildMissing();
}

void ProjectSaver::rebuildMissing()
{
    missing_.clear();
    allMissing_ = false;
    missingAt_ = session_.bus().revision();
    if (missingIds_.empty())
    {
        dismissedIds_.clear();
        return;
    }
    const auto project = session_.bus().snapshot();
    // A song that the person took out leaves its media in the project, and nobody hears that one.
    std::set<Id> used;
    for (const auto &entry : project.queue)
        if (entry.mediaId)
            used.insert(*entry.mediaId);
    for (const auto &track : project.tracks)
        for (const auto &clip : track.clips)
            used.insert(clip.mediaId);
    std::set<Id> active;
    for (const auto &id : missingIds_)
        if (used.contains(id))
            active.insert(id);
    // A song that returned or left the mix is no longer remembered as dismissed.
    std::erase_if(dismissedIds_, [&](const Id &id) { return !active.contains(id); });
    if (active.empty())
        return;
    const bool hasUndismissed = std::ranges::any_of(active, [&](const Id &id) { return !dismissedIds_.contains(id); });
    if (!hasUndismissed)
        return;
    dismissedIds_.clear();
    for (const auto &song : project.media)
        if (active.contains(song.id))
            missing_.push_back(nameOf(song, project.queue));
    allMissing_ = !missing_.empty() && missing_.size() == used.size();
}

void ProjectSaver::dismissMissing()
{
    dismissedIds_.insert(missingIds_.begin(), missingIds_.end());
    missing_.clear();
    allMissing_ = false;
}

void ProjectSaver::setEngineMissing(const std::vector<Id> &mediaIds)
{
    missingIds_.clear();
    missingIds_.insert(mediaIds.begin(), mediaIds.end());
    rebuildMissing();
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
    letGo([this, done] { changeTo([this] { return session_.startNewProject(); }, done); }, stayAfter(done));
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
            // Closing the app takes the place of this.
            if (go_)
                return stayAfter(done)();
            letGo([this, folder, project = loaded.project, done] { offer(folder, project, done); }, stayAfter(done));
        });
    });
}

void ProjectSaver::offer(const std::filesystem::path &folder, std::shared_ptr<ProjectSession::Loaded> project,
                         Answer done)
{
    const auto open = [this, project, done](OpenVersion version) {
        changeTo([this, project, version] { return session_.replaceProject(*project, version); }, done);
    };
    const auto &copy = ProjectSession::newerBackupOf(*project);
    const auto &saved = ProjectSession::savedLastWriteTimeOf(*project);
    if (!copy || !saved)
        return open(OpenVersion::Saved);
    offer_ = Offer{.id = generateId(),
                   .kind = Offer::Kind::Version,
                   .name = storage::pathToUtf8(folder.filename()),
                   .copiedAt = timeOf(copy->lastWriteTime),
                   .savedAt = timeOf(*saved)};
    recoverable_.clear();
    stay_ = stayAfter(done);
    choose_ = [this, folder, project, done, open, revision = session_.bus().revision()](OpenVersion version) {
        if (!fits(folder, ProjectSession::snapshotOf(*project, version)))
        {
            changing_ = false;
            return done({Saved::Outcome::Failed, tooLongToOpen});
        }
        // The person already said what to do with the open project, but not with what changed since then.
        if (session_.bus().revision() == revision && !saving_ && !choosing_)
            return open(version);
        letGo([open, version] { open(version); }, stayAfter(done));
    };
}

void ProjectSaver::checkRecovery(const std::filesystem::path &sessionsRoot, const std::filesystem::path &legacyRoot)
{
    if (asking_ || isBusy() || (offer_ && offer_->kind == Offer::Kind::Version))
        return;
    std::vector<storage::RecoverableMix> all;
    for (const auto &root : {sessionsRoot, legacyRoot})
    {
        if (root.empty())
            continue;
        auto found = storage::findRecoverableMixes(root);
        all.insert(all.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
    }
    // Newest first by UTC autosave filename timestamp, with directory path as deterministic tie-breaker.
    std::sort(all.begin(), all.end(), [](const storage::RecoverableMix &a, const storage::RecoverableMix &b) {
        if (a.newestBackup.fileName != b.newestBackup.fileName)
            return a.newestBackup.fileName > b.newestBackup.fileName;
        return storage::pathToUtf8(a.directory) > storage::pathToUtf8(b.directory);
    });
    all.erase(std::unique(all.begin(), all.end(),
                          [](const storage::RecoverableMix &a, const storage::RecoverableMix &b) {
                              return a.directory == b.directory;
                          }),
              all.end());
    recoverable_ = std::move(all);
    offerNextRecovery();
}

void ProjectSaver::offerNextRecovery()
{
    if (recoverable_.empty())
    {
        offer_.reset();
        return;
    }
    const auto &next = recoverable_.front();
    offer_ = Offer{.id = generateId(),
                   .kind = Offer::Kind::Recovery,
                   .songCount = next.songCount,
                   .copiedAt = recoveryTimeOf(next.newestBackup)};
}

bool ProjectSaver::answerOffer(const std::string &id, Version version, Answer done)
{
    if (asking_ || !offer_ || offer_->id != id)
        return false;

    if (offer_->kind == Offer::Kind::Version)
    {
        if (version != Version::Copy && version != Version::Saved && version != Version::Cancel)
            return false;
        if (version == Version::Cancel)
        {
            stay();
            if (done)
                done({});
            return true;
        }
        offer_.reset();
        stay_ = {};
        std::exchange(choose_, {})(version == Version::Copy ? OpenVersion::NewerBackup : OpenVersion::Saved);
        if (done)
            done({});
        return true;
    }

    // Recovery offer.
    if (version != Version::Recover && version != Version::Delete && version != Version::Later)
        return false;

    if (version == Version::Later)
    {
        offer_.reset();
        recoverable_.clear();
        if (done)
            done({});
        return true;
    }

    if (version == Version::Delete)
    {
        if (!recoverable_.empty())
        {
            const auto dir = recoverable_.front().directory;
            recoverable_.erase(recoverable_.begin());
            (void)storage::deleteRecoverableMix(dir);
        }
        offerNextRecovery();
        if (done)
            done({});
        return true;
    }

    // Recover.
    if (recoverable_.empty())
    {
        offer_.reset();
        if (done)
            done({Saved::Outcome::Failed, recoveryFailed});
        return true;
    }
    const auto dir = recoverable_.front().directory;
    offer_.reset();
    recoverable_.clear();

    auto runRecovery = [this, dir]() -> OperationResult {
        auto res = session_.recoverUnsavedMix(dir);
        if (res)
            return OperationResult::success();
        return OperationResult::failure(res.error.value_or(StorageError{}));
    };
    auto finish = [done = std::move(done)](const Saved &saved) {
        if (!done)
            return;
        if (saved.outcome == Saved::Outcome::Failed)
            done({Saved::Outcome::Failed, recoveryFailed});
        else
            done(saved);
    };
    if (change_.replace)
    {
        changing_ = true;
        changeTo(std::move(runRecovery), std::move(finish));
    }
    else
    {
        const auto res = runRecovery();
        if (res)
        {
            findMissing();
            finish({});
        }
        else
            finish({Saved::Outcome::Failed, recoveryFailed});
    }
    return true;
}

std::function<void()> ProjectSaver::stayAfter(Answer done)
{
    return [this, done = std::move(done)] {
        changing_ = false;
        done({Saved::Outcome::GaveUp, {}});
    };
}

void ProjectSaver::changeTo(std::function<OperationResult()> next, Answer done)
{
    replacing_ = true;
    const auto result = std::make_shared<OperationResult>();
    change_.replace(
        [this, next = std::move(next), result] {
            *result = next();
            if (*result)
                findMissing();
        },
        [this, alive = std::weak_ptr(alive_), result, done = std::move(done)] {
            if (alive.expired())
                return;
            changing_ = replacing_ = false;
            if (*result)
                done({});
            else
                done({Saved::Outcome::Failed, explainOpening(*result->error)});
            settle();
        });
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
    letGo(
        [this, go = std::move(go)] {
            session_.declineCopies();
            go();
        },
        std::move(stayed));
}

void ProjectSaver::letGo(std::function<void()> go, std::function<void()> stayed)
{
    go_ = std::move(go);
    auto previous = std::exchange(stay_, std::move(stayed));
    offer_.reset();
    choose_ = {};
    recoverable_.clear();
    if (previous)
    {
        const auto alive = std::weak_ptr(alive_);
        previous();
        if (alive.expired())
            return;
    }
    settle();
}

void ProjectSaver::stay()
{
    go_ = {};
    offer_.reset();
    choose_ = {};
    if (const auto stayed = std::exchange(stay_, {}))
        stayed();
}

void ProjectSaver::settle()
{
    if (!go_ || choosing_ || saving_ || replacing_)
        return;
    asking_ = state().unsaved;
    if (asking_)
    {
        // Flush a final unsaved copy when "Salvar a mixagem?" opens (e.g. Windows shutdown via WM_QUERYENDSESSION),
        // without blocking the message thread. If the user picks "Não salvar", declineCopies() clears it afterwards.
        (void)session_.flushUnsavedAutosave();
        return;
    }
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
    if (!missingIds_.empty() && session_.bus().revision() != missingAt_)
        rebuildMissing();
    if (auto now = state(); now != told_)
    {
        told_ = std::move(now);
        changed_();
    }
}
} // namespace deejai
