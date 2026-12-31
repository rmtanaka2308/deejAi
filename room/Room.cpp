#include "Room.h"
#include "AutoOrder.h"
#include "Changes.h"
#include "ClipTime.h"
#include "Draft.h"
#include "Mashups.h"
#include "QueueChanges.h"
#include "ShuffleOrder.h"
#include "SongSound.h"
#include "Suggestions.h"
#include "Timeline.h"
#include "TransitionChoices.h"
#include "Utf8.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <utility>

namespace deejai::room
{
namespace
{
constexpr auto kNextIsBeingRead = "A próxima música ainda está sendo lida.";
constexpr auto kSongIsBeingRead = "Esta música ainda está sendo lida.";
constexpr auto kNoLongerHolds = "Esta sugestão não vale mais.";
constexpr auto kChangeIsStarting = "A troca começa em instantes.";
constexpr auto kEditorClosed = "A fila mudou enquanto você escolhia. Abra a transição de novo.";
// Only for the AI, which cannot see it in the draft.
constexpr auto kChangedMeanwhile = "A fila ou esta transição mudou durante o pedido, e get_queue não mostra isso. Não "
                                   "tente de novo: avise a pessoa.";
constexpr auto kTooLateToChoose = "Não vai dar tempo de mudar a transição.";
constexpr auto kPlainChange = "Sem análise, a troca é simples.";
constexpr auto kGoesOn = "O mashup liga as duas músicas sem troca.";
constexpr auto kTooLateForLonger = "Já não dá tempo para uma troca mais longa.";

// The time to make a mashup, before the app proposes one with the song that plays. The two separations took 37 s where
// they were measured, and other computers are slower.
constexpr double kMashupSeconds = 60;

// The windows of the analysis have half a second, so the real end is up to that much earlier. By then the next song
// already covers it. mix/QueueOrder.cpp uses the same level for silence.
constexpr double kSilenceDbfs = -60;

// How many changes mix/ builds in one go. Each takes about 1 ms, and nothing may hold the window for more than 10. When
// the first of 100 songs changes, the speed of all the others may change too, and then the rest waits for the next
// updates.
constexpr int kBuiltAtOnce = 5;
// A preview stops at the first unknown entry instead of arranging the rest. Spend part of that time on a
// longer chain of speeds, so successive readings can reach the middle of a long queue.
constexpr int kPreviewChanges = 12;

// The next song stays when less than this is left until the change, in seconds, because preparing another one takes a
// while (RF-31). The order is asked for a little sooner, so that it comes before that.
constexpr double kNextStays = 30, kLastOrder = 31;

// Up to this long after the start of a song, in seconds, Previous goes to the one before it. So a second click does.
constexpr double kStillPrevious = 3;

std::filesystem::path toPath(const std::string &utf8)
{
    return std::u8string(utf8.begin(), utf8.end());
}
std::string toUtf8(const std::filesystem::path &path)
{
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

// std::ranges::contains comes only with C++23.
template <class List, class Value, class Projection = std::identity>
bool contains(const List &list, const Value &value, Projection projection = {})
{
    return std::ranges::find(list, value, projection) != list.end();
}

const Id &clipId(const PlacedSong &song)
{
    return song.clip.id;
}

CommandError refused(std::string reason)
{
    return {ErrorCode::InvalidTarget, std::move(reason)};
}

std::string formatBeats(double beats)
{
    if (std::floor(beats) == beats && std::abs(beats) < 1e9)
        return std::to_string(static_cast<std::int64_t>(beats));
    std::ostringstream out;
    out << std::setprecision(4) << beats;
    return out.str();
}

std::string whatFitsImmediate(const mix::TransitionChoices &choices)
{
    constexpr std::pair<TransitionType, const char *> kTypes[] = {{TransitionType::Crossfade, "crossfade"},
                                                                  {TransitionType::BassSwap, "bassSwap"},
                                                                  {TransitionType::Fade, "fade"},
                                                                  {TransitionType::Cut, "cut"}};
    std::string text;
    for (const auto &[type, name] : kTypes)
    {
        const auto found = choices.types.find(type);
        if (found == choices.types.end() || found->second.blocked)
            continue;
        text += (text.empty() ? " Cabem: " : "; ") + std::string(name);
        std::string beats;
        for (const auto &duration : found->second.durations)
            beats += (beats.empty() ? "" : ", ") + formatBeats(duration.beats);
        text += beats.empty() ? " (sem beats)" : " com beats " + beats;
    }
    return text.empty() ? text : text + ".";
}
} // namespace

struct Room::Impl
{
    // What the project does not keep about a song. It stays here after the song leaves the queue, because an undo or a
    // redo may bring it back, and then no file is read again.
    struct Memory
    {
        // Never goes to the project. Empty for a song that a command put in the queue.
        std::string path{};
        // The file did not open, or nobody knows where it is, so the song leaves whenever the history brings it back.
        bool gone = false;
        // Once the file is read.
        Id mediaId{};
        // The same each time that the song goes into the mix, so the history never changes the one that plays.
        Id clipId = generateId(), trackId = generateId();
        // The songs that went ahead because their turn came before this one was read.
        std::vector<Id> passedBy{};
        // The person asked for the next song during this one, which gives way sooner.
        struct Skip
        {
            // Where, in samples since the start of the song.
            std::int64_t at = 0;
            // Absent for Next, which takes whatever song comes next.
            std::optional<Id> wanted;
            // The person asked on another day, and the file of the next song was late for the change that was saved.
            // The short one starts at the same point, `at` is where the app gave up on the file, and going back to
            // before it brings back the songs that were as saved.
            struct Saved
            {
                // Since the start of the song, as `at`.
                std::int64_t changeAt = 0;
                std::size_t songs = 0;
                // What the next song needs for the change that was saved.
                Id mediaId{};
                double speed = 1;
            };
            std::optional<Saved> saved{};
            // Immediate transition chosen for this skip (RF-10, RF-30, RF-39).
            std::optional<mix::TransitionWish> wish{};
        };
        std::optional<Skip> skip{};
        // The ones that the app gave it. Any other came from a command.
        std::vector<double> speeds{1};
        // The person already saw it in the order that the app chose, and what its analysis says was used for that.
        bool seen = false, arranged = false;
        // Saved when the song leaves the mix because of the window limit, so that ids, curves and volume return with
        // it.
        std::optional<PlacedSong> unmounted{};
    };
    struct Read
    {
        MediaItem media;
        double gainDb = 0;
        std::int64_t firstSoundSample = 0;
        // The Sala asked for it, so for the person it is only a part of the song.
        bool own = false;
    };
    struct Shown
    {
        Notice notice;
        // Of the file to try again.
        std::string path;
        // The mashup that it tells about.
        std::optional<Mashups::End> mashup{};
        // Song that was playing when another file failed to open.
        Id stillPlaying{};
    };
    struct Facts
    {
        std::optional<double> bpm;
        std::optional<std::int64_t> musicEnd;
    };
    // The transitions that the person chose, by the entry that comes in.
    using Choices = std::map<Id, ChosenTransition>;
    // How the queue and the mix of a project come together again.
    struct Plan
    {
        std::vector<Command> commands;
        // What the commands lead to.
        std::vector<QueueEntry> queue;
        Timeline mix;
        // The songs from this one on are where the app wants them.
        std::size_t kept = 0;
        Moment when;
        // Songs that were not read in time, each with one that goes ahead of it.
        std::vector<std::pair<Id, Id>> late;
        std::optional<NextChange> next;
        // More changes than the times of the songs.
        bool structural = false;
        // Some song of the queue was not read yet.
        bool isMoreComing = false;
        // The transitions that the person chose in that queue.
        Choices choices{};
        // The mix is again the one that was opened, up to this many songs.
        std::size_t reopened = 0;
        // Songs that left the mix because of the window limit, while staying in the queue.
        std::vector<PlacedSong> unmounted{};
    };
    struct FollowKey
    {
        std::uint64_t revision = 0;
        std::size_t settled = 0;
        std::size_t anchor = 0;
        bool atEnd = false;
        bool operator==(const FollowKey &) const = default;
    };
    // What the answers about the history depend on, besides the history.
    struct HistoryKey
    {
        std::uint64_t revision = 0;
        bool playing = false;
        std::size_t settled = 0, staying = 0, current = 0;
        bool operator==(const HistoryKey &) const = default;
    };

    CommandBus &bus;
    JobManager &jobs;
    Transport &transport;
    const SongAnalyses &analyses;
    const std::function<void()> changed, progressed;
    const std::optional<std::size_t> mixedAhead;

    // By entry of the queue.
    std::map<Id, Memory> memory;
    // By media.
    std::map<Id, Read> read;
    // The entry whose file is being read. Only one at a time.
    struct
    {
        Id entry, job;
        // Absent until the job tells it, and for good when the file does not say its length.
        std::optional<double> progress;
    } reading;
    // What the screen knows of readingProgress(), either from the state or from `progressed`.
    std::optional<double> toldProgress;
    // What follow() already brought up to date.
    std::optional<FollowKey> followed;
    std::vector<Shown> notices;
    // Playback reached the end while a song or mashup was still being prepared.
    bool waiting = false;
    // Says that, from when the last song starts to fall. Empty when there is nothing to say.
    Id waitingNotice;
    // The app made the last song fall at its end, because the others were not read.
    bool lastFalls = false;
    // Whether at the last look it was too late to change how the last song ends.
    bool wasEndDecided = false;
    // An analysis ended, and the end or the beat of some song may be known now.
    bool analysesChanged = false;
    // Some changes on the beat were left for the next update.
    bool unfinished = false;
    // What was decided about the next change of songs.
    std::optional<NextChange> next;
    // The songs that had started at the last update, to notice when an undo takes one of them out.
    Timeline started;
    // The first songs of the mix that was opened. Nobody here knows why each of them gives way where it does, so they
    // stay as they were saved (ADR 0009, part 4), wherever the playback is. The end of the last one still follows the
    // song after it. It gets shorter when the person, or a file that is not ready in time, changes one of them.
    Timeline opened;
    // All of it, for when an undo leads back there, and the choices that it had.
    Timeline saved;
    Choices savedChoices;
    std::vector<QueueEntry> savedQueue;
    bool savedShuffle = false;
    // The person did not ask for another order of all the songs, by turning shuffle on or off.
    bool hasSavedOrder = true;
    // The ones that the mix of now follows.
    Choices followedChoices;
    // Nothing was planned since then.
    bool isAsOpened = true;
    State published;

    // The automatic order. The last calculation asked for, whose answer comes from another thread.
    struct Calculation
    {
        // Of the project when it was asked for.
        std::vector<QueueEntry> queue;
        std::size_t keep = 0;
        // The entries whose analysis it uses, or that will never have one.
        std::set<Id> known;

        std::mutex mutex;
        std::optional<std::vector<mix::OrderedSong>> order;
    };
    const Ordering ordering;
    std::shared_ptr<Calculation> calculation;
    // Each draw of the shuffle takes the next number.
    std::mt19937_64 draws;
    // Each OrderHold has a copy.
    const std::shared_ptr<const void> orderHeld = std::make_shared<int>();
    Suggestions suggestions;

    // The transition that the person is changing.
    struct Editing
    {
        // Of this opening, and the two entries of the queue.
        Id id, from, to;
        // The bridge mashup currently between `from` and `to`, when editing a bridged pair.
        std::optional<Id> bridge{};
        // The last question to mix/ and its answer.
        std::optional<std::pair<mix::MixSong, mix::MixSong>> asked{};
        std::shared_ptr<const media::AudioAnalysis> outgoing{}, incoming{};
        mix::TransitionChoices fits{};
        // Cached mashup compatibility for (from, to) so screen ticks do not recompute it.
        struct MashupCache
        {
            std::uint64_t revision = 0;
            bool playing = false;
            std::int64_t playedSecond = 0;
            std::shared_ptr<const media::AudioAnalysis> outgoing{}, incoming{};
            std::optional<std::string> reason{}, blocked{};
        };
        std::optional<MashupCache> mashup{};
    };
    std::optional<Editing> editing;
    // The automatic order waits while it is open.
    bool orderWaits = true;
    // Immediate transition checks pending in an open RoomTools request, verified inside assemble() before commit.
    std::weak_ptr<const std::vector<Room::ImmediateCheck>> immediateChecks;

    // Read again only when they change.
    mutable std::map<Id, Facts> facts;
    mutable std::optional<std::uint64_t> projectRevision;
    mutable ProjectSnapshot snapshot;
    mutable Timeline mixNow;
    mutable std::map<Id, std::size_t> mediaIndex;
    // Whether the project has some mashup that joins two songs.
    mutable bool hasBridge = false;
    mutable std::set<Id> mixedEntries;
    // What outlook() says. Only while the window has a limit.
    struct
    {
        Timeline mix;
        // The one that it is about. Absent when it has to be made again.
        std::optional<std::uint64_t> revision;
        // Some changes on the beat were left for the next update.
        bool unfinished = false;
    } ahead;
    Changes changes;
    std::optional<HistoryKey> historyKey;
    // Where the history leads.
    struct Way
    {
        // Why it cannot go there.
        std::optional<std::string> blocked;
        std::vector<QueueEntry> queue;
    };
    Way undoing, redoing;
    // What lastMashup() tells, without the progress, and the place of the new song in the queue, once it has one.
    std::optional<LastMashup> latestMashup;
    Id latestVoice, latestBase;
    Id latestMashupEntry;
    // Starts when the one that was cancelled stops.
    std::optional<Mashups::Recipe> nextMashup;
    const bool hasMashups = false;
    // The last one, so that it goes first. The jobs that it stops then are still told to this object.
    Mashups mashups;

    Impl(CommandBus &b, JobManager &j, Transport &t, const SongAnalyses &a, std::function<void()> c,
         std::function<void()> p, Rhythm r, Ordering o, std::optional<std::size_t> limit, MashupTools m)
        : bus(b), jobs(j), transport(t), analyses(a), changed(std::move(c)), progressed(std::move(p)),
          mixedAhead(limit), ordering(std::move(o)), draws(ordering.randomSeed.value_or(std::random_device{}())),
          changes(std::move(r)), hasMashups(bool(m.stems)),
          mashups(
              std::move(m), j, b,
              [this](const Id &voice, const Id &base) { return gapBetween(project().queue, voice, base); },
              [this](const Mashups::Recipe &recipe) { return whyRepeated(project().queue, recipe); })
    {
        // A mix that is opened keeps its order.
        for (const auto &entry : project().queue)
            memory[entry.id].seen = memory[entry.id].arranged = true;
        savedQueue = project().queue;
        savedShuffle = project().queueShuffle;
        opened = saved = timeline();
        savedChoices = followedChoices = choicesOf(project().queue);
        for (const auto &song : opened.songs)
            if (auto &speeds = memory[song.entryId].speeds; !contains(speeds, song.clip.speed))
                speeds.push_back(song.clip.speed);
    }

    // What there is now.

    const ProjectSnapshot &project() const
    {
        if (projectRevision != bus.revision())
        {
            snapshot = bus.snapshot();
            mixNow = readTimeline(snapshot);
            mediaIndex.clear();
            for (std::size_t i = 0; i < snapshot.media.size(); ++i)
                mediaIndex.emplace(snapshot.media[i].id, i);
            hasBridge =
                std::ranges::any_of(snapshot.media, [](const MediaItem &item) { return bridgeOf(item).has_value(); });
            mixedEntries.clear();
            for (const auto &song : mixNow.songs)
                mixedEntries.insert(song.entryId);
            projectRevision = bus.revision();
        }
        return snapshot;
    }
    const Timeline &timeline() const
    {
        project();
        return mixNow;
    }

    bool playing() const
    {
        return transport.status().state == Transport::State::playing;
    }
    // Before the first Play nobody heard anything, so even the first song may change.
    bool isUnheard() const
    {
        const auto status = transport.status();
        return status.state == Transport::State::stopped && status.sample == 0;
    }
    Moment moment() const
    {
        const auto status = transport.status();
        return momentAt(status.sample, status.state == Transport::State::playing, timeline().sampleRate);
    }

    const Facts &factsOf(const Id &mediaId) const
    {
        if (const auto known = facts.find(mediaId); known != facts.end())
            return known->second;
        static const Facts none;
        if (analyses.read(mediaId, std::nullopt).state != SongAnalyses::State::Ready)
            return none;
        const auto status = analyses.read(mediaId, SongAnalyses::Range{0, std::numeric_limits<std::int64_t>::max()});
        Facts found;
        if (status.summary)
            found.bpm = status.summary->bpm;
        if (status.detail)
        {
            const auto &energy = status.detail->energy;
            // Backwards, so the window after the last music is the one before in this order.
            const auto last = std::find_if(energy.rbegin(), energy.rend(),
                                           [](const auto &window) { return window.second > kSilenceDbfs; });
            if (last != energy.rend() && last != energy.rbegin())
                found.musicEnd = std::prev(last)->first;
        }
        return facts.emplace(mediaId, found).first->second;
    }
    MusicEnd musicEnd() const
    {
        return [this](const PlacedSong &song) { return factsOf(song.clip.mediaId).musicEnd; };
    }

    // The song that is heard, or the one coming in during a change. Only for a timeline with songs.
    static std::size_t currentIndex(const Timeline &timeline, std::int64_t now)
    {
        return std::max<std::size_t>(songsUntil(timeline, now), 1) - 1;
    }
    static TransitionType typeOf(const PlacedSong &leaving)
    {
        return leaving.transition ? leaving.transition->type : TransitionType::Crossfade;
    }
    // The end of the change that brought this song in, or nothing if it is over. In the last thirtieth of a crossfade,
    // the song that leaves is 30 dB below its level, and for the person the next one already plays alone.
    static std::optional<std::int64_t> changeEnd(const Timeline &timeline, std::size_t index, std::int64_t now)
    {
        if (index == 0)
            return {};
        const auto &leaving = timeline.songs[index - 1];
        const auto start = timeline.songs[index].start, end = leaving.end;
        const auto shown = typeOf(leaving) == TransitionType::Crossfade ? end - (end - start) / 30 : end;
        return now < shown ? std::optional(shown) : std::nullopt;
    }

    const MediaItem *mediaOf(const QueueEntry &entry, const ProjectSnapshot &from) const
    {
        const auto known = memory.find(entry.id);
        if (known != memory.end() && known->second.gone)
            return nullptr;
        const auto mediaId = entry.mediaId.value_or(known == memory.end() ? Id{} : known->second.mediaId);
        if (mediaId.empty())
            return nullptr;
        if (&from == &snapshot)
        {
            if (const auto found = mediaIndex.find(mediaId); found != mediaIndex.end())
                return &snapshot.media[found->second];
        }
        else if (const auto media = std::ranges::find(from.media, mediaId, &MediaItem::id); media != from.media.end())
            return &*media;
        if (const auto learned = read.find(mediaId); learned != read.end())
            return &learned->second.media;
        return nullptr;
    }
    bool isRead(const QueueEntry &entry, const ProjectSnapshot &from) const
    {
        return mediaOf(entry, from) != nullptr;
    }
    bool isRead(const QueueEntry &entry) const
    {
        return isRead(entry, project());
    }
    // Some song is still being read (its file was not imported yet).
    bool isReading() const
    {
        return std::ranges::any_of(project().queue, [this](const QueueEntry &entry) {
            return !entry.clipId && !isRead(entry) && !isLost(entry);
        });
    }
    bool hasLost() const
    {
        return std::ranges::any_of(project().queue,
                                   [this](const QueueEntry &entry) { return !entry.clipId && isLost(entry); });
    }
    // Some read song is still waiting outside the mounted window.
    bool hasUnmixedRead() const
    {
        project();
        return std::ranges::any_of(snapshot.queue, [this](const QueueEntry &entry) {
            return !mixedEntries.contains(entry.id) && isRead(entry, snapshot);
        });
    }
    // The song around which the window of `mixedAhead` counts. During a change it is still the leaving one, so the next
    // song enters only once that change is over.
    static std::size_t windowAnchor(const Timeline &mix, const Moment &when)
    {
        const auto current = currentIndex(mix, when.now);
        return changeEnd(mix, current, when.now) ? current - 1 : current;
    }
    std::size_t windowLimit(const Timeline &mix, const Moment &when) const
    {
        if (!mixedAhead)
            return std::numeric_limits<std::size_t>::max();
        if (mix.songs.empty())
            return 1 + *mixedAhead;
        const auto anchor = windowAnchor(mix, when);
        const bool atEnd = when.now >= mix.songs.back().end && anchor + 1 == mix.songs.size();
        return atEnd ? std::max<std::size_t>(*mixedAhead, 1) : *mixedAhead;
    }
    bool windowNeedsMore(const Moment &when) const
    {
        if (!hasUnmixedRead())
            return false;
        if (!mixedAhead)
            return true;
        const auto &mix = timeline();
        if (mix.songs.empty())
            return true;
        const auto anchor = windowAnchor(mix, when);
        const auto mountedAhead = mix.songs.size() - 1 - anchor;
        return mountedAhead < windowLimit(mix, when);
    }
    FollowKey followKey(std::size_t settled, const Moment &when) const
    {
        const auto &mix = timeline();
        if (!mixedAhead)
            return {bus.revision(), settled, 0, false};
        return {bus.revision(), settled, mix.songs.empty() ? 0 : windowAnchor(mix, when),
                !mix.songs.empty() && when.now >= mix.songs.back().end};
    }
    bool isQueued(const Id &entry) const
    {
        return contains(project().queue, entry, &QueueEntry::id);
    }

    // Its file did not open, or nobody knows where it is, so it only leaves the queue.
    bool isLost(const QueueEntry &entry) const
    {
        const auto known = memory.find(entry.id);
        if (known == memory.end())
            return !entry.mediaId;
        return known->second.gone || (!entry.mediaId && known->second.mediaId.empty() && known->second.path.empty());
    }
    static Choices choicesOf(const std::vector<QueueEntry> &queue)
    {
        Choices choices;
        for (const auto &entry : queue)
            if (entry.chosenTransition)
                choices.emplace(entry.id, *entry.chosenTransition);
        return choices;
    }
    // The choice for these two songs in a row. One that was made after another song only waits (ADR 0013).
    static std::optional<ChosenTransition> choiceBetween(const Choices &choices, const Id &from, const Id &to)
    {
        const auto choice = choices.find(to);
        return choice != choices.end() && choice->second.previousEntryId == from ? std::optional(choice->second)
                                                                                 : std::nullopt;
    }
    // How many songs of the mix that was opened stay as they are with this queue. The person may have chosen another
    // transition into the next one.
    std::size_t openedSongs(const std::vector<QueueEntry> &queue) const
    {
        const auto &songs = timeline().songs;
        const auto limit = sameStart(opened, timeline(), opened.songs.size());
        const auto choices = choicesOf(queue);
        const auto isChosenAsSaved = [&](std::size_t index) {
            if (index == 0)
                return true;
            const auto &from = songs[index - 1].entryId, &to = songs[index].entryId;
            return choiceBetween(choices, from, to) == choiceBetween(savedChoices, from, to);
        };
        std::size_t count = 0;
        for (const auto &entry : queue)
        {
            if (count < limit && entry.id == songs[count].entryId)
            {
                if (!isChosenAsSaved(count))
                    break;
                ++count;
            }
            else if (!isLost(entry))
                break;
        }
        return count;
    }
    void keepOpened(std::size_t count)
    {
        if (count < opened.songs.size())
            opened.songs.resize(count);
    }

