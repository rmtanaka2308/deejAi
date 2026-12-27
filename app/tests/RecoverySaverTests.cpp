#include "AtomicFile.h"
#include "Autosave.h"
#include "FolderLock.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "ProjectSaver.h"
#include "ProjectSession.h"
#include "SessionFolder.h"
#include "StorageTypes.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Acceptance tests for issue #236 (RNF-07) at the ProjectSaver level:
// Recuperar / Apagar / Agora nao, two lost mixes, double-click on Apagar,
// recovery failure preserving files, Nao salvar clearing backups, WM_QUERYENDSESSION flush,
// recovered folder lock retention across first save, legacy Roaming migration, and dialog precedence.

namespace
{
using namespace deejai;
using namespace deejai::storage;
using Path = std::filesystem::path;

struct TempDir
{
    Path path = std::filesystem::temp_directory_path() / utf8ToPath("deejai-saver-rec-" + generateId());

    TempDir()
    {
        std::error_code ec;
        createDirectoriesLong(path, ec);
        REQUIRE_FALSE(ec);
    }

    ~TempDir()
    {
        std::error_code ec;
        removeAllLong(path, ec);
    }
};

void writeDummyMedia(const Path &dir, const std::string &relPath)
{
    const auto full = dir / utf8ToPath(relPath);
    std::error_code ec;
    createDirectoriesLong(full.parent_path(), ec);
    REQUIRE_FALSE(ec);
    std::ofstream out(toNativeLongPath(full), std::ios::binary);
    out << "RIFFdummy";
    REQUIRE(out.good());
}

void addSongs(CommandBus &bus, const Path &dir, const std::vector<std::string> &names)
{
    for (std::size_t i = 0; i < names.size(); ++i)
    {
        const Id mediaId = generateId();
        const Id trackId = generateId();
        const Id clipId = generateId();
        const Id queueId = generateId();
        const std::string relPath = "media/song-" + std::to_string(i) + ".wav";
        writeDummyMedia(dir, relPath);
        REQUIRE(bus.execute(ImportMediaCommand{mediaId, relPath, "sha256:0000", 480000}).ok);
        REQUIRE(bus.execute(AddTrackCommand{trackId, names[i]}).ok);
        REQUIRE(bus.execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, 96000, 0.25, 0.5}).ok);
        REQUIRE(bus.execute(AddToQueueCommand{queueId, names[i]}).ok);
        REQUIRE(bus.execute(LinkQueueEntryCommand{queueId, mediaId, clipId}).ok);
    }
}

Path seedLostMix(const Path &sessionsRoot, const std::string &backupName, const std::vector<std::string> &songNames,
                 double tempo = 122.0)
{
    const Id id = generateId();
    const auto dir = sessionsRoot / utf8ToPath(id);
    std::error_code ec;
    createDirectoriesLong(dir / utf8ToPath(kBackupsDirName), ec);
    REQUIRE_FALSE(ec);

    auto created = CommandBus::create({id, "Sem titulo", 48000, tempo, {4, 4}});
    REQUIRE(static_cast<bool>(created));
    addSongs(*created.bus, dir, songNames);

    auto serialized = serializeProject(created.bus->snapshot());
    REQUIRE(serialized.ok);
    const auto backupPath = dir / utf8ToPath(kBackupsDirName) / utf8ToPath(backupName);
    REQUIRE(atomicWriteFile(backupPath, serialized.jsonText).ok);
    return dir;
}

struct SaverHarness
{
    SteadyTimePoint steady{};
    SystemTimePoint wall{std::chrono::seconds{1798300000}}; // 2026-12-26T15:46:40Z
    std::optional<Path> chosenSaveDir;
    std::unique_ptr<ProjectSession> session;
    std::unique_ptr<ProjectSaver> saver;
    int changedCount = 0;

