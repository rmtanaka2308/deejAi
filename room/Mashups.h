#pragma once

#include "MashupSuggestions.h"
#include "Room.h"
#include "RoomControl.h"

#include <array>
#include <compare>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace deejai::room
{
// Where a mashup fits between two songs of the queue, in samples of their files. The voice of the first one starts
// there or later, because of another mashup that brings this song in, and after what already played of it. The base of
// the second one ends there or sooner, because of another mashup that takes that one out.
//
// Not inside Mashups, which would need the values below before it is complete. Only MSVC accepts that.
struct MashupGap
{
    std::int64_t voiceFrom = 0, baseUntil = std::numeric_limits<std::int64_t>::max(), played = 0;
    bool operator==(const MashupGap &) const = default;
    auto operator<=>(const MashupGap &) const = default;
};

// The mashups of the Sala, one at a time (RF-21, RF-40, ADR 0016): the pairs that fit, the separation of the two songs
// and the new song that comes out of them, which joins the two in the queue. Room says what is in the queue, puts the
// two in a row and shows how each one ends. All the work goes to the job manager, so nothing here takes long. Message
// thread only.
//
// Where somebody sings is only known once the voice is separated. So it starts with the end of the first song, or with
// what comes before the point that the person chose, takes its parts from there, and separates more only when nobody
// sings in it.
class Mashups
{
  public:
    // Where a song of the queue stands for a mashup with one that is not next to it. The base then moves to right after
    // the voice.
    struct Place
    {
        // Whether another song may come right after it, and whether it may go right after another one.
        bool leads = true, follows = true;
        // The first of the songs that other mashups join to it, which only move together. Empty without any.
        Id block{};
        // As the voice and as the base.
        MashupGap gap{};
        bool operator==(const Place &) const = default;
    };
    // A song of the queue that was read and analyzed.
    struct Song
    {
        // Of its place in the queue.
        Id entry;
        Id mediaId;
        std::shared_ptr<const media::AudioAnalysis> analysis;
        // Only for a song that the person chose: its file, as in the project, its name on the screen and the volume of
        // its track.
        std::string path{}, name{};
        double volumeDb = 0;
        // Only for the pairs that the app proposes.
        Place place{};
        bool operator==(const Song &) const = default;
    };
    struct Recipe;
    // Between these two entries. Absent when the second one is not right after the first one.
    using GapBetween = std::function<std::optional<MashupGap>(const Id &voice, const Id &base)>;
    // Why the queue has no place for another mashup of the pair of this recipe, in words for the person.
    using WhyRepeated = std::function<std::optional<std::string>(const Recipe &)>;
    // Result of evaluating one future neighboring pair, kept in memory without logging (RF-40).
    struct PairEvaluation
    {
        enum class Status
        {
            Accepted,
            Refused,
            Pending,
        };
        Id voice, base;
        Status status = Status::Pending;
        // Why the pair fits, why it was refused, or why it is still waiting for analysis.
        std::string reason{};
        bool operator==(const PairEvaluation &) const = default;
    };
    // Two songs in a row of the queue, by their places in it.
    struct Neighbours
    {
        Id voice, base;
        MashupGap gap{};
        // Present when one of the songs cannot be evaluated yet (pending reading/analysis) or is ineligible (such as a
        // mashup or a song whose analysis failed).
        std::optional<PairEvaluation::Status> unavailableStatus{};
        std::string unavailableReason{};
        bool operator==(const Neighbours &) const = default;
    };
    // Full result of evaluating future neighboring pairs, separating queue coverage from the 4 shown suggestions.
    struct Evaluation
    {
        // All compatible neighboring pairs, ordered by quality and distribution across the queue, without non-neighbor
        // pairs.
        std::vector<Mashup::Pair> candidates{};
        // Up to 4 pairs to show: compatible neighbors first, filled with non-neighbor pairs only when fewer than 4 fit.
        // The base of these can move to right after the voice.
        std::vector<Mashup::Pair> shown{};
        // One record per evaluated neighboring pair, in queue order, with acceptance, refusal reason, or pending
        // status.
        std::vector<PairEvaluation> evaluations{};
        bool operator==(const Evaluation &) const = default;
    };
    // The voice and the base of each mashup that the queue already has, by their media.
    using Made = std::set<std::pair<Id, Id>>;
    // All that a mashup needs. It goes between its two songs (#536), wherever they are in a row when it is ready.
    struct Recipe
    {
        Song voice, base;
        // The ones that would do with what is known so far.
        mix::MashupSuggestion parts;
        MashupLimits limits{};
        // The one for which `parts` were chosen. The base may still be on its way to right after the voice.
        MashupGap gap{};
    };
    // How one ended, for the notice.
    struct End
    {
        Notice::Tone tone = Notice::Tone::Info;
        std::string text;
        // The place of the new song in the queue.
        Id entry{};
        // For another try. Absent when it would end the same way.
        std::optional<Recipe> again{};
    };
    static std::string bridgeNotice(const std::string &voice, const std::string &base);

    Mashups(MashupTools tools, JobManager &jobs, const CommandBus &bus, GapBetween gapBetween = {},
            WhyRepeated whyRepeated = {});
    // The one that is being made stops, because it belongs to the project that is open.
    ~Mashups();
    Mashups(const Mashups &) = delete;
    Mashups &operator=(const Mashups &) = delete;

    // Opens the choice of the two songs. Nothing while a mashup is being made.
    void choose();
    bool isChoosing() const
    {
        return choice_.has_value();
    }
    // The songs that there are to choose from. mix/ only answers again when something of this changes.
    void offer(std::vector<Song> songs, std::vector<Neighbours> neighbours = {}, Made made = {});
    // The up-to-4 pairs that the choice shows for these songs. Neighbors come first, never one that was made already.
    static std::vector<Mashup::Pair> pairs(const std::vector<Song> &songs,
                                           const std::vector<Neighbours> &neighbours = {}, const Made &made = {});
    // Reuse unchanged analyses and excerpts across batches and the picker.
    Evaluation evaluateCached(const std::vector<Song> &songs, const std::vector<Neighbours> &neighbours = {},
                              const Made &made = {}, bool includeNonNeighbors = true) const;
    // Per-pair evaluation records from the latest offer() or evaluateCached() call, kept in memory without logging.
    const std::vector<PairEvaluation> &evaluations() const
    {
        return lastEvaluations_;
    }

    // What to do with two songs that the person chose, or why they do not fit, in words for the person. `gap` is the
    // one that there is once the base is right after the voice.
    static std::variant<Recipe, CommandError> match(Song voice, Song base, const MashupGap &gap = {},
                                                    const MashupLimits &limits = {});
    // Why none can start now, for the person. With `replaces`, the one that is being made is about to be cancelled.
    std::optional<CommandError> whyNotNow(bool replaces = false) const;
    // Starts, and closes the choice. The error is for the person too, and then nothing started.
    std::optional<CommandError> make(Recipe recipe);
    // Closes the choice, or stops the work. An answer means that it ended now. Otherwise jobChanged() tells it, because
    // the new song may already be on its way to the queue.
    std::optional<End> cancel();
    // Includes the import, until the job adds the song to the queue or fails.
    bool isMaking() const
    {
        return making_.has_value();
    }
    // The two songs that the mashup on its way joins, by their places in the queue. The app keeps them in a row (#595).
    std::optional<std::pair<Id, Id>> joining() const
    {
        if (!making_)
            return {};
        return std::pair{making_->recipe.voice.entry, making_->recipe.base.entry};
    }
    // Between cancel() and that end.
    bool isStopping() const
    {
        return making_ && making_->stopping;
    }
    std::optional<End> jobChanged(const JobStatus &status);
    // Ends the one that can no longer come in time, so that nobody waits for it. For each update of the Sala.
    std::optional<End> checkTime();

    std::optional<Mashup> state() const;

  private:
    struct BridgeKey
    {
        Id voiceMediaId, baseMediaId;
        MashupGap gap{};
        bool operator==(const BridgeKey &) const = default;
        auto operator<=>(const BridgeKey &) const = default;
    };
    struct BridgeResult
    {
        bool accepted = false;
        bool clashing = false;
        bool shifted = false;
        double score = 0;
        std::string reason{};
    };
    struct CachedBridge
    {
        std::weak_ptr<const media::AudioAnalysis> voiceAnalysis, baseAnalysis;
        std::string voiceName, baseName;
        BridgeResult result{};
    };
    struct Choice
    {
        std::vector<Song> songs;
        std::vector<Neighbours> neighbours;
        Made made;
        std::vector<Mashup::Pair> pairs;
    };
    struct Separation
    {
        // Only what the mashup needs of the song.
        StemJob wanted{};
        // Until it ends.
        Id job{};
        // Nobody had asked for it before, so it stops together with the mashup.
        bool own = false;
        // Its part of the work that goes on, and how much of it is done.
        double work = 0, done = 0;
        // What the last one that ended gave.
        std::shared_ptr<const media::CachedStems> stems{};
    };
    struct Making
    {
        Recipe recipe;
        // Of the voice and of the base.
        std::array<Separation, 2> separations{};
        // How far from the end of its song, or from the point that the person chose, the voice is looked for the next
        // time.
        double searchSeconds = 0;
        // The job that makes the new song, once both are separated, and the place of this song in the queue.
        Id building{}, entry{};
        double built = 0;
        // The progress when the work that goes on started, because separating something more never takes it back.
        double before = 0;
        bool stopping = false;
    };

    std::optional<MashupGap> gapOf(const Recipe &recipe) const;
    // Of the voice, where to find out whether somebody sings.
    SampleRange whereToListen();
    // Starts to separate what the parts need and is not separated yet.
    std::optional<CommandError> separateMissing();
    std::optional<CommandError> separate(std::size_t which, const SampleRange &part);
    // What comes after a separation: another one, or the new song.
    std::optional<End> goOn();
    std::optional<End> build();
    // The person may edit the names of the two songs while the mashup is being made.
    void refreshNames();
    double progress() const;
    // Gives the new song its place in the queue, right before it enters the project. An error means that it stays out.
    std::optional<JobError> place(JobSuccess &song);
    // The job that makes the new song ended.
    End finish(const JobStatus &status);
    // The work ended before that.
    End stop(Notice::Tone tone, std::string text);
    // As above, for a reason that another try would find again.
    End refuse(std::string reason);
    // Forgets the work, and stops the separations that nobody else wants.
    Making leave();

    static Evaluation evaluateImpl(const std::vector<Song> &songs, const std::vector<Neighbours> &neighbours,
                                   const Made &made, bool includeNonNeighbors,
                                   std::map<BridgeKey, CachedBridge> &cache);

    const MashupTools tools_;
    JobManager &jobs_;
    const CommandBus &bus_;
    const GapBetween gapBetween_;
    const WhyRepeated whyRepeated_;
    // A job may outlive this object, and what it still has to ask here goes with it.
    const std::shared_ptr<const void> alive_ = std::make_shared<int>();
    std::optional<Choice> choice_;
    std::optional<Making> making_;
    mutable std::map<BridgeKey, CachedBridge> bridgeCache_{};
    mutable std::vector<PairEvaluation> lastEvaluations_{};
};
} // namespace deejai::room
