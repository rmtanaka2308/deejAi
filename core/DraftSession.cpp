#include "DraftSession.h"

#include "CommandBus.h"

#include <utility>

namespace deejai
{
DraftSession::DraftSession(CommandBus &bus, Assembly assemble, Fit fit)
    : bus_(&bus), assemble_(std::move(assemble)), fit_(std::move(fit))
{
}

DraftSession::Opening DraftSession::canOpen() const
{
    return request_ ? Opening::Taken : Opening::Free;
}

std::optional<Id> DraftSession::open(std::string label)
{
    if (request_)
        return std::nullopt;
    auto created = Draft::open(bus_->snapshot(), bus_->revision());
    if (!created)
        return std::nullopt;
    request_ = Request{generateId(), std::move(label), std::move(created.draft)};
    return request_->id;
}

Draft *DraftSession::find(const Id &id)
{
    return request_ && request_->id == id && !request_->accepted ? request_->draft.get() : nullptr;
}

void DraftSession::apply(const Id &id, Done done)
{
    if (!request_ || request_->id != id)
        return done({});
    if (request_->done)
        return done({Outcome::Refused,
                     {},
                     CommandError{ErrorCode::GroupAlreadyActive, "The request is already waiting to be applied"}});
    request_->accepted = true;
    request_->done = std::move(done);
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

DraftSession::Answer DraftSession::enter(const Request &request)
{
    const auto &draft = *request.draft;
    // Before the conflicts: what the AI took back is in nobody's way.
    if (!draft.changed())
        return {Outcome::NothingChanged, {}, {}};
    auto commands = draft.commands();
    const auto current = bus_->snapshot();
    if (auto conflicts = findDraftConflicts(draft.origin(), current, draft.snapshot(), commands); !conflicts.empty())
        return {Outcome::Conflict, std::move(conflicts), {}};

    // The bus would also make a step of commands that cancel each other out, and here the person may have done the
    // same.
    auto rehearsal = Draft::open(current, bus_->revision());
    if (!rehearsal)
        return {Outcome::Refused, {}, std::move(rehearsal.error)};
    if (auto result = rehearsal.draft->executeGroup(request.label, commands); !result.ok)
        return {Outcome::Refused, {}, std::move(result.error)};
    if (!rehearsal.draft->changed())
        return {Outcome::NothingChanged, {}, {}};

    if (assemble_)
    {
        auto step = assemble_(commands, rehearsal.draft->snapshot());
        if (auto *refusal = std::get_if<CommandError>(&step))
            return {Outcome::Refused, {}, std::move(*refusal)};
        commands = std::get<std::vector<Command>>(std::move(step));
    }
    auto result = bus_->executeGroup(request.label, commands);
    return {result.ok ? Outcome::Applied : Outcome::Refused, {}, std::move(result.error)};
}

void DraftSession::projectReplaced(CommandBus &bus)
{
    bus_ = &bus;
    if (request_)
        discard(request_->id);
}
} // namespace deejai