    // Everything after the song that is heard, in the order in which it will play.
    std::vector<QueueEntry> upcoming(const Moment &when) const
    {
        auto queue = project().queue;
        const auto &songs = timeline().songs;
        for (std::size_t i = 0; i < songs.size() && i <= currentIndex(timeline(), when.now); ++i)
            std::erase_if(queue, [&](const QueueEntry &entry) { return entry.id == songs[i].entryId; });
        return queue;
    }

    // Bringing the queue and the mix together.

    // For a song that was read before the project was opened again, when only its other places in the mix still say how
    // loud it is. The project of now may have one that an edit takes out of `from`.
    double volumeOf(const Id &mediaId, const ProjectSnapshot &from) const
    {
        for (const auto *tracks : {&from.tracks, &project().tracks})
            for (const auto &track : *tracks)
                if (contains(track.clips, mediaId, &Clip::mediaId))
                    return track.mixer.volumeDb;
        return 0;
    }

    // Absent while the file of the entry was not read. `mix` is the one of `from`.
    std::optional<PlacedSong> songOf(const QueueEntry &entry, const ProjectSnapshot &from, const Timeline &mix)
    {
        if (const auto placed = std::ranges::find(mix.songs, entry.id, &PlacedSong::entryId); placed != mix.songs.end())
            return *placed;
        auto &known = memory[entry.id];
        const auto mediaId = entry.mediaId.value_or(known.mediaId);
        if (known.gone || mediaId.empty())
            return {};
        const auto learned = read.find(mediaId);
        auto media = std::ranges::find(from.media, mediaId, &MediaItem::id);
        if (media == from.media.end() && learned == read.end())
            return {};
        const auto &item = media == from.media.end() ? learned->second.media : *media;
        PlacedSong song;
        if (known.unmounted && known.unmounted->clip.mediaId == mediaId)
        {
            song = *known.unmounted;
            song.transition.reset();
            known.clipId = song.clip.id;
            known.trackId = song.trackId;
        }
        // A command may have left the old clip in the mix without its entry.
        for (const auto &track : from.tracks)
            if (track.id == known.trackId || contains(track.clips, known.clipId, &Clip::id))
            {
                known.clipId = generateId();
                known.trackId = generateId();
            }
        song.entryId = entry.id;
        song.clip.id = known.clipId;
        song.clip.mediaId = mediaId;
        song.trackId = known.trackId;
        song.name = shownName(&item, entry.fileName);
        song.artist = item.artist;
        if (!known.unmounted || known.unmounted->clip.mediaId != mediaId)
            song.volumeDb = learned == read.end() ? volumeOf(mediaId, from) : learned->second.gainDb;
        song.fileSamples = item.durationSamples;
        song.bridge = bridgeOf(item);
        // The history may lead to before the song was put in the mix, and its curves came after that.
        if (const auto now = std::ranges::find(timeline().songs, known.clipId, clipId); now != timeline().songs.end())
        {
            song.clip = now->clip;
            soundLike(song, *now);
        }
        return song;
    }

    // The mix with all the songs of the queue that were read, as if the window had no limit: how each of them will play
    // once it enters. The project never gets it. The reference lasts until the project changes.
    const Timeline &outlook()
    {
        if (!mixedAhead)
            return timeline();
        if (ahead.revision != bus.revision())
        {
            changes.allow(kBuiltAtOnce);
            ahead.mix = lookAhead(project().queue, timeline());
            ahead.unfinished = changes.unfinished();
            ahead.revision = bus.revision();
            changes.forgetAllBut(ahead.mix);
        }
        return ahead.mix;
    }
    // The same for a queue and its mix that are not in the project yet.
    Timeline lookAhead(const std::vector<QueueEntry> &queue, const Timeline &mix, bool knownOnly = false)
    {
        if (!mixedAhead || (knownOnly && changes.unfinished()))
            return mix;
        Timeline all{mix.sampleRate, mix.bpm, {}};
        std::optional<std::size_t> firstOut;
        for (const auto &entry : queue)
            if (const auto placed = std::ranges::find(mix.songs, entry.id, &PlacedSong::entryId);
                placed != mix.songs.end())
                all.songs.push_back(*placed);
            else if (auto song = songOf(entry, project(), timeline()))
            {
                firstOut = firstOut.value_or(all.songs.size());
                all.songs.push_back(std::move(*song));
            }
        if (!firstOut)
            return mix;
        // Their time is still far, so it does not matter where the playback is.
        arrange(all, *firstOut, {}, musicEnd(),
                {changes.enabled() ? &changes : nullptr,
                 &ahead.mix,
                 {},
                 false,
                 false,
                 [choices = choicesOf(queue)](const PlacedSong &from, const PlacedSong &to) {
                     return choiceBetween(choices, from.entryId, to.entryId);
                 },
                 knownOnly});
        return all;
    }

    // Whether only the app made the two sound different. Then no step of the person is behind it.
    bool onlyAppChanged(const PlacedSong &a, const PlacedSong &b)
    {
        const auto &speeds = memory[a.entryId].speeds;
        return changes.enabled() && contains(speeds, a.clip.speed) && contains(speeds, b.clip.speed) &&
               sameBesidesChanges(a, b, timeline());
    }

    // Where the last of the `settled` songs gives way because the person asked for another one. Nothing if nobody did,
    // or if that is no longer what comes next.
    std::optional<std::int64_t> exitOf(const Timeline &mix, std::size_t settled, const Moment &when) const
    {
        if (settled == 0 || settled >= mix.songs.size())
            return {};
        const auto &song = mix.songs[settled - 1];
        const auto known = memory.find(song.entryId);
        if (known == memory.end() || !known->second.skip || isBackBeforeSkip(song, when))
            return {};
        const auto &[at, wanted, saved, wish] = *known->second.skip;
        if (wanted && mix.songs[settled].entryId != *wanted)
            return {};
        if (saved)
            return song.start + saved->changeAt;
        return momentAt(song.start + at, true, mix.sampleRate).entry;
    }
    std::optional<mix::TransitionWish> exitWishOf(const Timeline &mix, std::size_t settled, const Moment &when) const
    {
        if (settled == 0 || settled >= mix.songs.size())
            return {};
        const auto &song = mix.songs[settled - 1];
        const auto known = memory.find(song.entryId);
        if (known == memory.end() || !known->second.skip || isBackBeforeSkip(song, when))
            return {};
        const auto &[at, wanted, saved, wish] = *known->second.skip;
        if (wanted && mix.songs[settled].entryId != *wanted)
            return {};
        return wish;
    }

    // What leads from `order` to the order of `queue`, which has the same songs. From the end, so that a song that goes
    // back over many others is one command.
    static std::vector<Command> movesTo(const std::vector<QueueEntry> &queue, std::vector<Id> order)
    {
        std::vector<Command> moves;
        for (auto i = queue.size(); i-- > 0;)
        {
            const auto &entry = queue[i];
            if (order[i] == entry.id)
                continue;
            moves.push_back(MoveInQueueCommand{entry.id, order[i], entry.fixed});
            const auto now = std::ranges::find(order, entry.id);
            std::rotate(now, now + 1, order.begin() + std::ptrdiff_t(i) + 1);
        }
        return moves;
    }

    // The one place that compares the queue with the mix. The first `keep` songs of `heard` stay as they are, and all
    // the others follow them in the order of `queue`, which has the entries of `from`. `built` is how many changes on
    // the beat may be built. With `asks`, somebody only wants to know the mix that this leads to, so there are no
    // commands. The mix of `from` is then the one of now, which is already known.
    Plan bring(const ProjectSnapshot &from, std::vector<QueueEntry> queue, const Timeline &heard, std::size_t keep,
               const Moment &when, int built = kBuiltAtOnce, bool asks = false, bool trimWindow = true)
    {
        const auto fresh = asks ? std::nullopt : std::optional(readTimeline(from));
        const auto &before = fresh ? *fresh : timeline();
        Plan plan{{}, {}, {before.sampleRate, before.bpm, {}}, keep, when, {}, {}};
        plan.mix.songs.reserve(std::max(keep, queue.size()));
        plan.mix.songs.assign(heard.songs.begin(), heard.songs.begin() + std::ptrdiff_t(keep));
        plan.choices = choicesOf(queue);
        std::vector<Id> order;
        for (const auto &entry : from.queue)
            order.push_back(entry.id);

        const auto leave = [&](const Id &entry) {
            plan.commands.push_back(RemoveFromQueueCommand{entry});
            std::erase(order, entry);
        };
        if (from.queueShuffle)
            for (const auto &entry : std::vector(queue))
                if (memory[entry.id].gone && !contains(before.songs, entry.id, &PlacedSong::entryId))
                {
                    queue = withoutLost(std::move(queue), entry.id, keep > 0 ? plan.mix.songs[keep - 1].entryId : Id{},
                                        when);
                    leave(entry.id);
                }
        const auto limit = mixedAhead ? windowLimit(heard, when) : std::numeric_limits<std::size_t>::max();
        const auto anchor = heard.songs.empty() ? 0 : windowAnchor(heard, when);
        std::size_t ahead = heard.songs.empty()                  ? plan.mix.songs.size()
                            : plan.mix.songs.size() > anchor + 1 ? plan.mix.songs.size() - (anchor + 1)
                                                                 : 0;
        std::erase_if(queue, [&](const QueueEntry &entry) {
            if (contains(plan.mix.songs, entry.id, &PlacedSong::entryId))
                return false;
            if (auto song = songOf(entry, from, before))
            {
                if (ahead < limit || (!trimWindow && contains(before.songs, entry.id, &PlacedSong::entryId)))
                {
                    plan.mix.songs.push_back(std::move(*song));
                    ++ahead;
                }
            }
            else if (memory[entry.id].gone)
            {
                leave(entry.id);
                return true;
            }
            else
                plan.isMoreComing = true;
            return false;
        });
        changes.allow(built);
        plan.next = arrange(plan.mix, keep, when, musicEnd(),
                            {changes.enabled() ? &changes : nullptr, &before, exitOf(plan.mix, keep, when),
                             plan.isMoreComing, isFalling(heard, keep, when),
                             [&](const PlacedSong &before, const PlacedSong &after) {
                                 return choiceBetween(plan.choices, before.entryId, after.entryId);
                             },
                             asks, exitWishOf(plan.mix, keep, when)});
        if (asks)
            return plan;
        // A song whose turn came goes ahead of the ones that were not read in time.
        for (std::size_t i = 0, settled = std::max(keep, settledSongs(plan.mix, moment())); i < settled; ++i)
        {
            const auto song = std::ranges::find(queue, plan.mix.songs[i].entryId, &QueueEntry::id);
            for (auto other = queue.begin(); other != song; ++other)
                if (!contains(heard.songs, other->id, &PlacedSong::entryId))
                    plan.late.emplace_back(other->id, song->id);
            plan.queue.push_back(*song);
            queue.erase(song);
        }
        plan.queue.insert(plan.queue.end(), queue.begin(), queue.end());
        std::set<Id> importedMedia;
        const auto ensureMedia = [&](const Id &mediaId) {
            if (importedMedia.contains(mediaId) || contains(from.media, mediaId, &MediaItem::id))
                return;
            if (const auto known = read.find(mediaId); known != read.end())
            {
                const auto &item = known->second.media;
                plan.commands.push_back(ImportMediaCommand{item.id, item.path, item.hash, item.durationSamples,
                                                           item.title, item.artist, item.mashup});
                importedMedia.insert(mediaId);
            }
        };
        std::vector<Command> unlinks, links;
        for (const auto &song : before.songs)
        {
            if (contains(plan.mix.songs, song.clip.id, clipId))
                continue;
            const auto entry = std::ranges::find(plan.queue, song.entryId, &QueueEntry::id);
            if (entry == plan.queue.end())
                continue;
            // Clear clipId before RemoveTrackCommand so the entry stays in the queue.
            unlinks.push_back(LinkQueueEntryCommand{song.entryId, song.clip.mediaId, std::nullopt});
            entry->mediaId = song.clip.mediaId;
            entry->clipId.reset();
            plan.unmounted.push_back(song);
        }
        for (const auto &song : plan.mix.songs)
        {
            if (contains(before.songs, song.clip.id, clipId))
                continue;
            const auto &mediaId = song.clip.mediaId;
            ensureMedia(mediaId);
            links.push_back(LinkQueueEntryCommand{song.entryId, mediaId, song.clip.id});
            auto &entry = *std::ranges::find(plan.queue, song.entryId, &QueueEntry::id);
            entry.mediaId = mediaId;
            entry.clipId = song.clip.id;
        }
        for (auto &entry : plan.queue)
        {
            if (entry.mediaId || contains(plan.mix.songs, entry.id, &PlacedSong::entryId))
                continue;
            const auto known = memory.find(entry.id);
            if (known == memory.end() || known->second.gone || known->second.mediaId.empty())
                continue;
            const auto &mediaId = known->second.mediaId;
            ensureMedia(mediaId);
            links.push_back(LinkQueueEntryCommand{entry.id, mediaId, std::nullopt});
            entry.mediaId = mediaId;
        }
        const auto moves = movesTo(plan.queue, std::move(order));
        plan.structural =
            !plan.commands.empty() || !unlinks.empty() || !links.empty() || !moves.empty() ||
            !std::ranges::equal(before.songs, plan.mix.songs, {}, &PlacedSong::entryId, &PlacedSong::entryId);
        for (const auto &group : {unlinks, commandsBetween(before, plan.mix), links, moves})
            plan.commands.insert(plan.commands.end(), group.begin(), group.end());
        return plan;
    }

    // The project is now, or is about to be, like the plan says.
    void remember(const Plan &plan)
    {
        if (plan.reopened > 0)
            opened.songs.assign(saved.songs.begin(), saved.songs.begin() + std::ptrdiff_t(plan.reopened));
        else
            keepOpened(plan.kept);
        followedChoices = plan.choices;
        isAsOpened = false;
        if (plan.kept > 0 && !exitOf(plan.mix, plan.kept, plan.when))
            memory[plan.mix.songs[plan.kept - 1].entryId].skip.reset();
        for (const auto &[song, ahead] : plan.late)
            if (auto &passed = memory[song].passedBy; !contains(passed, ahead))
                passed.push_back(ahead);
        for (auto i = plan.kept; i < plan.mix.songs.size(); ++i)
        {
            const auto &song = plan.mix.songs[i];
            if (auto &speeds = memory[song.entryId].speeds; !contains(speeds, song.clip.speed))
                speeds.push_back(song.clip.speed);
        }
        for (const auto &song : plan.unmounted)
            memory[song.entryId].unmounted = song;
        for (const auto &song : plan.mix.songs)
            memory[song.entryId].unmounted.reset();
        lastFalls =
            !plan.mix.songs.empty() && plan.mix.songs.back().clip.fadeOutBeats > 0 && (plan.isMoreComing || lastFalls);
        unfinished = changes.unfinished();
        // With a limit, outlook() still needs the answers about the songs that are out.
        if (!mixedAhead)
            changes.forgetAllBut(plan.mix);
    }

    // The playback jumped back to before the point where Next was pressed, so the song goes on to its own end again.
    bool isBackBeforeSkip(const PlacedSong &song, const Moment &when) const
    {
        const auto known = memory.find(song.entryId);
        if (known == memory.end() || !known->second.skip || when.now >= song.start + known->second.skip->at)
            return false;
        const auto &late = known->second.skip->saved;
        if (!late)
            return true;
        // What was saved only comes back while the next song can still change, and if its file is ready or may still
        // come. Otherwise that song would be silent.
        const auto start = song.start + late->changeAt;
        const NextChange change{late->mediaId, late->speed, start, start};
        return start > when.editable && change.canBeOnBeat(changes, when, timeline().sampleRate);
    }

    // After anything changes, puts in the mix what can be there and takes out of the queue what cannot come, in an
    // automatic step. It fails during a drag, and then the next update tries again.
    // Only an update goes on with the changes left for later, so a request that is refused leaves the project as it
    // was.
    // With `target`, the mix is the one for a jump to there that comes right after this.
    bool follow(bool isUpdate = false, const std::optional<std::int64_t> &target = {})
    {
        // Nothing after the jump was heard yet, so all of it can change, as with the sound paused.
        const auto when = target ? momentAt(*target, false, timeline().sampleRate) : moment();
        const auto settled = settledToFollow(when);
        // Not even the end of the last song, which an analysis would write again.
        if (isAsOpened && !isReading() && !hasLost() && !windowNeedsMore(when) && settled == timeline().songs.size())
        {
            analysesChanged = false;
            return true;
        }
        const auto isBack = [&](const PlacedSong &song) { return isBackBeforeSkip(song, when); };
        const bool isDecided = isEndDecided(settled, when);
        const bool isBeforeEnd =
            std::exchange(wasEndDecided, isDecided) && !isDecided && followed && settled <= followed->settled;
        // Changes that were already decided may have time again.
        const bool wentBack =
            (followed && settled < followed->settled) || isBeforeEnd || std::ranges::any_of(timeline().songs, isBack);
        const bool decided = !next || next->onBeat == next->canBeOnBeat(changes, when, timeline().sampleRate);
        if (!wentBack && !analysesChanged && !(isUpdate && unfinished) && decided &&
            followed == followKey(settled, when))
            return true;
        for (const auto &entry : project().queue)
            if (isLost(entry) && !std::exchange(memory[entry.id].gone, true))
                show(Notice::Tone::Error, "Retiramos " + entry.fileName +
                                              " da fila porque não sabemos onde está o arquivo. Adicione de novo.");
        const bool isLate = leaveAsSaved(settled, when);
        const auto restored = songsToRestore(settled, when);
        auto plan = bring(project(), project().queue, restored > 0 ? saved : timeline(), std::max(settled, restored),
                          when, kBuiltAtOnce, false, false);
        plan.reopened = restored;
        // What cannot wait for the changes that are still to be built.
        const bool now = plan.structural || wentBack || isLate || isEndOther(plan) || plan.choices != followedChoices ||
                         (plan.next && plan.next->onBeat != isNextOnBeat(settled));
        const bool later = analysesChanged || unfinished;
        // A record alone would only make the project look different from the saved one. transitionInto() does without
        // it.
        const bool isHeard = std::ranges::any_of(plan.commands, [](const Command &command) {
            return !std::holds_alternative<SetTransitionInfoCommand>(command) &&
                   !std::holds_alternative<RemoveTransitionInfoCommand>(command);
        });
        if ((now || (later && !changes.unfinished())) && isHeard &&
            !bus.executeAutomaticGroup("Montar a mixagem", plan.commands).ok)
            return false;
        for (const auto &song : plan.mix.songs)
            if (isBack(song))
                memory[song.entryId].skip.reset();
        remember(plan);
        next = plan.next;
        analysesChanged = false;
        followed = followKey(settledToFollow(when), when);
        wasEndDecided = isEndDecided(followed->settled, when);
        return true;
    }
    // When settledToFollow() gives up on a change that was saved, because its file is late, the song still gives way at
    // the same point. Without the file the next one would be silent there, and nobody knows whether the person asked
    // for that change or the app chose it.
    bool leaveAsSaved(std::size_t settled, const Moment &when)
    {
        const auto count = openedSongs(project().queue);
        if (settled == 0 || settled >= count)
            return false;
        const auto &song = timeline().songs[settled - 1];
        // A cut stays where it is by itself.
        if (song.transition && song.transition->type == TransitionType::Cut)
            return false;
        const auto &next = timeline().songs[settled];
        memory[song.entryId].skip = {when.now - song.start, next.entryId,
                                     Memory::Skip::Saved{changeStart(timeline(), settled) - song.start, count,
                                                         next.clip.mediaId, next.clip.speed}};
        return true;
    }
    // How many songs are again as saved, because the playback went back to before leaveAsSaved(). The file may still
    // come in time.
    std::size_t songsToRestore(std::size_t settled, const Moment &when) const
    {
        for (const auto &song : timeline().songs)
            if (isBackBeforeSkip(song, when))
                if (const auto &late = memory.at(song.entryId).skip->saved)
                {
                    const auto count = std::min(late->songs, songsAsSaved(project().queue, saved, settled, when));
                    return count > settled ? count : 0;
                }
        return 0;
    }
    // The songs that follow() leaves where they are. When the next one is about to enter and its file is not ready, a
    // change of plans is better than silence.
    std::size_t settledToFollow(const Moment &when) const
    {
        const auto &songs = timeline().songs;
        const auto settled = settledSongs(timeline(), when);
        const auto kept = std::max(settled, openedSongs(project().queue));
        if (!changes.enabled())
            return kept;
        const auto isReady = [&](const PlacedSong &song) {
            return changes.canPlay(song.clip.mediaId, song.clip.speed);
        };
        if (settled >= 2 && changeStart(timeline(), settled - 1) > when.now && !isReady(songs[settled - 1]))
            return settled - 1;
        // While it is paused, the file still has time.
        if (settled < kept && playing())
        {
            const auto &clip = songs[settled].clip;
            const auto start = changeStart(timeline(), settled);
            const NextChange coming{clip.mediaId, clip.speed, start, start};
            if (!coming.canBeOnBeat(changes, when, timeline().sampleRate))
                return settled;
        }
        return kept;
    }
    // Whether the last song that is ready already falls, or ends too soon for that. A jump back gives it time again.
    bool isEndDecided(std::size_t settled, const Moment &when) const
    {
        const auto &songs = timeline().songs;
        return isFalling(timeline(), settled, when) ||
               (settled > 0 && settled == songs.size() && songs.back().end <= when.editable);
    }
    // Whether the last song has to start or stop falling at its end. A fade that a command gave it is not of the app.
    bool isEndOther(const Plan &plan) const
    {
        const auto &songs = timeline().songs;
        return (plan.isMoreComing || lastFalls) && !songs.empty() && !plan.mix.songs.empty() &&
               songs.back().clip.fadeOutBeats != plan.mix.songs.back().clip.fadeOutBeats;
    }
    // Whether the project has the change after this many songs on the beat.
    bool isNextOnBeat(std::size_t settled) const
    {
        return isOnBeat(timeline(), settled);
    }

    // The automatic order (RF-31).

    bool choosesOrder() const
    {
        return ordering.inBackground && changes.enabled() && !project().queueShuffle;
    }

