#pragma once

#include "Commands.h"
#include "ProjectChanges.h"
#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace deejai
{
// What a HistoryReview answers. A refusal wins over the rest.
struct HistoryDecision
{
    // Why the undo or redo must not happen, in words for the person.
    std::optional<std::string> refusal;
    // Applied on top of the result, in the same step, as an automatic step.
    std::vector<Command> automaticCommands;
    // The person would see nothing change, so the undo or redo also takes the next edit of the person, and the review
    // is asked again about the result. The commands of this answer are not used.
    bool skip = false;
};

// Decides about an undo or redo before it takes effect, from the project as it is and as it would be.
// The bus still reads as before the call, and refuses mutations with ReentrancyNotAllowed.
using HistoryReview = std::function<HistoryDecision(const ProjectSnapshot &current, const ProjectSnapshot &proposed)>;

// Single owner of the project model and its command/undo history.
//
// Threading contract:
//   CommandBus is NOT thread-safe. All calls must execute on the single owner
//   (message/UI) thread and never on the real-time audio thread (RNF-02).
//
// Observer re-entrancy contract:
//   Observers are notified synchronously after a state mutation completes.
//   If an observer or a HistoryReview calls any mutating method (execute, executeGroup,
//   executeAutomaticGroup, undo, redo, beginTransaction, commitTransaction) while it runs,
//   that call fails immediately with ErrorCode::ReentrancyNotAllowed and changes nothing.
//   Reading snapshot(), changes(), revision(), canUndo(), canRedo(), and adding/removing
//   observers are allowed at that point.
class CommandBus
{
  public:
    struct CreateResult
    {
        std::unique_ptr<CommandBus> bus;
        std::optional<CommandError> error;

        explicit operator bool() const noexcept
        {
            return bus != nullptr;
        }
    };

    // Move-only witness proving that a ProjectSnapshot passed all model
    // invariants and can be hydrated on the message thread without repeating
    // validation.
    class ValidatedSnapshot
    {
      public:
        ValidatedSnapshot(ValidatedSnapshot &&) noexcept = default;
        ValidatedSnapshot &operator=(ValidatedSnapshot &&) noexcept = default;
        ValidatedSnapshot(const ValidatedSnapshot &) = delete;
        ValidatedSnapshot &operator=(const ValidatedSnapshot &) = delete;

        const ProjectSnapshot &snapshot() const noexcept
        {
            return snapshot_;
        }

      private:
        friend class CommandBus;
        explicit ValidatedSnapshot(ProjectSnapshot snapshot) noexcept : snapshot_(std::move(snapshot))
        {
        }
        ProjectSnapshot snapshot_;
    };

    struct ValidateResult
    {
        std::optional<ValidatedSnapshot> validated;
        std::optional<CommandError> error;

        explicit operator bool() const noexcept
        {
            return validated.has_value();
        }
    };

    // Creates a valid empty project with a generated UUID.
    CommandBus();

    // Validates and creates a project with explicit initial metadata.
    static CreateResult create(const ProjectInit &init, std::uint64_t initialRevision = 0);

    // Validates all model invariants on `snapshot` without mutating any bus.
    static std::optional<CommandError> validateSnapshot(const ProjectSnapshot &snapshot);

    // Validates `snapshot` once (safe to run off the message thread) and returns
    // an unforgeable token for fromValidatedSnapshot().
    static ValidateResult validateSnapshotForLoad(ProjectSnapshot snapshot);

    // Hydrates a CommandBus from a pre-validated snapshot with empty undo/redo
    // history and the given starting revision, without repeating validation.
    static std::unique_ptr<CommandBus> fromValidatedSnapshot(ValidatedSnapshot validated,
                                                             std::uint64_t initialRevision = 0);

    // Validates all model invariants on `snapshot` and creates a bus directly
    // from it with an empty undo/redo history and the given starting revision.
    static CreateResult fromSnapshot(const ProjectSnapshot &snapshot, std::uint64_t initialRevision = 0);

    ~CommandBus();

    // Not movable: ScopedTransaction holds a reference to the bus, so moving it would leave the transaction behind.
    CommandBus(const CommandBus &) = delete;
    CommandBus &operator=(const CommandBus &) = delete;

    // Applies a single command. Unless an interactive transaction is active,
    // a valid mutating command becomes one undo step.
    CommandResult execute(const Command &command);

    // Validates and applies a sequence of commands atomically as a single undo
    // step. If any command fails validation, neither the model nor the undo/redo
    // stacks are modified. Rejected while an interactive transaction is active.
    //
    // Out-of-memory contract: atomicity covers command validation errors only,
    // not memory allocation failures (std::bad_alloc) thrown while applying
    // mutations. If std::bad_alloc escapes during application, the CommandBus
    // state is undefined and the caller must not continue using the project.
    CommandResult executeGroup(std::string_view label, const std::vector<Command> &commands);

    // The same, for what the app assembles by itself while the music plays. The person never undoes
    // an automatic step alone, and it never discards their redo. Only for C++ code of the app:
    // whatever comes through the contract is an edit of the person.
    CommandResult executeAutomaticGroup(std::string_view label, const std::vector<Command> &commands);

    // Explicitly coalesces subsequent execute() calls (e.g., dragging a fader
    // or clip) into a single undo step without relying on wall-clock timing.
    // Valid commands still apply and notify observers immediately.
    CommandResult beginTransaction(std::string_view label);
    CommandResult commitTransaction();
    bool hasActiveTransaction() const noexcept;

    // Undo / redo. Implicitly commits any open interactive transaction first.
    // One step is an edit of the person with the automatic steps that came after it. `review` is only
    // asked when there is a step to move. If it refuses, the call fails with HistoryRefused, its reason
    // as the message, and nothing changes: an open transaction stays open. The same if it throws, and
    // the exception reaches the caller. It may skip steps, which stay in the history. If it skips all that
    // are left, the call fails as if there were none, and nothing changes either.
    bool canUndo() const noexcept;
    bool canRedo() const noexcept;
    CommandResult undo(const HistoryReview &review = {});
    CommandResult redo(const HistoryReview &review = {});

    // Which edit of the person an undo would take back now, or nullopt when there is none. Automatic steps never
    // count. The id is a UUID that the edit keeps through undo and redo, and an open transaction has one from its
    // first change. It lives only as long as this bus: the history is not saved with the project.
    std::optional<Id> lastEdit() const;

    // Whether that edit is in the project now. False after an undo, also when the undo only went past it, and for
    // an id this bus does not know, such as an edit whose redo was discarded.
    bool isDone(const Id &edit) const noexcept;

    // Returns an immutable value snapshot of the current project state.
    ProjectSnapshot snapshot() const;
    // The queue of snapshot(), without reading the rest of the project.
    std::vector<QueueEntry> queue() const;
    int sampleRate() const;

    // Monotonically increasing revision number; starts at 0 and increments on
    // every state mutation (execute, executeGroup, undo, redo).
    std::uint64_t revision() const noexcept;

    // What the last revision changed. It is worked out here, not during the edit, so only who asks pays for
    // it. Returns nullopt, and the caller reads snapshot(), when there are more than `maxObjects` or when
    // an edit given up since then erased the notes. An observer always asks in time.
    std::optional<ProjectChanges> changes(std::size_t maxObjects) const;

    // The last revision changed the queue of the Sala and nothing else, so the sound is the same. False when the bus
    // cannot tell, for the reasons above.
    bool onlyQueueChanged() const;

    ObserverToken addObserver(ChangeCallback callback);
    void removeObserver(ObserverToken token);

    // True while synchronously notifying observers or asking a HistoryReview. Callers (such as ProjectSession)
    // must not destroy or replace the bus while this returns true.
    bool isNotifying() const noexcept;

    // Called each time a notification or a HistoryReview ends, when isNotifying() is false
    // again. It still runs inside the call that started it: it may only schedule work for
    // later, never use, replace or destroy the bus.
    void setNotificationEndedCallback(std::function<void()> callback);

  private:
    friend class ScopedTransaction;
    struct Impl;
    explicit CommandBus(std::unique_ptr<Impl> impl) noexcept;
    std::uint64_t currentTransactionGeneration() const noexcept;
    void commitTransactionIfGeneration(std::uint64_t generation);
    std::unique_ptr<Impl> impl_;
};

// RAII helper for interactive drag coalescing transactions.
// Tracks the transaction generation it opened so its destructor never commits
// a later transaction if the original one was already closed (e.g., by undo()).
class ScopedTransaction
{
  public:
    ScopedTransaction(CommandBus &bus, std::string_view label)
        : bus_(bus), started_(bus.beginTransaction(label).ok),
          generation_(started_ ? bus.currentTransactionGeneration() : 0)
    {
    }

    ~ScopedTransaction()
    {
        if (started_)
            bus_.commitTransactionIfGeneration(generation_);
    }

    ScopedTransaction(const ScopedTransaction &) = delete;
    ScopedTransaction &operator=(const ScopedTransaction &) = delete;

    explicit operator bool() const noexcept
    {
        return started_;
    }

  private:
    CommandBus &bus_;
    bool started_ = false;
    std::uint64_t generation_ = 0;
};
} // namespace deejai
