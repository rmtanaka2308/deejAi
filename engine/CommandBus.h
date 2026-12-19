#pragma once

#include "Commands.h"
#include "ProjectModel.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace deejai
{
// Single owner of the project model and its command/undo history.
//
// Threading contract:
//   CommandBus is NOT thread-safe. All calls must execute on the single owner
//   (message/UI) thread and never on the real-time audio thread (RNF-02).
//
// Observer re-entrancy contract:
//   Observers are notified synchronously after a state mutation completes.
//   If an observer calls any mutating method (execute, executeGroup, undo,
//   redo, beginTransaction, commitTransaction) during notification, that call
//   fails immediately with ErrorCode::ReentrancyNotAllowed and changes nothing.
//   Reading snapshot(), revision(), canUndo(), canRedo(), and adding/removing
//   observers are allowed during notification.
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

    // Creates a valid empty project with a generated UUID.
    CommandBus();

    // Validates and creates a project with explicit initial metadata.
    static CreateResult create(const ProjectInit &init, std::uint64_t initialRevision = 0);

    // Validates all model invariants on `snapshot` without mutating any bus.
    static std::optional<CommandError> validateSnapshot(const ProjectSnapshot &snapshot);

    // Validates all model invariants on `snapshot` and creates a bus directly
    // from it with an empty undo/redo history and the given starting revision.
    static CreateResult fromSnapshot(const ProjectSnapshot &snapshot, std::uint64_t initialRevision = 0);

    ~CommandBus();

    CommandBus(const CommandBus &) = delete;
    CommandBus &operator=(const CommandBus &) = delete;
    CommandBus(CommandBus &&) noexcept;
    CommandBus &operator=(CommandBus &&) noexcept;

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

    // Explicitly coalesces subsequent execute() calls (e.g., dragging a fader
    // or clip) into a single undo step without relying on wall-clock timing.
    // Valid commands still apply and notify observers immediately.
    CommandResult beginTransaction(std::string_view label);
    CommandResult commitTransaction();
    bool hasActiveTransaction() const noexcept;

    // Undo / redo. Implicitly commits any open interactive transaction first.
    bool canUndo() const noexcept;
    bool canRedo() const noexcept;
    CommandResult undo();
    CommandResult redo();

    // Returns an immutable value snapshot of the current project state.
    ProjectSnapshot snapshot() const;

    // Monotonically increasing revision number; starts at 0 and increments on
    // every state mutation (execute, executeGroup, undo, redo).
    std::uint64_t revision() const noexcept;

    ObserverToken addObserver(ChangeCallback callback);
    void removeObserver(ObserverToken token);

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