    // How many songs of the queue, from the first, the app leaves where they are, and the seconds until the change into
    // the next one.
    struct Kept
    {
        std::size_t songs = 0;
        std::optional<double> untilChange;
    };
    Kept keptByOrder(const Moment &when) const
    {
        const auto &queue = project().queue;
        const auto &mix = timeline();
        if (mix.songs.empty() || isUnheard())
            return {};
        Kept kept;
        const auto current = currentIndex(mix, when.now);
        const auto last = std::max(settledSongs(mix, when), current + 1) - 1;
        const auto place = std::ranges::find(queue, mix.songs[last].entryId, &QueueEntry::id);
        kept.songs = std::size_t(place - queue.begin()) + 1;
        if (current + 1 < mix.songs.size())
            kept.untilChange = double(changeStart(mix, current + 1) - when.now) / mix.sampleRate;
        // Every upcoming mounted song within 30 s stays in place, even past a short settled song or unread ones.
        for (auto i = last + 1;
             i < mix.songs.size() && double(changeStart(mix, i) - when.now) / mix.sampleRate < kNextStays; ++i)
            if (const auto next = std::ranges::find(queue, mix.songs[i].entryId, &QueueEntry::id); next != queue.end())
                kept.songs = std::max(kept.songs, std::size_t(next - queue.begin()) + 1);
        return kept;
    }
    // The same when songs come in by themselves. They go after the ones that were saved, also after Play, because
    // nobody could put the changes between those together again (#320, #441).
    Kept keptByArrival(const Moment &when) const
    {
        auto kept = keptByOrder(when);
        const auto &queue = project().queue;
        if (hasSavedOrder)
            for (std::size_t i = kept.songs; i < queue.size(); ++i)
                if (contains(savedQueue, queue[i].id, &QueueEntry::id))
                    kept.songs = i + 1;
        return kept;
    }

    // Once for all the songs that arrived, when their last analysis ends, or with what is known when the next change is
    // near. What the person does with the songs never asks for it.
    void chooseOrder()
    {
        // An answer from before the shuffle never comes after it.
        if (project().queueShuffle)
            calculation.reset();
        if (!choosesOrder() || bus.hasActiveTransaction())
            return;
        if (orderHeld.use_count() > 1 || (orderWaits && editedPlace(moment())))
            return;
        const auto when = moment();
        const auto kept = keptByArrival(when);
        if (calculation && !takeOrder(kept.songs, when))
            return;

        const auto &queue = project().queue;
        if (kept.songs >= queue.size())
            return;
        std::set<Id> known;
        bool isNew = false, isWaiting = false;
        // The last one that stays also counts, because the others follow it.
        for (auto i = std::max<std::size_t>(kept.songs, 1) - 1; i < queue.size(); ++i)
        {
            const auto &entry = queue[i];
            const bool isKnown =
                entry.mediaId && (changes.analysisOf(*entry.mediaId) ||
                                  analyses.read(*entry.mediaId, std::nullopt).state == SongAnalyses::State::Failed);
            if (isKnown)
                known.insert(entry.id);
            if (!memory[entry.id].arranged)
                (isKnown ? isNew : isWaiting) = true;
        }
        const bool isNear = playing() && kept.untilChange && *kept.untilChange < kLastOrder;
        if (isNew && (!isWaiting || isNear))
            askOrder(kept.songs, std::move(known));
    }

    TraitsOf traits() const
    {
        return [this](const Id &mediaId) {
            const auto analysis = changes.analysisOf(mediaId);
            return analysis ? std::optional(mix::describeSong(*analysis)) : std::nullopt;
        };
    }
    // Of the group that this song plays in. Absent when it plays at its own speed.
    std::optional<double> groupBpmOf(const Id &entry) const
    {
        const auto song = std::ranges::find(timeline().songs, entry, &PlacedSong::entryId);
        if (song == timeline().songs.end() || song->clip.speed == 1)
            return {};
        const auto known = traits()(song->clip.mediaId);
        return known && known->bpm ? std::optional(*known->bpm * song->clip.speed) : std::nullopt;
    }

    void askOrder(std::size_t keep, std::set<Id> known)
    {
        const auto &queue = project().queue;
        // New songs go to the end, so anything before the last one that was seen was seen too.
        auto seen = queue.size();
        while (seen > 0 && !memory[queue[seen - 1].id].seen)
            --seen;
        const auto groupBpm = keep > 0 ? groupBpmOf(queue[keep - 1].id) : std::nullopt;

        calculation = std::make_shared<Calculation>();
        calculation->queue = queue;
        calculation->keep = keep;
        calculation->known = std::move(known);
        ordering.inBackground(
            [asked = calculation, question = queueToOrder(withJoinedFixed(queue), keep, seen, groupBpm, traits())] {
                auto order = mix::orderQueue(question);
                const std::scoped_lock lock(asked->mutex);
                asked->order = std::move(order);
            });
    }

    // The mix with the songs of `from` in the order of `queue`, whose first `keep` stay as they are.
    Plan reorder(const ProjectSnapshot &from, std::vector<QueueEntry> queue, std::size_t keep, const Moment &when)
    {
        const auto isKept = [&](const PlacedSong &song) {
            const auto end = queue.begin() + std::ptrdiff_t(keep);
            return std::ranges::find(queue.begin(), end, song.entryId, &QueueEntry::id) != end;
        };
        // Some of the songs that stay may not be in the mix yet.
        const auto mixed = std::max(std::size_t(std::ranges::count_if(timeline().songs, isKept)), openedSongs(queue));
        return bring(from, std::move(queue), timeline(), mixed, when);
    }

    // Puts the queue in the order that was calculated, in an automatic step. False while there is no answer.
    bool takeOrder(std::size_t keep, const Moment &when)
    {
        std::optional<std::vector<mix::OrderedSong>> order;
        {
            const std::scoped_lock lock(calculation->mutex);
            order = std::exchange(calculation->order, std::nullopt);
        }
        if (!order)
            return false;
        const auto asked = std::exchange(calculation, nullptr);
        // For another queue, or with another song playing, the answer may be another one.
        if (keep != asked->keep || !std::ranges::equal(project().queue, asked->queue, [](const auto &a, const auto &b) {
                return a.id == b.id && a.fixed == b.fixed && a.chosenTransition == b.chosenTransition;
            }))
            return true;

        std::vector queue(asked->queue.begin(), asked->queue.begin() + std::ptrdiff_t(keep));
        for (const auto &song : *order)
            queue.push_back(*std::ranges::find(project().queue, song.id, &QueueEntry::id));
        if (!std::ranges::equal(queue, asked->queue, {}, &QueueEntry::id, &QueueEntry::id))
        {
            const auto plan = reorder(project(), std::move(queue), keep, when);
            if (!bus.executeAutomaticGroup("Ordenar a fila", plan.commands).ok)
                return true;
            remember(plan);
            next = plan.next;
            followed = followKey(settledToFollow(when), when);
        }
        for (const auto &entry : asked->queue)
        {
            auto &song = memory[entry.id];
            song.seen = true;
            song.arranged = song.arranged || asked->known.contains(entry.id);
        }
        return true;
    }

    // Shuffle (RF-31).

    // Whether the sound of this song of the queue goes on in the one after it, or the one before it goes on in this
    // one. The app never puts another song between a mashup and the two that it joins (#536), nor between these two
    // while it is being made (#595).
    bool isJoined(const std::vector<QueueEntry> &queue, std::size_t index) const
    {
        project();
        const auto coming = mashups.joining();
        const auto isJoinedToNext = [&](std::size_t i) {
            if (i + 1 >= queue.size())
                return false;
            if (coming && queue[i].id == coming->first && queue[i + 1].id == coming->second)
                return true;
            if (!hasBridge)
                return false;
            const auto *from = mediaOf(queue[i], project()), *to = mediaOf(queue[i + 1], project());
            return from && to && goesOn(*from, *to);
        };
        return isJoinedToNext(index) || (index > 0 && isJoinedToNext(index - 1));
    }
    std::vector<QueueEntry> withJoinedFixed(const std::vector<QueueEntry> &queue) const
    {
        auto fixed = queue;
        for (std::size_t i = 0; i < queue.size(); ++i)
            fixed[i].fixed = fixed[i].fixed || isJoined(queue, i);
        return fixed;
    }

    // The queue after `change`, which takes the songs that a mashup joins for fixed, so that they stay together, and
    // also the two of the open editor. Not these when the person let the order separate them.
    template <class Change>
    std::vector<QueueEntry> keepingTogether(std::vector<QueueEntry> queue, const Moment &when, Change &&change)
    {
        std::set<Id> held;
        const bool isEditing = orderWaits && editedPlace(when);
        for (std::size_t i = 0; i < queue.size(); ++i)
            if ((isJoined(queue, i) || (isEditing && (queue[i].id == editing->from || queue[i].id == editing->to))) &&
                !std::exchange(queue[i].fixed, true))
                held.insert(queue[i].id);
        queue = change(std::move(queue));
        for (auto &entry : queue)
            entry.fixed = entry.fixed && !held.contains(entry.id);
        return queue;
    }

    // The drawn queue without a file that did not open, which must not leave the others in the places that they took
    // because of it. The songs up to `last` stay where they are.
    std::vector<QueueEntry> withoutLost(std::vector<QueueEntry> queue, const Id &entry, const Id &last,
                                        const Moment &when)
    {
        const auto place = std::ranges::find(queue, last, &QueueEntry::id);
        const auto front = place == queue.end() ? 0 : std::size_t(place - queue.begin()) + 1;
        return keepingTogether(std::move(queue), when,
                               [&](auto now) { return withoutInserted(std::move(now), front, entry); });
    }

    std::optional<CommandError> setShuffle(bool on)
    {
        follow();
        if (project().queueShuffle == on)
            return {};
        const auto when = moment();
        const auto keep = keptByOrder(when).songs;
        auto queue = project().queue;
        if (on)
            queue = keepingTogether(std::move(queue), when,
                                    [&](auto now) { return shuffleOrder(std::move(now), keep, draws()); });
        auto after = project();
        after.queueShuffle = on;
        auto plan = reorder(after, std::move(queue), keep, when);
        plan.commands.insert(plan.commands.begin(), SetQueueShuffleCommand{on});
        if (const auto result = bus.executeGroup(on ? "Ligar o aleatório" : "Desligar o aleatório", plan.commands);
            !result.ok)
            return CommandError{result.error->code, "Não foi possível mudar o modo agora. Tente de novo."};
        remember(plan);
        shuffleChanged(on, project().queue);
        return {};
    }
    void shuffleChanged(bool on, const std::vector<QueueEntry> &queue)
    {
        calculation.reset();
        hasSavedOrder = false;
        // The next updates order all of them again, as if they had just arrived.
        if (!on)
            for (const auto &entry : queue)
                memory[entry.id].seen = memory[entry.id].arranged = false;
    }

    // The queue with one more song, in a drawn place among the ones that are still to come.
    std::vector<QueueEntry> withDrawn(const QueueEntry &entry, std::size_t keep, const Moment &when)
    {
        return keepingTogether(project().queue, when,
                               [&](auto now) { return insertShuffled(std::move(now), keep, entry, draws()); });
    }

    // Puts a new song in the queue, in a step of the person. The mix follows in the next update.
    bool enqueue(const Id &entry, const std::string &name)
    {
        const AddToQueueCommand adding{entry, name};
        if (!project().queueShuffle)
            return bus.execute(adding).ok;
        const auto when = moment();
        const auto queue = withDrawn({entry, name}, keptByArrival(when).songs, when);
        std::vector<Id> order;
        for (const auto &other : project().queue)
            order.push_back(other.id);
        order.push_back(entry);
        auto commands = movesTo(queue, std::move(order));
        commands.insert(commands.begin(), adding);
        // During a drag there are no groups, and all of it belongs to the step of the drag.
        if (bus.hasActiveTransaction())
            return std::ranges::all_of(commands, [&](const Command &command) { return bus.execute(command).ok; });
        return bus.executeGroup("Adicionar à fila", commands).ok;
    }

    // The suggestion of the next song (RF-39).

    // What may show at this moment, or null. It asks mix/ again only when the answer may be another one.
    const Suggestions::Proposal *suggestionNow(const Moment &when)
    {
        const auto &mix = timeline();
        suggestions.lookAtChoices(project().queue);
        // The order that the app is choosing may already put that song there.
        if (!suggestions.areOn() || calculation || mix.songs.empty())
            return nullptr;
        const auto current = currentIndex(mix, when.now);
        const auto &playing = mix.songs[current];
        const auto &queue = project().queue;
        suggestions.look(playing.entryId, queue);
        const auto keep = std::size_t(std::ranges::find(queue, playing.entryId, &QueueEntry::id) - queue.begin()) + 1;
        const auto stays = [&](std::size_t index) { return staysInPlace(queue, index) || isJoined(queue, index); };
        if (suggestions.isSilent(playing.entryId) || keep >= queue.size() || stays(keep))
            return nullptr;
        // Later there may be no time to prepare another song.
        if (current + 1 >= mix.songs.size() ||
            double(changeStart(mix, current + 1) - when.now) <= kNextStays * mix.sampleRate)
            return nullptr;

        Suggestions::Question question{playing.entryId,
                                       changes.analysisOf(playing.clip.mediaId) != nullptr,
                                       playing.clip.speed,
                                       playing.clip.sourceOffsetSamples,
                                       {}};
        for (auto i = keep; i < queue.size(); ++i)
        {
            const auto *media = mediaOf(queue[i], project());
            const bool isKnown = media && changes.analysisOf(media->id);
            question.queue.push_back({queue[i].id, stays(i), isKnown, queue[i].chosenTransition});
        }
        if (!suggestions.isAnswered(question))
        {
            auto proposal = propose(playing, keep);
            suggestions.answer(std::move(question), std::move(proposal));
        }
        const auto &proposal = suggestions.proposal();
        return proposal ? &*proposal : nullptr;
    }

    // `playing` is the last of the first `keep` songs of the queue.
    std::optional<Suggestions::Proposal> propose(const PlacedSong &playing, std::size_t keep) const
    {
        const auto &mix = timeline();
        const auto outgoing = changes.analysisOf(playing.clip.mediaId);
        if (!outgoing || outgoing->sampleRate != mix.sampleRate)
            return {};
        const auto best = mix::suggestNext(
            queueToOrder(withJoinedFixed(project().queue), keep, keep, groupBpmOf(playing.entryId), traits()));
        if (!best)
            return {};
        PlacedSong candidate;
        if (const auto song = std::ranges::find(mix.songs, best->id, &PlacedSong::entryId); song != mix.songs.end())
            candidate = *song;
        else
        {
            const auto entry = std::ranges::find(project().queue, best->id, &QueueEntry::id);
            const auto *item = entry == project().queue.end() ? nullptr : mediaOf(*entry, project());
            if (!item)
                return {};
            candidate.entryId = entry->id;
            candidate.clip.mediaId = item->id;
            candidate.clip.lengthSamples = item->durationSamples;
            candidate.fileSamples = item->durationSamples;
        }
        const auto incoming = changes.analysisOf(candidate.clip.mediaId);
        if (!incoming || incoming->sampleRate != mix.sampleRate)
            return {};
        // What plays after the person accepts.
        const auto [from, to] = forChange(mix, playing, candidate, musicEnd());
        const auto choices = mix::transitionChoices({*outgoing, from}, {*incoming, to}, mix.bpm);
        const auto chosen = choiceBetween(choicesOf(project().queue), playing.entryId, best->id);
        return Suggestions::Proposal{best->id,
                                     transitionOf(choices, chosen),
                                     suggestionReason(best->reason),
                                     {outgoing->audioSha256, incoming->audioSha256}};
    }

    std::optional<CommandError> acceptSuggestion(const Id &id)
    {
        // The page may answer to one that it had on the screen a moment ago.
        const auto when = moment();
        if (const auto editor = editorNow(when); editor && editor->suggestion && editor->suggestion->id == id)
        {
            const auto offer = suggestions.editorOffer().value();
            if (auto error =
                    applyTransition(editor->id, offer.suggestion.transition.type, offer.suggestion.transition.beats))
                return error;
            suggestions.accept(editor->song, offer);
            return {};
        }
        const auto *proposal = suggestionNow(when);
        if (!proposal || proposal->id != id)
            return refused(kNoLongerHolds);
        const auto accepted = *proposal;
        if (auto error = move(accepted.song, std::nullopt))
            return error;
        suggestions.accept(accepted);
        return {};
    }

    // The transition into a song of the queue, changed by hand (ADR 0013).

    // The duration of this type with these beats, if it fits between the two songs.
    static std::optional<ShownTransition> fitting(const mix::TransitionChoices &fits, TransitionType type, double beats)
    {
        if (type == TransitionType::Cut)
            return beats == 0 ? std::optional(ShownTransition{type, 0, 0}) : std::nullopt;
        const auto *duration = mix::findDuration(fits.types.at(type), beats);
        return duration ? std::optional(ShownTransition{type, duration->beats, double(duration->seconds)})
                        : std::nullopt;
    }
    // What plays between two songs: what the person chose or, when that does not fit, what buildTransition() uses.
    static ShownTransition transitionOf(const mix::TransitionChoices &fits,
                                        const std::optional<ChosenTransition> &chosen)
    {
        if (chosen)
            if (const auto shown = fitting(fits, chosen->type, chosen->beats))
                return *shown;
        return fitting(fits, fits.best, *fits.types.at(fits.best).usual).value();
    }
    // The one that the mix has, or will have, into this entry of the queue, from the one right before it.
    std::optional<ShownTransition> transitionInto(const Id &entry, const Moment &when)
    {
        const auto &queue = project().queue;
        const auto &mix = outlook();
        const auto place = std::ranges::find(queue, entry, &QueueEntry::id);
        const auto song = std::ranges::find(mix.songs, entry, &PlacedSong::entryId);
        if (place == queue.begin() || place == queue.end() || song == mix.songs.begin() || song == mix.songs.end())
            return {};
        const auto &from = *std::prev(song);
        if (from.entryId != std::prev(place)->id || goesOn(from, *song))
            return {};
        const auto index = std::size_t(song - mix.songs.begin());
        if (hasRecord(from, *song))
            return recorded(mix, index);
        if ((analysesChanged || unfinished || ahead.unfinished) && index >= openedSongs(queue))
            return {};
        return withoutRecord(mix, index, when);
    }
    // The project keeps fewer decimals of the beats than mix/ gives, and the seconds are only for reading.
    static bool isSameTransition(const ShownTransition &a, const ShownTransition &b)
    {
        return a.type == b.type && quantizeDouble(a.beats) == quantizeDouble(b.beats);
    }
    static bool hasRecord(const PlacedSong &from, const PlacedSong &to)
    {
        return from.transition && from.transition->toClipId == to.clip.id;
    }
    // What the record says of the change into this song. There has to be one.
    ShownTransition recorded(const Timeline &mix, std::size_t index) const
    {
        const auto &record = *mix.songs[index - 1].transition;
        const auto known = changes.secondsOf(mix.songs[index - 1], mix.songs[index]);
        const auto seconds = known ? double(*known) : std::round(changeSeconds(mix, index));
        return {record.type, record.lengthBeats, record.type == TransitionType::Cut ? 0 : seconds};
    }
    // `transition` is what plays from `from` into `to`, in a queue with these choices.
    static PlannedTransition planned(const ShownTransition &transition, const Choices &choices, const Id &from,
                                     const Id &to)
    {
        const auto chosen = choiceBetween(choices, from, to);
        return {transition, from,
                chosen && chosen->type == transition.type &&
                    quantizeDouble(chosen->beats) == quantizeDouble(transition.beats)};
    }

    PlannedTransitions plannedTransitions(const std::vector<Command> &commands, const std::vector<QueueEntry> &asked)
    {
        const auto when = moment();
        std::vector<QueueEntry> queue;
        const auto edits = refit(commands, project(), held(when), &queue).commands;
        Timeline mix;
        if (!edits.empty())
        {
            auto after = asAsked(edits, std::move(queue), asked);
            if (!after)
                after = withEdits(edits);
            if (!after)
                return {};
            queue = after->queue;
            auto plan = planWith(edits, *std::move(after), when, true);
            // Without a limit it is the same, and copying it takes time.
            mix = mixedAhead ? lookAhead(queue, plan.mix, true) : std::move(plan.mix);
        }
        const auto choices = choicesOf(asked);
        const bool sameQueue = std::ranges::equal(queue, asked, [](const QueueEntry &a, const QueueEntry &b) {
            return a.id == b.id && a.chosenTransition == b.chosenTransition;
        });
        PlannedTransitions all;
        for (std::size_t i = 1; i < asked.size(); ++i)
        {
            const auto &from = asked[i - 1].id, &to = asked[i].id;
            // The project moved on since the request began, and the two no longer agree about this song.
            if (!sameQueue && !isSameChange(queue, asked, to))
                continue;
            std::optional<ShownTransition> shown;
            if (edits.empty())
                shown = transitionInto(to, when);
            else
            {
                const auto song = std::ranges::find(mix.songs, to, &PlacedSong::entryId);
                if (song == mix.songs.begin() || song == mix.songs.end() || std::prev(song)->entryId != from ||
                    goesOn(*std::prev(song), *song))
                    continue;
                const auto index = std::size_t(song - mix.songs.begin());
                if (hasRecord(*std::prev(song), *song))
                    shown = recorded(mix, index);
                else
                    shown = withoutRecord(mix, index, when);
            }
            if (shown)
                all.emplace(to, planned(*shown, choices, from, to));
        }
        return all;
    }

    // The change of 3 s that was put in the mix before the analyses of both songs ended. When they lead to the same
    // sound, follow() writes no record, but the person may still choose another transition (#472). Nothing while the
    // app may still put a better one there, or when it is too late to choose.
    std::optional<ShownTransition> withoutRecord(const Timeline &mix, std::size_t index, const Moment &when) const
    {
        if (index < settledSongs(mix, when) || !isAnalyzed(mix.songs[index - 1], mix) ||
            !isAnalyzed(mix.songs[index], mix))
            return {};
        return plainChange(mix, index);
    }
    ShownTransition plainChange(const Timeline &mix, std::size_t index) const
    {
        const auto &from = mix.songs[index - 1];
        const auto seconds = changeSeconds(mix, index);
        if (seconds <= 0)
            return {TransitionType::Cut, 0, 0};
        const auto bpm = changes.analysisOf(from.clip.mediaId)->beats.bpm;
        return {TransitionType::Crossfade,
                quantizeDouble(seconds * (bpm > 0 ? bpm : Tempo{}.bpm) * from.clip.speed / 60), std::round(seconds)};
    }
    // Whether the mix already has this change into the song. `there` is what its record stands for.
    bool isInMix(const ShownTransition &wanted, const Timeline &mix, std::size_t index,
                 const ShownTransition &there) const
    {
        if (hasRecord(mix.songs[index - 1], mix.songs[index]))
            return isSameTransition(wanted, there);
        const auto plain = plainChange(mix, index);
        // The place in beats may round it by a sample.
        return wanted.type == plain.type && std::abs(wanted.beats - plain.beats) < 0.001;
    }
    bool isAnalyzed(const PlacedSong &song, const Timeline &mix) const
    {
        const auto analysis = changes.analysisOf(song.clip.mediaId);
        return analysis && analysis->sampleRate == mix.sampleRate;
    }
    // Its analysis ended, and it is of no use.
    bool hasNoAnalysis(const PlacedSong &song, const Timeline &mix) const
    {
        return !isAnalyzed(song, mix) &&
               (changes.analysisOf(song.clip.mediaId) ||
                analyses.read(song.clip.mediaId, std::nullopt).state == SongAnalyses::State::Failed);
    }
    // Why a song without transitionInto() will not get one. Nothing while the app may still find it.
    std::optional<std::string> whyNoTransition(const Id &entry, const Moment &when)
    {
        const auto &queue = project().queue;
        const auto &mix = outlook();
        const auto place = std::ranges::find(queue, entry, &QueueEntry::id);
        const auto song = std::ranges::find(mix.songs, entry, &PlacedSong::entryId);
        if (place != queue.begin() && song != mix.songs.begin() && song != mix.songs.end() &&
            std::prev(song)->entryId == std::prev(place)->id)
        {
            if (goesOn(*std::prev(song), *song))
                return kGoesOn;
            if (hasNoAnalysis(*song, mix) || hasNoAnalysis(*std::prev(song), mix))
                return kPlainChange;
        }
        const auto &songs = timeline().songs;
        const auto mounted = std::ranges::find(songs, entry, &PlacedSong::entryId);
        if (mounted != songs.end() && std::size_t(mounted - songs.begin()) < settledSongs(timeline(), when))
            return kTooLateToChoose;
        return {};
    }

