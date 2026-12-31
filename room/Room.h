#pragma once

#include "CommandBus.h"
#include "JobManager.h"
#include "Mashup.h"
#include "ProjectFolder.h"
#include "QueueEdits.h"
#include "RoomControl.h"
#include "SongAnalyses.h"
#include "Transport.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace deejai::media
{
struct AudioAnalysis;
}

namespace deejai::room
{
// What a change on the beat needs to know (ADR 0009). Both answer from memory, on the message thread.
struct Rhythm
{
    // The whole analysis of a song. Nothing until it is ready.
    std::function<std::shared_ptr<const media::AudioAnalysis>(const Id &mediaId)> analysis;
    // Whether the song can already be heard at a speed other than 1. Until then it would be silent.
    std::function<bool(const Id &mediaId, double speed)> canPlay;
};

// What the automatic order of the queue needs (RF-31). It also needs a Rhythm, for the analyses.
struct Ordering
{
    // Runs the work once, outside the message thread, because choosing the order of a long queue holds it for too long.
    // The work has its own copy of the queue, so it may still run after the Sala is gone. The Sala only looks at the
    // result in update(), and drops it when the queue changed meanwhile.
    std::function<void(std::function<void()> work)> inBackground;
    // Only for tests: each draw of the shuffle takes the next number of std::mt19937_64 with this seed. Without it, no
    // two Salas draw the same.
    std::optional<std::uint64_t> randomSeed = std::nullopt;
};

// What a mashup needs (RF-21, RF-40, ADR 0016). It also needs a Rhythm, for the analyses. The Sala itself asks the job
// manager to separate the songs.
struct MashupTools
{
    // The voice and the instruments of what was asked for, or of more of the same song, from memory and on the message
    // thread. Nothing until that is separated. Without this function the Sala makes no mashups.
    std::function<std::shared_ptr<const media::CachedStems>(const StemJob &wanted)> stems;
    // The project that is open. The work is done in a folder of its cache, and what a crash leaves there is deleted
    // when the project opens again.
    ProjectFolder files;
    // Tests replace it to stop halfway or to fail. Runs on the thread of the job.
    std::function<media::MashupResult(const media::MashupOptions &)> render = media::renderMashup;
};

// While one of these exists, the app does not change the order of the queue by itself (ADR 0012). Everything else goes
// on: the person still moves songs, and a song that is ready still passes one that was not read. When the last one
// goes, the next update() orders the queue once, with all that was learned meanwhile. It may outlive the Room.
class [[nodiscard]] OrderHold
{
  public:
    OrderHold() = default;
    OrderHold(OrderHold &&) noexcept = default;
    OrderHold &operator=(OrderHold &&) noexcept = default;
    OrderHold(const OrderHold &) = delete;
    OrderHold &operator=(const OrderHold &) = delete;

  private:
    friend class Room;
    explicit OrderHold(std::shared_ptr<const void> held) : held_(std::move(held))
    {
    }
    std::shared_ptr<const void> held_;
};

// The Sala (RF-30): reads the files that the person adds, assembles the mix in the project with commands of the bus and
// follows the playback. The project is the only place where the queue and the mix live, and the queue decides what
// plays. Here stay only what the project does not keep: where each file is, what was learned by reading it, the notices
// and the playback point.
//
// Message thread only. The bus, the jobs, the transport and the analyses must outlive it. Destroying it does not stop
// the file being read: the job manager does that when it goes.
class Room final : public Control
{
  public:
    // `changed` says that state() is different, and `progressed` that only readingProgress() is. Only update() calls
    // them, one at most each time, never the call that caused the change. Without `rhythm` every song plays at its own
    // speed and the changes last 3 s. Without `ordering` the songs stay in the order in which they arrived. With
    // `mixedAhead`, only that many read songs after the current one are kept in the mix. Without `mashups` there are
    // none.
    Room(CommandBus &bus, JobManager &jobs, Transport &transport, const SongAnalyses &analyses,
         std::function<void()> changed, std::function<void()> progressed = {}, Rhythm rhythm = {},
         Ordering ordering = {}, std::optional<std::size_t> mixedAhead = std::nullopt, MashupTools mashups = {});
    ~Room() override;
    Room(const Room &) = delete;
    Room &operator=(const Room &) = delete;

    static constexpr std::size_t maxQueued = kMaxQueued;

