#include "CommandBus.h"

#include "ChangeNotes.h"
#include "CommandExecutor.h"
#include "ValueTreeSchema.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <utility>

namespace deejai
{
struct CommandBus::Impl
{
    struct ObserverEntry
    {
        ObserverToken token = 0;
        // Stable heap-allocated callback so stateful (e.g., mutable lambda)
        // observers execute in place and survive vector reallocations or
        // self-removal during notification.
        std::shared_ptr<ChangeCallback> callback;
        bool active = true;
    };

    // One step of the history, with a JUCE history of its own. A single one for the whole project would
    // discard the redo at the first automatic step, and could not give that step back after a refusal.
    struct Step
    {
        std::unique_ptr<juce::UndoManager> actions;
        std::vector<Id> affectedIds;
        bool automatic = false;
        // Only an edit of the person has one, given when it enters the history.
        Id editId{};

        void undo()
        {
            while (actions->undo())
            {
            }
        }
        void redo()
        {
            while (actions->redo())
            {
            }
        }
    };

    // What a group would do, worked out on a copy of the project.
    struct Rehearsal
    {
        std::optional<CommandError> error;
        bool changed = false;
        std::vector<Id> affectedIds;
    };

    // How far an undo or redo goes: steps to take back from the end of `done`, then steps to bring from
    // the end of `undone`.
    struct Trip
    {
        std::size_t back = 0;
        std::size_t forward = 0;
    };

    explicit Impl(juce::ValueTree initialRoot, std::uint64_t initialRevision)
        : root(std::move(initialRoot)), notes(root), revision(initialRevision)
    {
    }

    juce::ValueTree root;
    internal::ChangeNotes notes;
    std::uint64_t revision = 0;

    bool transactionActive = false;
    // The last of `done` is the step of the open transaction. Until its first edit there is none.
    bool transactionHasStep = false;
    bool closeTransactionAfterNotify = false;
    std::uint64_t transactionGeneration = 0;
    std::string transactionLabel;

    // Both grow at the end, so the next step to undo or redo is always the last one. Undo stops at an
    // edit of the person, so `undone` always ends with one.
    std::vector<Step> done;
    std::vector<Step> undone;
    // Automatic steps at the end of `done` made while a redo was waiting. The next undo or redo throws
    // them away, because the steps in `undone` were recorded without them.
    std::size_t provisional = 0;

    bool notifying = false;
    ObserverToken nextObserverToken = 1;
    std::vector<ObserverEntry> observers;
    std::function<void()> notificationEnded;

    void closeTransactionState()
    {
        transactionActive = false;
        transactionHasStep = false;
        transactionLabel.clear();
        closeTransactionAfterNotify = false;
    }

    // Refuses mutations while code from outside runs.
    struct CallbackGuard
    {
        Impl &self;
        explicit CallbackGuard(Impl &impl) noexcept : self(impl)
        {
            self.notifying = true;
        }
        ~CallbackGuard()
        {
            self.notifying = false;
            if (self.closeTransactionAfterNotify)
                self.closeTransactionState();
            std::erase_if(self.observers, [](const ObserverEntry &entry) { return !entry.active; });
            if (!self.notificationEnded)
                return;
            try
            {
                self.notificationEnded();
            }
            catch (...)
            {
                // A destructor must not throw, and the edit itself already succeeded.
            }
        }
    };

    static Step newStep(std::string_view label, bool automatic)
    {
        // JUCE must not discard older actions (RF-07).
        constexpr auto unlimited = std::numeric_limits<int>::max();
        Step step{std::make_unique<juce::UndoManager>(unlimited, unlimited), {}, automatic};
        step.actions->beginNewTransaction(schema::toJuceString(label));
        return step;
    }

    void push(Step step)
    {
        if (!step.automatic)
        {
            step.editId = generateId();
            undone.clear();
            provisional = 0;
        }
        else if (!undone.empty())
            ++provisional;
        done.push_back(std::move(step));
    }