    // When this entry is a mashup joining the song right before it to the one right after it (#554).
    std::optional<Bridge> bridgeAt(const std::vector<QueueEntry> &queue, std::size_t index) const
    {
        project();
        if (!hasBridge || index == 0 || index + 1 >= queue.size())
            return {};
        const auto *from = mediaOf(queue[index - 1], project()), *mid = mediaOf(queue[index], project()),
                   *to = mediaOf(queue[index + 1], project());
        if (!from || !mid || !to || !goesOn(*from, *mid) || !goesOn(*mid, *to))
            return {};
        return Bridge{describeEntry(queue[index - 1]).name, describeEntry(queue[index + 1]).name};
    }
    // The bridge mashup right before `song`, when it joins the song before it to `song`.
    std::optional<Id> bridgeBefore(const std::vector<QueueEntry> &queue, const Id &song) const
    {
        project();
        if (!hasBridge)
            return {};
        const auto entry = std::ranges::find(queue, song, &QueueEntry::id);
        if (entry == queue.end() || entry - queue.begin() < 2)
            return {};
        const auto *from = mediaOf(*(entry - 2), project()), *mid = mediaOf(*(entry - 1), project()),
                   *to = mediaOf(*entry, project());
        if (from && mid && to && goesOn(*from, *mid) && goesOn(*mid, *to))
            return (entry - 1)->id;
        return {};
    }

    // Where the song that enters is in outlook(). Without it the editor is closed for good: its songs are no longer one
    // after the other, or the change between them started.
    std::optional<std::size_t> editedPlace(const Moment &when)
    {
        const auto place = placeInEditor(when);
        if (!place)
            editing.reset();
        return place;
    }
    std::optional<std::size_t> placeInEditor(const Moment &when)
    {
        if (!editing)
            return {};
        const auto &queue = project().queue;
        const auto &songs = outlook().songs;
        const auto entry = std::ranges::find(queue, editing->to, &QueueEntry::id);
        const auto song = std::ranges::find(songs, editing->to, &PlacedSong::entryId);
        if (editing->bridge)
        {
            if (entry != queue.end() && entry - queue.begin() >= 2 && (entry - 1)->id == *editing->bridge &&
                (entry - 2)->id == editing->from && bridgeBefore(queue, editing->to) == editing->bridge &&
                song != songs.end() && song - songs.begin() >= 2 && (song - 1)->entryId == *editing->bridge &&
                (song - 2)->entryId == editing->from)
                if (const auto place = std::size_t(song - songs.begin());
                    place - 1 > currentIndex(timeline(), when.now))
                    return place;
            return {};
        }
        if (entry != queue.begin() && entry != queue.end() && std::prev(entry)->id == editing->from &&
            song != songs.begin() && song != songs.end() && std::prev(song)->entryId == editing->from)
            if (const auto place = std::size_t(song - songs.begin()); place > currentIndex(timeline(), when.now))
                return place;
        return {};
    }

    // Why the transition into this song cannot change now.
    std::optional<CommandError> cannotEdit(const Id &id, const Moment &when, bool allowBridge = false)
    {
        return cannotEdit(id, project().queue, outlook(), when, allowBridge);
    }
    // The same in the queue and the mix that a request leads to.
    std::optional<CommandError> cannotEdit(const Id &id, const std::vector<QueueEntry> &queue, const Timeline &mix,
                                           const Moment &when, bool allowBridge = false)
    {
        const auto &songs = mix.songs;
        const auto entry = std::ranges::find(queue, id, &QueueEntry::id);
        if (entry == queue.end())
            return CommandError{ErrorCode::NotFound, kNotInQueue};
        const auto song = std::ranges::find(songs, id, &PlacedSong::entryId);
        // Also during the change into it.
        if (song != songs.end() && std::size_t(song - songs.begin()) <= currentIndex(mix, when.now))
            return refused(kAlreadyPlayed);
        const auto untouchable = held(when);
        if (const auto *why = untouchable.whyNot(id))
            return refused(*why);
        if (song == songs.end())
            return refused(kSongIsBeingRead);
        if (entry == queue.begin())
            return refused(kAlreadyPlayed);
        const auto bridge = allowBridge ? bridgeBefore(queue, id) : std::nullopt;
        if (bridge)
        {
            if (song - songs.begin() < 2 || (song - 1)->entryId != *bridge || (song - 2)->entryId != (entry - 2)->id)
                return refused("A música antes desta ainda está sendo lida.");
            const auto bridgePlace = std::size_t((song - 1) - songs.begin());
            if (bridgePlace <= currentIndex(mix, when.now))
                return refused(kAlreadyPlayed);
            if (const auto *why = untouchable.whyNot(*bridge))
                return refused(*why);
            if (bridgePlace == currentIndex(mix, when.now) + 1 && exitOf(mix, bridgePlace, when))
                return refused(kChangeIsStarting);
        }
        else
        {
            if (song == songs.begin() || std::prev(song)->entryId != std::prev(entry)->id)
                return refused("A música antes desta ainda está sendo lida.");
            if (goesOn(*std::prev(song), *song))
                return refused(kGoesOn);
        }
        const auto &before = bridge ? *(song - 2) : *std::prev(song);
        const auto isKnown = [&](const PlacedSong &each) { return isAnalyzed(each, mix); };
        const auto hasFailed = [&](const PlacedSong &each) { return hasNoAnalysis(each, mix); };
        if (!isKnown(*song))
            return refused(hasFailed(*song)
                               ? "Não conseguimos analisar esta música, então não dá para mudar a transição para ela."
                               : "Esta música ainda está sendo analisada.");
        if (!isKnown(before))
            return refused(
                hasFailed(before)
                    ? "Não conseguimos analisar a música antes desta, então não dá para mudar esta transição."
                    : "A música antes desta ainda está sendo analisada.");
        // The person already asked for the next song, and that change does not follow any choice.
        const auto place = std::size_t(song - songs.begin());
        if (!bridge && place == currentIndex(mix, when.now) + 1 && exitOf(mix, place, when))
            return refused(kChangeIsStarting);
        return {};
    }

    using Offered = std::map<TransitionType, TransitionEditor::Choice>;
    // Source-sample window and speed matching mix/TransitionBuild.cpp for a candidate duration.
    static std::optional<TransitionEditor::Window> windowOf(const mix::Duration &duration, const mix::MixSong &outSong,
                                                            const mix::MixSong &inSong, int sampleRate,
                                                            std::int64_t outDurationSamples,
                                                            std::int64_t inDurationSamples)
    {
        if (sampleRate <= 0)
            return {};
        const auto &outClip = outSong.clip, &inClip = inSong.clip;
        const double outSpeed = outClip.speed;
        if (const auto *aligned = std::get_if<mix::AlignedTransition>(&duration.plan))
        {
            const auto outStart = std::max<std::int64_t>(0, std::llround(aligned->entrySample));
            const auto outEnd = std::min<std::int64_t>(
                std::llround(aligned->entrySample + aligned->beats * aligned->beatSamples), outDurationSamples);
            const auto inStart = std::max<std::int64_t>(0, aligned->incomingStart);
            const double inSpeed = quantizeDouble(aligned->incomingSpeed);
            const double inFull = double(aligned->incomingStart) +
                                  aligned->beats * aligned->beatSamples / outSpeed * aligned->incomingSpeed;
            const auto inEnd =
                std::min<std::int64_t>(std::max<std::int64_t>(inStart, std::llround(inFull)), inDurationSamples);
            const double durationSeconds = double(std::max<std::int64_t>(0, outEnd - outStart)) / sampleRate / outSpeed;
            std::optional<int> bars;
            if (aligned->beats >= 4 && aligned->beats % 4 == 0)
                bars = aligned->beats / 4;
            return TransitionEditor::Window{outStart, outEnd, outSpeed, inStart, inEnd, inSpeed, durationSeconds, bars};
        }
        if (const auto *fade = std::get_if<mix::FadeTransition>(&duration.plan))
        {
            const auto outStart = std::max<std::int64_t>(0, std::llround(fade->outgoingFadeStart));
            const auto outEnd = std::min<std::int64_t>(std::llround(fade->outgoingEnd), outDurationSamples);
            const auto inStart = std::max<std::int64_t>(0, fade->incomingStart);
            const double inFull = std::max(fade->incomingFull, fade->bassFull);
            const auto inEnd =
                std::min<std::int64_t>(std::max<std::int64_t>(inStart, std::llround(inFull)), inDurationSamples);
            const double entry = (fade->entrySample - fade->outgoingFadeStart) / outSpeed;
            const double end = (double(outEnd) - fade->outgoingFadeStart) / outSpeed;
            const double whole = inFull - double(fade->incomingStart);
            const double durationSeconds = std::max(0.0, std::max(end, entry + whole)) / sampleRate;
            return TransitionEditor::Window{outStart, outEnd, outSpeed, inStart, inEnd, 1.0, durationSeconds, {}};
        }
        // Short 3 s crossfade without a beat grid (same formula as mix/TransitionBuild.cpp).
        const auto outEnd =
            std::min<std::int64_t>(outClip.sourceOffsetSamples + outClip.lengthSamples, outDurationSamples);
        const auto outPlayable = std::max<std::int64_t>(0, outEnd - outClip.sourceOffsetSamples);
        const auto inStart = std::max<std::int64_t>(0, inClip.sourceOffsetSamples);
        const auto inEndMax =
            std::min<std::int64_t>(inClip.sourceOffsetSamples + inClip.lengthSamples, inDurationSamples);
        const auto inPlayable = std::max<std::int64_t>(0, inEndMax - inStart);
        const auto outHeard = static_cast<std::int64_t>(std::floor(double(outPlayable) / outSpeed));
        const std::int64_t shortest = std::llround(mix::kShortCrossfadeSeconds * sampleRate);
        const auto sharedHeard = std::min({shortest, inPlayable / 2, outHeard / 2});
        const auto outStart =
            std::max<std::int64_t>(outClip.sourceOffsetSamples, outEnd - std::llround(double(sharedHeard) * outSpeed));
        const auto inEnd = std::min<std::int64_t>(inEndMax, inStart + sharedHeard);
        const double durationSeconds = double(std::max<std::int64_t>(0, sharedHeard)) / sampleRate;
        return TransitionEditor::Window{outStart, outEnd, outSpeed, inStart, inEnd, 1.0, durationSeconds, {}};
    }
    // What still has time. What is `there` stays: when it is too late for it, nothing can change any more.
    static Offered offered(
        const mix::TransitionChoices &all, const PlacedSong &from, const Moment &when,
        const std::optional<ShownTransition> &there,
        const std::function<std::optional<TransitionEditor::Window>(const mix::Duration &)> &window = {})
    {
        Offered choices;
        for (const auto &[type, fits] : all.types)
        {
            auto &choice = choices[type];
            choice = {{}, fits.usual, fits.reason, fits.blocked};
            for (const auto &duration : fits.durations)
            {
                const ShownTransition shown{type, duration.beats, double(duration.seconds)};
                const auto fall = mix::fallOf(duration, from.clip.speed);
                const auto start =
                    from.start - heardRange(from.clip).start + std::llround(fall.value_or(0) / from.clip.speed);
                if (fall && start < when.entry && !(there && isSameTransition(shown, *there)))
                    choice.reason = kTooLateForLonger;
                else
                    choice.durations.push_back({shown.beats, shown.seconds, window ? window(duration) : std::nullopt});
            }
            if (choice.durations.empty() && !fits.durations.empty())
                choice = {{}, {}, {}, kTooLateForLonger};
            else if (choice.usual &&
                     !contains(choice.durations, *choice.usual, &TransitionEditor::Choice::Duration::beats))
                choice.usual = choice.durations.back().beats;
        }
        return choices;
    }
    // What the editor starts with when the mix has the change of 3 s without a record: `best`, or what still fits.
    static ShownTransition startingWith(const Offered &choices, const ShownTransition &best)
    {
        for (const auto type : {best.type, TransitionType::Crossfade})
            if (const auto &choice = choices.at(type); choice.usual)
            {
                const auto same =
                    std::ranges::find(choice.durations, best.beats, &TransitionEditor::Choice::Duration::beats);
                const auto usual =
                    std::ranges::find(choice.durations, *choice.usual, &TransitionEditor::Choice::Duration::beats);
                const auto &duration = type == best.type && same != choice.durations.end() ? *same : *usual;
                return {type, duration.beats, duration.seconds};
            }
        return {TransitionType::Cut, 0, 0};
    }
    static std::variant<ShownTransition, CommandError> pick(const mix::TransitionChoices &fits, const Offered &choices,
                                                            TransitionType type, const std::optional<double> &beats)
    {
        const auto &choice = choices.at(type);
        if (choice.blocked)
            return refused(*choice.blocked);
        const auto wanted =
            beats || type == TransitionType::Cut ? fitting(fits, type, beats.value_or(0)) : std::nullopt;
        if (!wanted || (type != TransitionType::Cut &&
                        !contains(choice.durations, wanted->beats, &TransitionEditor::Choice::Duration::beats)))
            return refused(choice.reason.value_or("Esta troca não tem essa duração."));
        return *wanted;
    }

    // A choice in the queue and the mix that a request leads to.
    Room::RequestedTransition requested(const std::vector<QueueEntry> &queue, const Timeline &mix, const Id &song,
                                        TransitionType type, const std::optional<double> &beats, const Moment &when)
    {
        if (auto error = cannotEdit(song, queue, mix, when))
            return {std::move(error)};
        const auto to = std::ranges::find(mix.songs, song, &PlacedSong::entryId), from = std::prev(to);
        const auto question = forChange(mix, *from, *to, musicEnd());
        const auto fits = mix::transitionChoices({*changes.analysisOf(from->clip.mediaId), question.first},
                                                 {*changes.analysisOf(to->clip.mediaId), question.second}, mix.bpm);
        const auto index = std::size_t(to - mix.songs.begin());
        const auto there = hasRecord(*from, *to) ? recorded(mix, index) : plainChange(mix, index);
        // Only what the project already plays may start too soon. What the request asked for before has no such right.
        const auto &now = project().queue;
        const auto place = std::ranges::find(now, song, &QueueEntry::id);
        const bool isPair = place != now.end() && place != now.begin() && std::prev(place)->id == from->entryId;
        Room::RequestedTransition result;
        result.before = planned(there, choicesOf(queue), from->entryId, song);
        result.choices = offered(fits, *from, when, isPair ? std::optional(there) : std::nullopt);
        auto picked = pick(fits, result.choices, type, beats);
        if (auto *error = std::get_if<CommandError>(&picked))
            result.error = std::move(*error);
        else if (result.transition = std::get<ShownTransition>(picked); !isInMix(result.transition, mix, index, there))
            result.commands = {SetChosenTransitionCommand{
                song, ChosenTransition{type, quantizeDouble(result.transition.beats), from->entryId}}};
        return result;
    }

    // Whether the same song comes before this one in both queues, with the same choice.
    static bool isSameChange(const std::vector<QueueEntry> &a, const std::vector<QueueEntry> &b, const Id &song)
    {
        const auto inA = std::ranges::find(a, song, &QueueEntry::id), inB = std::ranges::find(b, song, &QueueEntry::id);
        if (inA == a.end() || inB == b.end())
            return inA == a.end() && inB == b.end();
        if (inA == a.begin() || inB == b.begin())
            return inA == a.begin() && inB == b.begin();
        return std::prev(inA)->id == std::prev(inB)->id && inA->chosenTransition == inB->chosenTransition;
    }

    // The project with these commands of QueueEdits, without entering it. Nothing when they do not fit.
    std::optional<ProjectSnapshot> withEdits(const std::vector<Command> &edits) const
    {
        auto after = project();
        if (edits.empty())
            return after;
        // They only touch the queue, and copying and checking 100 tracks would take most of the time of the tool.
        auto queueOnly = after;
        queueOnly.tracks.clear();
        queueOnly.transitions.clear();
        for (auto &entry : queueOnly.queue)
            entry.clipId.reset();
        const auto copy = Draft::open(queueOnly, 0);
        if (!copy || !copy.draft->executeGroup("Request", edits).ok)
            return {};
        auto queue = copy.draft->snapshot().queue;
        for (auto &entry : queue)
            if (const auto now = std::ranges::find(after.queue, entry.id, &QueueEntry::id); now != after.queue.end())
                entry.clipId = now->clipId;
        after.queue = std::move(queue);
        return after;
    }

    // The same, much faster, when the project did not move on since the request began: then these commands lead to the
    // queue of the draft. `queue` has the order that refit() says. Nothing when it is another one, or when it takes
    // withEdits() to know.
    std::optional<ProjectSnapshot> asAsked(const std::vector<Command> &edits, std::vector<QueueEntry> queue,
                                           const std::vector<QueueEntry> &asked) const
    {
        const auto &now = project();
        std::map<Id, std::optional<ChosenTransition>> choices;
        for (const auto &entry : now.queue)
            choices[entry.id] = entry.chosenTransition;
        bool isOn = now.queueShuffle;
        for (const auto &edit : edits)
        {
            if (const auto *choice = std::get_if<SetChosenTransitionCommand>(&edit))
                choices[choice->entryId] = choice->chosenTransition;
            else if (const auto *mode = std::get_if<SetQueueShuffleCommand>(&edit))
                isOn = mode->enabled;
        }
        if (!std::ranges::equal(queue, asked, [&](const QueueEntry &entry, const QueueEntry &other) {
                return entry.id == other.id && choices[other.id] == other.chosenTransition;
            }))
            return {};
        std::map<Id, const QueueEntry *> known;
        for (const auto &entry : now.queue)
            known[entry.id] = &entry;
        for (std::size_t i = 0; i < queue.size(); ++i)
        {
            queue[i] = asked[i];
            // The app may have read the file since then.
            const auto entry = known.find(queue[i].id);
            if (entry != known.end())
                queue[i].mediaId = entry->second->mediaId;
            queue[i].clipId = entry == known.end() ? std::nullopt : entry->second->clipId;
        }
        // For mounted songs bring() reads the clips from timeline(). Only an unmounted song needs the tracks
        // and media of the project.
        ProjectSnapshot after;
        if (std::ranges::any_of(queue, [](const QueueEntry &entry) { return !entry.clipId; }))
            after = now;
        after.queue = std::move(queue);
        after.queueShuffle = isOn;
        return after;
    }

    // The question is about the queue that the request would lead to now, so it goes the way of assemble() without
    // entering the project.
    Room::RequestedTransition chooseTransition(const std::vector<Command> &commands,
                                               const std::vector<QueueEntry> &asked, const Id &song,
                                               TransitionType type, const std::optional<double> &beats)
    {
        const auto when = moment();
        const auto edits = refit(commands, project(), held(when)).commands;
        auto edited = withEdits(edits);
        if (!edited)
            return {refused(kChangedMeanwhile)};
        auto &after = *edited;
        const auto untouchable = held(when);
        // Before the playback starts, the first song is held as one that already played, but nobody heard it.
        const bool isHeld = !isUnheard() && untouchable.whyNot(song);
        // With another song before it, or another choice, the draft would not get what fits here, and the request would
        // be a conflict. One that is held, or that left, has a better reason.
        if (!isHeld && isQueued(song) && !isSameChange(after.queue, asked, song))
            return {refused(kChangedMeanwhile)};
        if (!after.queue.empty() && after.queue.front().id == song && !isHeld)
            return {refused("Esta é a primeira música da fila, e nenhuma vem antes dela.")};
        // What comes later changes nothing between these two, so it only would take time. The held songs always stay.
        const auto last = std::ranges::find_if(after.queue.rbegin(), after.queue.rend(), [&](const QueueEntry &entry) {
            return entry.id == song || untouchable.whyNot(entry.id);
        });
        after.queue.erase(last.base(), after.queue.end());
        const auto queue = after.queue;
        const auto plan = planWith(edits, std::move(after), when, true);
        const auto mix = lookAhead(queue, plan.mix, true);
        // Even the choices that fit depend on the speed of the song before this one. A retry uses the answers
        // already built, without putting a speculative choice in the draft.
        if (changes.unfinished())
            return {refused("A Sala ainda está calculando as transições. Tente de novo.")};
        return requested(queue, mix, song, type, beats, when);
    }

    std::optional<TransitionEditor::Mashup> editorMashup(const PlacedSong &from,
                                                         const std::shared_ptr<const media::AudioAnalysis> &outgoing,
                                                         const std::shared_ptr<const media::AudioAnalysis> &incoming,
                                                         const Moment &when)
    {
        if (!hasMashups)
            return {};
        if (editing->bridge)
            return TransitionEditor::Mashup{editing->from, editing->bridge};
        if (auto error = mashups.whyNotNow())
            return TransitionEditor::Mashup{editing->from, {}, {}, error->message};
        if (auto full = whyFull(project().queue, held(when)))
            return TransitionEditor::Mashup{editing->from, {}, {}, *full};
        const auto &songs = timeline().songs;
        const auto place = std::ranges::find(songs, from.entryId, &PlacedSong::entryId);
        const bool isCurrent =
            place != songs.end() && std::size_t(place - songs.begin()) < settledSongs(timeline(), when);
        const auto playedSecond = isCurrent ? playedAt(*place, when.entry) / timeline().sampleRate : std::int64_t{0};
        const bool isPlaying = playing();
        auto &cache = editing->mashup;
        if (!cache || cache->revision != bus.revision() || cache->playing != isPlaying ||
            cache->playedSecond != playedSecond || cache->outgoing != outgoing || cache->incoming != incoming)
        {
            Editing::MashupCache next{bus.revision(), isPlaying, playedSecond, outgoing, incoming};
            const auto recipe = recipeOf(project().queue, editing->from, editing->to);
            if (const auto *error = std::get_if<CommandError>(&recipe))
                next.blocked = error->message;
            else
                next.reason = std::get<Mashups::Recipe>(recipe).parts.reason.text;
            cache = std::move(next);
        }
        return TransitionEditor::Mashup{editing->from, {}, cache->reason, cache->blocked};
    }

