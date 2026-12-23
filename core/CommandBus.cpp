#include "CommandBus.h"

#include "CommandExecutor.h"
#include "ValueTreeSchema.h"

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

    explicit Impl(juce::ValueTree initialRoot, std::uint64_t initialRevision)
        // Configure JUCE UndoManager not to discard older transactions (RF-07).
        : undoManager(std::numeric_limits<int>::max(), std::numeric_limits<int>::max()), root(std::move(initialRoot)),
          revision(initialRevision)
    {
    }

    juce::UndoManager undoManager;
    juce::ValueTree root;
    std::uint64_t revision = 0;

    bool transactionActive = false;
    bool transactionOpenedInUndoManager = false;
    bool closeTransactionAfterNotify = false;
    std::uint64_t transactionGeneration = 0;
    std::string transactionLabel;

    std::vector<std::vector<Id>> undoAffectedIds;
    std::vector<std::vector<Id>> redoAffectedIds;

    bool notifying = false;
    ObserverToken nextObserverToken = 1;
    std::vector<ObserverEntry> observers;
    std::function<void()> notificationEnded;

    void closeTransactionState()
    {
        transactionActive = false;
        transactionOpenedInUndoManager = false;
        transactionLabel.clear();
        closeTransactionAfterNotify = false;
    }

    void notify(const std::vector<Id> &affectedIds)
    {
        struct NotifyGuard
        {
            Impl &self;
            explicit NotifyGuard(Impl &impl) noexcept : self(impl)
            {
                self.notifying = true;
            }
            ~NotifyGuard()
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

        const ChangeEvent event{revision, affectedIds};
        // Visit only observers registered before this notification starts, and keep
        // removed entries alive as tombstones until the pass finishes so a callback
        // removed by another observer is skipped immediately and self-removal never
        // destroys the currently executing callback.
        const std::size_t initialCount = observers.size();
        NotifyGuard guard(*this);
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
CommandBus::CommandBus(CommandBus &&) noexcept = default;
CommandBus &CommandBus::operator=(CommandBus &&) noexcept = default;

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

    // beginNewTransaction runs lazily inside beforeMutate so invalid or no-op
    // commands never touch the model, UndoManager, or redo stack.
    auto outcome = internal::applyCommand(impl_->root, &impl_->undoManager, command, [&]() {
        if (impl_->transactionActive)
        {
            if (!impl_->transactionOpenedInUndoManager)
            {
                impl_->undoManager.beginNewTransaction(schema::toJuceString(impl_->transactionLabel));
                impl_->transactionOpenedInUndoManager = true;
                impl_->redoAffectedIds.clear();
                impl_->undoAffectedIds.emplace_back();
            }
        }
        else
        {
            impl_->undoManager.beginNewTransaction(schema::toJuceString(commandName(command)));
            impl_->redoAffectedIds.clear();
            impl_->undoAffectedIds.emplace_back();
        }
    });

    if (!outcome.ok)
        return CommandResult::failure(outcome.error->code, std::move(outcome.error->message), impl_->revision);

    if (!outcome.changed)
        return CommandResult::success(impl_->revision);

    auto &bucket = impl_->undoAffectedIds.back();
    for (const auto &id : outcome.affectedIds)
        internal::appendUniqueId(bucket, id);

    ++impl_->revision;
    impl_->notify(outcome.affectedIds);
    return CommandResult::success(impl_->revision);
}

CommandResult CommandBus::executeGroup(std::string_view label, const std::vector<Command> &commands)
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed,
                                      "Cannot execute command groups while notifying observers", impl_->revision);
    if (impl_->transactionActive)
        return CommandResult::failure(ErrorCode::GroupAlreadyActive,
                                      "Cannot execute an atomic group while an interactive "
                                      "transaction is active",
                                      impl_->revision);
    if (!internal::isValidUtf8Text(label))
        return CommandResult::failure(ErrorCode::InvalidValue,
                                      "Command group label must be valid UTF-8 and contain no NUL bytes",
                                      impl_->revision);
    if (commands.empty())
        return CommandResult::failure(ErrorCode::EmptyGroup, "Command group must contain at least one command",
                                      impl_->revision);

    // Simulate the entire group on a deep copy first. If any command fails,
    // the live model, undo stack, and redo stack remain untouched.
    juce::ValueTree staging = impl_->root.createCopy();
    bool anyChanged = false;
    std::vector<Id> affectedIds;

    for (const auto &cmd : commands)
    {
        auto dryOutcome = internal::applyCommand(staging, nullptr, cmd);
        if (!dryOutcome.ok)
            return CommandResult::failure(dryOutcome.error->code, std::move(dryOutcome.error->message),
                                          impl_->revision);
        if (dryOutcome.changed)
        {
            anyChanged = true;
            for (const auto &id : dryOutcome.affectedIds)
                internal::appendUniqueId(affectedIds, id);
        }
    }

    if (!anyChanged)
        return CommandResult::success(impl_->revision);

    impl_->undoManager.beginNewTransaction(schema::toJuceString(label));
    impl_->redoAffectedIds.clear();
    impl_->undoAffectedIds.push_back(affectedIds);

    for (const auto &cmd : commands)
    {
        auto outcome = internal::applyCommand(impl_->root, &impl_->undoManager, cmd);
        if (!outcome.ok)
            return CommandResult::failure(outcome.error->code, std::move(outcome.error->message), impl_->revision);
    }

    ++impl_->revision;
    impl_->notify(affectedIds);
    return CommandResult::success(impl_->revision);
}

