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
    static CreateResult create(const ProjectInit &init);

    ~CommandBus();

    CommandBus(const CommandBus &) = delete;
    CommandBus &operator=(const CommandBus &) = delete;
    CommandBus(CommandBus &&) noexcept;
    CommandBus &operator=(CommandBus &&) noexcept;

    // Applies a single command. Unless an interactive transaction is active,
    // a valid mutating command becomes one undo step.
    CommandResult execute(const Command &command);

    // Validates and applies a sequence of commands atomically as a single undo
    // step. If any command fails, neither the model nor the undo/redo stacks
    // are modified. Rejected while an interactive transaction is active.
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
    struct Impl;
    explicit CommandBus(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

// RAII helper for interactive drag coalescing transactions.
class ScopedTransaction
{
  public:
    ScopedTransaction(CommandBus &bus, std::string_view label) : bus_(bus), started_(bus.beginTransaction(label).ok)
    {
    }

    ~ScopedTransaction()
    {
        if (started_)
            (void)bus_.commitTransaction();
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
};
} // namespace deejai
