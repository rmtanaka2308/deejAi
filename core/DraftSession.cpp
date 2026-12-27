#include "DraftSession.h"

#include "CommandBus.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace deejai
{
namespace
{
// The project that the AI wanted, with the chosen transitions of the commands that enter. The fit may have given them
// another previous song, and that is no change of the person.
ProjectSnapshot withChoicesOf(const std::vector<Command> &commands, ProjectSnapshot wanted)
{
    for (const auto &command : commands)
        if (const auto *choice = std::get_if<SetChosenTransitionCommand>(&command))
        {
            const auto entry = std::ranges::find(wanted.queue, choice->entryId, &QueueEntry::id);
            if (entry != wanted.queue.end())
                entry->chosenTransition = choice->chosenTransition;
        }
        // The project forgets a choice whose first song leaves.
        else if (const auto *removal = std::get_if<RemoveFromQueueCommand>(&command))
        {
            for (auto &entry : wanted.queue)
                if (entry.chosenTransition && entry.chosenTransition->previousEntryId == removal->entryId)
                    entry.chosenTransition.reset();
        }
    return wanted;
}

// Whether the command moves one of these songs or takes it out of the queue.
bool changesOneOf(const std::vector<Id> &songs, const Command &command)
{
    const auto *move = std::get_if<MoveInQueueCommand>(&command);
    const auto *removal = std::get_if<RemoveFromQueueCommand>(&command);
    return (move != nullptr && std::ranges::find(songs, move->entryId) != songs.end()) ||
           (removal != nullptr && std::ranges::find(songs, removal->entryId) != songs.end());
}

// The songs whose place in the draft was drawn. Only the app moves a song without fixing it.
std::vector<Id> drawnBy(const std::vector<Command> &commands)
{
    std::vector<Id> drawn;
    for (const auto &command : commands)
        if (const auto *move = std::get_if<MoveInQueueCommand>(&command))
        {
            // The AI may ask for the place of one that was drawn before.
            std::erase(drawn, move->entryId);
            if (!move->fixed)
                drawn.push_back(move->entryId);
        }
    return drawn;
}
} // namespace

DraftSession::DraftSession(CommandBus &bus, Assembly assemble, Fit fit)
    : bus_(&bus), assemble_(std::move(assemble)), fit_(std::move(fit))
{
}

DraftSession::Opening DraftSession::canOpen() const
{
    if (request_)
        return Opening::Taken;
    return bus_->hasActiveTransaction() || bus_->isNotifying() ? Opening::Busy : Opening::Free;
}

std::optional<Id> DraftSession::open(std::string label, std::optional<ProjectSnapshot> from)
{
    if (canOpen() != Opening::Free)
        return std::nullopt;
    auto created = Draft::open(from ? *from : bus_->snapshot(), bus_->revision());
    if (!created)
        return std::nullopt;
    request_ = Request{generateId(), std::move(label), std::move(created.draft)};
    return request_->id;
}

Draft *DraftSession::find(const Id &id)
{
    return request_ && request_->id == id && !request_->accepted ? request_->draft.get() : nullptr;
}

void DraftSession::apply(const Id &id, Done done, std::vector<Id> played)
{
    if (!request_ || request_->id != id)
        return done({});
    if (request_->done)
        return done({Outcome::Refused,
                     {},
                     CommandError{ErrorCode::GroupAlreadyActive, "The request is already waiting to be applied"}});
    request_->accepted = true;
    request_->done = std::move(done);
    request_->played = std::move(played);
    update();
}

bool DraftSession::discard(const Id &id)
{
    if (!request_ || request_->id != id)
        return false;
    // Out of here before the answer, which may open another request.
    const auto request = std::exchange(request_, std::nullopt);
    if (request->done)
        request->done({});
    return true;
}

void DraftSession::update()
{
    if (!request_ || !request_->done || bus_->hasActiveTransaction() || bus_->isNotifying())
        return;
    auto request = *std::exchange(request_, std::nullopt);
    const auto done = std::exchange(request.done, nullptr);
    const auto answer = enter(request);
    if (answer.outcome == Outcome::Conflict || answer.outcome == Outcome::Refused)
        request_ = std::move(request);
    done(answer);
}

std::variant<std::vector<DraftConflict>, CommandError> DraftSession::conflictsOfPlaying(
    const Request &request, const std::vector<Id> &played, std::vector<Command> commands,
    const ProjectSnapshot &current) const
{
    const auto &draft = *request.draft;
    const auto queue = draft.snapshot().queue;
    for (const auto &song : played)
        if (std::ranges::find(queue, song, &QueueEntry::id) != queue.end())
            commands.push_back(MoveInQueueCommand{song, std::nullopt});
    if (commands.empty())
        return std::vector<DraftConflict>{};
    // Only to compare: the playback itself moves them, when they play.
    auto wanted = Draft::open(draft.origin(), draft.originRevision());
    if (!wanted)
        return *std::move(wanted.error);
    if (auto result = wanted.draft->executeGroup(request.label, commands); !result.ok)
        return *std::move(result.error);
    const auto fit = fit_ ? fit_(commands, current) : DraftFit{commands};
    return findDraftConflicts(draft.origin(), current, withChoicesOf(fit.commands, wanted.draft->snapshot()),
                              fit.commands, fit.held, drawnBy(commands));
}

DraftSession::Rehearsal DraftSession::rehearse(const Request &request, const std::vector<Id> &played) const
{
    const auto &draft = *request.draft;
    const auto current = bus_->snapshot();
    // Before the conflicts: what the AI took back is in nobody's way.
    const bool isChanged = draft.changed();
    auto commands = isChanged ? draft.commands() : std::vector<Command>{};
    std::vector<DraftConflict> ofPlaying;
    if (!played.empty())
    {
        auto found = conflictsOfPlaying(request, played, commands, current);
        if (auto *error = std::get_if<CommandError>(&found))
            return {{Outcome::Refused, {}, std::move(*error)}};
        ofPlaying = std::get<std::vector<DraftConflict>>(std::move(found));
    }
    if (!isChanged)
        return {{ofPlaying.empty() ? Outcome::NothingChanged : Outcome::Conflict, std::move(ofPlaying), {}}};
    auto fit = fit_ ? fit_(commands, current) : DraftFit{commands};
    auto wanted = draft.snapshot();
    const auto drawn = drawnBy(commands);
    if (!fit.started.empty())
    {
        // What the AI wanted without these songs, or leaving them alone would look like a conflict.
        // The choices come from the fit, because without a move their two songs may not be together in the origin.
        std::erase_if(commands, [&](const Command &command) {
            return changesOneOf(fit.started, command) || std::holds_alternative<SetChosenTransitionCommand>(command);
        });
        auto rest = Draft::open(draft.origin(), draft.originRevision());
        if (!rest)
            return {{Outcome::Refused, {}, std::move(rest.error)}};
        // A group cannot be empty.
        if (!commands.empty())
            if (auto result = rest.draft->executeGroup(request.label, commands); !result.ok)
                return {{Outcome::Refused, {}, std::move(result.error)}};
        wanted = rest.draft->snapshot();
    }
    commands = std::move(fit.commands);
    wanted = withChoicesOf(commands, std::move(wanted));
    auto conflicts = findDraftConflicts(draft.origin(), current, wanted, commands, fit.held, drawn);
    if (!fit.started.empty())
        return {{Outcome::Conflict, std::move(conflicts), {}, std::move(fit.started), std::move(commands)}};
    std::ranges::copy_if(ofPlaying, std::back_inserter(conflicts), [&](const DraftConflict &other) {
        return std::ranges::find(conflicts, other) == conflicts.end();
    });
    if (!conflicts.empty())
        return {{Outcome::Conflict, std::move(conflicts), {}}};
    // The app already did all of it.
    if (commands.empty())
        return {{Outcome::NothingChanged, {}, {}}};

    // The bus would also make a step of commands that cancel each other out, and here the person may have done the
    // same.
    auto rehearsal = Draft::open(current, bus_->revision());
    if (!rehearsal)
        return {{Outcome::Refused, {}, std::move(rehearsal.error)}};
    if (auto result = rehearsal.draft->executeGroup(request.label, commands); !result.ok)
        return {{Outcome::Refused, {}, std::move(result.error)}};
    if (!rehearsal.draft->changed())
        return {{Outcome::NothingChanged, {}, {}}};

    return {{Outcome::Applied, {}, {}, {}, std::move(commands)}, rehearsal.draft->snapshot()};
}

DraftSession::Answer DraftSession::rehearse(const Id &id, std::vector<Id> played) const
{
    if (!request_ || request_->id != id || request_->accepted)
        return {};
    return rehearse(*request_, played).answer;
}

DraftSession::Answer DraftSession::enter(const Request &request)
{
    auto [answer, after] = rehearse(request, request.played);
    if (answer.outcome != Outcome::Applied)
        return answer;
    auto commands = std::move(answer.rest);
    if (assemble_)
    {
        auto step = assemble_(commands, after);
        if (auto *refusal = std::get_if<CommandError>(&step))
            return {Outcome::Refused, {}, std::move(*refusal)};
        commands = std::get<std::vector<Command>>(std::move(step));
    }
    auto result = bus_->executeGroup(request.label, commands);
    return {result.ok ? Outcome::Applied : Outcome::Refused, {}, std::move(result.error)};
}

std::optional<Id> DraftSession::lastEdit() const
{
    return bus_->lastEdit();
}

void DraftSession::projectReplaced(CommandBus &bus)
{
    bus_ = &bus;
    if (request_)
        discard(request_->id);
}
} // namespace deejai