CommandResult CommandBus::executeAutomaticGroup(std::string_view label, const std::vector<Command> &commands)
{
    return executeGroup(label, commands);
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

    // Unique across buses: a ScopedTransaction may outlive the project its bus held
    // when another project is moved into that bus.
    static std::atomic<std::uint64_t> nextGeneration{1};

    impl_->transactionActive = true;
    impl_->transactionOpenedInUndoManager = false;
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
    return impl_->undoManager.canUndo();
}

bool CommandBus::canRedo() const noexcept
{
    return impl_->undoManager.canRedo();
}

CommandResult CommandBus::undo(const HistoryReview &)
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed, "Cannot undo while notifying observers",
                                      impl_->revision);

    if (impl_->transactionActive)
        impl_->closeTransactionState();

    if (!impl_->undoManager.canUndo())
        return CommandResult::failure(ErrorCode::OutOfRange, "Nothing to undo", impl_->revision);

    const bool didUndo = impl_->undoManager.undo();
    if (!didUndo)
        return CommandResult::failure(ErrorCode::OutOfRange, "Nothing to undo", impl_->revision);

    std::vector<Id> affectedIds;
    if (!impl_->undoAffectedIds.empty())
    {
        affectedIds = std::move(impl_->undoAffectedIds.back());
        impl_->undoAffectedIds.pop_back();
        impl_->redoAffectedIds.push_back(affectedIds);
    }

    ++impl_->revision;
    impl_->notify(affectedIds);
    return CommandResult::success(impl_->revision);
}

CommandResult CommandBus::redo(const HistoryReview &)
{
    if (impl_->notifying)
        return CommandResult::failure(ErrorCode::ReentrancyNotAllowed, "Cannot redo while notifying observers",
                                      impl_->revision);

    if (impl_->transactionActive)
        impl_->closeTransactionState();

    if (!impl_->undoManager.canRedo())
        return CommandResult::failure(ErrorCode::OutOfRange, "Nothing to redo", impl_->revision);

    const bool didRedo = impl_->undoManager.redo();
    if (!didRedo)
        return CommandResult::failure(ErrorCode::OutOfRange, "Nothing to redo", impl_->revision);

    std::vector<Id> affectedIds;
    if (!impl_->redoAffectedIds.empty())
    {
        affectedIds = std::move(impl_->redoAffectedIds.back());
        impl_->redoAffectedIds.pop_back();
        impl_->undoAffectedIds.push_back(affectedIds);
    }

    ++impl_->revision;
    impl_->notify(affectedIds);
    return CommandResult::success(impl_->revision);
}

int CommandBus::sampleRate() const
{
    return static_cast<int>(impl_->root[schema::kSampleRate]);
}

ProjectSnapshot CommandBus::snapshot() const
{
    return schema::readSnapshot(impl_->root);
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
