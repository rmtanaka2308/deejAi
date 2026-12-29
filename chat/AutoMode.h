#pragma once

#include "ChatControl.h"
#include "CommandBus.h"
#include "Draft.h"
#include "Room.h"
#include "RoomTools.h"
#include "SongAnalyses.h"
#include "Transport.h"

#include <chrono>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace deejai::chat
{
// Orchestrates automatic DJ rounds inside Chat (RF-10, RF-31, RF-39, RF-40, #556):
// - decides when a new automatic round is warranted (add/remove/analysis completion, coalescing slow batches, cooldown
//   and 10-round/30-min rolling cap without turning off);
// - tracks in memory which moves/transitions belong to automatic mode vs the person;
// - builds code-enforced restrictions for RoomTools and validates completed drafts before applying (fixed non-bridge
//   slots, locked pairs, ready bridge mashups, imminent 30 s transitions, fluency improvement, no repeating undone
//   rounds);
// - runs queued neighbor mashups one after another in playback order, skipping those without time.
//
// Message thread only.
class AutoModeController
{
  public:
    using Time = std::chrono::steady_clock::time_point;

    struct Plan
    {
        std::string prompt;
        mcp::RoomTools::Restrictions restrictions;
    };

    void attach(const CommandBus &bus, const SongAnalyses &analyses);
    void detach();

    AutoMode state() const;
    bool isOn() const
    {
        return state_.on;
    }

    // Turns automatic mode on and holds Room's heuristic ordering while active.
    void turnOn(Time now, const CommandBus &bus, room::Room &room, const SongAnalyses &analyses);
    // Turns automatic mode off, keeps the AI's current order in Room before releasing OrderHold, and drops unstarted
    // queued mashups (any mashup already building in Room keeps going).
    void turnOff(room::Room *room);
    // Same as turnOff(), recording why it could not turn on or stopped on error.
    void failOff(Problem problem, room::Room *room);

    // Observes manual edits and undo/redo on the bus so ownership and undone rounds stay accurate.
    void observeHistory(const CommandBus &bus);
    // Called from a CommandBus observer (read-only) to timestamp queue/analysis changes when they happen.
    void onProjectChanged(Time now, const CommandBus &bus, const SongAnalyses &analyses);
    // Syncs trigger state after a manual chat turn finishes so AI edits never trigger an automatic round.
    void syncAfterManualEdit(const CommandBus &bus, const SongAnalyses &analyses);

    // Returns a round plan when automatic mode should start one now, or nullopt otherwise.
    std::optional<Plan> maybeStart(Time now, const CommandBus &bus, room::Room &room, const SongAnalyses &analyses,
                                   const Transport &transport, bool chatBusy);

    // Code-enforced check before accepting a completed automatic draft. False discards the draft cleanly.
    bool validateDraft(const Draft &draft, const std::vector<std::pair<Id, Id>> &mashups, const room::Room &room) const;

    // Records the end of an automatic round (applied, rejected, or nothing changed) and pumps any queued mashups.
    void roundEnded(Time now, bool applied, const std::optional<Id> &edit,
                    const std::vector<std::pair<Id, Id>> &mashups, const std::vector<Change> &changes,
                    const CommandBus &bus, room::Room &room);
    // Called when a manual request preempts an automatic round.
    void roundPreempted();

    // Starts the next queued neighbor mashup (earliest-playing first) when Room is idle.
    void pumpMashups(const CommandBus &bus, room::Room &room);

  private:
    struct TriggerKey
    {
        // Sorted by entry id: non-mashup queue entries with whether reading+analysis finished (1) or is pending (0).
        std::vector<std::pair<Id, int>> entries;
        bool operator==(const TriggerKey &) const = default;
    };
    struct RoundDiff
    {
        // Song -> predecessor in non-bridge queue (nullopt = first).
        std::map<Id, std::optional<Id>> movedAfter;
        std::map<Id, ChosenTransition> transitions;
    };
    struct RoundRecord
    {
        Id edit;
        RoundDiff diff;
        std::string summary;
    };
    struct ActiveRound
    {
        ProjectSnapshot origin;
        mcp::RoomTools::Restrictions restrictions;
        // Non-bridge index of each person-fixed song in `origin`.
        std::map<Id, std::size_t> personFixedSlots;
        std::map<Id, ChosenTransition> personTransitions;
    };

    static TriggerKey triggerOf(const ProjectSnapshot &project, const SongAnalyses &analyses, std::size_t &pendingOut);
    static RoundDiff diffOf(const ProjectSnapshot &before, const ProjectSnapshot &after,
                            const std::vector<Command> &commands);
    mcp::RoomTools::Restrictions buildRestrictions(const ProjectSnapshot &project, const room::Held &held,
                                                   ActiveRound &active) const;
    std::string buildPrompt(const ProjectSnapshot &project, const room::Room &room, const ActiveRound &active) const;
    bool onlyRepeatsUndone(const RoundDiff &diff) const;
    void pruneWindow(Time now);

    AutoMode state_{};
    room::OrderHold orderHold_{};

    // Entries whose fixed flag or chosenTransition came solely from automatic mode in this session.
    std::set<Id> aiMoved_{};
    std::map<Id, ChosenTransition> aiTransitions_{};
    std::optional<Id> lastObservedEdit_{};
    std::vector<QueueEntry> lastObservedQueue_{};

    std::vector<RoundRecord> appliedRounds_{};
    std::vector<RoundRecord> undoneRounds_{};

    std::optional<TriggerKey> lastTriggered_{};
    std::optional<TriggerKey> pendingKey_{};
    std::optional<Time> batchStartedAt_{};
    std::optional<Time> lastChangeAt_{};
    bool triggerImmediately_ = false;
    std::optional<Time> lastRoundEndedAt_{};
    std::deque<Time> roundStarts_{};

    std::optional<ActiveRound> active_{};
    std::vector<std::pair<Id, Id>> pendingMashups_{};
    // Tracks whether Room is currently running a mashup started by AutoMode, to detect user cancellation.
    bool waitingAutoMashup_ = false;
};
} // namespace deejai::chat