    SaverHarness()
    {
        ProjectSession::Options opts;
        opts.clock.steadyNow = [this] { return steady; };
        opts.clock.systemNow = [this] { return wall; };
        session = std::make_unique<ProjectSession>(std::move(opts));
        saver = std::make_unique<ProjectSaver>(
            *session, [this](const std::string &, auto done) { done(chosenSaveDir); }, [this] { ++changedCount; },
            ProjectSaver::Change{
                [](auto done) { done(std::nullopt); },
                [](auto change, auto then) {
                    change();
                    then();
                },
            });
    }

    std::optional<ProjectControl::Offer> recoveryOffer() const
    {
        const auto offer = saver->state().offer;
        if (offer && offer->kind == ProjectControl::Offer::Kind::Recovery)
            return offer;
        return std::nullopt;
    }
};
} // namespace

TEST_CASE("Recovery offer handles Recuperar, Apagar, and Agora nao across two lost mixes", "[recovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";

    // Older mix (1 song) and newer mix (2 songs); give both the exact same mtime so order relies on filename timestamp.
    const auto olderDir = seedLostMix(sessionsRoot, "autosave-20261226-100000-000.json", {"Aurora.wav"}, 118.0);
    const auto newerDir =
        seedLostMix(sessionsRoot, "autosave-20261226-110000-000.json", {"Brisa.wav", "Mare.wav"}, 128.0);
    const auto sameTime = std::filesystem::file_time_type::clock::now();
    std::error_code ec;
    std::filesystem::last_write_time(
        toNativeLongPath(olderDir / utf8ToPath(kBackupsDirName) / "autosave-20261226-100000-000.json"), sameTime, ec);
    std::filesystem::last_write_time(
        toNativeLongPath(newerDir / utf8ToPath(kBackupsDirName) / "autosave-20261226-110000-000.json"), sameTime, ec);

    SaverHarness harness;
    harness.saver->checkRecovery(sessionsRoot);

    const auto first = harness.recoveryOffer();
    REQUIRE(first.has_value());
    CHECK(first->songCount == 2);
    CHECK(first->copiedAt == "2026-12-26T11:00:00Z");

    // "Agora nao" keeps both mixes on disk and clears the current offer.
    REQUIRE(harness.saver->answerOffer(first->id, ProjectControl::Version::Later));
    CHECK_FALSE(harness.recoveryOffer().has_value());
    CHECK(std::filesystem::exists(newerDir));
    CHECK(std::filesystem::exists(olderDir));

    // Next open still offers the newer mix (no expiration).
    harness.saver->checkRecovery(sessionsRoot);
    const auto offeredAgain = harness.recoveryOffer();
    REQUIRE(offeredAgain.has_value());
    CHECK(offeredAgain->songCount == 2);
    CHECK(offeredAgain->id != first->id);

    // "Apagar" removes the newer mix and immediately offers the older one with a new id.
    REQUIRE(harness.saver->answerOffer(offeredAgain->id, ProjectControl::Version::Delete));
    CHECK_FALSE(std::filesystem::exists(newerDir));
    CHECK(std::filesystem::exists(olderDir));

    const auto second = harness.recoveryOffer();
    REQUIRE(second.has_value());
    CHECK(second->songCount == 1);
    CHECK(second->id != offeredAgain->id);

    // "Recuperar" restores songs, queue, and edits, marks unsaved, and keeps the folder locked.
    ProjectControl::Saved outcome;
    bool answered = false;
    REQUIRE(
        harness.saver->answerOffer(second->id, ProjectControl::Version::Recover, [&](const ProjectControl::Saved &s) {
            outcome = s;
            answered = true;
        }));
    harness.session->waitForPendingOperations();
    REQUIRE(answered);
    CHECK(outcome.outcome == ProjectControl::Saved::Outcome::Done);
    CHECK_FALSE(harness.recoveryOffer().has_value());
    CHECK(harness.saver->state().unsaved);
    CHECK(harness.session->bus().snapshot().tempo.bpm == 118.0);
    REQUIRE(harness.session->bus().snapshot().queue.size() == 1);
    CHECK(harness.session->bus().snapshot().queue[0].fileName == "Aurora.wav");
    CHECK(FolderLock::acquire(olderDir, nullptr).inUse);
}

