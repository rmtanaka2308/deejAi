#pragma once

#include "TransitionChoices.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace deejai::mix
{
struct RoomSong
{
    // Of the entry in the queue, not of the music, which can be there twice.
    std::string id;
    // Null until the song is read, analyzed and prepared.
    const media::AudioAnalysis *analysis = nullptr;
    // How many times faster than the original it plays. It only matters for the song that another one follows.
    double speed = 1;
    // The person put it where it is. Otherwise the automatic order did.
    bool pinned = false;
};

// The transition that the person is changing.
struct OpenTransition
{
    // The queued song that it leads to.
    std::string songId;
    // As it is now.
    TransitionType type = TransitionType::Crossfade;
    double beats = 0;
};

// What the person sees when a suggestion is worked out.
struct Room
{
    // The last song that can no longer change: the one that plays or, once a transition starts, the one coming in.
    std::optional<RoomSong> playing;
    // What comes next, as orderQueue arranged it and the person sees it.
    std::vector<RoomSong> queue;
    std::optional<OpenTransition> editing;
};

// With a transition open, how to change it. Otherwise, a song to play next, and how to get to it.
struct Suggestion
{
    // Stays the same for as long as accepting it would do the same thing in the same place.
    std::string id;
    // Of the entry in the queue: the song to play next, or the one that the open transition leads to.
    std::string songId;
    TransitionType type = TransitionType::Crossfade;
    // As in Duration.
    double beats = 0;
    int seconds = 0;
    // In Portuguese, ready to show.
    std::string reason;
};

// Suggests the next step while the person changes the mix by hand (RF-39). It never changes the project or the queue.
// The only things that it remembers are the ids that it gave and what the person dismissed.
class Suggestions
{
  public:
    void turn(bool on);
    // At most one, worked out again on each call. Nothing when it would only repeat what the person already has.
    std::optional<Suggestion> suggest(const Room &room);
    // What to apply, as one step to undo. Nothing when the suggestion no longer holds in the room of now.
    std::optional<Suggestion> accept(std::string_view id, const Room &room);
    // It does not come back to the same place: after the song that plays now, or in the same transition. No other one
    // takes its place until something changes in the room. False when it no longer holds.
    bool dismiss(std::string_view id, const Room &room);

  private:
    bool on = true;
    std::map<std::string, std::string> ids;
    std::set<std::string> dismissed;
};
} // namespace deejai::mix
