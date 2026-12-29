#pragma once
#include "Commands.h"
#include "ProjectModel.h"
#include "Transport.h"
#include <cstdint>
#include <map>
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

// How one song leads into the next one. The project has another Transition, which is a record.
struct ShownTransition
{
    TransitionType type = TransitionType::Crossfade;
    // Of the song that leaves, while both sound together. 0 in a Cut.
    double beats = 0;
    // The whole passage. Rounded, because it is only for reading.
    double seconds = 0;
    bool operator==(const ShownTransition &) const = default;
};

// A mashup while it joins its two neighboring songs in the queue, or plays between them (#554).
struct Bridge
{
    // Names of the two songs that it joins.
    std::string voice, base;
    bool operator==(const Bridge &) const = default;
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
    // How the song right before it in the queue leads into it. Absent while one of the two was not read.
    std::optional<ShownTransition> transition{};
    // Why there will be no `transition`. Absent when there is one, and while the app still prepares it.
    std::optional<std::string> transitionBlocked{};
    // The one of State::played that went back to the queue as this one (ADR 0014).
    std::optional<Id> replaces{};
    // Present while this song is a mashup joining the song right before it to the one right after it.
    std::optional<Bridge> bridge{};
    bool operator==(const QueuedSong &) const = default;
};

struct PlayedSong : Song
{
    // Why it cannot go back to the queue right now.
    std::optional<std::string> blocked{};
    bool operator==(const PlayedSong &) const = default;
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
    // Present while `song` is a mashup joining the song before it to the next one.
    std::optional<Bridge> bridge{};
    bool operator==(const Playback &) const = default;
};

struct Notice
{
    enum class Tone
    {
        Info,
        Success,
        Warning,
        Error,
    };
    Id id;
    Tone tone = Tone::Info;
    std::string text;
    bool canRetry = false;
    // An undo now would take back exactly what the notice tells.
    bool canUndo = false;
    bool operator==(const Notice &) const = default;
};

// The next song that the app proposes to whoever arranges the queue by hand (RF-39). The project only changes when the
// person accepts it.
struct Suggestion
{
    using Transition = ShownTransition;
    // Of the suggestion, and not of the song. It stays the same while the suggestion does.
    Id id;
    Song song;
    Transition transition;
    std::string reason;
    bool operator==(const Suggestion &) const = default;
};

// The transition into a song of the queue, while the person changes it (ADR 0013).
struct TransitionEditor
{
    struct SongWaveform
    {
        Id mediaId;
        std::int64_t minSample = 0, maxSample = 0;
        double speed = 1;
        bool operator==(const SongWaveform &) const = default;
    };
    struct Waveforms
    {
        int sampleRate = 0;
        SongWaveform outgoing, incoming;
        bool operator==(const Waveforms &) const = default;
    };
    struct Window
    {
        std::int64_t outgoingStartSample = 0, outgoingEndSample = 0;
        double outgoingSpeed = 1;
        std::int64_t incomingStartSample = 0, incomingEndSample = 0;
        double incomingSpeed = 1;
        double durationSeconds = 0;
        std::optional<int> bars{};
        bool operator==(const Window &) const = default;
    };
    // What fits between the two songs, as in TransitionChoice of ui/room/state.ts.
    struct Choice
    {
        struct Duration
        {
            double beats = 0, seconds = 0;
            std::optional<Window> window{};
            bool operator==(const Duration &) const = default;
        };
        // From the shortest to the longest. Empty for a Cut and for a blocked type.
        std::vector<Duration> durations;
        // The beats of the duration that this type starts with. Absent only when there are no durations.
        std::optional<double> usual;
        // Why there is no longer or shorter one, and why this type cannot be used.
        std::optional<std::string> reason, blocked;
        bool operator==(const Choice &) const = default;
    };
    // What the app would choose between these two songs, when it differs from `transition` (RF-39).
    struct Suggestion
    {
        // Of this suggestion, not of the editor. Lets the engine refuse one that no longer holds.
        Id id;
        ShownTransition transition;
        std::string reason;
        bool operator==(const Suggestion &) const = default;
    };
    // Whether a mashup can join these two songs, or already does (#554).
    struct Mashup
    {
        // Id of the song that gives the voice, for makeMashup().
        Id voice;
        // Id of the mashup that already joins them. Absent when there is none.
        std::optional<Id> bridge{};
        // Why they fit, or why a mashup cannot join them now.
        std::optional<std::string> reason{}, blocked{};
        bool operator==(const Mashup &) const = default;
    };
    // Of this opening, and so of these two songs. It stays the same when what fits between them changes.
    Id id;
    // The one that enters.
    Id song;
    // The name of the one that leaves.
    std::string from;
    // What plays if nobody changes anything. Its beats are exactly the ones of a duration in `choices`.
    ShownTransition transition;
    // Always the four types.
    std::map<TransitionType, Choice> choices;
    // Absent when it would be the same as `transition`, when dismissed, or when suggestions are off.
    std::optional<Suggestion> suggestion{};
    // Absent when the Sala makes no mashups.
    std::optional<Mashup> mashup{};
    // Absent in fixtures/tests without waveform bounds.
    std::optional<Waveforms> waveforms{};
    // Draft transition preview state (RF-42). Absent while idle.
    struct Preview
    {
        enum class State
        {
            Preparing,
            Playing,
            Failed,
        };
        State state = State::Preparing;
        TransitionType type = TransitionType::Crossfade;
        double beats = 0;
        double durationSeconds = 0;
        double contextBeforeSeconds = 0;
        double contextAfterSeconds = 0;
        std::optional<std::string> reason{};
        bool operator==(const Preview &) const = default;
    };
    std::optional<Preview> preview{};
    bool operator==(const TransitionEditor &) const = default;
};

