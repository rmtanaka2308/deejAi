#pragma once

#include "Commands.h"
#include "Draft.h"
#include "DraftConflicts.h"
#include "ProjectModel.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace deejai
{
class CommandBus;

// The requests to the AI on the open project, one at a time (ADR 0005). Each one has a draft of its own, which ends up
// in the project as a single undo step or does not touch it at all.
//
// Message thread only, and never from an observer of the bus. It must be told when the project is replaced.
class DraftSession
{
  public:
    enum class Outcome
    {
        Applied,
        // The project already is as the request would leave it, so there is no step.
        NothingChanged,
        // The person changed the same things, or what the request needs, and `conflicts` says which. Or some of its
        // songs already started, and `started` says which.
        Conflict,
        // `error` says why.
        Refused,
        // It was cancelled, it already ended, or it was for another project.
        Gone,
    };
    // Only Applied changes the project.
    struct Answer
    {
        Outcome outcome = Outcome::Gone;
        std::vector<DraftConflict> conflicts;
        std::optional<CommandError> error;
        // As in DraftFit. The person may still want the `rest`, which only enters with another request. When there are
        // `conflicts`, they are in its way too.
        std::vector<Id> started{};
        std::vector<Command> rest{};
    };
    using Done = std::function<void(const Answer &)>;

    // Turns what the AI asked for into all that enters the project, or says why it cannot enter now, in words for the
    // person. `after` is the project with `commands`. The step enters right after the answer, and what it adds never
    // counts as a conflict.
    using Assembly = std::function<std::variant<std::vector<Command>, CommandError>(
        const std::vector<Command> &commands, const ProjectSnapshot &after)>;

    // Adjusts what the AI asked for to `current`, the project where it is about to enter. Asked before anything else.
    using Fit = std::function<DraftFit(const std::vector<Command> &commands, const ProjectSnapshot &current)>;

    // Without an assembly, the commands of the AI enter as they are. Without a fit, nothing in them is adjusted.
    explicit DraftSession(CommandBus &bus, Assembly assemble = {}, Fit fit = {});

    enum class Opening
    {
        Free,
        // The person drags something, or the bus is telling the app of a change. Trying again later is enough.
        Busy,
        // There already is a request, which has to end first. It wins over Busy.
        Taken,
    };
    Opening canOpen() const;
    // `label` names the undo step. Returns the id of the request, never used again, or nothing unless canOpen() is
    // Free: in the middle of a drag, the draft would start from a value that the person did not choose.
    //
    // With `from`, the draft starts from that copy of this project, taken before. What the person changed since then
    // may conflict with the request, as if it had been open all along.
    std::optional<Id> open(std::string label, std::optional<ProjectSnapshot> from = std::nullopt);
    // Where the tools of the AI act. Null when the request is gone, and from apply() on, because the person accepted
    // the draft as it was. Valid until the next call that is not const.
    Draft *find(const Id &id);

    // What apply() would answer now, without asking the assembly, which may still refuse. Changes nothing. With
    // Applied, `rest` has the commands that would enter. Gone when find() would be null.
    Answer rehearse(const Id &id, std::vector<Id> played = {}) const;

    // Answers exactly once, unless this is destroyed first. `done` may already open or discard a request. While the
    // person drags something, the answer waits for update(). After Conflict and Refused the request stays open, to be
    // applied again or discarded.
    //
    // `played` are the songs of the queue that the request plays right after it enters, in order. Each one goes to the
    // front then, so a place that the person chose meanwhile for one of them, or against it, is a conflict too, also
    // when the draft had nothing to move.
    void apply(const Id &id, Done done, std::vector<Id> played = {});
    // Returns false when the request is already gone. One that waits to be applied is answered with Gone.
    bool discard(const Id &id);
    // Applies what was waiting, once the drag ends. Call it about ten times per second.
    void update();

    // CommandBus::lastEdit() of the open project.
    std::optional<Id> lastEdit() const;

    // Call right after the open project is swapped, also for the same one opened again. The old bus is not used.
    void projectReplaced(CommandBus &bus);

  private:
    struct Request
    {
        Id id;
        std::string label;
        std::unique_ptr<Draft> draft;
        // The person accepted the draft as it is.
        bool accepted = false;
        // Set while the request waits to be applied.
        Done done{};
        std::vector<Id> played{};
    };

    // What rehearse() answers, with the project as the request would leave it when that is Applied.
    struct Rehearsal
    {
        Answer answer{};
        ProjectSnapshot after{};
    };
    Rehearsal rehearse(const Request &request, const std::vector<Id> &played) const;
    // Changes nothing unless the answer is Applied.
    Answer enter(const Request &request);
    // What is in the way of the songs that the request plays. `commands` are the ones of the draft.
    std::variant<std::vector<DraftConflict>, CommandError> conflictsOfPlaying(const Request &request,
                                                                              const std::vector<Id> &played,
                                                                              std::vector<Command> commands,
                                                                              const ProjectSnapshot &current) const;

    CommandBus *bus_;
    Assembly assemble_;
    Fit fit_;
    std::optional<Request> request_;
};
} // namespace deejai