    std::optional<TransitionEditor> editorNow(const Moment &when)
    {
        const auto place = editedPlace(when);
        if (!place)
            return {};
        const auto &mix = outlook();
        const auto &from = editing->bridge ? mix.songs[*place - 2] : mix.songs[*place - 1], &to = mix.songs[*place];
        const auto outgoing = changes.analysisOf(from.clip.mediaId), incoming = changes.analysisOf(to.clip.mediaId);
        if (!outgoing || !incoming || outgoing->sampleRate != mix.sampleRate || incoming->sampleRate != mix.sampleRate)
        {
            editing.reset();
            return {};
        }
        if (auto question = forChange(mix, from, to, musicEnd());
            editing->asked != question || editing->outgoing != outgoing || editing->incoming != incoming)
        {
            editing->fits = mix::transitionChoices({*outgoing, question.first}, {*incoming, question.second}, mix.bpm);
            editing->asked = std::move(question);
            editing->outgoing = outgoing;
            editing->incoming = incoming;
        }

        const auto chosen = choiceBetween(choicesOf(project().queue), from.entryId, to.entryId);
        const bool isRecorded = !editing->bridge && hasRecord(from, to);
        auto there = transitionOf(editing->fits, chosen);
        const auto &outSong = editing->asked->first, &inSong = editing->asked->second;
        const auto makeWindow = [&](const mix::Duration &duration) {
            return windowOf(duration, outSong, inSong, mix.sampleRate, outgoing->durationSamples,
                            incoming->durationSamples);
        };
        auto choices = offered(editing->fits, from, when, isRecorded ? std::optional(there) : std::nullopt, makeWindow);
        if (!isRecorded)
            there = startingWith(choices, there);
        auto offer = editing->bridge
                         ? std::nullopt
                         : suggestions.editorSuggestion(editing->id, {outgoing->audioSha256, incoming->audioSha256},
                                                        editing->fits.best, editing->fits.reason, choices, there,
                                                        chosen, held(when).whyNot(to.entryId) != nullptr);
        auto mashup = editorMashup(from, outgoing, incoming, when);
        const auto outMin = std::max<std::int64_t>(0, outSong.clip.sourceOffsetSamples);
        const auto outMax = std::min<std::int64_t>(outSong.clip.sourceOffsetSamples + outSong.clip.lengthSamples,
                                                   outgoing->durationSamples);
        const auto inMin = std::max<std::int64_t>(0, inSong.clip.sourceOffsetSamples);
        const auto inMax = std::min<std::int64_t>(inSong.clip.sourceOffsetSamples + inSong.clip.lengthSamples,
                                                  incoming->durationSamples);
        TransitionEditor::Waveforms waveforms{
            mix.sampleRate,
            {from.clip.mediaId, outMin, outMax, outSong.clip.speed},
            {to.clip.mediaId, inMin, inMax, inSong.clip.speed},
        };
        return TransitionEditor{editing->id,        to.entryId,       from.name,         there,
                                std::move(choices), std::move(offer), std::move(mashup), std::move(waveforms)};
    }

    std::optional<CommandError> editTransition(const Id &song)
    {
        follow();
        const auto when = moment();
        if (auto error = cannotEdit(song, when, true))
            return error;
        const auto &queue = project().queue;
        const auto entry = std::ranges::find(queue, song, &QueueEntry::id);
        const auto bridge = bridgeBefore(queue, song);
        editing = {generateId(), (bridge ? entry - 2 : std::prev(entry))->id, song, bridge};
        // As in Room::holdOrder().
        if (orderWaits)
            calculation.reset();
        return {};
    }

    std::optional<CommandError> applyTransition(const Id &id, TransitionType type, double beats)
    {
        follow();
        const auto when = moment();
        const auto place = editedPlace(when);
        if (!place || editing->id != id)
            return refused(kEditorClosed);
        const auto song = editing->to;
        if (auto error = cannotEdit(song, when, true))
            return error;
        const auto editor = editorNow(when).value();
        const auto picked = pick(editing->fits, editor.choices, type, beats);
        if (const auto *error = std::get_if<CommandError>(&picked))
            return *error;
        const auto *wanted = &std::get<ShownTransition>(picked);
        if (editing->bridge)
        {
            auto next = project();
            const auto removed = removeSong(next.queue, held(when), *editing->bridge, next.media);
            if (const auto *error = std::get_if<CommandError>(&removed))
                return *error;
            std::erase_if(next.queue, [&](const QueueEntry &entry) { return entry.id == *editing->bridge; });
            const ChosenTransition chosen{type, quantizeDouble(wanted->beats), editing->from};
            std::ranges::find(next.queue, song, &QueueEntry::id)->chosenTransition = chosen;
            auto edits = std::get<std::vector<Command>>(removed);
            edits.push_back(SetChosenTransitionCommand{song, chosen});
            if (auto error = edit("Mudar a transição", edits, next, when,
                                  "Não foi possível mudar a transição agora. Tente de novo."))
                return error;
            stopReading();
            editing.reset();
            return {};
        }
        if (!isInMix(*wanted, outlook(), *place, editor.transition))
        {
            const ChosenTransition chosen{type, quantizeDouble(wanted->beats), editing->from};
            auto next = project();
            std::ranges::find(next.queue, song, &QueueEntry::id)->chosenTransition = chosen;
            if (auto error = edit("Mudar a transição", {SetChosenTransitionCommand{song, chosen}}, next, when,
                                  "Não foi possível mudar a transição agora. Tente de novo."))
                return error;
        }
        editing.reset();
        return {};
    }

    // Edits of the person.

    // What the playback keeps in its place at this moment.
    Held held(const Moment &when)
    {
        const auto &mix = timeline();
        Held held;
        if (mix.songs.empty())
            return held;
        const auto current = currentIndex(mix, when.now);
        held.started = current + 1;
        held.over = changeEnd(mix, current, when.now) ? current - 1 : current;
        for (std::size_t i = 0; i < std::max(held.started, settledSongs(mix, when)); ++i)
        {
            const bool isNear = i > current || (i == current && changeEnd(mix, i, when.now));
            held.songs.push_back({mix.songs[i].entryId, isNear ? kChangeIsNear : kAlreadyPlayed});
        }
        const auto &queue = project().queue;
        for (std::size_t i = 0; i < keptByOrder(when).songs; ++i)
            if (!held.whyNot(queue[i].id))
                held.undrawn.push_back(queue[i].id);
        if (orderWaits && placeInEditor(when))
            held.undrawn.insert(held.undrawn.end(), {editing->from, editing->to});
        for (std::size_t i = 0; i < queue.size(); ++i)
            if (isJoined(queue, i) && !held.whyNot(queue[i].id) && !contains(held.undrawn, queue[i].id))
                held.undrawn.push_back(queue[i].id);
        return held;
    }

    // All that enters the project in one step so that the mix follows these edits of the queue, which come first.
    // In a preview only the mix matters, up to the first unknown change.
    Plan planWith(std::vector<Command> edits, ProjectSnapshot after, const Moment &when, bool asks = false)
    {
        // A song that leaves the queue takes its part of the mix along.
        std::erase_if(edits, [&](Command &edit) {
            const auto *removed = std::get_if<RemoveFromQueueCommand>(&edit);
            if (!removed)
                return false;
            const auto placed = std::ranges::find(timeline().songs, removed->entryId, &PlacedSong::entryId);
            if (placed == timeline().songs.end())
                return false;
            edit = RemoveTrackCommand{placed->trackId};
            // Without the track, another song that was on it already took this one out.
            return std::erase_if(after.tracks, [&](const Track &track) { return track.id == placed->trackId; }) == 0;
        });
        const auto keep = std::max(settledSongs(timeline(), when), openedSongs(after.queue));
        auto plan = bring(after, after.queue, timeline(), keep, when, asks ? kPreviewChanges : kBuiltAtOnce, asks);
        if (!asks)
            plan.commands.insert(plan.commands.begin(), edits.begin(), edits.end());
        return plan;
    }
    // The edits are in the project, or are about to be.
    void rememberEdits(const std::vector<Command> &edits, const Plan &plan)
    {
        for (const auto &edit : edits)
            if (const auto *moved = std::get_if<MoveInQueueCommand>(&edit); moved && moved->fixed)
                isWantedThere(moved->entryId);
        remember(plan);
    }

    // `after` is the project with `edits`.
    std::optional<CommandError> edit(std::string_view label, const std::vector<Command> &edits,
                                     const ProjectSnapshot &after, const Moment &when,
                                     const char *failure = "Não foi possível mudar a fila agora. Tente de novo.")
    {
        return enter(label, edits, planWith(edits, after, when), failure);
    }
    // The plan already has the edits of the person.
    std::optional<CommandError> enter(std::string_view label, const std::vector<Command> &edits, const Plan &plan,
                                      const char *failure = "Não foi possível mudar a fila agora. Tente de novo.")
    {
        if (const auto result = bus.executeGroup(label, plan.commands); !result.ok)
            return CommandError{result.error->code, failure};
        rememberEdits(edits, plan);
        return {};
    }

    // The song that the playback holds and that a queue took out or put after another one.
    const PlacedSong *disturbed(const std::vector<QueueEntry> &queue, const Held &held) const
    {
        const auto &before = project().queue;
        for (const auto &song : held.songs)
        {
            const auto was = std::ranges::find(before, song.id, &QueueEntry::id);
            const auto place = std::ranges::find(queue, song.id, &QueueEntry::id);
            const auto wasAhead = [&](const QueueEntry &other) {
                return std::ranges::find(before.begin(), was, other.id, &QueueEntry::id) != was;
            };
            if (place == queue.end() || !std::all_of(queue.begin(), place, wasAhead))
                return &*std::ranges::find(timeline().songs, song.id, &PlacedSong::entryId);
        }
        return nullptr;
    }

    // The first transition that a request chose and that cannot be there any more, in the queue and the mix that it
    // leads to.
    std::optional<CommandError> noLongerFits(const std::vector<Command> &edits, const ProjectSnapshot &after,
                                             const Timeline &mix, const Moment &when)
    {
        for (const auto &edit : edits)
        {
            const auto *command = std::get_if<SetChosenTransitionCommand>(&edit);
            if (!command)
                continue;
            const auto *entry = pairedChoice(after.queue, command->entryId);
            if (!entry)
                continue;
            const auto &choice = *entry->chosenTransition;
            const auto error = requested(after.queue, mix, entry->id, choice.type, choice.beats, when).error;
            if (!error)
                continue;
            const auto media =
                std::ranges::find_if(after.media, [&](const MediaItem &item) { return item.id == entry->mediaId; });
            return refused("O pedido não entrou por causa de “" +
                           shownName(media == after.media.end() ? nullptr : &*media, entry->fileName) + "”. " +
                           error->message);
        }
        return {};
    }

    // The project must not change here, because `after` was made from the one of now. So there is no follow(), and the
    // file that nobody wants any more stops being read at the next update.
    std::variant<std::vector<Command>, CommandError> assemble(const std::vector<Command> &edits,
                                                              const ProjectSnapshot &after)
    {
        const auto when = moment();
        const auto now = held(when);
        if (const auto *song = disturbed(after.queue, now))
            return refused("O pedido não entrou por causa de “" + song->name + "”. " + *now.whyNot(song->entryId));
        // A queue that already was too long may still get shorter, or change its order.
        if (const auto count = songsToCome(after.queue, now);
            count > kMaxQueued && count > songsToCome(project().queue, now))
            return refused("O pedido não entrou porque, por enquanto, a fila aceita até " + std::to_string(kMaxQueued) +
                           " músicas.");
        const bool moves = std::ranges::any_of(edits, [](const Command &command) {
            const auto *moved = std::get_if<MoveInQueueCommand>(&command);
            return moved && moved->fixed;
        });
        if (const auto error = moves ? repeatsInARow(after.queue) : std::nullopt)
            return refused("O pedido não entrou. " + error->message);
        auto plan = planWith(edits, after, when);
        if (const auto checks = immediateChecks.lock())
            for (const auto &check : *checks)
                if (check.song && check.transition)
                    if (auto error = checkImmediate(after, check, when))
                        return *std::move(error);
        if (auto error = noLongerFits(edits, after, lookAhead(after.queue, plan.mix), when))
            return *std::move(error);
        rememberEdits(edits, plan);
        if (after.queueShuffle != project().queueShuffle)
            shuffleChanged(after.queueShuffle, after.queue);
        return std::move(plan.commands);
    }

    // Puts the song right after another one, or first in the queue, because the person wants it there.
    static void place(std::vector<QueueEntry> &queue, const Id &song, const std::optional<Id> &after)
    {
        const auto find = [&](const Id &id) { return std::ranges::find(queue, id, &QueueEntry::id); };
        const auto from = find(song), to = after ? find(*after) + 1 : queue.begin();
        from->fixed = true;
        if (from < to)
            std::rotate(from, from + 1, to);
        else
            std::rotate(to, from, from + 1);
    }
    void isWantedThere(const Id &song)
    {
        memory[song].passedBy.clear();
        for (auto &[id, known] : memory)
            std::erase(known.passedBy, song);
    }

    std::optional<CommandError> move(const Id &song, const std::optional<Id> &after)
    {
        follow();
        const auto when = moment();
        auto next = project();
        const auto moved = moveSong(next.queue, held(when), song, after, next.media);
        if (const auto *error = std::get_if<CommandError>(&moved))
            return *error;
        const auto &commands = std::get<std::vector<Command>>(moved);
        if (commands.empty())
            return {};
        for (const auto &command : commands)
            if (const auto *step = std::get_if<MoveInQueueCommand>(&command))
                place(next.queue, step->entryId, step->afterId);
        if (auto error = repeatsInARow(next.queue))
            return error;
        return edit("Mudar a ordem da fila", commands, next, when);
    }

    std::optional<CommandError> remove(const Id &song)
    {
        follow();
        const auto when = moment();
        auto next = project();
        const auto removed = removeSong(next.queue, held(when), song, next.media);
        if (const auto *error = std::get_if<CommandError>(&removed))
            return *error;
        std::erase_if(next.queue, [&](const QueueEntry &entry) { return entry.id == song; });
        if (auto error = edit("Tirar da fila", std::get<std::vector<Command>>(removed), next, when))
            return error;
        stopReading();
        return {};
    }

    std::optional<CommandError> editSongInfo(const Id &song, std::string title, std::string artist)
    {
        // Played songs stay in the project queue. A removed entry may still have a file in memory.
        const auto &queue = project().queue;
        const auto entry = std::ranges::find(queue, song, &QueueEntry::id);
        if (entry == queue.end())
            return CommandError{ErrorCode::NotFound, kNotInQueue};
        const auto *media = mediaOf(*entry, project());
        if (!media)
            return refused(kSongIsBeingRead);
        const auto result = bus.executeGroup("Editar nome e autor",
                                             {SetMediaMetadataCommand{media->id, std::move(title), std::move(artist)}});
        if (result.error)
            return CommandError{result.error->code, result.error->code == ErrorCode::InvalidValue
                                                        ? "O nome ou o autor contém caracteres inválidos."
                                                        : "Não foi possível editar o nome e o autor desta música."};
        return {};
    }

    std::optional<CommandError> requeue(const Id &song, const std::optional<Id> &after)
    {
        follow();
        const auto when = moment();
        auto next = project();
        const auto put = putBack(next, held(when), song, after);
        if (const auto *error = std::get_if<CommandError>(&put))
            return *error;
        const auto &commands = std::get<std::vector<Command>>(put);
        const auto &added = std::get<AddToQueueCommand>(commands.front());
        const auto &old = *std::ranges::find(next.queue, song, &QueueEntry::id);
        QueueEntry entry{added.id, added.fileName, false, old.mediaId};
        entry.replacesEntryId = song;
        next.queue.push_back(entry);
        // As any song that comes in without a chosen place while shuffle is on.
        if (next.queueShuffle && !after)
        {
            const auto keep = keptByArrival(when).songs;
            auto plan = reorder(next, withDrawn(entry, keep, when), keep, when);
            plan.commands.insert(plan.commands.begin(), commands.begin(), commands.end());
            return enter("Colocar na fila de novo", {}, plan);
        }
        if (const auto *moved = std::get_if<MoveInQueueCommand>(&commands.back()))
        {
            place(next.queue, added.id, moved->afterId);
            if (auto error = repeatsInARow(next.queue))
                return error;
        }
        return edit("Colocar na fila de novo", commands, next, when);
    }

    // Files.

    void show(Notice::Tone tone, std::string text, std::string path = {})
    {
        const bool canRetry = !path.empty();
        notices.push_back({{generateId(), tone, std::move(text), canRetry}, std::move(path)});
    }
    void hide(const Id &notice)
    {
        std::erase_if(notices, [&](const Shown &shown) { return shown.notice.id == notice; });
    }

    static std::string fileName(const std::string &path)
    {
        return toUtf8(toPath(path).filename());
    }

    void add(const std::string &path)
    {
        const auto entry = generateId();
        memory[entry].path = path;
        auto name = fileName(path);
        // Only Windows forbids it in the name of a file, and in the project it would look like a folder.
        std::ranges::replace(name, '\\', '_');
        if (!enqueue(entry, name))
            leaveOut(entry, {ErrorCode::InternalError, "job", {}});
    }

    void leaveOut(const Id &entry, const JobError &error)
    {
        auto &known = memory[entry];
        known.gone = true;
        followed.reset();
        auto text = "Retiramos " + fileName(known.path) + " da fila";
        if (error.code == ErrorCode::MediaUnreadable)
            text += " porque o arquivo não abriu.";
        else
            // The other errors may come from inside the app, with words that are not for the person.
            text +=
                ". " + (error.code == ErrorCode::MediaWriteFailed ? error.message : "Algo deu errado. Tente de novo.");
        show(Notice::Tone::Error, std::move(text), known.path);
        if (playing() && !timeline().songs.empty())
            notices.back().stillPlaying = timeline().songs[currentIndex(timeline(), moment().now)].entryId;
        follow();
    }

    void readNext()
    {
        if (!reading.job.empty())
            return;
        // A copy, because a file that cannot be read leaves the queue.
        for (const auto &entry : std::vector(project().queue))
        {
            const auto &known = memory[entry.id];
            if (entry.mediaId || !known.mediaId.empty() || known.gone || known.path.empty())
                continue;
            const auto started = jobs.start(ImportJob{known.path}, true);
            if (const auto *job = std::get_if<Id>(&started))
            {
                reading = {entry.id, *job, {}};
                return;
            }
            leaveOut(entry.id, std::get<JobError>(started));
        }
    }
    // Nobody wants the file any more. If it is too late to stop, what was read is kept for when the song comes back.
    void stopReading()
    {
        // The job may end during the call.
        if (!reading.job.empty() && !isQueued(reading.entry))
            jobs.cancel(Id(reading.job));
    }

    void jobChanged(const JobStatus &status)
    {
        if (auto end = mashups.jobChanged(status))
        {
            tellMashup(*std::move(end));
            if (const auto next = std::exchange(nextMashup, std::nullopt))
                startOrTell(*next);
        }
        if (!status.finished())
        {
            if (status.id == reading.job)
                reading.progress = status.progress;
            return;
        }
        if (status.kind == JobKind::AnalyzeMedia)
        {
            facts.clear();
            analysesChanged = true;
            ahead.revision.reset();
        }
        const bool own = !reading.job.empty() && status.id == reading.job;
        const auto *imported = status.result ? std::get_if<ImportResult>(&*status.result) : nullptr;
        if (imported)
            if (const auto media = std::ranges::find(project().media, imported->mediaId, &MediaItem::id);
                media != project().media.end())
                read[media->id] = {*media, imported->gainDb, imported->firstSoundSample, own};
        if (!own)
            return;
        const auto entry = std::exchange(reading, {}).entry;
        const bool wanted = isQueued(entry);
        if (imported)
        {
            memory[entry].mediaId = imported->mediaId;
            followed.reset();
            if (!follow() && !bus.hasActiveTransaction())
                leaveOut(entry, {ErrorCode::InternalError, "job", {}});
            else if (wanted && !imported->warning.empty())
                show(Notice::Tone::Warning, fileName(memory[entry].path) + ": " + imported->warning);
        }
        else if (status.error && wanted)
            leaveOut(entry, *status.error);
        readNext();
    }

    // Mashups (RF-40).