// A song made with the voice of one song over the base of another (RF-21, RF-40, ADR 0016), from the choice of the two
// until it is in the queue.
struct Mashup
{
    enum class Step
    {
        // The person chooses the two songs.
        Choosing,
        // In voice and instruments. Only what is heard of each song, which takes less than a minute for each.
        Separating,
        // The new song, out of those parts.
        Building,
    };
    // Two songs that fit, by the ids of their places.
    struct Pair
    {
        Id voice, base;
        std::string reason;
        bool operator==(const Pair &) const = default;
    };
    Step step = Step::Choosing;
    // Only while choosing. The best one first, and empty while no two songs fit.
    std::vector<Pair> pairs{};
    // Only after it: the names of the two songs, and how much of all the steps together is done, from 0 to 1. In
    // hundredths, so that the state does not change too often.
    std::string voice{}, base{};
    double progress = 0;
    // Only while choosing: the songs that are mashups already, by their places. None of them goes in another one.
    std::vector<Id> mashups{};
    bool operator==(const Mashup &) const = default;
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
    std::vector<PlayedSong> played;
    // What comes after `playback->song`, or after `playback->mix->to` during a transition.
    std::vector<QueuedSong> queue;
    std::vector<Notice> notices;
    // The app chooses the order of the queue.
    bool automaticOrder = false;
    // The songs to come are in a drawn order. Never together with the automatic one.
    bool shuffle = false;
    // The person can turn them off until the app closes. Nothing of this goes to the project.
    bool suggestionsOn = true;
    // Absent as soon as it no longer holds.
    std::optional<Suggestion> suggestion{};
    // Absent as soon as its two songs are no longer one after the other, or the change between them starts.
    std::optional<TransitionEditor> editor{};
    // While the editor is open, the app does not change the order of the queue. The person can turn that off, and
    // then the editor closes when the order separates its songs.
    bool orderWaitsForEditor = true;
    std::optional<Mashup> mashup{};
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

// Optional transition type and duration chosen for an immediate change of songs (RF-10, RF-30, RF-39).
struct ImmediateTransition
{
    TransitionType type = TransitionType::Crossfade;
    // Absent picks the usual duration that fits from now. Must be absent or 0 for a Cut.
    std::optional<double> beats{};
    bool operator==(const ImmediateTransition &) const = default;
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
    virtual std::optional<CommandError> next(SongChange change = SongChange::Transition,
                                             const std::optional<ImmediateTransition> &transition = std::nullopt) = 0;
    // Back to the start of a song, playing or paused: of the one that leaves during a change, of the one that plays
    // after its first 3 s, and before that of the one that played before it. The first song only goes back to its own
    // start. It is not an edit, so the queue, undo and redo stay as they are.
    virtual std::optional<CommandError> previous() = 0;
    // The same with any song of the queue. It goes to the front, and the ones that were before it come right after.
    virtual std::optional<CommandError> playSong(
        const Id &song, SongChange change, const std::optional<ImmediateTransition> &transition = std::nullopt) = 0;
    // Without `after`, the song becomes the next one.
    virtual std::optional<CommandError> move(const Id &song, const std::optional<Id> &after) = 0;
    // A song of State::played goes back to the queue, in one step of undo: right after another one or, without it, at
    // the end, or in a drawn place while shuffle is on. It is a new entry: what was heard stays in the mix, and only
    // leaves the list of the songs that played (ADR 0014).
    virtual std::optional<CommandError> requeueSong(const Id &song, const std::optional<Id> &after) = 0;
    virtual std::optional<CommandError> remove(const Id &song) = 0;
    virtual void retryNotice(const Id &notice) = 0;
    virtual void dismissNotice(const Id &notice) = 0;
    // The song becomes the next one, as with move(). A suggestion that no longer holds is refused.
    virtual std::optional<CommandError> acceptSuggestion(const Id &suggestion) = 0;
    // No other one comes until the next song starts. Nothing happens with the id of an older one.
    virtual void dismissSuggestion(const Id &suggestion) = 0;
    virtual void setSuggestions(bool on) = 0;
    // The transition into a song of the queue, changed by hand (RF-39, ADR 0013).
    virtual std::optional<CommandError> editTransition(const Id &song) = 0;
    virtual void cancelTransition() = 0;
    virtual std::optional<CommandError> applyTransition(const Id &editor, TransitionType type, double beats) = 0;
    // Draft transition preview (RF-42). Changes neither the project, queue, nor undo history.
    virtual std::optional<double> previewElapsedSeconds() const
    {
        return std::nullopt;
    }
    virtual std::optional<CommandError> previewTransition(const Id &editor, TransitionType type, double beats)
    {
        (void)editor;
        (void)type;
        (void)beats;
        return CommandError{ErrorCode::AudioUnavailable, "A prévia não está disponível agora."};
    }
    virtual void stopPreview()
    {
    }
    virtual void setOrderWaits(bool on) = 0;
    // The order of the songs to come (RF-31), drawn or chosen by the app, in one step of undo.
    virtual std::optional<CommandError> setShuffle(bool on) = 0;
    // A mashup of two songs of the Sala, one at a time. This opens State::mashup with the pairs that fit, and does
    // nothing while one is being made.
    virtual void chooseMashup() = 0;
    // Any two songs of the Sala, also the one that plays and the ones that played. An error says why they will not do,
    // and nothing started. Otherwise State::mashup tells how it goes, and a notice tells the end. The new song enters
    // at the end of the queue as if the person had put it there, in one step of undo.
    virtual std::optional<CommandError> makeMashup(const Id &voice, const Id &base) = 0;
    // Closes the choice, or stops the work. Nothing of it stays in the project.
    virtual void cancelMashup() = 0;
};
} // namespace deejai::room
