#pragma once
#include "Commands.h"
#include "ProjectModel.h"
#include "Transport.h"
#include <cstdint>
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
    std::optional<std::string> blocked{};
    // Its file is being read now. The app reads one at a time, so the others wait for their turn.
    bool reading = false;
    // Why it cannot play right now, in any of the two ways. `blocked` is about moving and removing it.
    std::optional<std::string> playBlocked{};
    bool operator==(const QueuedSong &) const = default;
};

// What is heard of a song, for whatever is drawn along with the sound: which part of its file, and how strong.
struct SongSound
{
    // From one point to the next it is a straight line in dB, and the values of the first and of the last one hold.
    struct Point
    {
        std::int64_t sample = 0;
        double db = 0;
        bool operator==(const Point &) const = default;
    };
    // Only the sounds below this frequency, as the EQ holds them.
    struct Bass
    {
        double belowHz = 0;
        std::vector<Point> points;
        bool operator==(const Bass &) const = default;
    };
    Id mediaId;
    // The song starts here in the project, at `sourceOffsetSamples` of the original file, and goes through that file
    // `speed` times faster than the original.
    std::int64_t startSample = 0, sourceOffsetSamples = 0;
    double speed = 1;
    // All that changes the volume of the song together: the one of its track, the fades of the clip and the curve.
    std::vector<Point> volume{};
    std::optional<Bass> bass{};
    bool operator==(const SongSound &) const = default;
};

// The screen gets the position from Transport::status(), so the state does not change on every tick.
struct Playback
{
    // Also `playing` while the sound waits for a file that is still being read.
    Transport::State state = Transport::State::stopped;
    Song song;
    // Samples of the project where the song starts and where it stops being heard. The end is exclusive, and it can be
    // before the end of the file, because the next song covers the rest.
    std::int64_t startSample = 0, endSample = 0;

    // Present from the start to the end of a transition. `song` is on its way out and `to` on its way in.
    struct Mix
    {
        Song to;
        std::int64_t startSample = 0, endSample = 0;
        // The only one that the Sala does so far.
        TransitionType type = TransitionType::Crossfade;
        // Of `to`, which can start after the change does.
        SongSound sound{};
        bool operator==(const Mix &) const = default;
    };
    std::optional<Mix> mix;
    // Where the change to the next song starts, or `endSample` without one. In a Fade it is before the next song
    // enters, because this one falls first.
    std::int64_t changeSample = 0;
    // Of `song`.
    SongSound sound{};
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

// The next song that the app proposes to whoever arranges the queue by hand (RF-39). The project only changes when the
// person accepts it.
struct Suggestion
{
    // In here because the project has another Transition, which is a record.
    struct Transition
    {
        TransitionType type = TransitionType::Crossfade;
        // Of the song that plays, while both sound together.
        double beats = 0;
        // The whole passage. Rounded, because it is only for reading.
        double seconds = 0;
        bool operator==(const Transition &) const = default;
    };
    // Of the suggestion, and not of the song. It stays the same while the suggestion does.
    Id id;
    Song song;
    Transition transition;
    std::string reason;
    bool operator==(const Suggestion &) const = default;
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
    // The songs before `playback->song`, in the order in which they played. They stay in the queue of the project.
    std::vector<Song> played;
    // What comes after `playback->song`, or after `playback->mix->to` during a transition.
    std::vector<QueuedSong> queue;
    std::vector<Notice> notices;
    // The app chooses the order of the queue.
    bool automaticOrder = false;
    // The person can turn them off until the app closes. Nothing of this goes to the project.
    bool suggestionsOn = true;
    // Absent as soon as it no longer holds.
    std::optional<Suggestion> suggestion{};
    bool operator==(const State &) const = default;
};

// How the song that plays gives way to the one that the person asked for.
enum class SongChange
{
    // At once: this one stops, and the other starts at its first sound, at its own speed.
    Cut,
    // On the next bar, with both playing together for a while.
    Transition,
};

// What the page can ask of the Sala (RF-30). Undo and redo go through the bus. Message thread only.
class Control
{
  public:
    virtual ~Control() = default;
    virtual State state() const = 0;
    // How much of the file being read is done, from 0 to 1. Absent without one, or when the file does not tell its
    // length. Like the playback position, it changes too often to be in the state.
    virtual std::optional<double> readingProgress() const = 0;

    // Absolute paths in UTF-8, in the order in which they will play. A file that cannot be read becomes a notice, and
    // so do the songs that did not fit.
    virtual void add(const std::vector<std::string> &paths) = 0;

    // An error means that nothing happened. Its message is ready to show.
    virtual std::optional<CommandError> play() = 0;
    virtual std::optional<CommandError> pause() = 0;
    // Changes to the next song. With the sound paused, it comes back.
    virtual std::optional<CommandError> next(SongChange change = SongChange::Transition) = 0;
    // Back to where a song starts, playing or paused: the one on its way out during a change, the one that plays after
    // its first 3 s, and before that the one that played before it. The first song only goes back to its own start. It
    // is not an edit, so the queue, undo and redo stay as they are. Until #211 is done, it does nothing.
    virtual std::optional<CommandError> previous()
    {
        return {};
    }
    // The same with any song of the queue. It goes to the front, and the ones that were before it come right after.
    virtual std::optional<CommandError> playSong(const Id &song, SongChange change) = 0;
    // Without `after`, the song becomes the next one.
    virtual std::optional<CommandError> move(const Id &song, const std::optional<Id> &after) = 0;
    virtual std::optional<CommandError> remove(const Id &song) = 0;
    virtual void retryNotice(const Id &notice) = 0;
    virtual void dismissNotice(const Id &notice) = 0;
    // The song becomes the next one, as with move(). A suggestion that no longer holds is refused.
    virtual std::optional<CommandError> acceptSuggestion(const Id &suggestion) = 0;
    // No other one comes until the next song starts. Nothing happens with the id of an older one.
    virtual void dismissSuggestion(const Id &suggestion) = 0;
    virtual void setSuggestions(bool on) = 0;
};
} // namespace deejai::room
