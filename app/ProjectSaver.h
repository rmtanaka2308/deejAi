#pragma once

#include "ProjectControl.h"
#include "ProjectSession.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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
    // How another project takes the place of the open one. Whoever does not give these cannot change projects.
    struct Change
    {
        // Asks for the folder of a saved project, and calls back like ChooseFolder.
        std::function<void(std::function<void(std::optional<std::filesystem::path>)>)> chooseProject;
        // Fades the music out, stops everything that uses the open project, calls the first function, which puts the
        // other project in the session, starts everything again and calls the second one. It may return before that.
        std::function<void(std::function<void()>, std::function<void()>)> replace;
    };

    // `changed` says that state() is different. Only update() calls it, never the call that caused the change.
    ProjectSaver(ProjectSession &session, ChooseFolder chooseFolder, std::function<void()> changed, Change change = {});

    State state() const override;
    void save(Answer done) override;
    void saveAs(Answer done) override;
    void answerQuestion(Choice choice, Answer done) override;
    void newProject(Answer done) override;
    void openProject(Answer done) override;
    bool answerOffer(const std::string &id, Version version) override;
    void dismissMissing() override;

    // Offer to recover an unsaved mix left behind by an unexpected close (#236).
    struct RecoveryOffer
    {
        std::string id;
        std::size_t songCount = 0;
        // When the automatic copy was written, in ISO 8601 and UTC, down to the second.
        std::string copiedAt;
        bool operator==(const RecoveryOffer &) const = default;
    };
    enum class RecoveryChoice
    {
        Recover,
        Delete,
        Later,
    };

    // Scans `sessionsRoot` for recoverable unsaved mixes and prepares the first offer, if any.
    void checkRecovery(const std::filesystem::path &sessionsRoot);
    std::optional<RecoveryOffer> recoveryOffer() const;
    // Handles Recuperar, Apagar, or Agora não for the current recovery offer. Returns false if `id` does not match.
    bool answerRecovery(const std::string &id, RecoveryChoice choice, Answer done = {});

    // Before the open project goes away, because the app closes or another project takes its place. Calls `go` once
    // nothing would be lost: at once, after a save that is running, or after the person answered. Never when they stay.
    // A new call takes the place of the one that still waits. `stayed` is called when either of these happens.
    void leave(std::function<void()> go, std::function<void()> stayed = {});

    // Notices what changed, and makes the automatic copy when its time comes. Call it a few times per second.
    void update();

  private:
    // Reads the whole project only after it changed, because state() is called many times per second.
    bool hasSongs() const;
    // What to call when the save ends. Empty when another one is still running, and then `done` already knows.
    ProjectSession::OperationCallback start(const Answer &done);
    static void refuse(const Answer &done);
    // Saves again while something changed during the last save, because the person asked to keep everything.
    void saveEverything(Answer done);
    // leave() without the end of the project: `go` may still ask something and stay.
    void letGo(std::function<void()> go, std::function<void()> stayed);
    // Goes on with letGo() when nothing else is under way.
    void settle();
    // Forgets leave() and the offer of a version, because the project is not going away.
    void stay();
    // Whether the person has to finish something else before the projects can change.
    bool isBusy() const;
    // Learns which songs of the project that just opened have no file.
    void findMissing();
    using OpenVersion = ProjectSession::OpenVersion;
    // Answers a request for another project that ends with this one still open.
    std::function<void()> stayAfter(Answer done);
    // Asks which version of the project to open, once nothing of the open one would be lost.
    void offer(const std::filesystem::path &folder, std::shared_ptr<ProjectSession::Loaded> project, Answer done);
    // Puts the other project in the session with `next`. Nothing of the open one is asked about anymore.
    void changeTo(std::function<OperationResult()> next, Answer done);

    ProjectSession &session_;
    const ChooseFolder chooseFolder_;
    const std::function<void()> changed_;
    const Change change_;
    bool choosing_ = false, saving_ = false, asking_ = false;
    // From a request for another project until its answer, and from when the open one is given up until the other one
    // is in its place.
    bool changing_ = false, replacing_ = false;
    // The last automatic copy failed, and nothing was saved after it.
    bool copyFailed_ = false;
    // Of State. They stay as they were when the project opened, until the person dismisses them.
    std::vector<std::string> missing_;
    bool allMissing_ = false;
    // What hasSongs() found, and in which revision. The app starts at 0, without songs, and the revision never goes
    // back, not even when the projects change.
    mutable bool hasSongs_ = false;
    mutable std::uint64_t songsAt_ = 0;
    // From leave(), until the project goes away or the person decides to stay. While a version is offered, only
    // `stay_`.
    std::function<void()> go_, stay_;
    std::optional<Offer> offer_;
    // What to do with the version that the person chooses. Set together with `offer_`.
    std::function<void(OpenVersion)> choose_;
    // The last state that `changed` told about.
    State told_;
    // Dies with this object. An answer that arrives later checks it before touching anything.
    const std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace deejai