    // A mashup is not a part of another one (#555).
    bool isMashup(const QueueEntry &entry) const
    {
        const auto *media = mediaOf(entry, project());
        return media && media->mashup;
    }
    // Where a song of this queue stands for a mashup with one that is not next to it, by the rules of inARow().
    Mashups::Place placeForMashup(const std::vector<QueueEntry> &queue, std::size_t index, const Held &held) const
    {
        const auto &song = queue[index].id;
        const auto block = bridgeBlock(queue, project().media, index);
        Mashups::Place place{
            index == block.last && !isOver(song), index == block.first, {}, gapOf(queue, song, song, true)};
        for (auto i = block.first; i <= block.last; ++i)
            place.follows = place.follows && (isUnheard() || !held.whyNot(queue[i].id));
        if (block.isBlock())
            place.block = queue[block.first].id;
        return place;
    }
    // The songs of a queue that the lists show, which are the ones to choose from.
    std::vector<Mashups::Song> songsForMashup(const std::vector<QueueEntry> &queue, const Held &held) const
    {
        const auto hidden = hiddenEntries(queue, held);
        std::vector<Mashups::Song> songs;
        for (std::size_t i = 0; i < queue.size(); ++i)
        {
            const auto &entry = queue[i];
            if (const auto *media = contains(hidden, entry.id) || isMashup(entry) ? nullptr : mediaOf(entry, project()))
                if (auto analysis = changes.analysisOf(media->id))
                    songs.push_back(
                        {entry.id, media->id, std::move(analysis), {}, {}, 0, placeForMashup(queue, i, held)});
        }
        return songs;
    }
    // The same music may come from two files.
    std::string musicOf(const Id &mediaId) const
    {
        const auto media = std::ranges::find(project().media, mediaId, &MediaItem::id);
        // One that is no longer there is only the same as itself.
        return media == project().media.end() || media->hash.empty() ? mediaId : media->hash;
    }
    // The music of the voice and of the base, when this is a mashup.
    std::optional<std::pair<std::string, std::string>> pairOf(const QueueEntry &entry) const
    {
        const auto *media = mediaOf(entry, project());
        if (!media || !media->mashup)
            return {};
        return std::pair{musicOf(media->mashup->voice.mediaId), musicOf(media->mashup->base.mediaId)};
    }
    // Another mashup of the same pair that plays or is still to come (#595). One that joins these songs in other places
    // of the queue is not a repeated one, because the person put them there twice.
    std::optional<std::string> whyRepeated(const std::vector<QueueEntry> &queue, const Mashups::Recipe &recipe) const
    {
        const std::pair pair{musicOf(recipe.voice.mediaId), musicOf(recipe.base.mediaId)};
        for (std::size_t i = 0; i < queue.size(); ++i)
        {
            if (pairOf(queue[i]) != pair || isOver(queue[i].id))
                continue;
            if (bridgeAt(queue, i) && queue[i - 1].id != recipe.voice.entry && queue[i + 1].id != recipe.base.entry)
                continue;
            return "Já existe um mashup com a voz de “" + recipe.voice.name + "” e a base de “" + recipe.base.name +
                   "” na fila. Use esse ou tire-o da fila antes de fazer outro.";
        }
        return {};
    }
    // Whether a queue would play two mashups of the same pair one after the other, and the one of now does not.
    std::optional<CommandError> repeatsInARow(const std::vector<QueueEntry> &queue) const
    {
        const auto &now = project().queue;
        for (std::size_t i = 0; i + 1 < queue.size(); ++i)
        {
            const auto pair = pairOf(queue[i]);
            if (!pair || pair != pairOf(queue[i + 1]) || isOver(queue[i].id))
                continue;
            const auto was = std::ranges::find(now, queue[i].id, &QueueEntry::id);
            if (now.end() - was < 2 || (was + 1)->id != queue[i + 1].id)
                return refused("Os dois mashups são das mesmas músicas e tocariam um após o outro. Escolha outro "
                               "lugar.");
        }
        return {};
    }
    // The pairs of these songs that already are a mashup of this queue.
    Mashups::Made madeIn(const std::vector<QueueEntry> &queue, const std::vector<Mashups::Song> &songs) const
    {
        std::vector<std::string> hashes;
        Mashups::Made made;
        for (const auto &entry : queue)
        {
            if (!isMashup(entry))
                continue;
            if (hashes.empty())
                for (const auto &song : songs)
                    hashes.push_back(musicOf(song.mediaId));
            const auto [voice, base] = pairOf(entry).value();
            for (std::size_t v = 0; v < songs.size(); ++v)
                for (std::size_t b = 0; hashes[v] == voice && b < songs.size(); ++b)
                    if (hashes[b] == base)
                        made.insert({songs[v].mediaId, songs[b].mediaId});
        }
        return made;
    }
    // Whether it may still be one of them.
    bool awaitsAnalysis(const QueueEntry &entry) const
    {
        if (isMashup(entry))
            return false;
        if (const auto *media = mediaOf(entry, project()))
            return !changes.analysisOf(media->id) &&
                   analyses.read(media->id, std::nullopt).state != SongAnalyses::State::Failed;
        const auto known = memory.find(entry.id);
        return known == memory.end() || !known->second.gone;
    }
    MashupPairs mashupPairs(const std::vector<QueueEntry> &asked, bool automatic)
    {
        const auto untouchable = held(moment());
        const auto hidden = hiddenEntries(asked, untouchable);
        const auto awaiting = std::ranges::count_if(
            asked, [&](const QueueEntry &entry) { return !contains(hidden, entry.id) && awaitsAnalysis(entry); });
        const auto songs = songsForMashup(asked, untouchable);
        auto result = mashups.evaluateCached(songs, neighboursIn(asked, songs), madeIn(asked, songs), !automatic);
        return {automatic ? std::move(result.candidates) : std::move(result.shown), std::size_t(awaiting)};
    }
    // One of them, or why it cannot be in a mashup now.
    std::variant<Mashups::Song, CommandError> songForMashup(const std::vector<QueueEntry> &queue, const Id &id) const
    {
        const auto entry = std::ranges::find(queue, id, &QueueEntry::id);
        if (entry == queue.end())
            return CommandError{ErrorCode::NotFound, kNotInQueue};
        const auto name = describeEntry(*entry).name;
        const auto *media = mediaOf(*entry, project());
        if (!media)
            return refused("“" + name + "” ainda está sendo lida. Tente de novo daqui a pouco.");
        if (isMashup(*entry))
            return refused("“" + name + "” já é um mashup. Escolha uma música que não seja um.");
        auto analysis = changes.analysisOf(media->id);
        if (analysis)
        {
            const auto placed = std::ranges::find(timeline().songs, id, &PlacedSong::entryId);
            const auto learned = read.find(media->id);
            const double volume = placed != timeline().songs.end() ? placed->volumeDb
                                  : learned != read.end()          ? learned->second.gainDb
                                                                   : volumeOf(media->id, project());
            return Mashups::Song{entry->id, media->id, std::move(analysis), media->path, name, volume};
        }
        if (analyses.read(media->id, std::nullopt).state == SongAnalyses::State::Failed)
            return refused("Não conseguimos analisar “" + name + "”, então ela não pode entrar em um mashup.");
        return refused("“" + name + "” ainda está sendo analisada. Tente de novo daqui a pouco.");
    }
    static bool isRightAfter(const std::vector<QueueEntry> &queue, const Id &first, const Id &second)
    {
        const auto place = std::ranges::find(queue, first, &QueueEntry::id);
        return place != queue.end() && std::next(place) != queue.end() && std::next(place)->id == second;
    }
    // The same as gapOf(), but nothing when the second song is not right after the first one.
    std::optional<MashupGap> gapBetween(const std::vector<QueueEntry> &queue, const Id &voice, const Id &base,
                                        bool isProposal = false) const
    {
        return isRightAfter(queue, voice, base) ? std::optional(gapOf(queue, voice, base, isProposal)) : std::nullopt;
    }
    // Where a mashup fits between two songs that are in a row in this queue. The mix may not have this order yet. The
    // one that the app proposes leaves time to make it.
    MashupGap gapOf(const std::vector<QueueEntry> &queue, const Id &voice, const Id &base,
                    bool isProposal = false) const
    {
        MashupGap gap;
        const auto &songs = timeline().songs;
        const auto alone = std::llround(mix::kMinAloneSeconds * timeline().sampleRate);
        if (const auto from = std::ranges::find(songs, voice, &PlacedSong::entryId); from != songs.end())
        {
            const auto when = moment();
            const auto index = std::size_t(from - songs.begin()), settled = settledSongs(timeline(), when);
            const auto work = std::llround(kMashupSeconds * timeline().sampleRate);
            // The next one is already coming in.
            if (index + 1 < settled)
                gap.played = std::numeric_limits<std::int64_t>::max();
            else if (index < settled)
                // In whole steps, so that the pairs do not change all the time.
                gap.played = playedAt(*from, isProposal && playing() ? (when.entry / work + 2) * work : when.entry);
            if (from != songs.begin() && goesOn(*std::prev(from), *from))
                gap.voiceFrom = from->clip.sourceOffsetSamples + alone;
        }
        if (const auto to = std::ranges::find(songs, base, &PlacedSong::entryId);
            to != songs.end() && std::next(to) != songs.end() && goesOn(*to, *std::next(to)))
            if (const auto &mashup = std::next(to)->bridge)
                gap.baseUntil = mashup->voice.startSample - alone;
        // The same for the mashups that only this queue puts right before or after them.
        const auto mediaAt = [&](auto place) { return place == queue.end() ? nullptr : mediaOf(*place, project()); };
        const auto first = std::ranges::find(queue, voice, &QueueEntry::id),
                   second = std::ranges::find(queue, base, &QueueEntry::id);
        if (const auto *song = mediaAt(first); song && first != queue.begin() && gap.voiceFrom == MashupGap{}.voiceFrom)
            if (const auto *before = mediaAt(std::prev(first)); before && goesOn(*before, *song))
                if (const auto mashup = bridgeOf(*before))
                    gap.voiceFrom = mashup->base.endSample + alone;
        if (const auto *song = mediaAt(second); song && gap.baseUntil == MashupGap{}.baseUntil)
            if (const auto *after = mediaAt(std::next(second)); after && goesOn(*song, *after))
                if (const auto mashup = bridgeOf(*after))
                    gap.baseUntil = mashup->voice.startSample - alone;
        return gap;
    }
    // Whether these two already have a mashup between them.
    bool haveMashup(const std::vector<QueueEntry> &queue, const Id &voice, const Id &base) const
    {
        const auto first = std::ranges::find(queue, voice, &QueueEntry::id);
        if (queue.end() - first < 3 || (first + 2)->id != base)
            return false;
        const auto *from = mediaOf(*first, project()), *between = mediaOf(*(first + 1), project()),
                   *to = mediaOf(*(first + 2), project());
        return from && between && to && goesOn(*from, *between) && goesOn(*between, *to);
    }
    // The songs of this queue in a row, for the app to propose first the mashups that join them.
    std::vector<Mashups::Neighbours> neighboursIn(const std::vector<QueueEntry> &queue,
                                                  const std::vector<Mashups::Song> &songs) const
    {
        std::vector<Mashups::Neighbours> found;
        for (std::size_t i = 0; i + 1 < queue.size(); ++i)
        {
            const auto &voice = queue[i].id;
            if (isOver(voice))
                continue;
            const auto &base = queue[i + 1].id;
            if (isMashup(queue[i]) || isMashup(queue[i + 1]))
                continue;
            if (std::ranges::find(songs, voice, &Mashups::Song::entry) == songs.end() ||
                std::ranges::find(songs, base, &Mashups::Song::entry) == songs.end())
            {
                using Status = Mashups::PairEvaluation::Status;
                const bool pending = awaitsAnalysis(queue[i]) || awaitsAnalysis(queue[i + 1]);
                found.push_back({voice,
                                 base,
                                 {},
                                 pending ? Status::Pending : Status::Refused,
                                 pending ? "Análise pendente." : "Uma das músicas está indisponível."});
            }
            else if (const auto gap = gapBetween(queue, voice, base, true))
                found.push_back({voice, base, *gap});
        }
        return found;
    }
    bool isOver(const Id &entry) const
    {
        const auto &songs = timeline().songs;
        const auto song = std::ranges::find(songs, entry, &PlacedSong::entryId);
        return song != songs.end() && std::size_t(song - songs.begin()) < currentIndex(timeline(), moment().now);
    }
    // A mashup always plays between its two songs (ADR 0016), so the base goes to right after the voice.
    struct InARow
    {
        std::vector<QueueEntry> queue;
        // What leads there. None when they already are in a row.
        std::vector<Command> moves{};
    };
    // Or why they cannot be, in words for the person. The songs that other mashups join to the base go along with it.
    std::variant<InARow, CommandError> inARow(const std::vector<QueueEntry> &queue, const Id &voice, const Id &base)
    {
        InARow result{queue};
        if (isRightAfter(queue, voice, base))
            return result;
        const auto find = [&](const Id &id) { return std::ranges::find(queue, id, &QueueEntry::id); };
        const auto first = find(voice), second = find(base);
        if (first == queue.end() || second == queue.end())
            return CommandError{ErrorCode::NotFound, kNotInQueue};
        const auto sung = "“" + describeEntry(*first).name + "”", played = "“" + describeEntry(*second).name + "”";
        const auto &media = project().media;
        const auto left = bridgeBlock(queue, media, std::size_t(first - queue.begin())),
                   right = bridgeBlock(queue, media, std::size_t(second - queue.begin()));
        if (left.isBlock() && left.first == right.first)
            return refused(sung + " e " + played + " já tocam juntas em um mashup. Tire esse mashup no × primeiro.");
        if (queue[left.last].id != voice)
            return refused(sung + " já continua em outro mashup. Tire esse mashup no × primeiro.");
        if (queue[right.first].id != base)
            return refused(played + " já vem de outro mashup. Tire esse mashup no × primeiro.");
        const auto now = isUnheard() ? Held{} : held(moment());
        if (const auto song = std::ranges::find(now.songs, base, &Held::Song::id); song != now.songs.end())
        {
            const auto place = std::size_t(song - now.songs.begin());
            if (place < now.over)
                return refused(played + " já tocou. Para usar a base dela, coloque-a de novo na fila.");
            return refused(played + (place < now.started ? " já começou a tocar" : " já vai começar a tocar") +
                           ", então não pode mais ir para depois de " + sung + ".");
        }
        auto moved = moveSong(queue, now, base, voice, media);
        if (auto *error = std::get_if<CommandError>(&moved))
            return std::move(*error);
        result.moves = std::get<std::vector<Command>>(std::move(moved));
        for (const auto &command : result.moves)
            if (const auto *step = std::get_if<MoveInQueueCommand>(&command))
                place(result.queue, step->entryId, step->afterId);
        if (!isRightAfter(result.queue, voice, base))
            return refused("Não dá para colocar " + played + " logo depois de " + sung + " agora.");
        if (auto error = repeatsInARow(result.queue))
            return *std::move(error);
        return result;
    }
    // In a step of undo of its own, before the one that brings the mashup. With `inCurrentStep` it belongs to the step
    // that the request of the AI has just made, so that one undo takes back all of it.
    std::optional<CommandError> enterInARow(InARow wanted, bool inCurrentStep)
    {
        if (wanted.moves.empty())
            return {};
        const auto when = moment();
        auto next = project();
        next.queue = std::move(wanted.queue);
        // An edit never takes the first song of the mix out of its place.
        const bool isFree = isUnheard();
        auto plan = isFree ? reorder(next, next.queue, 0, when) : planWith(wanted.moves, next, when);
        if (isFree)
            plan.commands.insert(plan.commands.begin(), wanted.moves.begin(), wanted.moves.end());
        constexpr auto label = "Juntar as músicas do mashup";
        if (const auto result = inCurrentStep ? bus.executeAutomaticGroup(label, plan.commands)
                                              : bus.executeGroup(label, plan.commands);
            !result.ok)
            return CommandError{result.error->code, "Não foi possível mudar a fila agora. Tente de novo."};
        rememberEdits(wanted.moves, plan);
        return {};
    }

    std::variant<Mashups::Recipe, CommandError> recipeOf(const std::vector<QueueEntry> &queue, const Id &voice,
                                                         const Id &base, const MashupLimits &limits = {})
    {
        auto voiceSong = songForMashup(queue, voice), baseSong = songForMashup(queue, base);
        for (const auto *song : {&voiceSong, &baseSong})
            if (const auto *error = std::get_if<CommandError>(song))
                return *error;
        if (haveMashup(queue, voice, base))
            return refused("“" + std::get<Mashups::Song>(voiceSong).name + "” e “" +
                           std::get<Mashups::Song>(baseSong).name + "” já têm um mashup entre elas.");
        if (auto error = whyOver(voice, std::get<Mashups::Song>(voiceSong).name))
            return *std::move(error);
        auto row = inARow(queue, voice, base);
        const auto *placed = std::get_if<InARow>(&row);
        // Whether the two go together comes first, because another order would not help the ones that do not.
        auto recipe =
            Mashups::match(std::get<Mashups::Song>(std::move(voiceSong)), std::get<Mashups::Song>(std::move(baseSong)),
                           placed ? gapOf(placed->queue, voice, base) : MashupGap{}, limits);
        const auto *found = std::get_if<Mashups::Recipe>(&recipe);
        if (!found)
            return recipe;
        if (auto why = whyRepeated(queue, *found))
            return refused(*std::move(why));
        if (auto *error = std::get_if<CommandError>(&row))
            return std::move(*error);
        return recipe;
    }
    // There is nothing left of the voice to go on in a mashup.
    std::optional<CommandError> whyOver(const Id &voice, const std::string &name) const
    {
        if (!isOver(voice))
            return {};
        return refused("“" + name +
                       "” já passou do ponto em que o mashup entraria. Para usar a voz dela, coloque-a de novo na "
                       "fila.");
    }
    std::optional<CommandError> makeMashup(const Id &voice, const Id &base, const MashupLimits &limits)
    {
        auto recipe = recipeOf(project().queue, voice, base, limits);
        if (auto *error = std::get_if<CommandError>(&recipe))
            return std::move(*error);
        return startMashup(std::get<Mashups::Recipe>(std::move(recipe)));
    }
    std::variant<PlannedMashup, CommandError> planMashup(const std::vector<QueueEntry> &asked, const Id &voice,
                                                         const Id &base, bool replaces, const MashupLimits &limits)
    {
        auto recipe = recipeOf(asked, voice, base, limits);
        if (auto *error = std::get_if<CommandError>(&recipe))
            return std::move(*error);
        if (auto full = whyFull(asked, held(moment())))
            return refused(*std::move(full));
        if (auto error = mashups.whyNotNow(replaces))
            return *std::move(error);
        const auto &found = std::get<Mashups::Recipe>(recipe);
        return PlannedMashup{found.voice.name, found.base.name, found.parts.reason.text,
                             !isRightAfter(asked, voice, base),
                             [this, found](bool inCurrentStep) { return startMashup(found, inCurrentStep); }};
    }
    std::string currentName(const Id &id, const std::string &fallback = {}) const
    {
        const auto &queue = project().queue;
        const auto entry = std::ranges::find(queue, id, &QueueEntry::id);
        return entry == queue.end() ? fallback : shownName(mediaOf(*entry, project()), entry->fileName);
    }
    void rememberMashup(const Mashups::Recipe &recipe)
    {
        latestVoice = recipe.voice.entry;
        latestBase = recipe.base.entry;
        latestMashup = {generateId(), recipe.voice.name, recipe.base.name, Mashup{}};
        latestMashupEntry.clear();
    }
    // An error means that nothing changed. The queue may be another one since the recipe was made.
    std::optional<CommandError> startMashup(Mashups::Recipe recipe, bool inCurrentStep = false)
    {
        // A retry or a request from the AI can outlive the names it was prepared with.
        recipe.voice.name = currentName(recipe.voice.entry, recipe.voice.name);
        recipe.base.name = currentName(recipe.base.entry, recipe.base.name);
        // Songs may still fill it before the new one is ready, which then enters anyway.
        if (auto full = whyFull(project().queue, held(moment())))
            return refused(*std::move(full));
        // The other one may have entered since the person or the AI asked for this one.
        if (auto why = whyRepeated(project().queue, recipe))
            return refused(*std::move(why));
        // The person who gives up on one to make another does not have to wait for the first to stop.
        if (mashups.isStopping() && !nextMashup)
        {
            nextMashup = std::move(recipe);
            editing.reset();
            return {};
        }
        if (auto error = mashups.whyNotNow())
            return error;
        follow();
        const auto voice = recipe.voice.entry, base = recipe.base.entry;
        for (const auto *song : {&recipe.voice, &recipe.base})
            if (!isQueued(song->entry))
                return refused("“" + song->name + "” não está mais na fila.");
        if (auto error = whyOver(voice, recipe.voice.name))
            return error;
        auto row = inARow(project().queue, voice, base);
        if (auto *error = std::get_if<CommandError>(&row))
            return std::move(*error);
        if (const auto gap = gapOf(std::get<InARow>(row).queue, voice, base); gap != recipe.gap)
        {
            auto again = Mashups::match(std::move(recipe.voice), std::move(recipe.base), gap, recipe.limits);
            if (auto *error = std::get_if<CommandError>(&again))
                return std::move(*error);
            recipe = std::get<Mashups::Recipe>(std::move(again));
        }
        if (auto error = mashups.make(recipe))
            return error;
        // Only now, because without the separator there would be no reason for another order.
        if (auto error = enterInARow(std::get<InARow>(std::move(row)), inCurrentStep))
        {
            mashups.cancel();
            return error;
        }
        // An order that was asked for before may still part the two songs.
        calculation.reset();
        editing.reset();
        rememberMashup(recipe);
        forgetMashupNotices();
        return {};
    }
    void startOrTell(const Mashups::Recipe &recipe)
    {
        auto error = startMashup(recipe);
        if (!error)
            return;
        rememberMashup(recipe);
        tellMashup({Notice::Tone::Error, std::move(error->message), {}, recipe});
    }
    void cancelMashup()
    {
        nextMashup.reset();
        if (auto end = mashups.cancel())
            tellMashup(*std::move(end));
    }
    std::optional<LastMashup> lastMashup() const
    {
        if (!latestMashup || (!latestMashupEntry.empty() && !isQueued(latestMashupEntry)))
            return {};
        auto last = *latestMashup;
        last.voice = currentName(latestVoice, last.voice);
        last.base = currentName(latestBase, last.base);
        if (auto *now = std::get_if<Mashup>(&last.now))
        {
            *now = mashups.state().value_or(Mashup{});
            now->voice = last.voice;
            now->base = last.base;
        }
        else if (auto &notice = std::get<Notice>(last.now); notice.tone == Notice::Tone::Success)
            notice.text = Mashups::bridgeNotice(last.voice, last.base);
        return last;
    }
    // Only about the last one.
    void tellMashup(Mashups::End end)
    {
        forgetMashupNotices();
        show(end.tone, end.text);
        notices.back().notice.canRetry = end.again.has_value();
        latestMashup->now = notices.back().notice;
        latestMashupEntry = end.entry;
        notices.back().mashup = std::move(end);
    }
    void forgetMashupNotices()
    {
        std::erase_if(notices, [](const Shown &shown) { return shown.mashup.has_value(); });
    }

    // Undo and redo.

    // The songs before which an undo or a redo puts no other. Nobody heard the one at the start of which the playback
    // waits, so another one may still take its place.
    std::size_t stayingSongs(const Moment &when) const
    {
        const auto count = settledSongs(timeline(), when);
        const bool isUnheard = count > 0 && !playing() && when.now <= timeline().songs[count - 1].start;
        return isUnheard ? count - 1 : count;
    }

    // The queue of `proposed`, but for what the app did since. See queueAfterHistory().
    std::vector<QueueEntry> queueOf(const ProjectSnapshot &proposed, const Moment &when)
    {
        auto history = proposed.queue;
        std::vector<Id> settled;
        for (std::size_t i = 0; i < stayingSongs(when); ++i)
            settled.push_back(timeline().songs[i].entryId);
        // The files that did not open leave right after this, so they take no place.
        std::vector<QueueEntry> leaving;
        std::ranges::copy_if(history, std::back_inserter(leaving),
                             [this](const QueueEntry &entry) { return memory[entry.id].gone; });
        for (const auto &entry : leaving)
            if (proposed.queueShuffle)
                history = withoutLost(std::move(history), entry.id, settled.empty() ? Id{} : settled.back(), when);
            else
                std::erase(history, entry);
        const auto wentAhead = [this](const Id &late, const Id &ahead) {
            return contains(memory[late].passedBy, ahead);
        };
        auto queue = queueAfterHistory(history, project().queue, settled, wentAhead,
                                       proposed.queueShuffle || project().queueShuffle,
                                       proposed.queueShuffle != project().queueShuffle);
        queue.insert(queue.end(), leaving.begin(), leaving.end());
        return queue;
    }

    // Whether the person would see no change from the project of now, although the history goes to `proposed` and then
    // to `plan`. The mark of a fixed place is not on the screen yet.
    bool looksTheSame(ProjectSnapshot proposed, const Plan &plan) const
    {
        const auto &queue = project().queue;
        if (!std::ranges::equal(queue, plan.queue, {}, &QueueEntry::id, &QueueEntry::id))
            return false;
        proposed = withSongs(std::move(proposed), plan.mix);
        proposed.queue = plan.queue;
        const auto seen = [this](ProjectSnapshot shown) {
            for (auto &entry : shown.queue)
                entry.fixed = false;
            std::erase_if(shown.media, [this](const MediaItem &media) {
                const auto known = read.find(media.id);
                // Reading a file is automatic. Changing the tags it came with is a visible edit.
                return known != read.end() && known->second.own && media.title == known->second.media.title &&
                       media.artist == known->second.media.artist;
            });
            std::ranges::sort(shown.tracks, {}, &Track::id);
            for (auto &track : shown.tracks)
                std::ranges::sort(track.automation, {}, &AutomationCurve::param);
            if (changes.enabled())
                std::erase_if(shown.transitions, [](const Transition &record) { return !isOnBeat(record); });
            std::ranges::sort(shown.transitions, {}, &Transition::id);
            return shown;
        };
        return seen(project()) == seen(std::move(proposed));
    }