TEST_CASE("Double-clicking Apagar with the same offer id never deletes the next lost mix", "[recovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";

    const auto olderDir = seedLostMix(sessionsRoot, "autosave-20261226-100000-000.json", {"Aurora.wav"});
    const auto newerDir = seedLostMix(sessionsRoot, "autosave-20261226-110000-000.json", {"Brisa.wav", "Mare.wav"});

    SaverHarness harness;
    harness.saver->checkRecovery(sessionsRoot);
    const auto first = harness.recoveryOffer();
    REQUIRE(first.has_value());

    // First click deletes newerDir and moves the offer to olderDir with a new id.
    REQUIRE(harness.saver->answerOffer(first->id, ProjectControl::Version::Delete));
    // Second click of a double-click carries the stale id and must be ignored.
    CHECK_FALSE(harness.saver->answerOffer(first->id, ProjectControl::Version::Delete));

    CHECK_FALSE(std::filesystem::exists(newerDir));
    CHECK(std::filesystem::exists(olderDir));
    const auto next = harness.recoveryOffer();
    REQUIRE(next.has_value());
    CHECK(next->songCount == 1);
    CHECK(next->id != first->id);
}

TEST_CASE("Failed recovery shows the approved message and keeps the lost mix files on disk", "[recovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";
    const auto lostDir = seedLostMix(sessionsRoot, "autosave-20261226-100000-000.json", {"Aurora.wav"});
    const auto backupFile = lostDir / utf8ToPath(kBackupsDirName) / "autosave-20261226-100000-000.json";

    SaverHarness harness;
    harness.saver->checkRecovery(sessionsRoot);
    const auto offer = harness.recoveryOffer();
    REQUIRE(offer.has_value());

    // Corrupt the backup after it was offered so recovery fails when clicked.
    REQUIRE(atomicWriteFile(backupFile, "{corrupted").ok);

    ProjectControl::Saved outcome;
    bool answered = false;
    REQUIRE(
        harness.saver->answerOffer(offer->id, ProjectControl::Version::Recover, [&](const ProjectControl::Saved &s) {
            outcome = s;
            answered = true;
        }));
    harness.session->waitForPendingOperations();
    REQUIRE(answered);
    CHECK(outcome.outcome == ProjectControl::Saved::Outcome::Failed);
    CHECK(outcome.message == "Não deu para recuperar esta mixagem. Ela continua guardada.");

    // Files remain untouched on disk.
    CHECK(std::filesystem::exists(lostDir));
    CHECK(std::filesystem::exists(backupFile));
    CHECK(std::filesystem::exists(lostDir / "media" / "song-0.wav"));
}