    Rehearsal rehearse(const std::vector<Command> &commands) const
    {
        auto staging = root.createCopy();
        Rehearsal result;
        for (const auto &command : commands)
        {
            auto outcome = internal::applyCommand(staging, nullptr, command);
            if (!outcome.ok)
                return {std::move(outcome.error), false, {}};
            result.changed |= outcome.changed;
            for (const auto &id : outcome.affectedIds)
                internal::appendUniqueId(result.affectedIds, id);
        }
        return result;
    }

    // Only for commands that passed the rehearsal on this same project.
    std::optional<CommandError> applyGroup(std::string_view label, const std::vector<Command> &commands,
                                           std::vector<Id> affectedIds, bool automatic)
    {
        auto step = newStep(label, automatic);
        step.affectedIds = std::move(affectedIds);
        auto *actions = step.actions.get();
        push(std::move(step));
        for (const auto &command : commands)
        {
            auto outcome = internal::applyCommand(root, actions, command);
            if (!outcome.ok)
                return std::move(outcome.error);
        }
        return std::nullopt;
    }

    CommandResult executeGroup(std::string_view label, const std::vector<Command> &commands, bool automatic)
    {
        if (notifying)
            return CommandResult::failure(ErrorCode::ReentrancyNotAllowed,
                                          "Cannot execute command groups while notifying observers", revision);
        if (transactionActive)
            return CommandResult::failure(ErrorCode::GroupAlreadyActive,
                                          "Cannot execute an atomic group while an interactive "
                                          "transaction is active",
                                          revision);
        if (!internal::isValidUtf8Text(label))
            return CommandResult::failure(ErrorCode::InvalidValue,
                                          "Command group label must be valid UTF-8 and contain no NUL bytes", revision);
        if (commands.empty())
            return CommandResult::failure(ErrorCode::EmptyGroup, "Command group must contain at least one command",
                                          revision);

        // If any command fails, the live model and the history remain untouched.
        auto rehearsal = rehearse(commands);
        if (rehearsal.error)
            return CommandResult::failure(rehearsal.error->code, std::move(rehearsal.error->message), revision);
        if (!rehearsal.changed)
            return CommandResult::success(revision);
        notes.begin();
        if (auto error = applyGroup(label, commands, rehearsal.affectedIds, automatic))
            return CommandResult::failure(error->code, std::move(error->message), revision);

        ++revision;
        notify(rehearsal.affectedIds);
        return CommandResult::success(revision);
    }

    static std::size_t automaticAtEnd(const std::vector<Step> &steps, std::size_t from)
    {
        std::size_t count = 0;
        while (from + count < steps.size() && steps[steps.size() - 1 - from - count].automatic)
            ++count;
        return count;
    }

    // Takes the trip one edit of the person further, with the automatic steps that came after it. Returns false when
    // there is no other edit that way.
    bool extend(Trip &trip, bool back) const
    {
        if (back)
        {
            // Here the automatic steps come first.
            const auto automatic = automaticAtEnd(done, trip.back);
            if (trip.back + automatic == done.size())
                return false;
            trip.back += automatic + 1;
            return true;
        }
        if (trip.forward == undone.size())
            return false;
        trip.forward += 1 + automaticAtEnd(undone, trip.forward + 1);
        return true;
    }

    // These two move the project and leave the lists alone, so one takes the other back.
    void go(const Trip &trip)
    {
        notes.begin();
        for (std::size_t i = 1; i <= trip.back; ++i)
            done[done.size() - i].undo();
        for (std::size_t i = 1; i <= trip.forward; ++i)
            undone[undone.size() - i].redo();
    }
    void comeBack(const Trip &trip)
    {
        for (std::size_t i = trip.forward; i > 0; --i)
            undone[undone.size() - i].undo();
        for (std::size_t i = trip.back; i > 0; --i)
            done[done.size() - i].redo();
    }

