#pragma once

#include "CommandBus.h"
#include "JobManager.h"
#include "SongAnalyses.h"
#include "Transport.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deejai::room
{
// What the Sala screen shows, ready to draw. It mirrors RoomState in ui/room/state.ts, and every text is in plain
// Portuguese. A missing reason in `blocked` means that the action can happen now.
struct Song
{
    // Of the place in the queue, not of the file, which can be there twice.
    Id id;
    // Title, or the file name when the file has no title. Never the folder.
    std::string name;
    std::string artist;
    // Absent while the file is still being read.
    std::optional<double> seconds;
    std::optional<double> bpm;

    bool operator==(const Song &) const = default;
};

struct QueuedSong
{
    Song song;
    // It can play as soon as its turn comes.
    bool ready = false;
    std::optional<std::string> blocked;

    bool operator==(const QueuedSong &) const = default;
};

// The screen gets the position from Transport::status(), so the state does not change on every tick.
struct Playback
{
    // Also `playing` while the sound waits for a file that is still being read.
    Transport::State state = Transport::State::stopped;
    Song song;
    // Sample of the project where the song starts.
    std::int64_t startSample = 0;

    // Present from the start to the end of a transition. `song` is on its way out and `to` on its way in.
    struct Mix
    {
        Song to;
        std::int64_t startSample = 0, endSample = 0;

        bool operator==(const Mix &) const = default;
    };
    std::optional<Mix> mix;

    bool operator==(const Playback &) const = default;
};

struct Notice
{
    enum class Tone
    {
        Info,
        Warning,
        Error,
    };
    Id id;
    Tone tone = Tone::Info;
    std::string text;
    bool canRetry = false;

    bool operator==(const Notice &) const = default;
};

struct State
{
    struct Blocked
    {
        std::optional<std::string> play, next, undo, redo;

        bool operator==(const Blocked &) const = default;
    };
    Blocked blocked;
    // The song that plays, or that plays first. Absent while no song is ready.
    std::optional<Playback> playback;
    // What comes after `playback->song`, or after `playback->mix->to` during a transition.
    std::vector<QueuedSong> queue;
    std::vector<Notice> notices;

    bool operator==(const State &) const = default;
};

// The Sala (RF-30): reads the files that the person adds, assembles the mix in the project with commands of the bus and
// follows the playback. The project is the only place where the mix lives. Here stay only the files being read, the
// notices and the playback point.
//
// Message thread only. The bus, the jobs, the transport and the analyses must outlive it. Destroying it does not stop
// the file being read: the job manager does that when it goes.
class Room
{
  public:
    // `changed` says that state() is different. Only update() calls it, never the call that caused the change.
    Room(CommandBus &bus, JobManager &jobs, Transport &transport, const SongAnalyses &analyses,
         std::function<void()> changed);
    ~Room();
    Room(const Room &) = delete;
    Room &operator=(const Room &) = delete;

    // Songs that fit in the queue. Each one takes about 92 MB of disk for 4 minutes, so a big folder could fill it.
    // Provisional: the long queue comes later (PR 5 of ADR 0010).
    static constexpr std::size_t maxQueued = 100;

    // Absolute paths in UTF-8, in the order in which they will play. A file that cannot be read becomes a notice, and
    // so do the ones that do not fit. They are read one at a time, so that each undo takes out the last one.
    void add(const std::vector<std::string> &paths);

    // An error means that nothing happened. Its message is ready to show.
    std::optional<CommandError> play();
    std::optional<CommandError> pause();
    // Changes to the next song at the next good point, a few seconds from now.
    std::optional<CommandError> next();
    // Without `after`, the song becomes the next one.
    std::optional<CommandError> move(const Id &song, const std::optional<Id> &after);
    std::optional<CommandError> remove(const Id &song);
    void retryNotice(const Id &notice);
    void dismissNotice(const Id &notice);

    // For BridgeServices::reviewHistory: while the music plays, what was already heard does not change.
    HistoryDecision review(const ProjectSnapshot &current, const ProjectSnapshot &proposed) const;

    // For JobManager::Options::onChange.
    void jobChanged(const JobStatus &status);
    // Follows the playback. Call it about ten times per second.
    void update();

    State state() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::room