    // After a cut a song enters from its first sound, and not from the silence before it. The app chose that, so alone
    // it is nothing to undo. This is `proposed` with the songs entering as they do now, or nothing if they already do.
    std::optional<ProjectSnapshot> withEntriesOfNow(const ProjectSnapshot &proposed, Timeline mix) const
    {
        bool isOther = false;
        for (auto &song : mix.songs)
        {
            const auto now = std::ranges::find(timeline().songs, song.clip.id, clipId);
            const auto known = read.find(song.clip.mediaId);
            if (now == timeline().songs.end() || known == read.end())
                continue;
            const auto from = song.clip.sourceOffsetSamples, to = now->clip.sourceOffsetSamples;
            const auto first = known->second.firstSoundSample;
            const auto isByApp = [&](std::int64_t offset) { return offset == 0 || offset == first; };
            if (from == to || !isByApp(from) || !isByApp(to))
                continue;
            enterFrom(mix, song, to);
            isOther = true;
        }
        return isOther ? std::optional(withSongs(proposed, mix)) : std::nullopt;
    }

    static bool entersAlike(const PlacedSong &a, const PlacedSong &b)
    {
        return a.clip.id == b.clip.id && a.start == b.start &&
               a.clip.sourceOffsetSamples == b.clip.sourceOffsetSamples && a.clip.speed == b.clip.speed &&
               a.clip.fadeInBeats == b.clip.fadeInBeats;
    }

    // How many songs of the mix that was opened come back whole with an undo or a redo. Nobody knows why each of them
    // gave way where it did, so it cannot be built again. How the last of them ends is built again, and an earlier edit
    // may have changed it. What the playback holds must be the same in the two mixes.
    std::size_t songsAsSaved(const std::vector<QueueEntry> &queue, const Timeline &mix, std::size_t settled,
                             const Moment &when) const
    {
        const auto choices = choicesOf(queue);
        const auto &songs = saved.songs;
        const auto end = std::min({songs.size(), mix.songs.size(), queue.size()});
        const auto isPlaced = [&](std::size_t i) {
            return queue[i].id == songs[i].entryId &&
                   (i == 0 || choiceBetween(choices, songs[i - 1].entryId, songs[i].entryId) ==
                                  choiceBetween(savedChoices, songs[i - 1].entryId, songs[i].entryId));
        };
        std::size_t count = 0;
        while (count < end && isPlaced(count) && mix.songs[count] == songs[count])
            ++count;
        if (count > 0 && count < end && isPlaced(count) && entersAlike(mix.songs[count], songs[count]))
            ++count;
        if (count < settled)
            return 0;
        for (std::size_t i = 0; i < settled; ++i)
        {
            auto now = timeline().songs[i];
            const auto &then = songs[i];
            // Only the end of the last one may be another, and only if it is still to come.
            if (i + 1 == settled && std::min(fadeOutStart(timeline(), now), fadeOutStart(saved, then)) > when.editable)
            {
                if (!entersAlike(now, then))
                    return 0;
            }
            else if (now != then)
                return 0;
        }
        return count;
    }

    // What to do about an undo or a redo that leads from the project of now to `proposed`. `verb` ends the sentence for
    // the button that was pressed.
    HistoryDecision decide(const ProjectSnapshot &proposed, const std::string &verb, Plan &plan,
                           int built = kBuiltAtOnce)
    {
        auto when = moment();
        const auto &mix = timeline();
        const auto queue = queueOf(proposed, when);
        const auto proposedMix = readTimeline(proposed);
        const auto settled = settledSongs(mix, when);
        const auto checkLimit = std::max(settled, openedSongs(queue));
        Timeline to;
        for (const auto &entry : queue)
        {
            if (to.songs.size() >= checkLimit)
                break;
            if (auto song = songOf(entry, proposed, proposedMix))
                to.songs.push_back(std::move(*song));
        }

        // Only the person changes which songs play and their order. The times that the app chose are put back below,
        // and what was heard stays as it was.
        auto kept = sameStart(mix, to, checkLimit);
        HistoryDecision decision;
        if (kept < settled)
        {
            if (playing())
            {
                decision.refusal = kept > currentIndex(mix, when.now)
                                       ? kChangeIsNear
                                       : "Este trecho já tocou. Pause a música para " + verb;
                return decision;
            }
            // With the sound paused, even a song that was heard can leave. The playback then goes back to that point.
            when = {};
        }
        // The app only chose their place and their changes. The rest of how they sound is what a command asked for, and
        // the history takes it back.
        auto heard = mix;
        for (std::size_t i = 0; i < kept; ++i)
        {
            auto &song = heard.songs[i];
            const auto was = std::ranges::find(proposedMix.songs, song.clip.id, clipId);
            if (was == proposedMix.songs.end())
                continue;
            if (!onlyAppChanged(song, *was))
                soundLike(song, *was);
            else if (i + 1 == kept)
                song.transition = was->transition;
        }
        const auto whole = kept < settled ? 0 : songsAsSaved(queue, proposedMix, settled, when);
        const bool isReopened = whole > kept;
        if (isReopened)
        {
            kept = whole;
            heard = proposedMix;
        }
        if (const auto alike = withEntriesOfNow(proposed, proposedMix))
        {
            plan = bring(*alike, queue, heard, kept, when, built);
            decision.skip = looksTheSame(*alike, plan);
            if (decision.skip)
                return decision;
        }
        plan = bring(proposed, queue, heard, kept, when, built);
        // A song that came back too late for its place stays after what already played, just as if it had not been read
        // in time. Future undos must not think that the history moved the songs that stayed ahead of it.
        for (std::size_t i = 0; i < kept && i < plan.queue.size(); ++i)
        {
            const auto ahead = std::ranges::find(proposed.queue, plan.queue[i].id, &QueueEntry::id);
            if (ahead == proposed.queue.end())
                continue;
            for (auto j = i + 1; j < plan.queue.size(); ++j)
                if (const auto late = std::ranges::find(proposed.queue, plan.queue[j].id, &QueueEntry::id);
                    late < ahead)
                    plan.late.emplace_back(late->id, ahead->id);
        }
        plan.reopened = isReopened ? kept : 0;
        decision.automaticCommands = plan.commands;
        decision.skip = looksTheSame(proposed, plan);
        return decision;
    }

    // Whether the songs that were saved, among these, still follow each other as they did.
    bool isInSavedOrder(const std::vector<QueueEntry> &queue) const
    {
        auto place = savedQueue.begin();
        for (const auto &entry : queue)
            if (contains(savedQueue, entry.id, &QueueEntry::id))
            {
                place = std::find_if(place, savedQueue.end(), [&](const QueueEntry &e) { return e.id == entry.id; });
                if (place == savedQueue.end())
                    return false;
            }
        return true;
    }

    HistoryDecision review(const ProjectSnapshot &proposed)
    {
        Plan plan;
        auto decision = decide(proposed, "desfazer.", plan);
        if (!decision.refusal && !decision.skip)
        {
            // An undo of the shuffle brings the saved order back.
            if (proposed.queueShuffle != project().queueShuffle)
                hasSavedOrder = proposed.queueShuffle == savedShuffle && isInSavedOrder(plan.queue);
            remember(plan);
        }
        return decision;
    }

    // Asks the bus where undo and redo lead, and refuses to go.
    void lookAtHistory(const Moment &when)
    {
        const auto &mix = timeline();
        const HistoryKey key{bus.revision(), playing(), settledSongs(mix, when), stayingSongs(when),
                             mix.songs.empty() ? 0 : currentIndex(mix, when.now)};
        if (historyKey == key || bus.isNotifying())
            return;
        historyKey = key;
        const auto look = [this](Way &way, const std::string &verb) {
            way = {"Nada para " + verb, {}};
            return [this, &way, verb](const ProjectSnapshot &, const ProjectSnapshot &proposed) {
                Plan plan;
                // The changes of the mix of now are already built, and any other mix looks different anyway.
                auto decision = decide(proposed, verb, plan, 0);
                if (!decision.skip)
                    way = {std::exchange(decision.refusal, "Only looking"), std::move(plan.queue)};
                return decision;
            };
        };
        const auto back = look(undoing, "desfazer."), forward = look(redoing, "refazer.");
        if (bus.canUndo())
            bus.undo(back);
        if (bus.canRedo())
            bus.redo(forward);
    }
    // Whether all that an undo does to the queue is to take this song out.
    bool isNextUndo(const Id &song) const
    {
        return !undoing.blocked && isQueued(song) && !contains(undoing.queue, song, &QueueEntry::id) &&
               undoing.queue.size() + 1 == project().queue.size();
    }

    // Changing songs when the person asks.

    // Why the song that plays cannot give way to any other.
    std::optional<std::string> cannotLeave(const Moment &when) const
    {
        const auto &mix = timeline();
        if (mix.songs.empty())
            return {};
        const auto current = currentIndex(mix, when.now);
        if (changeEnd(mix, current, when.now))
            return "A troca já começou.";
        // The person already asked, and the bar did not come yet.
        const bool isLeaving = playing() && exitOf(mix, current + 1, when);
        if (isLeaving || settledSongs(mix, when) > current + 1)
            return kChangeIsStarting;
        return {};
    }
    std::optional<std::string> cannotSkip(const Moment &when) const
    {
        const auto &mix = timeline();
        const auto leaving = cannotLeave(when);
        const bool hasNext = !mix.songs.empty() &&
                             (currentIndex(mix, when.now) + 1 < mix.songs.size() ||
                              std::ranges::any_of(upcoming(when), [this](const QueueEntry &e) { return isRead(e); }));
        if (!hasNext)
            return leaving ? leaving : isReading() ? kNextIsBeingRead : "Não há outra música na fila.";
        if (!leaving && transport.status().state == Transport::State::stopped)
            return "Toque a música para poder ir para a próxima.";
        return leaving;
    }
    // `leaving` is what cannotLeave() says.
    std::optional<CommandError> cannotPlaySong(const Id &id, const Moment &when,
                                               const std::optional<std::string> &leaving) const
    {
        const auto &songs = timeline().songs;
        const auto &queue = project().queue;
        const auto entry = std::ranges::find(queue, id, &QueueEntry::id);
        const auto song = std::ranges::find(songs, id, &PlacedSong::entryId);
        if (song == songs.end())
        {
            if (entry == queue.end())
                return CommandError{ErrorCode::NotFound, kNotInQueue};
            if (!isRead(*entry))
                return refused(kSongIsBeingRead);
            if (songs.empty())
                return refused("Não foi possível trocar de música agora. Tente de novo.");
            if (hasBridge)
            {
                const auto idx = std::size_t(entry - queue.begin());
                if (const auto block = bridgeBlock(queue, project().media, idx); block.isBlock() && idx > block.first)
                    return refused(kPlayInMashup);
            }
            return leaving ? std::optional(refused(*leaving)) : std::nullopt;
        }
        if (std::size_t(song - songs.begin()) <= currentIndex(timeline(), when.now))
            return refused(kAlreadyPlayed);
        if (hasBridge && entry != queue.end())
        {
            const auto idx = std::size_t(entry - queue.begin());
            if (const auto block = bridgeBlock(queue, project().media, idx); block.isBlock() && idx > block.first)
                return refused(kPlayInMashup);
        }
        return leaving ? std::optional(refused(*leaving)) : std::nullopt;
    }

    std::optional<PlacedSong> songOfReadOnly(const QueueEntry &entry, const ProjectSnapshot &from,
                                             const Timeline &mix) const
    {
        if (const auto placed = std::ranges::find(mix.songs, entry.id, &PlacedSong::entryId); placed != mix.songs.end())
            return *placed;
        const auto known = memory.find(entry.id);
        if (known != memory.end() && known->second.gone)
            return {};
        const auto mediaId = entry.mediaId.value_or(known == memory.end() ? Id{} : known->second.mediaId);
        if (mediaId.empty())
            return {};
        const auto learned = read.find(mediaId);
        const auto media = std::ranges::find(from.media, mediaId, &MediaItem::id);
        if (media == from.media.end() && learned == read.end())
            return {};
        const auto &item = media == from.media.end() ? learned->second.media : *media;
        PlacedSong song;
        song.entryId = entry.id;
        song.clip.id = known == memory.end() ? generateId() : known->second.clipId;
        song.clip.mediaId = mediaId;
        song.trackId = known == memory.end() ? generateId() : known->second.trackId;
        song.name = shownName(&item, entry.fileName);
        song.artist = item.artist;
        song.fileSamples = item.durationSamples;
        song.bridge = bridgeOf(item);
        song.clip.lengthSamples = item.durationSamples;
        return song;
    }

    std::variant<std::optional<mix::TransitionWish>, CommandError> resolveImmediate(
        const PlacedSong &from, const PlacedSong &to, const Timeline &mix, const ImmediateTransition &requested,
        const Moment &when) const
    {
        if (goesOn(from, to))
            return refused(kGoesOn);
        const auto outgoing = changes.analysisOf(from.clip.mediaId);
        const auto incoming = changes.analysisOf(to.clip.mediaId);
        std::optional<mix::TransitionChoices> fits;
        if (outgoing && incoming && outgoing->sampleRate == mix.sampleRate && incoming->sampleRate == mix.sampleRate)
        {
            const auto leaves = momentAt(when.now, true, mix.sampleRate).entry;
            const auto speed = changes.canPlay(to.clip.mediaId, to.clip.speed) ? to.clip.speed : 1.0;
            auto question = forChange(mix, from, to, musicEnd());
            if (question.second.volume.empty() && question.second.bass.empty())
                question.second.clip.speed = speed;
            fits = mix::transitionChoices({*outgoing, question.first}, {*incoming, question.second}, mix.bpm,
                                          leaves - from.start);
        }
        const auto whatFits = [&] { return fits ? whatFitsImmediate(*fits) : std::string(" Cabem: cut (sem beats)."); };
        if (requested.type == TransitionType::Cut)
        {
            if (requested.beats && *requested.beats != 0)
                return refused("O corte seco não tem duração em batidas." + whatFits());
            return std::optional<mix::TransitionWish>{};
        }
        if (!fits)
            return refused(std::string(kPlainChange) + " Cabem: cut (sem beats).");
        const auto &choice = fits->types.at(requested.type);
        if (choice.blocked)
            return refused(*choice.blocked + whatFitsImmediate(*fits));
        if (requested.beats)
        {
            const auto *duration = mix::findDuration(choice, *requested.beats);
            if (!duration)
                return refused(choice.reason.value_or("Esta troca não tem essa duração.") + whatFitsImmediate(*fits));
            return std::optional<mix::TransitionWish>(mix::TransitionWish{requested.type, duration->beats});
        }
        if (!choice.usual)
            return refused(choice.reason.value_or("Esta troca não cabe agora.") + whatFitsImmediate(*fits));
        return std::optional<mix::TransitionWish>(mix::TransitionWish{requested.type, *choice.usual});
    }

    std::optional<CommandError> checkImmediate(const ProjectSnapshot &draft, const Room::ImmediateCheck &check,
                                               const Moment &when) const
    {
        if (!check.transition)
            return {};
        const auto &requested = *check.transition;
        const auto &mix = timeline();
        const auto &songs = mix.songs;
        const auto leavingReason = cannotLeave(when);
        if (!check.song)
        {
            if (const auto reason = cannotSkip(when))
                return refused(*reason);
            const auto current = currentIndex(mix, when.now);
            const auto &from = songs[current];
            std::optional<PlacedSong> target;
            if (current + 1 < songs.size())
                target = songs[current + 1];
            else
            {
                const auto rest = upcoming(when);
                const auto nextEntry = std::ranges::find_if(rest, [this](const QueueEntry &e) { return isRead(e); });
                if (nextEntry != rest.end())
                    target = songOfReadOnly(*nextEntry, draft, mix);
            }
            if (!target)
                return refused("Não foi possível trocar de música agora. Tente de novo.");
            const auto resolved = resolveImmediate(from, *target, mix, requested, when);
            return std::holds_alternative<CommandError>(resolved) ? std::optional(std::get<CommandError>(resolved))
                                                                  : std::nullopt;
        }

        const auto &songId = *check.song;
        const auto placed = std::ranges::find(songs, songId, &PlacedSong::entryId);
        std::optional<PlacedSong> target;
        if (placed == songs.end())
        {
            const auto entry = std::ranges::find(draft.queue, songId, &QueueEntry::id);
            if (entry == draft.queue.end())
                return CommandError{ErrorCode::NotFound, kNotInQueue};
            target = songOfReadOnly(*entry, draft, mix);
            if (!target)
                return refused(kSongIsBeingRead);
            if (songs.empty())
                return refused("Não foi possível trocar de música agora. Tente de novo.");
            if (leavingReason)
                return refused(*leavingReason);
        }
        else
        {
            if (std::size_t(placed - songs.begin()) <= currentIndex(mix, when.now))
                return refused(kAlreadyPlayed);
            if (leavingReason)
                return refused(*leavingReason);
            target = *placed;
        }
        const auto current = currentIndex(mix, when.now);
        const bool isUnheard = !playing() && when.now <= songs[current].start;
        if (isUnheard)
        {
            if (requested.type == TransitionType::Cut)
                return requested.beats && *requested.beats != 0
                           ? std::optional(refused("O corte seco não tem duração em batidas. Cabem: cut (sem beats)."))
                           : std::nullopt;
            return refused("Nenhuma música está tocando ainda para fazer essa transição. Cabem: cut (sem beats).");
        }
        const auto resolved = resolveImmediate(songs[current], *target, mix, requested, when);
        return std::holds_alternative<CommandError>(resolved) ? std::optional(std::get<CommandError>(resolved))
                                                              : std::nullopt;
    }

    std::optional<CommandError> skip(SongChange how, const std::optional<ImmediateTransition> &requested = {})
    {
        follow();
        const auto when = moment();
        if (const auto reason = cannotSkip(when))
            return refused(*reason);
        const auto entering = currentIndex(timeline(), when.now) + 1;
        Id target;
        if (entering < timeline().songs.size())
            target = timeline().songs[entering].entryId;
        else
        {
            const auto rest = upcoming(when);
            target = std::ranges::find_if(rest, [this](const QueueEntry &e) { return isRead(e); })->id;
        }
        // Not an edit: undo takes back the last thing that the person did to the queue, and this was already heard.
        return changeTo(target, how, entering, when, {}, false, requested);
    }

    std::optional<CommandError> previous()
    {
        follow();
        if (const auto reason = cannotPlay())
            return refused(*reason);
        const auto &mix = timeline();
        const auto now = moment().now;
        auto index = currentIndex(mix, now);
        if (index > 0 && (changeEnd(mix, index, now) ||
                          now - mix.songs[index].start <= std::llround(kStillPrevious * mix.sampleRate)))
            --index;
        const auto start = mix.songs[index].start;
        // Next may have been pressed right at the start, and this is still before it.
        if (auto &skip = memory[mix.songs[index].entryId].skip)
            skip->at = std::max<std::int64_t>(skip->at, 1);
        // A song that was cut gets its end again before the jump, because it may have been too short to do it after.
        // During a drag this fails, and the next update tries again.
        follow(false, start);
        return transport.seek(start);
    }

    // With `inCurrentStep`, the new place of the song belongs to the last step of the person, and is not one of its
    // own.
    std::optional<CommandError> playSong(const Id &song, SongChange how, bool inCurrentStep = false,
                                         const std::optional<ImmediateTransition> &requested = {})
    {
        follow();
        const auto when = moment();
        if (auto error = cannotPlaySong(song, when, cannotLeave(when)))
            return error;
        const auto &songs = timeline().songs;
        const auto current = currentIndex(timeline(), when.now);
        // What nobody heard yet stays in the queue, after the song that the person chose instead of it.
        const bool isUnheard = !playing() && when.now <= songs[current].start;
        if (!isUnheard && current + 1 < songs.size() && songs[current + 1].entryId == song)
            return changeTo(song, how, current + 1, when, {}, inCurrentStep, requested);
        const auto entering = isUnheard ? current : current + 1;
        const auto after = entering > 0 ? std::optional(songs[entering - 1].entryId) : std::nullopt;
        std::vector<MoveInQueueCommand> moves;
        const auto &queue = project().queue;
        const auto entry = std::ranges::find(queue, song, &QueueEntry::id);
        if (hasBridge && entry != queue.end())
        {
            const auto block = bridgeBlock(queue, project().media, std::size_t(entry - queue.begin()));
            auto prev = after;
            for (std::size_t i = block.first; i <= block.last; ++i)
            {
                moves.push_back(MoveInQueueCommand{queue[i].id, prev});
                prev = queue[i].id;
            }
        }
        else
            moves.push_back(MoveInQueueCommand{song, after});
        return changeTo(song, isUnheard ? SongChange::Cut : how, entering, when, std::move(moves), inCurrentStep,
                        requested);
    }