    // Brings the lists in line with a project that went on `trip`. Returns every id it touched.
    std::vector<Id> settle(const Trip &trip)
    {
        std::vector<Id> affectedIds;
        const auto collect = [&](const Step &step) {
            if (affectedIds.empty())
                affectedIds = step.affectedIds;
            else
                for (const auto &id : step.affectedIds)
                    internal::appendUniqueId(affectedIds, id);
        };
        for (std::size_t i = 0; i < trip.back; ++i)
        {
            collect(done.back());
            if (i >= provisional)
                undone.push_back(std::move(done.back()));
            done.pop_back();
        }
        for (std::size_t i = 0; i < trip.forward; ++i)
        {
            collect(undone.back());
            done.push_back(std::move(undone.back()));
            undone.pop_back();
        }
        provisional = 0;
        return affectedIds;
    }

    CommandResult travel(bool back, const HistoryReview &review)
    {
        const auto nothingLeft = [&] {
            return CommandResult::failure(ErrorCode::OutOfRange, back ? "Nothing to undo" : "Nothing to redo",
                                          revision);
        };
        Trip trip{back ? 0 : provisional, 0};
        if (!extend(trip, back))
        {
            closeTransactionState();
            return nothingLeft();
        }
        HistoryDecision decision;
        if (review)
        {
            const auto current = schema::readSnapshot(root);
            for (;;)
            {
                go(trip);
                const auto proposed = schema::readSnapshot(root);
                // The review runs on the project as it was, so a refusal or an exception needs no repair.
                comeBack(trip);
                {
                    CallbackGuard guard(*this);
                    decision = review(current, proposed);
                }
                if (decision.refusal || !decision.skip)
                    break;
                if (!extend(trip, back))
                    return nothingLeft();
            }
        }
        if (decision.refusal)
            return CommandResult::failure(ErrorCode::HistoryRefused, std::move(*decision.refusal), revision);

        go(trip);
        Rehearsal rehearsal;
        if (!decision.automaticCommands.empty())
            rehearsal = rehearse(decision.automaticCommands);
        if (rehearsal.error)
        {
            comeBack(trip);
            return CommandResult::failure(rehearsal.error->code, std::move(rehearsal.error->message), revision);
        }

        closeTransactionState();
        auto affectedIds = settle(trip);
        if (rehearsal.changed)
        {
            for (const auto &id : rehearsal.affectedIds)
                internal::appendUniqueId(affectedIds, id);
            if (auto error =
                    applyGroup("Automatic", decision.automaticCommands, std::move(rehearsal.affectedIds), true))
                return CommandResult::failure(error->code, std::move(error->message), revision);
        }
        ++revision;
        notify(affectedIds);
        return CommandResult::success(revision);
    }