    State state() const override;
    std::optional<double> readingProgress() const override;
    // Each song enters the queue of the project at once, as a step of its own, so each undo takes out the last one. The
    // files are read later, one at a time, in automatic steps.
    void add(const std::vector<std::string> &paths) override;
    std::optional<CommandError> play() override;
    std::optional<CommandError> pause() override;
    std::optional<CommandError> next(SongChange change = SongChange::Transition,
                                     const std::optional<ImmediateTransition> &transition = std::nullopt) override;
    std::optional<CommandError> previous() override;
    std::optional<CommandError> playSong(const Id &song, SongChange change,
                                         const std::optional<ImmediateTransition> &transition = std::nullopt) override;
    std::optional<CommandError> move(const Id &song, const std::optional<Id> &after) override;
    std::optional<CommandError> remove(const Id &song) override;
    std::optional<CommandError> editSongInfo(const Id &song, std::string title, std::string artist) override;
    std::optional<CommandError> requeueSong(const Id &song, const std::optional<Id> &after = std::nullopt) override;
    void retryNotice(const Id &notice) override;
    void dismissNotice(const Id &notice) override;
    std::optional<CommandError> acceptSuggestion(const Id &suggestion) override;
    void dismissSuggestion(const Id &suggestion) override;
    void setSuggestions(bool on) override;

    // The transition into a song of the queue, changed by hand (RF-39, ADR 0013).
    //
    // Opens State::editor for this song and the one right before it, in the place of the one that was open. While it is
    // open, the app does not change the order of the queue by itself, unless the person turned that off.
    std::optional<CommandError> editTransition(const Id &song) override;
    void cancelTransition() override;
    // Both together, in one step of undo, and closes the editor. The transition that is already there is no step. An
    // editor that is no longer open and a duration that no longer fits are refused.
    std::optional<CommandError> applyTransition(const Id &editor, TransitionType type, double beats) override;
    // Whether the automatic order waits for the open editor. Like the suggestions, it is no edit. It starts on, and
    // whoever makes the Room remembers what the person chose.
    void setOrderWaits(bool on) override;

    // The order of the songs to come (RF-31), drawn or chosen by the app. On, the free ones are drawn at once and each
    // new song takes a drawn place, in one step of undo. Off, the automatic order comes with the next updates, and the
    // same undo takes it back.
    std::optional<CommandError> setShuffle(bool on) override;

    // A mashup (RF-21, RF-40, ADR 0016). It stays out of the queue when its two songs come apart meanwhile, and stops
    // when this Sala goes, because it belongs to the open project.
    void chooseMashup() override;
    std::optional<CommandError> makeMashup(const Id &voice, const Id &base, const MashupLimits &limits = {}) override;
    void cancelMashup() override;

    // For the tools of the AI: what they cannot touch in the queue of a draft.
    Held held() const;
    // What setShuffle() would do to the queue of a draft, by the same rules. The draw enters the draft, so the AI sees
    // the order that will enter the project.
    std::vector<Command> shuffleDraft(const ProjectSnapshot &draft, bool on);
    // inDrawnPlace() for a song that goes to the queue of a draft, with the next draw of the Sala.
    QueueEdit drawPlace(const ProjectSnapshot &draft, QueueEdit edit);
    // For DraftSession::Assembly: a request that only has commands of QueueEdits, and all that enters with it so that
    // the mix follows the queue. It looks at the playback again, because a song may have started during the request.
    // One change that no longer fits refuses the whole request.
    std::variant<std::vector<Command>, CommandError> assemble(const std::vector<Command> &commands,
                                                              const ProjectSnapshot &after);
    // The transition into each song of the queue that a request with these `commands` leaves, by the id of the song.
    // `asked` is that queue in the draft. Without commands they are the ones of State::queue. A song is absent when the
    // app does not know its transition yet, never with the one of another pair. Changes nothing.
    PlannedTransitions plannedTransitions(const std::vector<Command> &commands, const std::vector<QueueEntry> &asked);
    // The same for the project as it is.
    PlannedTransitions plannedTransitions();
    // For set_transition: a choice between a song and the one before it, in the queue as a request with these
    // `commands` leaves it. `asked` is that queue in the draft, which does not know what happened in the project since
    // the request began. Refused when the two no longer agree about this song. Changes nothing.
    struct RequestedTransition
    {
        // In words for the person, or for the AI when only it can ask for that.
        std::optional<CommandError> error{};
        // None when it is what already plays there.
        std::vector<Command> commands{};
        ShownTransition transition{};
        // What plays there without this choice. Absent when the app does not know it.
        std::optional<PlannedTransition> before{};
        // What fits between the two, also with the error. Empty when nothing can change.
        std::map<TransitionType, TransitionEditor::Choice> choices{};
    };
    RequestedTransition chooseTransition(const std::vector<Command> &commands, const std::vector<QueueEntry> &asked,
                                         const Id &song, TransitionType type, const std::optional<double> &beats);
    // The same as playSong(), for a request to the AI that has just entered the project. The place of the song goes
    // along with the step of the request, so that one undo takes back all of it.
    std::optional<CommandError> playSongFromRequest(
        const Id &song, SongChange change, const std::optional<ImmediateTransition> &transition = std::nullopt);
    // For RoomTools: validates an immediate transition choice against a draft snapshot without changing anything.
    struct ImmediateCheck
    {
        // Absent for play_next; present for play_song.
        std::optional<Id> song{};
        SongChange change = SongChange::Transition;
        std::optional<ImmediateTransition> transition{};
    };
    std::optional<CommandError> checkImmediate(const ProjectSnapshot &draft, const ImmediateCheck &check) const;
    // Pending immediate checks owned by RoomTools so assemble() refuses before anything enters the project.
    // Stored as a weak_ptr so Room and RoomTools can be destroyed in either order.
    void setImmediateChecks(std::weak_ptr<const std::vector<ImmediateCheck>> checks);