TEST_CASE("Discard clears unsaved backups, closing during recovery offer preserves the mix, and asking takes "
          "precedence",
          "[recovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";

    SECTION("Opening SaveQuestion via leave() flushes the latest edit immediately, and Nao salvar clears it")
    {
        SaverHarness harness;
        const auto dir = sessionsRoot / utf8ToPath(harness.session->projectId());
        SessionFolder folder(dir);
        harness.session->setUnsavedFolder(dir, folder.lock());
        addSongs(harness.session->bus(), dir, {"Aurora.wav"});
        REQUIRE(harness.session->bus().execute(SetProjectTempoCommand{136.0}).ok);

        // No 2-minute wait yet: leave() opens "Salvar a mixagem?" and immediately flushes the latest edit
        // (protecting against Windows killing the app on WM_QUERYENDSESSION before App::shutdown()).
        bool left = false;
        harness.saver->leave([&] { left = true; });
        REQUIRE(harness.saver->state().asking);
        harness.session->waitForPendingOperations();

        const auto flushed = listAutosaveFiles(dir / utf8ToPath(kBackupsDirName));
        REQUIRE(flushed.size() == 1);

        // If the person answers "Nao salvar", the copy disappears and will not be offered again.
        ProjectControl::Saved answerRes;
        harness.saver->answerQuestion(ProjectControl::Choice::Discard,
                                      [&](const ProjectControl::Saved &s) { answerRes = s; });
        harness.session->waitForPendingOperations();
        CHECK(left);
        CHECK(answerRes.outcome == ProjectControl::Saved::Outcome::Done);
        CHECK(listAutosaveFiles(dir / utf8ToPath(kBackupsDirName)).empty());
    }

    SECTION("Closing the app while recovery offer is open does not count as an answer and preserves files")
    {
        const auto lostDir = seedLostMix(sessionsRoot, "autosave-20261226-100000-000.json", {"Aurora.wav"});
        SaverHarness harness;
        harness.saver->checkRecovery(sessionsRoot);
        REQUIRE(harness.recoveryOffer().has_value());

        bool closed = false;
        harness.saver->leave([&] { closed = true; });
        CHECK(closed);
        CHECK_FALSE(harness.recoveryOffer().has_value());
        CHECK(std::filesystem::exists(lostDir));
        CHECK(listAutosaveFiles(lostDir / utf8ToPath(kBackupsDirName)).size() == 1);
    }

    SECTION("Save question (asking) takes precedence over recovery offer")
    {
        seedLostMix(sessionsRoot, "autosave-20261226-100000-000.json", {"Aurora.wav"});
        SaverHarness harness;
        const auto currentDir = sessionsRoot / utf8ToPath(harness.session->projectId());
        // Defer background cleanup until after checkRecovery(), matching App::initialise().
        SessionFolder folder(currentDir, {}, /*deferCleanup=*/true);
        harness.session->setUnsavedFolder(currentDir, folder.lock());
        addSongs(harness.session->bus(), currentDir, {"Atual.wav"});

        harness.saver->checkRecovery(sessionsRoot);
        folder.startCleanup();
        REQUIRE(harness.recoveryOffer().has_value());

        harness.saver->leave([] {});
        CHECK(harness.saver->state().asking);
        // While "Salvar a mixagem?" is open, recovery offer must not be active alongside it.
        CHECK_FALSE(harness.recoveryOffer().has_value());
    }
}

TEST_CASE("Recovered folder lock stays held across first save until switching projects", "[recovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";
    const auto lostDir = seedLostMix(sessionsRoot, "autosave-20261226-100000-000.json", {"Aurora.wav"}, 124.0);

    SaverHarness harness;
    harness.saver->checkRecovery(sessionsRoot);
    const auto offer = harness.recoveryOffer();
    REQUIRE(offer.has_value());

    REQUIRE(harness.saver->answerOffer(offer->id, ProjectControl::Version::Recover));
    harness.session->waitForPendingOperations();
    CHECK(FolderLock::acquire(lostDir, nullptr).inUse);

    // Another window running removeOldSessions() cannot delete the recovered folder while it is open.
    removeOldSessions(sessionsRoot, false);
    CHECK(std::filesystem::exists(lostDir));

    // First save clears backups/ in lostDir, yet songs continue to be read from lostDir so the lock MUST stay held.
    harness.chosenSaveDir = temp.path / "SavedMix";
    ProjectControl::Saved saved;
    harness.saver->save([&](const ProjectControl::Saved &s) { saved = s; });
    harness.session->waitForPendingOperations();
    // Wait for the follow-up backups cleanup enqueued by applySaveAsCompletion().
    harness.session->waitForPendingOperations();
    REQUIRE(saved.outcome == ProjectControl::Saved::Outcome::Done);
    CHECK(listAutosaveFiles(lostDir / utf8ToPath(kBackupsDirName)).empty());
    CHECK(FolderLock::acquire(lostDir, nullptr).inUse);

    removeOldSessions(sessionsRoot, false);
    CHECK(std::filesystem::exists(lostDir));

    // Once the user switches to a new project, the lock on lostDir is released and cleanup removes it.
    ProjectControl::Saved switched;
    harness.saver->newProject([&](const ProjectControl::Saved &s) { switched = s; });
    harness.session->waitForPendingOperations();
    REQUIRE(switched.outcome == ProjectControl::Saved::Outcome::Done);
    CHECK_FALSE(FolderLock::acquire(lostDir, nullptr).inUse);

    removeOldSessions(sessionsRoot, false);
    CHECK_FALSE(std::filesystem::exists(lostDir));
}