    void notify(const std::vector<Id> &affectedIds)
    {
        notes.finish();
        const ChangeEvent event{revision, affectedIds};
        // Visit only observers registered before this notification starts, and keep
        // removed entries alive as tombstones until the pass finishes so a callback
        // removed by another observer is skipped immediately and self-removal never
        // destroys the currently executing callback.
        const std::size_t initialCount = observers.size();
        CallbackGuard guard(*this);
        for (std::size_t i = 0; i < initialCount; ++i)
        {
            if (!observers[i].active)
                continue;
            // Hold a shared_ptr copy so addObserver() reallocations and
            // self-removal cannot dangle or destroy the callable while running,
            // while invoking the stored callback object preserves its state.
            auto callback = observers[i].callback;
            if (callback && *callback)
                (*callback)(event);
        }
    }
};

CommandBus::CommandBus()
    : CommandBus(std::make_unique<Impl>(
          schema::createProjectTree(ProjectInit{generateId(), "Untitled", 48000, 120.0, {4, 4}}), 0))
{
}

CommandBus::CommandBus(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
{
}

CommandBus::~CommandBus() = default;

CommandBus::CreateResult CommandBus::create(const ProjectInit &init, std::uint64_t initialRevision)
{
    if (auto err = internal::validateProjectInit(init))
        return {nullptr, std::move(err)};
    return {std::unique_ptr<CommandBus>(
                new CommandBus(std::make_unique<Impl>(schema::createProjectTree(init), initialRevision))),
            std::nullopt};
}

std::optional<CommandError> CommandBus::validateSnapshot(const ProjectSnapshot &snapshot)
{
    return internal::validateProjectSnapshot(snapshot);
}

CommandBus::ValidateResult CommandBus::validateSnapshotForLoad(ProjectSnapshot snapshot)
{
    if (auto err = internal::validateProjectSnapshot(snapshot))
        return {std::nullopt, std::move(err)};
    return {ValidatedSnapshot(std::move(snapshot)), std::nullopt};
}

std::unique_ptr<CommandBus> CommandBus::fromValidatedSnapshot(ValidatedSnapshot validated,
                                                              std::uint64_t initialRevision)
{
    return std::unique_ptr<CommandBus>(new CommandBus(
        std::make_unique<Impl>(schema::createProjectTreeFromSnapshot(validated.snapshot_), initialRevision)));
}

CommandBus::CreateResult CommandBus::fromSnapshot(const ProjectSnapshot &snapshot, std::uint64_t initialRevision)
{
    if (auto err = validateSnapshot(snapshot))
        return {nullptr, std::move(err)};
    return {std::unique_ptr<CommandBus>(new CommandBus(
                std::make_unique<Impl>(schema::createProjectTreeFromSnapshot(snapshot), initialRevision))),
            std::nullopt};
}

CommandResult CommandBus::execute(const Command &command)
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed,
                                      "Cannot execute commands while notifying observers", impl_->revision);

    const bool sameStep = impl_->transactionHasStep;
    Impl::Step step;
    if (!sameStep)
        step = Impl::newStep(impl_->transactionActive ? impl_->transactionLabel : commandName(command), false);
    auto *actions = sameStep ? impl_->done.back().actions.get() : step.actions.get();

    impl_->notes.begin();
    // The step enters the history inside beforeMutate, so invalid or no-op commands never touch the
    // model or the redo.
    auto outcome = internal::applyCommand(impl_->root, actions, command, [&]() {
        if (sameStep)
            return;
        impl_->push(std::move(step));
        impl_->transactionHasStep = impl_->transactionActive;
    });

    if (!outcome.ok)
        return CommandResult::failure(outcome.error->code, std::move(outcome.error->message), impl_->revision);

    if (!outcome.changed)
        return CommandResult::success(impl_->revision);

    auto &bucket = impl_->done.back().affectedIds;
    for (const auto &id : outcome.affectedIds)
        internal::appendUniqueId(bucket, id);

    ++impl_->revision;
    impl_->notify(outcome.affectedIds);
    return CommandResult::success(impl_->revision);
}

CommandResult CommandBus::executeGroup(std::string_view label, const std::vector<Command> &commands)
{
    return impl_->executeGroup(label, commands, false);
}

CommandResult CommandBus::executeAutomaticGroup(std::string_view label, const std::vector<Command> &commands)
{
    return impl_->executeGroup(label, commands, true);
}

CommandResult CommandBus::beginTransaction(std::string_view label)
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed,
                                      "Cannot begin a transaction while notifying observers", impl_->revision);
    if (impl_->transactionActive)
        return CommandResult::failure(ErrorCode::GroupAlreadyActive, "An interactive transaction is already active",
                                      impl_->revision);
    if (!internal::isValidUtf8Text(label))
        return CommandResult::failure(
            ErrorCode::InvalidValue, "Transaction label must be valid UTF-8 and contain no NUL bytes", impl_->revision);

    // Unique across buses, so a number never stands for two transactions.
    static std::atomic<std::uint64_t> nextGeneration{1};

    impl_->transactionActive = true;
    impl_->transactionHasStep = false;
    impl_->transactionGeneration = nextGeneration.fetch_add(1, std::memory_order_relaxed);
    impl_->transactionLabel = std::string(label);
    return CommandResult::success(impl_->revision);
}