    // Makes `song` the one at the place `entering` of the mix, and leads the playback there. `moving` is what the
    // person did to the queue, if anything.
    std::optional<CommandError> changeTo(const Id song, SongChange how, std::size_t entering, const Moment &when,
                                         std::vector<MoveInQueueCommand> moving = {}, bool inCurrentStep = false,
                                         const std::optional<ImmediateTransition> &requested = {})
    {
        auto after = project();
        for (const auto &step : moving)
            place(after.queue, step.entryId, step.afterId);
        auto heard = timeline();
        std::optional<mix::TransitionWish> wish;
        if (requested)
        {
            if (entering == 0)
            {
                if (requested->type == TransitionType::Cut)
                {
                    if (requested->beats && *requested->beats != 0)
                        return refused("O corte seco não tem duração em batidas. Cabem: cut (sem beats).");
                    how = SongChange::Cut;
                }
                else
                    return refused(
                        "Nenhuma música está tocando ainda para fazer essa transição. Cabem: cut (sem beats).");
            }
            else
            {
                const auto entry = std::ranges::find(after.queue, song, &QueueEntry::id);
                const auto placed = std::ranges::find(heard.songs, song, &PlacedSong::entryId);
                std::optional<PlacedSong> target;
                if (placed != heard.songs.end())
                    target = *placed;
                else if (entry != after.queue.end())
                    target = songOfReadOnly(*entry, after, heard);
                if (!target)
                    return refused("Não foi possível trocar de música agora. Tente de novo.");
                const auto resolved = resolveImmediate(heard.songs[entering - 1], *target, heard, *requested, when);
                if (const auto *error = std::get_if<CommandError>(&resolved))
                    return *error;
                wish = std::get<std::optional<mix::TransitionWish>>(resolved);
                how = wish ? SongChange::Transition : SongChange::Cut;
            }
        }
        // It says why there is no sound, before anything changes.
        const bool wasPlaying = playing();
        if (!wasPlaying && !transport.status().outputReady)
            if (auto error = transport.play())
                return error;

        auto *leaving = entering > 0 ? &memory[heard.songs[entering - 1].entryId] : nullptr;
        const auto before = leaving ? leaving->skip : std::nullopt;
        auto keep = entering;
        auto from = when;
        std::int64_t start = when.now;
        bool jumps = false;
        if (how == SongChange::Cut)
        {
            const auto chosen = std::ranges::find(heard.songs, song, &PlacedSong::entryId);
            if (chosen == heard.songs.end())
            {
                const auto entry = std::ranges::find(after.queue, song, &QueueEntry::id);
                auto placed = entry == after.queue.end() ? std::nullopt : songOf(*entry, after, heard);
                if (!placed)
                {
                    if (leaving)
                        leaving->skip = before;
                    return refused("Não foi possível trocar de música agora. Tente de novo.");
                }
                heard.songs.insert(heard.songs.begin() + std::ptrdiff_t(entering), std::move(*placed));
            }
            else
                std::rotate(heard.songs.begin() + std::ptrdiff_t(entering), chosen, chosen + 1);
            const auto known = read.find(heard.songs[entering].clip.mediaId);
            const auto cut =
                cutTo(heard, entering, when.now, wasPlaying, known == read.end() ? 0 : known->second.firstSoundSample,
                      musicEnd(), changes.enabled() ? &changes : nullptr);
            start = cut.start;
            jumps = cut.jumps;
            // By then the new song plays, and the ones after it have to wait for it.
            from = {start, start, start + 1, start};
            ++keep;
            if (leaving)
                leaving->skip.reset();
        }
        else
            leaving->skip = {when.now - heard.songs[entering - 1].start,
                             !moving.empty() || inCurrentStep ? std::optional(song) : std::nullopt, std::nullopt, wish};

        auto plan = bring(after, after.queue, heard, keep, from);
        if (!moving.empty())
            plan.commands.insert(plan.commands.begin(), moving.begin(), moving.end());
        // Without commands, the change that was coming already starts on that bar.
        if (!plan.commands.empty())
            if (const auto result = !moving.empty() && !inCurrentStep
                                        ? bus.executeGroup("Tocar uma música da fila", plan.commands)
                                        : bus.executeAutomaticGroup("Ir para a próxima", plan.commands);
                !result.ok)
            {
                if (leaving)
                    leaving->skip = before;
                return CommandError{result.error->code, "Não foi possível trocar de música agora. Tente de novo."};
            }
        for (const auto &step : moving)
            isWantedThere(step.entryId);
        remember(plan);
        // This change is of now, so going back to before it gives the song its end again.
        keepOpened(entering);
        // With the sound paused, this makes the engine have the edit before it plays.
        if (jumps || !wasPlaying)
            if (auto error = transport.seek(start))
                return error;
        return wasPlaying ? std::nullopt : transport.play();
    }

    // Playback.

    std::optional<std::string> cannotPlay() const
    {
        if (!timeline().songs.empty())
            return {};
        return isReading() ? "A primeira música ainda está sendo lida." : "Coloque uma música na fila para tocar.";
    }

    // A mashup on its way plays before a song that is still to come, so it never is what comes after the last one.
    bool moreComing() const
    {
        return isReading() || hasUnmixedRead();
    }
    void wait()
    {
        waiting = true;
        tellWaiting();
    }
    void stopWaiting()
    {
        waiting = false;
        tellWaiting();
    }
    // The volume that falls already needs the reason. Once the person closes the notice, it stays closed.
    void tellWaiting()
    {
        const auto &mix = timeline();
        const bool falls =
            playing() && isReading() && !mix.songs.empty() && moment().now >= fadeOutStart(mix, mix.songs.back());
        if (!waiting && !falls)
            hide(std::exchange(waitingNotice, {}));
        else if (waitingNotice.empty())
        {
            show(Notice::Tone::Info, std::string(kNextIsBeingRead) + " O som volta sozinho.");
            waitingNotice = notices.back().notice.id;
        }
    }

    std::optional<CommandError> play()
    {
        if (const auto reason = cannotPlay())
            return refused(*reason);
        if (waiting)
            return {};
        followHistory();
        if (!playing() && moment().now >= timeline().songs.back().end)
        {
            if (isReading() || hasUnmixedRead())
            {
                wait();
                return {};
            }
            if (auto error = transport.seek(0))
                return error;
        }
        return transport.play();
    }

    // With the sound paused, an undo may take out what was heard. The playback goes back to the first song that is
    // different, and never forward.
    void followHistory()
    {
        const auto &mix = timeline();
        const auto status = transport.status();
        if (status.state == Transport::State::playing)
            return;
        if (mix.songs.empty())
        {
            if (status.sample != 0 || status.state != Transport::State::stopped)
                transport.stop();
            return;
        }
        const auto same = sameStart(started, mix, started.songs.size());
        auto place = std::min(status.sample, mix.songs.back().end);
        if (same < started.songs.size() && same < mix.songs.size())
            place = std::min(place, mix.songs[same].start);
        // The song before it may have been cut short, and goes on from where it stopped being heard.
        if (same > 0 && same < started.songs.size())
            place = std::min(place, started.songs[same - 1].end);
        if (place != status.sample)
            transport.seek(place);
    }

    void update()
    {
        followHistory();
        stopReading();
        if (auto end = mashups.checkTime())
            tellMashup(*std::move(end));
        if (follow(true))
            chooseOrder();
        // The changes that play first are built first.
        if (ahead.unfinished && !unfinished)
            ahead.revision.reset();
        readNext();
        const auto &songs = timeline().songs;
        const auto end = songs.empty() ? 0 : songs.back().end;
        if (playing() && moment().now >= end)
        {
            transport.pause();
            transport.seek(end);
            if (moreComing())
                wait();
        }
        if (waiting && moment().now < end)
        {
            stopWaiting();
            if (const auto error = transport.play())
                show(Notice::Tone::Warning, error->message);
        }
        else if (waiting && (songs.empty() || !moreComing()))
            stopWaiting();
        tellWaiting();

        started = timeline();
        std::erase_if(started.songs, [now = moment().now](const PlacedSong &song) { return song.start > now; });
        const auto told = std::exchange(toldProgress, readingProgress());
        if (auto now = state(); now != published)
        {
            published = std::move(now);
            if (changed)
                changed();
        }
        else if (toldProgress && toldProgress != told && progressed)
            progressed();
    }

    bool isBeingRead(const Id &entry) const
    {
        return !reading.job.empty() && reading.entry == entry;
    }
    std::optional<double> readingProgress() const
    {
        return isQueued(reading.entry) ? reading.progress : std::nullopt;
    }

    Song describe(const PlacedSong &song) const
    {
        return {song.entryId, song.name, song.artist, double(song.fileSamples) / timeline().sampleRate,
                factsOf(song.clip.mediaId).bpm};
    }
    Song describeEntry(const QueueEntry &entry) const
    {
        if (const auto song = std::ranges::find(timeline().songs, entry.id, &PlacedSong::entryId);
            song != timeline().songs.end())
            return describe(*song);
        if (const auto *item = mediaOf(entry, project()))
            return {entry.id, shownName(item, entry.fileName), item->artist,
                    double(item->durationSamples) / timeline().sampleRate, factsOf(item->id).bpm};
        return {entry.id, shownName(nullptr, entry.fileName), {}, {}, {}};
    }

    State state()
    {
        const auto when = moment();
        const auto &mix = timeline();
        State now;
        now.automaticOrder = choosesOrder();
        now.shuffle = project().queueShuffle;
        now.blocked.play = cannotPlay();
        now.blocked.next = cannotSkip(when);
        lookAtHistory(when);
        now.blocked.undo = undoing.blocked;
        now.blocked.redo = redoing.blocked;
        const auto untouchable = held(when);
        if (!mix.songs.empty())
        {
            const auto current = currentIndex(mix, when.now);
            const auto &song = mix.songs[current];
            const auto startOf = [&](std::size_t index) {
                return index < mix.songs.size() ? changeStart(mix, index) : mix.songs.back().end;
            };
            auto &playback = now.playback.emplace();
            playback.state = waiting ? Transport::State::playing : transport.status().state;
            playback.song = describe(song);
            playback.startSample = song.start;
            playback.endSample = song.end;
            playback.changeSample = startOf(current + 1);
            playback.sound = soundOf(song, mix);
            auto played = current;
            if (const auto end = changeEnd(mix, current, when.now))
            {
                const auto &leaving = mix.songs[--played];
                playback.changeSample = startOf(current);
                playback.mix = {playback.song, playback.changeSample, *end, typeOf(leaving), playback.sound};
                playback.song = describe(leaving);
                playback.startSample = leaving.start;
                playback.endSample = leaving.end;
                playback.sound = soundOf(leaving, mix);
            }
            if (!playback.mix)
            {
                const auto &queue = project().queue;
                if (const auto at = std::ranges::find(queue, playback.song.id, &QueueEntry::id); at != queue.end())
                    playback.bridge = bridgeAt(queue, std::size_t(at - queue.begin()));
            }
            const auto hidden = hiddenEntries(project().queue, untouchable);
            const auto full = whyFull(project().queue, untouchable);
            for (std::size_t i = 0; i < played; ++i)
                if (!contains(hidden, mix.songs[i].entryId))
                    now.played.push_back({describe(mix.songs[i]), full});
        }
        const auto leaving = cannotLeave(when);
        const auto &fullQueue = project().queue;
        for (const auto &entry : upcoming(when))
        {
            QueuedSong queued;
            const auto song = std::ranges::find(mix.songs, entry.id, &PlacedSong::entryId);
            queued.ready = song != mix.songs.end() || isRead(entry);
            queued.song = song != mix.songs.end() ? describe(*song) : describeEntry(entry);
            queued.reading = isBeingRead(entry.id);
            const auto at = std::ranges::find(fullQueue, entry.id, &QueueEntry::id);
            if (const auto *why = untouchable.whyNot(entry.id))
                queued.blocked = *why;
            else if (hasBridge && at != fullQueue.end())
            {
                const auto idx = std::size_t(at - fullQueue.begin());
                const auto block = bridgeBlock(fullQueue, project().media, idx);
                if (block.isBlock() && !isBridgeAt(fullQueue, project().media, idx))
                    for (std::size_t i = block.first; i <= block.last; ++i)
                        if (const auto *why = untouchable.whyNot(fullQueue[i].id))
                        {
                            queued.blocked = *why;
                            break;
                        }
            }
            if (const auto error = cannotPlaySong(entry.id, when, leaving))
                queued.playBlocked = error->message;
            queued.transition = transitionInto(entry.id, when);
            if (queued.ready && !queued.transition)
                queued.transitionBlocked = whyNoTransition(entry.id, when);
            queued.replaces = entry.replacesEntryId;
            if (at != fullQueue.end())
                queued.bridge = bridgeAt(fullQueue, std::size_t(at - fullQueue.begin()));
            now.queue.push_back(std::move(queued));
        }
        now.suggestionsOn = suggestions.areOn();
        if (const auto *proposal = suggestionNow(when))
        {
            const auto entry = std::ranges::find(project().queue, proposal->song, &QueueEntry::id);
            now.suggestion = {proposal->id, describeEntry(*entry), proposal->transition, proposal->reason};
        }
        now.orderWaitsForEditor = orderWaits;
        now.editor = editorNow(when);
        if (mashups.isChoosing())
        {
            auto songs = songsForMashup(project().queue, untouchable);
            auto made = madeIn(project().queue, songs);
            auto neighbours = neighboursIn(project().queue, songs);
            mashups.offer(std::move(songs), std::move(neighbours), std::move(made));
        }
        const auto last = lastMashup();
        if (last && std::holds_alternative<Mashup>(last->now))
            now.mashup = std::get<Mashup>(last->now);
        else
            now.mashup = mashups.state();
        if (mashups.isChoosing())
            for (const auto &entry : project().queue)
                if (isMashup(entry))
                    now.mashup->mashups.push_back(entry.id);
        // The mashup that it tells about is no longer there.
        std::erase_if(notices, [this](const Shown &shown) {
            return shown.mashup && !shown.mashup->entry.empty() && !isQueued(shown.mashup->entry);
        });
        for (const auto &shown : notices)
        {
            now.notices.push_back(shown.notice);
            if (shown.mashup && last && std::holds_alternative<Notice>(last->now))
                now.notices.back().text = std::get<Notice>(last->now).text;
            if (!shown.stillPlaying.empty())
                if (const auto name = currentName(shown.stillPlaying); !name.empty())
                    now.notices.back().text += " " + name + " continua tocando.";
            now.notices.back().canUndo = shown.mashup && isNextUndo(shown.mashup->entry);
        }
        return now;
    }
};

Room::Room(CommandBus &bus, JobManager &jobs, Transport &transport, const SongAnalyses &analyses,
           std::function<void()> changed, std::function<void()> progressed, Rhythm rhythm, Ordering ordering,
           std::optional<std::size_t> mixedAhead, MashupTools mashups)
    : impl_(std::make_unique<Impl>(bus, jobs, transport, analyses, std::move(changed), std::move(progressed),
                                   std::move(rhythm), std::move(ordering), mixedAhead, std::move(mashups)))
{
}
Room::~Room() = default;

void Room::add(const std::vector<std::string> &paths)
{
    const auto queued = impl_->upcoming(impl_->moment()).size();
    const auto fit = std::min(paths.size(), maxQueued - std::min(maxQueued, queued));
    std::vector<std::string> unreadable;
    for (std::size_t i = 0; i < fit; ++i)
        // Windows accepts names with half of an emoji, which no other part of the app can open or show.
        if (internal::isValidUtf8Text(paths[i]))
            impl_->add(paths[i]);
        else
            unreadable.push_back(paths[i]);
    if (!unreadable.empty())
    {
        auto name = unreadable.front().substr(unreadable.front().find_last_of("/\\") + 1);
        // What comes before the symbol is enough to recognize the file.
        const bool cut = !internal::isValidUtf8Text(name);
        while (!internal::isValidUtf8Text(name))
            name.pop_back();
        const auto others = unreadable.size() - 1;
        impl_->show(Notice::Tone::Error,
                    "“" + name + (cut ? "…”" : "”") +
                        (others == 0 ? " ficou" : " e mais " + std::to_string(others) + " ficaram") +
                        " de fora porque o nome do arquivo ou da pasta tem um símbolo que não dá para ler. Mude o " +
                        "nome e adicione de novo.");
    }
    // Where a mix keeps its songs, each file has an id for a name (#603).
    const auto isFromMix = [](const std::string &path) {
        if (!internal::isValidUtf8Text(path))
            return false;
        const auto file = toPath(path);
        return toUtf8(file.parent_path().filename()) == "media" && isValidUuid(toUtf8(file.stem()));
    };
    if (std::any_of(paths.begin(), paths.begin() + std::ptrdiff_t(fit), isFromMix))
        impl_->show(Notice::Tone::Warning,
                    "Estas músicas vieram de dentro de uma mixagem do deejAi, onde o arquivo tem um código no lugar do "
                    "nome. Para ver os nomes, abra a mixagem em vez de adicionar os arquivos.");
    // Without how many: the search in a folder stops at the limit, so the number would be wrong.
    if (fit < paths.size())
        impl_->show(Notice::Tone::Warning, "Por enquanto, a fila aceita até " + std::to_string(maxQueued) +
                                               " músicas. As outras ficaram de fora.");
    impl_->readNext();
}

std::optional<CommandError> Room::play()
{
    return impl_->play();
}
std::optional<CommandError> Room::pause()
{
    if (!impl_->waiting)
        return impl_->transport.pause();
    impl_->stopWaiting();
    return std::nullopt;
}
std::optional<CommandError> Room::next(SongChange change, const std::optional<ImmediateTransition> &transition)
{
    return impl_->skip(change, transition);
}
std::optional<CommandError> Room::previous()
{
    return impl_->previous();
}
std::optional<CommandError> Room::playSong(const Id &song, SongChange change,
                                           const std::optional<ImmediateTransition> &transition)
{
    return impl_->playSong(song, change, false, transition);
}
std::optional<CommandError> Room::move(const Id &song, const std::optional<Id> &after)
{
    return impl_->move(song, after);
}
std::optional<CommandError> Room::remove(const Id &song)
{
    return impl_->remove(song);
}
std::optional<CommandError> Room::editSongInfo(const Id &song, std::string title, std::string artist)
{
    return impl_->editSongInfo(song, std::move(title), std::move(artist));
}
std::optional<CommandError> Room::requeueSong(const Id &song, const std::optional<Id> &after)
{
    return impl_->requeue(song, after);
}

Held Room::held() const
{
    return impl_->held(impl_->moment());
}
std::variant<std::vector<Command>, CommandError> Room::assemble(const std::vector<Command> &commands,
                                                                const ProjectSnapshot &after)
{
    return impl_->assemble(commands, after);
}

PlannedTransitions Room::plannedTransitions(const std::vector<Command> &commands, const std::vector<QueueEntry> &asked)
{
    return impl_->plannedTransitions(commands, asked);
}
PlannedTransitions Room::plannedTransitions()
{
    return impl_->plannedTransitions({}, impl_->project().queue);
}
Room::RequestedTransition Room::chooseTransition(const std::vector<Command> &commands,
                                                 const std::vector<QueueEntry> &asked, const Id &song,
                                                 TransitionType type, const std::optional<double> &beats)
{
    return impl_->chooseTransition(commands, asked, song, type, beats);
}
std::optional<CommandError> Room::playSongFromRequest(const Id &song, SongChange change,
                                                      const std::optional<ImmediateTransition> &transition)
{
    return impl_->playSong(song, change, true, transition);
}
std::optional<CommandError> Room::checkImmediate(const ProjectSnapshot &draft, const ImmediateCheck &check) const
{
    return impl_->checkImmediate(draft, check, impl_->moment());
}
void Room::setImmediateChecks(std::weak_ptr<const std::vector<ImmediateCheck>> checks)
{
    impl_->immediateChecks = std::move(checks);
}

OrderHold Room::holdOrder()
{
    // Now, and not at the next update(), which does nothing during a drag: its answer would come first after the hold,
    // and then another one with what was learned during it.
    impl_->calculation.reset();
    return OrderHold(impl_->orderHeld);
}
void Room::acceptCurrentOrder()
{
    for (const auto &entry : impl_->project().queue)
    {
        auto &song = impl_->memory[entry.id];
        song.seen = true;
        song.arranged = true;
    }
    impl_->calculation.reset();
}
std::shared_ptr<const media::AudioAnalysis> Room::analysisOf(const Id &mediaId) const
{
    return impl_->changes.analysisOf(mediaId);
}

void Room::retryNotice(const Id &notice)
{
    const auto shown = std::ranges::find(impl_->notices, notice, [](const auto &item) { return item.notice.id; });
    if (shown == impl_->notices.end() || !shown->notice.canRetry)
        return;
    const auto again = std::move(*shown);
    impl_->notices.erase(shown);
    if (again.mashup)
        impl_->startOrTell(again.mashup->again.value());
    else
        add({again.path});
}
void Room::dismissNotice(const Id &notice)
{
    impl_->hide(notice);
}
std::optional<CommandError> Room::acceptSuggestion(const Id &suggestion)
{
    return impl_->acceptSuggestion(suggestion);
}
void Room::dismissSuggestion(const Id &suggestion)
{
    impl_->suggestions.dismiss(suggestion);
}
void Room::setSuggestions(bool on)
{
    impl_->suggestions.turn(on);
}

std::optional<CommandError> Room::editTransition(const Id &song)
{
    return impl_->editTransition(song);
}
void Room::cancelTransition()
{
    impl_->editing.reset();
}
std::optional<CommandError> Room::applyTransition(const Id &editor, TransitionType type, double beats)
{
    return impl_->applyTransition(editor, type, beats);
}
void Room::setOrderWaits(bool on)
{
    impl_->orderWaits = on;
    // As in holdOrder().
    if (on && impl_->editing)
        impl_->calculation.reset();
}

std::optional<CommandError> Room::setShuffle(bool on)
{
    return impl_->setShuffle(on);
}

void Room::chooseMashup()
{
    impl_->mashups.choose();
}
std::optional<CommandError> Room::makeMashup(const Id &voice, const Id &base, const MashupLimits &limits)
{
    return impl_->makeMashup(voice, base, limits);
}
void Room::cancelMashup()
{
    impl_->cancelMashup();
}
Room::MashupPairs Room::mashupPairs(const std::vector<QueueEntry> &asked) const
{
    return impl_->mashupPairs(asked, false);
}
std::vector<Mashup::Pair> Room::mashupCandidates(const std::vector<QueueEntry> &asked,
                                                 std::size_t *stillAnalyzing) const
{
    auto found = impl_->mashupPairs(asked, true);
    if (stillAnalyzing)
        *stillAnalyzing = found.stillAnalyzing;
    return std::move(found.pairs);
}
std::variant<Room::PlannedMashup, CommandError> Room::planMashup(const std::vector<QueueEntry> &asked, const Id &voice,
                                                                 const Id &base, bool replaces,
                                                                 const MashupLimits &limits) const
{
    return impl_->planMashup(asked, voice, base, replaces, limits);
}
std::optional<Room::LastMashup> Room::lastMashup() const
{
    return impl_->lastMashup();
}
std::optional<CommandError> Room::cancelMashup(const Id &mashup)
{
    const auto last = lastMashup();
    if (!last || last->id != mashup)
        return {};
    if (const auto *end = std::get_if<Notice>(&last->now))
        return end->tone == Notice::Tone::Success ? std::optional(refused("O mashup já ficou pronto e entrou na fila."))
                                                  : std::nullopt;
    cancelMashup();
    return {};
}

std::vector<Command> Room::shuffleDraft(const ProjectSnapshot &draft, bool on)
{
    return draft.queueShuffle == on ? std::vector<Command>{} : switchShuffle(draft, held(), on, impl_->draws());
}

QueueEdit Room::drawPlace(const ProjectSnapshot &draft, QueueEdit edit)
{
    if (!draft.queueShuffle)
        return edit;
    auto untouchable = held();
    // Same as keptByArrival(): while the saved order still holds, the AI draws only after the saved songs (#441).
    if (impl_->hasSavedOrder && impl_->project().queueShuffle)
    {
        std::size_t keep = 0;
        for (std::size_t i = 0; i < draft.queue.size(); ++i)
            if (contains(impl_->savedQueue, draft.queue[i].id, &QueueEntry::id))
                keep = i + 1;
        for (std::size_t i = 0; i < keep; ++i)
            if (!untouchable.whyNot(draft.queue[i].id) && !contains(untouchable.undrawn, draft.queue[i].id))
                untouchable.undrawn.push_back(draft.queue[i].id);
    }
    return inDrawnPlace(draft, untouchable, std::move(edit), impl_->draws());
}

HistoryDecision Room::review(const ProjectSnapshot &, const ProjectSnapshot &proposed) const
{
    return impl_->review(proposed);
}
void Room::jobChanged(const JobStatus &status)
{
    impl_->jobChanged(status);
}
void Room::update()
{
    impl_->update();
}
State Room::state() const
{
    return impl_->state();
}
std::optional<double> Room::readingProgress() const
{
    return impl_->readingProgress();
}
} // namespace deejai::room
pace deejai::room