TEST_CASE("Legacy Roaming folder is scanned for recovery and safely cleaned when empty", "[recovery]")
{
    TempDir temp;
    const auto localRoot = temp.path / "Local" / "Projects";
    const auto legacyRoot = temp.path / "Roaming" / "Projects";
    const auto legacyLost = seedLostMix(legacyRoot, "autosave-20261226-090000-000.json", {"Antiga.wav"}, 115.0);

    // A SessionFolder with legacyRoot does not delete the recoverable mix in legacyRoot.
    {
        const auto currentDir = localRoot / utf8ToPath(generateId());
        SessionFolder folder(currentDir, legacyRoot);
    }
    CHECK(std::filesystem::exists(legacyLost));

    // checkRecovery across localRoot and legacyRoot finds the mix in legacyRoot.
    SaverHarness harness;
    harness.saver->checkRecovery(localRoot, legacyRoot);
    const auto offer = harness.recoveryOffer();
    REQUIRE(offer.has_value());
    CHECK(offer->songCount == 1);

    // Deleting it leaves legacyRoot empty; next SessionFolder cleanup removes legacyRoot itself.
    REQUIRE(harness.saver->answerOffer(offer->id, ProjectControl::Version::Delete));
    CHECK_FALSE(std::filesystem::exists(legacyLost));

    {
        const auto currentDir = localRoot / utf8ToPath(generateId());
        SessionFolder folder(currentDir, legacyRoot);
        for (int i = 0; i < 400 && std::filesystem::exists(legacyRoot); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK_FALSE(std::filesystem::exists(legacyRoot));
}

TEST_CASE("Nao salvar prevents shutdown flush from recreating a recovery offer", "[recovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";

    SECTION("Edit while SaveQuestion is open, then Nao salvar, then App::shutdown flush leaves no offer")
    {
        Path dir;
        {
            SaverHarness harness;
            dir = sessionsRoot / utf8ToPath(harness.session->projectId());
            SessionFolder folder(dir);
            harness.session->setUnsavedFolder(dir, folder.lock());
            addSongs(harness.session->bus(), dir, {"Aurora.wav"});

            bool left = false;
            harness.saver->leave([&] { left = true; });
            REQUIRE(harness.saver->state().asking);
            harness.session->waitForPendingOperations();

            // Something edits the project while "Salvar a mixagem?" is open (e.g., an analysis finishes).
            REQUIRE(harness.session->bus().execute(SetProjectTempoCommand{140.0}).ok);

            harness.saver->answerQuestion(ProjectControl::Choice::Discard, [](const ProjectControl::Saved &) {});
            REQUIRE(left);

            // App::shutdown() calls flushUnsavedAutosave() unconditionally before destroying the session.
            REQUIRE(harness.session->flushUnsavedAutosave().ok);
            harness.session->waitForPendingOperations();
        }
        CHECK(listAutosaveFiles(dir / utf8ToPath(kBackupsDirName)).empty());
        SaverHarness nextOpen;
        nextOpen.saver->checkRecovery(sessionsRoot);
        CHECK_FALSE(nextOpen.recoveryOffer().has_value());
    }

    SECTION("Answering Nao salvar before the first flush finishes, then App::shutdown flush leaves no offer")
    {
        Path dir;
        {
            SaverHarness harness;
            dir = sessionsRoot / utf8ToPath(harness.session->projectId());
            SessionFolder folder(dir);
            harness.session->setUnsavedFolder(dir, folder.lock());
            addSongs(harness.session->bus(), dir, {"Aurora.wav"});

            bool left = false;
            harness.saver->leave([&] { left = true; });
            REQUIRE(harness.saver->state().asking);

            // Answer immediately before waiting for the first flush to complete.
            harness.saver->answerQuestion(ProjectControl::Choice::Discard, [](const ProjectControl::Saved &) {});
            REQUIRE(left);
            REQUIRE(harness.session->flushUnsavedAutosave().ok);
            harness.session->waitForPendingOperations();
        }
        CHECK(listAutosaveFiles(dir / utf8ToPath(kBackupsDirName)).empty());
        SaverHarness nextOpen;
        nextOpen.saver->checkRecovery(sessionsRoot);
        CHECK_FALSE(nextOpen.recoveryOffer().has_value());
    }

    SECTION("Cancelling SaveQuestion keeps unsaved autosave and shutdown flush working")
    {
        Path dir;
        {
            SaverHarness harness;
            dir = sessionsRoot / utf8ToPath(harness.session->projectId());
            SessionFolder folder(dir);
            harness.session->setUnsavedFolder(dir, folder.lock());
            addSongs(harness.session->bus(), dir, {"Aurora.wav"});

            harness.saver->leave([] {});
            REQUIRE(harness.saver->state().asking);
            harness.saver->answerQuestion(ProjectControl::Choice::Cancel, [](const ProjectControl::Saved &) {});
            REQUIRE_FALSE(harness.saver->state().asking);

            REQUIRE(harness.session->bus().execute(SetProjectTempoCommand{142.0}).ok);
            REQUIRE(harness.session->flushUnsavedAutosave().ok);
            harness.session->waitForPendingOperations();
        }
        SaverHarness nextOpen;
        nextOpen.saver->checkRecovery(sessionsRoot);
        REQUIRE(nextOpen.recoveryOffer().has_value());
    }
}

TEST_CASE("Unsaved folder lock passed to setUnsavedFolder stays held across first save even if SessionFolder is "
          "released",
          "[recovery]")
{
    TempDir temp;
    const auto sessionsRoot = temp.path / "Projects";

    SaverHarness harness;
    const auto dir = sessionsRoot / utf8ToPath(harness.session->projectId());
    {
        SessionFolder folder(dir);
        harness.session->setUnsavedFolder(dir, folder.lock());
        addSongs(harness.session->bus(), dir, {"Aurora.wav"});
    }
    // SessionFolder is gone (e.g., reset by App::startProject() after a failed recovery), yet the session still holds
    // the lock.
    CHECK(FolderLock::acquire(dir, nullptr).inUse);

    harness.chosenSaveDir = temp.path / "SavedMix";
    ProjectControl::Saved saved;
    harness.saver->save([&](const ProjectControl::Saved &s) { saved = s; });
    harness.session->waitForPendingOperations();
    harness.session->waitForPendingOperations();
    REQUIRE(saved.outcome == ProjectControl::Saved::Outcome::Done);

    // Even after the first save, songs are still read from `dir`, so the lock must remain held.
    CHECK(FolderLock::acquire(dir, nullptr).inUse);
    removeOldSessions(sessionsRoot, false);
    CHECK(std::filesystem::exists(dir));

    // Switching projects releases the lock so cleanup can delete `dir`.
    ProjectControl::Saved switched;
    harness.saver->newProject([&](const ProjectControl::Saved &s) { switched = s; });
    harness.session->waitForPendingOperations();
    REQUIRE(switched.outcome == ProjectControl::Saved::Outcome::Done);
    CHECK_FALSE(FolderLock::acquire(dir, nullptr).inUse);
    removeOldSessions(sessionsRoot, false);
    CHECK_FALSE(std::filesystem::exists(dir));
}