CommandResult CommandBus::commitTransaction()
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed,
                                      "Cannot commit a transaction while notifying observers", impl_->revision);
    if (!impl_->transactionActive)
        return CommandResult::failure(ErrorCode::NoActiveGroup, "No interactive transaction is active",
                                      impl_->revision);

    impl_->closeTransactionState();
    return CommandResult::success(impl_->revision);
}

bool CommandBus::hasActiveTransaction() const noexcept
{
    return impl_->transactionActive;
}

std::uint64_t CommandBus::currentTransactionGeneration() const noexcept
{
    return impl_ ? impl_->transactionGeneration : 0;
}

void CommandBus::commitTransactionIfGeneration(std::uint64_t generation)
{
    if (!impl_ || !impl_->transactionActive || impl_->transactionGeneration != generation)
        return;
    // A destructor cannot retry later, so an observer that destroys the guard
    // defers the close until the notification ends.
    if (impl_->notifying)
        impl_->closeTransactionAfterNotify = true;
    else
        impl_->closeTransactionState();
}

bool CommandBus::canUndo() const noexcept
{
    return Impl::automaticAtEnd(impl_->done, 0) < impl_->done.size();
}

bool CommandBus::canRedo() const noexcept
{
    return !impl_->undone.empty();
}

CommandResult CommandBus::undo(const HistoryReview &review)
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed, "Cannot undo while notifying observers",
                                      impl_->revision);
    return impl_->travel(true, review);
}

CommandResult CommandBus::redo(const HistoryReview &review)
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed, "Cannot redo while notifying observers",
                                      impl_->revision);
    return impl_->travel(false, review);
}

std::optional<Id> CommandBus::lastEdit() const
{
    const auto &done = impl_->done;
    const auto automatic = Impl::automaticAtEnd(done, 0);
    if (automatic == done.size())
        return std::nullopt;
    return done[done.size() - 1 - automatic].editId;
}

bool CommandBus::isDone(const Id &edit) const noexcept
{
    return std::any_of(impl_->done.begin(), impl_->done.end(),
                       [&](const Impl::Step &step) { return !step.automatic && step.editId == edit; });
}

std::vector<QueueEntry> CommandBus::queue() const
{
    std::vector<QueueEntry> queue;
    for (const auto &entry : impl_->root.getChildWithName(schema::kQueue))
        queue.push_back(schema::readQueueEntry(entry));
    return queue;
}

int CommandBus::sampleRate() const
{
    return static_cast<int>(impl_->root[schema::kSampleRate]);
}

ProjectSnapshot CommandBus::snapshot() const
{
    return schema::readSnapshot(impl_->root);
}

std::optional<ProjectChanges> CommandBus::changes(std::size_t maxObjects) const
{
    return impl_->notes.read(maxObjects);
}

bool CommandBus::onlyQueueChanged() const
{
    return impl_->notes.onlyQueue();
}

std::uint64_t CommandBus::revision() const noexcept
{
    return impl_->revision;
}

ObserverToken CommandBus::addObserver(ChangeCallback callback)
{
    const auto token = impl_->nextObserverToken++;
    impl_->observers.push_back({token, std::make_shared<ChangeCallback>(std::move(callback)), true});
    return token;
}

void CommandBus::removeObserver(ObserverToken token)
{
    auto &observers = impl_->observers;
    for (auto it = observers.begin(); it != observers.end(); ++it)
    {
        if (it->token == token)
        {
            if (impl_->notifying)
                it->active = false;
            else
                observers.erase(it);
            return;
        }
    }
}

bool CommandBus::isNotifying() const noexcept
{
    return impl_ && impl_->notifying;
}

void CommandBus::setNotificationEndedCallback(std::function<void()> callback)
{
    impl_->notificationEnded = std::move(callback);
}
} // namespace deejai
