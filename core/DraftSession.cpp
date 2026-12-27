#include "DraftSession.h"

#include "CommandBus.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace deejai
{
namespace
{
// Whether the command moves one of these songs or takes it out of the queue.
bool changesOneOf(const std::vector<Id> &songs, const Command &command)
{
    const auto *move = std::get_if<MoveInQueueCommand>(&command);
    const auto *removal = std::get_if<RemoveFromQueueCommand>(&command);
    return (move != nullptr && std::ranges::find(songs, move->entryId) != songs.end()) ||
           (removal != nullptr && std::ranges::find(songs, removal->entryId) != songs.end());
}

// Only the app draws a place that is not fixed. Nobody asked for it, so it is never in the way of another one, and the
// fit draws it again for the queue of now.
bool isDrawn(const Command &command)
{
    const auto *move = std::get_if<MoveInQueueCommand>(&command);
    return move != nullptr && !move->fixed;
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
    std::erase_if(commands, isDrawn);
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
    return findDraftConflicts(draft.origin(), current, wanted.draft->snapshot(), fit.commands, fit.held);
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
    if (!fit.started.empty() || std::ranges::any_of(commands, isDrawn))
    {
        // What the AI wanted without these songs, or leaving them alone would look like a conflict.
        std::erase_if(commands,
                      [&](const Command &command) { return isDrawn(command) || changesOneOf(fit.started, command); });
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
    auto asked = commands;
    std::erase_if(asked, isDrawn);
    auto conflicts = findDraftConflicts(draft.origin(), current, wanted, asked, fit.held);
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
