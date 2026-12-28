#pragma once

#include "Room.h"
#include "TransitionBuild.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace deejai::room
{
struct PlacedSong;
struct Timeline;

// How each song leads into the next one on the beat. mix/ decides it, and the answers stay here: each one takes about
// 1 ms, and most of them are still good after a change in the queue. Message thread only.
class Changes
{
  public:
    struct Change
    {
        // Each one counted from its own start.
        mix::MixSong from, to;
        // Where `to` enters and where the change starts, in samples since the start of `from`. In a Fade the change
        // starts sooner, because `from` falls first.
        std::int64_t entry = 0, start = 0;
        TransitionType type = TransitionType::Crossfade;
        double lengthBeats = 0;
        // Not the one of 3 s.
        bool onBeat = false;
        // Of `from`, as it is heard.
        double beatSamples = 0;
        // The whole passage, rounded, for the screen.
        int seconds = 0;
    };

    explicit Changes(Rhythm rhythm) : rhythm_(std::move(rhythm))
    {
    }
    // Without it every song keeps the speed that it has.
    bool enabled() const
    {
        return rhythm_.analysis && rhythm_.canPlay;
    }
    // Null until it is ready.
    std::shared_ptr<const media::AudioAnalysis> analysisOf(const Id &mediaId) const
    {
        return rhythm_.analysis ? rhythm_.analysis(mediaId) : nullptr;
    }
    bool canPlay(const Id &mediaId, double speed) const
    {
        return speed == 1 || rhythm_.canPlay(mediaId, speed);
    }

    // How many new questions mix/ gets until the next call. The songs that play first ask first.
    void allow(int questions)
    {
        allowed_ = questions;
        unfinished_ = false;
    }
    // Some question was left for later.
    bool unfinished() const
    {
        return unfinished_;
    }
    // `from` goes until the end of its music and `to` is bare. Absent without the analysis of both, or when there are
    // no more questions. With `leaves`, the first song gives way on the next bar after that sample since its start.
    // Then `to` has a speed whose file may be ready, and mix/ keeps it if it can. A wish that does not fit gives the
    // change of the app, which is another question.
    const Change *find(const mix::MixSong &from, const mix::MixSong &to, int sampleRate, double bpm,
                       const std::optional<std::int64_t> &leaves = {},
                       const std::optional<mix::TransitionWish> &wish = {});
    // How long mix/ said that the change between these two songs of a mix takes. The same two may have had others, as
    // before an undo, with the same beats at another speed, so only the one that is there counts. Absent when it is
    // none of the answers on the beat, as in a mix that was opened again.
    std::optional<int> secondsOf(const PlacedSong &from, const PlacedSong &to) const;
    // The answers keep the analyses of their songs. When an undo brings a song back, it asks again.
    void forgetAllBut(const Timeline &timeline);

    // The same ids each time, so that rebuilding a change that is already there changes nothing.
    const Id &eqOf(const Id &clip);
    const Id &recordOf(const Id &from, const Id &to);

  private:
    using Analysis = std::shared_ptr<const media::AudioAnalysis>;
    struct Answer
    {
        mix::MixSong from, to;
        std::optional<std::int64_t> leaves;
        std::optional<mix::TransitionWish> wish;
        Analysis outgoing, incoming;
        double bpm = 0;
        // Absent when the wish does not fit.
        std::optional<Change> change;
    };

    Rhythm rhythm_;
    int allowed_ = 0;
    bool unfinished_ = false;
    // By the clips of the two songs. The first one may play at more than one speed, because of the songs before it.
    std::map<std::pair<Id, Id>, std::vector<Answer>> answers_;
    std::map<std::pair<Id, Id>, Id> records_;
    std::map<Id, Id> eqs_;
};
} // namespace deejai::room
