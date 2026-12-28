#pragma once

#include "MashupSuggestions.h"
#include "Room.h"
#include "RoomControl.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace deejai::room
{
// The mashups of the Sala, one at a time (RF-21, RF-40, ADR 0016): the pairs that fit, the separation of the two songs
// and the new song that comes out of them. Room says what is in the queue and shows how each one ends. All the work
// goes to the job manager, so nothing here takes long. Message thread only.
class Mashups
{
  public:
    // A song of the queue that was read and analyzed.
    struct Song
    {
        // Of its place in the queue.
        Id entry;
        Id mediaId;
        std::shared_ptr<const media::AudioAnalysis> analysis;
        // Only for a song that the person chose: its file, as in the project, and its name on the screen.
        std::string path{}, name{};
        bool operator==(const Song &) const = default;
    };
    // All that a mashup needs, so that it goes on when its songs leave the queue.
    struct Recipe
    {
        Song voice, base;
        mix::MashupSuggestion parts;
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

    Mashups(MashupTools tools, JobManager &jobs, const CommandBus &bus);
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
    // The songs that there are to choose from. mix/ only answers again when they change.
    void offer(std::vector<Song> songs);
    // The pairs that the choice shows for these songs.
    static std::vector<Mashup::Pair> pairs(const std::vector<Song> &songs);

    // What to do with two songs that the person chose, or why they do not fit, in words for the person.
    static std::variant<Recipe, CommandError> match(Song voice, Song base);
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
    // Between cancel() and that end.
    bool isStopping() const
    {
        return making_ && making_->stopping;
    }
    std::optional<End> jobChanged(const JobStatus &status);

    std::optional<Mashup> state() const;

  private:
    struct Choice
    {
        std::vector<Song> songs;
        std::vector<Mashup::Pair> pairs;
    };
    struct Separation
    {
        // Only what the mashup needs of the song.
        StemJob wanted;
        Id job{};
        // Nobody had asked for it before, so it stops together with the mashup.
        bool own = false;
        // Its part of the whole work, and how much of it is done.
        double work = 0, done = 0;
        // Once it ends.
        std::shared_ptr<const media::CachedStems> stems{};
    };
    struct Making
    {
        Recipe recipe;
        // Of the voice and of the base.
        std::array<Separation, 2> separations{};
        // The job that makes the new song, once both are separated, and the place of this song in the queue.
        Id building{}, entry{};
        double built = 0;
        bool stopping = false;
    };

    std::optional<End> build();
    // The job that makes the new song ended.
    End finish(const JobStatus &status);
    // The work ended before that.
    End stop(Notice::Tone tone, std::string text);
    // Forgets the work, and stops the separations that nobody else wants.
    Making leave();

    const MashupTools tools_;
    JobManager &jobs_;
    const CommandBus &bus_;
    std::optional<Choice> choice_;
    std::optional<Making> making_;
};
} // namespace deejai::room