    // Mashups for the tools of the AI, by the same rules as on the screen. `asked` is the queue as a request leaves it.
    struct MashupPairs
    {
        // As State::mashup has them while the person chooses.
        std::vector<Mashup::Pair> pairs{};
        // How many songs may still bring others, once they are read and analyzed.
        std::size_t stillAnalyzing = 0;
    };
    // Opens and starts nothing.
    MashupPairs mashupPairs(const std::vector<QueueEntry> &asked) const;
    // All eligible neighbours for automatic batches, independent of the four suggestions on screen.
    std::vector<Mashup::Pair> mashupCandidates(const std::vector<QueueEntry> &asked,
                                               std::size_t *stillAnalyzing = nullptr) const;
    struct PlannedMashup
    {
        std::string voice, base, reason;
        // The base is somewhere else in the queue, and moves to right after the voice when it starts.
        bool movesBase = false;
        // For when the request ends. By then the queue may be another one, and all is checked again. With
        // `inCurrentStep`, that move belongs to the step of undo that the request has just made.
        std::function<std::optional<CommandError>(bool inCurrentStep)> start;
    };
    // Checks now all that makeMashup() checks. With `replaces`, the request also cancels the one that is being made.
    std::variant<PlannedMashup, CommandError> planMashup(const std::vector<QueueEntry> &asked, const Id &voice,
                                                         const Id &base, bool replaces,
                                                         const MashupLimits &limits = {}) const;
    struct LastMashup
    {
        Id id;
        std::string voice, base;
        // How it goes, as in State::mashup, or how it ended, as its notice says, also after the person closed that.
        std::variant<Mashup, Notice> now;
    };
    // Whoever asked for it. Nothing once its song is no longer in the queue.
    std::optional<LastMashup> lastMashup() const;
    // Like cancelMashup(), but never another one. An error when its song is already in the queue.
    std::optional<CommandError> cancelMashup(const Id &mashup);

    // For a request to the AI, from when it is sent until it ends or the person answers.
    OrderHold holdOrder();
    // Marks the current queue order as already arranged so releasing an OrderHold does not reshuffle it.
    void acceptCurrentOrder();
    // Full analysis of a media item from the Room's rhythm source, or null until ready.
    std::shared_ptr<const media::AudioAnalysis> analysisOf(const Id &mediaId) const;

    // For BridgeServices::reviewHistory: while the music plays, what was already heard does not change. The songs whose
    // reading came after the step stay read, and a step that would change nothing on the screen is skipped.
    HistoryDecision review(const ProjectSnapshot &current, const ProjectSnapshot &proposed) const;

    // For JobManager::Options::onChange.
    void jobChanged(const JobStatus &status);
    // Follows the playback. Call it about ten times per second.
    void update();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::room
