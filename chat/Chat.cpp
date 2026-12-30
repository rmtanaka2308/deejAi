#include "Chat.h"

#include "Agents.h"
#include "AutoMode.h"
#include "ModelChoices.h"
#include "Preview.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <variant>

namespace deejai::chat
{
namespace
{
using Outcome = DraftSession::Outcome;
using TurnState = Turn::State;
using Action = Problem::Action;
#ifdef _WIN32
constexpr auto kSystem = System::Windows;
#else
constexpr auto kSystem = System::Linux;
#endif
using Time = std::chrono::steady_clock::time_point;

constexpr auto kLabel = "Pedido à IA";
constexpr auto kAutoLabel = "Modo automático";
constexpr auto kIsOver = "Este pedido já terminou.";
constexpr auto kOtherEdit = "Você mudou outra coisa depois. Use Desfazer no alto da tela.";
constexpr auto kNothingToSee = "O app já voltou essa mudança, então não há o que desfazer aqui.";

CommandError notNow(std::string why)
{
    return {ErrorCode::InvalidTarget, std::move(why)};
}
CommandError didNotEnter()
{
    return {ErrorCode::InternalError, "Não foi possível aplicar o resto. Envie o pedido de novo."};
}

std::string activityOf(const std::string &tool)
{
    if (tool == "get_queue")
        return "Conferindo a fila";
    if (tool == "list_media" || tool == "get_analysis" || tool == "suggest_mashups")
        return "Conferindo as músicas";
    return "Preparando as mudanças";
}
} // namespace

struct Chat::Impl
{
    // What a conflict left to apply, and the project where it was worked out.
    struct Rest
    {
        std::vector<Command> commands;
        ProjectSnapshot from;
    };
    // A request with what the page does not see. Only the last one can be Working, Proposed or in Conflict.
    struct Entry
    {
        Turn turn;
        bool askFirst = false;
        Preview preview{};
        std::optional<Rest> rest{};
        // The step that it made in the open project.
        std::optional<Id> edit{};
        // The agent got it in the conversation that is open.
        bool isKnown = false;
        // The agent also knows that the changes are not in the project.
        bool isKnownGone = false;
        // Queue entries added or removed by this manual request, to absorb without hiding person edits.
        std::vector<Id> manualAdded{}, manualRemoved{};
    };
    struct Project
    {
        AiRequest::Services services;
        CommandBus &bus;
        const Transport &transport;
        agent::McpTarget tools;
        std::unique_ptr<AiRequest> request{};
        ObserverToken busObserver = 0;
    };
    // The conversation of the open project with the chosen agent.
    struct Session
    {
        enum class Phase
        {
            Closed,
            Opening,
            Open,
        };
        Phase phase = Phase::Closed;
        // It is gone when nobody waits for the answer to AgentLink::start() any more.
        std::shared_ptr<int> opening{};
        // The agent takes no more requests in it.
        bool isTooLong = false;
    };
    // What a preview depends on, besides the draft.
    struct Seen
    {
        std::uint64_t revision = 0;
        std::size_t started = 0;
        std::vector<Id> held{};
        bool operator==(const Seen &) const = default;
    };
    // An undo that the Sala would skip, which is only known by trying.
    struct Skipped
    {
        Id edit;
        std::uint64_t revision = 0;
        bool operator==(const Skipped &) const = default;
    };

    Clock clock;
    WallClock wallClock;
    DefaultFolders defaultFolders{};
    std::unique_ptr<Project> project{};
    std::vector<Entry> entries{};
    Preferences preferences{};
    SavePreferences save{};
    Agents agents{};
    Session session{};
    // The requests that the next text tells about.
    std::vector<Id> telling{};
    std::optional<Warning> warning{};
    std::optional<std::string> failed{};

    // Of the proposal.
    Time deadline{};
    std::optional<Id> heardThen{};
    std::optional<Seen> seen{};
    // Where the last draft started, for the names of the songs that the person took out since then.
    ProjectSnapshot origin{};

    // While the rest of a conflict waits for the end of a drag.
    std::optional<room::OrderHold> restWaits{};
    std::optional<Skipped> skipped{};
    // The request is being dropped by this class, which already knows how it ends.
    bool isDropping = false;
    AutoModeController autoMode{};

    Entry *find(const Id &turn)
    {
        const auto found = std::ranges::find(entries, turn, [](const Entry &entry) { return entry.turn.id; });
        return found == entries.end() ? nullptr : &*found;
    }
    bool lastIs(TurnState state) const
    {
        return !entries.empty() && entries.back().turn.state == state;
    }

    std::chrono::system_clock::time_point wallNow() const
    {
        return wallClock ? wallClock() : std::chrono::system_clock::now();
    }

    std::vector<Account> allAccounts() const
    {
        return preferences.accounts.empty() ? defaultAccounts() : normalizeAccounts(preferences.accounts);
    }

    const Account *findAccount(const std::vector<Account> &list, const Id &id) const
    {
        const auto found = std::ranges::find(list, id, &Account::id);
        return found == list.end() ? nullptr : &*found;
    }

    std::optional<Id> effectiveActiveAccountId(const std::vector<Account> &list) const
    {
        if (preferences.activeAccountId && findAccount(list, *preferences.activeAccountId))
            return preferences.activeAccountId;
        if (preferences.agent)
            return defaultAccountId(*preferences.agent);
        return std::nullopt;
    }

    std::optional<Id> effectiveActiveAccountId() const
    {
        return effectiveActiveAccountId(allAccounts());
    }

    Preferences::Choice &choiceOf(Agent agent)
    {
        return const_cast<Preferences::Choice &>(std::as_const(*this).choiceOf(agent));
    }
    const Preferences::Choice &choiceOf(Agent agent) const
    {
        switch (agent)
        {
        case Agent::Codex:
            return preferences.codex;
        case Agent::OpenRouter:
            return preferences.openRouter;
        case Agent::Claude:
            break;
        }
        return preferences.claude;
    }

    Preferences::Choice choiceForAccount(const Id &id, Agent agent) const
    {
        if (const auto found = preferences.accountChoices.find(id); found != preferences.accountChoices.end())
            return found->second;
        if (id == defaultAccountId(agent))
            return choiceOf(agent);
        return {};
    }

    std::optional<Id> pickAccountForAgent(const std::vector<Account> &list, Agent agent) const
    {
        const auto last = agent == Agent::Claude  ? preferences.lastClaudeAccountId
                          : agent == Agent::Codex ? preferences.lastCodexAccountId
                                                  : std::nullopt;
        if (last)
            if (const auto *acc = findAccount(list, *last); acc && acc->agent == agent && acc->enabled)
                return acc->id;
        if (const auto *def = findAccount(list, defaultAccountId(agent)); def && def->enabled)
            return def->id;
        for (const auto &acc : list)
            if (acc.agent == agent && acc.enabled)
                return acc.id;
        return std::nullopt;
    }

    std::string activeFolder() const
    {
        const auto list = allAccounts();
        if (const auto activeId = effectiveActiveAccountId(list))
            if (const auto *acc = findAccount(list, *activeId))
                return acc->folder;
        return {};
    }

    std::string defaultFolderOf(Agent agent) const
    {
        return agent == Agent::Claude  ? defaultFolders.claude
               : agent == Agent::Codex ? defaultFolders.codex
                                       : std::string{};
    }

    bool folderTaken(const std::vector<Account> &list, Agent agent, const std::string &folder,
                     const std::optional<Id> &ignoreId = std::nullopt) const
    {
        const auto key = normalizeFolderKey(folder);
        if (const auto defFolder = defaultFolderOf(agent); !defFolder.empty() && normalizeFolderKey(defFolder) == key)
            return true;
        for (const auto &acc : list)
        {
            if (acc.agent != agent || acc.folder.empty() || (ignoreId && acc.id == *ignoreId))
                continue;
            if (normalizeFolderKey(acc.folder) == key)
                return true;
        }
        return false;
    }

    AgentStatus statusOf(Agent agent) const
    {
        const auto list = allAccounts();
        if (const auto activeId = effectiveActiveAccountId(list))
            if (const auto *acc = findAccount(list, *activeId); acc && acc->agent == agent)
                return withChoice(agents.statusOfAccount(acc->id, agent), choiceForAccount(acc->id, agent));
        if (const auto id = pickAccountForAgent(list, agent))
            return withChoice(agents.statusOfAccount(*id, agent), choiceForAccount(*id, agent));
        return withChoice(agents.of(agent), choiceOf(agent));
    }

    AgentStatus statusOfAccount(const Account &acc) const
    {
        return withChoice(agents.statusOfAccount(acc.id, acc.agent), choiceForAccount(acc.id, acc.agent));
    }

    std::optional<std::string> blocked() const
    {
        if (!project)
            return "Abra um projeto para conversar.";
        if (lastIs(TurnState::Working) && !entries.back().turn.automatic)
            return "Espere a IA terminar ou pare o pedido.";
        if (lastIs(TurnState::Proposed))
            return "Aceite ou recuse a proposta antes de pedir outra coisa.";
        if (!preferences.agent)
            return "Escolha um agente para conversar.";
        const auto status = statusOf(*preferences.agent);
        if (status.problem)
            return "O " + nameOf(status.agent) + " não está pronto para conversar.";
        if (!status.ready)
            return "Espere o deejAi verificar o " + nameOf(status.agent) + ".";
        if (status.modelProblem)
            return "O modelo " + status.model->name + " não está mais disponível. Escolha outro para continuar.";
        if (session.isTooLong)
            return "Comece uma conversa nova para continuar.";
        if (const auto failure = project->request->stopFailure())
            return failure->message;
        return {};
    }

    void keep()
    {
        if (save)
            save(preferences);
    }

    // The conversation with the agent.

    void openSession()
    {
        const auto list = allAccounts();
        const auto activeId = effectiveActiveAccountId(list);
        const auto *active = activeId ? findAccount(list, *activeId) : nullptr;
        const std::string folder = active ? active->folder : std::string{};
        session = {.phase = Session::Phase::Opening, .opening = std::make_shared<int>()};
        project->services.agent.start(
            kindOf(*preferences.agent), folder, project->tools,
            [this, asked = std::weak_ptr(session.opening)](const std::optional<agent::Error> &error) {
                if (!asked.expired())
                    opened(error);
            });
    }
    void opened(const std::optional<agent::Error> &error)
    {
        if (error)
        {
            session = {};
            project->request->conversationNotOpened(*error);
            return;
        }
        session = {.phase = Session::Phase::Open};
        project->request->conversationOpened();
        updateRequest();
    }
    // It ended by itself, or because of closeSession(). The next one knows nothing of what was said.
    void sessionEnded()
    {
        session = {};
        for (auto &entry : entries)
            entry.isKnown = entry.isKnownGone = false;
        project->request->conversationClosed();
    }
    void closeSession()
    {
        if (!project || session.phase == Session::Phase::Closed)
            return;
        sessionEnded();
        project->services.agent.stop([](const std::optional<agent::Error> &) {});
    }

    void updateRequest()
    {
        project->request->update();
        followRequest();
    }
    // Call it after what may hand the text to the agent.
    void followRequest()
    {
        if (project->request->phase() != AiRequest::Phase::Working)
            return;
        entries.back().isKnown = true;
        for (const auto &id : std::exchange(telling, {}))
            if (auto *entry = find(id))
                entry->isKnownGone = true;
    }

    // The ones that the agent still counts on, although their changes are not in the project.
    std::vector<Entry *> goneUnknown()
    {
        std::vector<Entry *> gone;
        for (auto &entry : entries)
            if (entry.turn.state == TurnState::Done)
                entry.isKnownGone = false;
            else if (entry.isKnown && !entry.isKnownGone)
                gone.push_back(&entry);
        return gone;
    }

    // Drops what is going on, and also what was said.
    void forgetTalk(bool keepAutoMode = false)
    {
        if (project)
        {
            const bool wasAuto = lastIs(TurnState::Working) && entries.back().turn.automatic;
            drop();
            if (keepAutoMode && wasAuto)
                autoMode.roundPreempted(clock());
        }
        if (!keepAutoMode)
            autoMode.turnOff(project ? &project->services.room : nullptr);
        restWaits.reset();
        entries.clear();
        closeSession();
    }

    void switchToAccount(const Account &account, bool materialize)
    {
        forgetTalk(/*keepAutoMode=*/true);
        warning.reset();
        // When auto mode was stopped by a previous account's quota/error, keep it off and clear the stale notice.
        if (!autoMode.isOn() && autoMode.state().problem)
            autoMode.clearProblem();
        if (materialize)
        {
            if (preferences.accounts.empty())
                preferences.accounts = defaultAccounts();
            preferences.activeAccountId = account.id;
            if (account.agent == Agent::Claude)
                preferences.lastClaudeAccountId = account.id;
            else if (account.agent == Agent::Codex)
                preferences.lastCodexAccountId = account.id;
        }
        preferences.agent = account.agent;
        if (autoMode.isOn())
            if (const auto problem = autoModeAgentProblem(/*allowChecking=*/true))
                autoMode.failOff(*problem, project ? &project->services.room : nullptr);
    }

    void switchTo(Agent agent)
    {
        const auto list = allAccounts();
        const auto targetId = pickAccountForAgent(list, agent).value_or(defaultAccountId(agent));
        if (const auto *account = findAccount(list, targetId))
            switchToAccount(*account, !preferences.accounts.empty() || preferences.activeAccountId.has_value());
        else
        {
            forgetTalk(/*keepAutoMode=*/true);
            warning.reset();
            preferences.agent = agent;
        }
    }

    // The song that is heard, or that plays first.
    std::optional<Id> heardSong() const
    {
        const auto held = project->services.room.held();
        return held.started > 0 ? std::optional(held.songs[held.started - 1].id) : std::nullopt;
    }

    // How a turn ends or waits. Each one starts from a turn that only has what was said.

    Turn &become(TurnState state)
    {
        restWaits.reset();
        return become(entries.back(), state);
    }
    static Turn &become(Entry &entry, TurnState state)
    {
        auto &turn = entry.turn;
        turn = {.id = std::move(turn.id),
                .request = std::move(turn.request),
                .automatic = turn.automatic,
                .state = state,
                .answer = std::move(turn.answer)};
        entry.rest.reset();
        return turn;
    }
    void drop()
    {
        isDropping = true;
        project->request->stop();
        isDropping = false;
    }
    void fail(Problem problem)
    {
        become(TurnState::Failed).problem = std::move(problem);
    }
    void fail(const CommandError &error)
    {
        fail({.text = error.message, .actions = {Action::SendAgain}});
    }

    void finish(bool madeStep)
    {
        auto &entry = entries.back();
        auto &turn = become(TurnState::Done);
        if (!madeStep)
            return;
        entry.edit = project->bus.lastEdit();
        turn.changes = entry.preview.changes;
        turn.heard = entry.preview.heard;
        // Playing a song moved it, which the draft did not foresee.
        if (turn.changes.empty())
            turn.changes.push_back({.what = "A ordem da fila mudou"});
    }

    // The request must already be gone.
    void conflict(DraftSession::Answer answer)
    {
        auto &entry = entries.back();
        auto &turn = become(TurnState::Conflict);
        auto now = project->bus.snapshot();
        auto &problem = turn.problem.emplace();
        if (answer.started.empty())
        {
            turn.changes = entry.preview.changes;
            problem.text = conflictText(answer.conflicts, {&now, &origin});
            problem.hint = "O projeto continua como está.";
        }
        else
        {
            turn.started = startedSongs(now, answer.started);
            problem.text = "Nada foi aplicado.";
            // What the person changed is in the way of the rest too.
            const auto rest = answer.conflicts.empty() ? previewIn(now, answer.rest) : std::nullopt;
            // What the request wanted at first has the started songs, and another conflict must not show them again.
            entry.preview = rest.value_or(Preview{});
            if (!entry.preview.changes.empty())
            {
                turn.changes = entry.preview.changes;
                entry.rest = Rest{std::move(answer.rest), std::move(now)};
                problem.actions.push_back(Action::ApplyRest);
            }
        }
        problem.actions.push_back(Action::SendAgain);
    }

    // The proposal.

    std::optional<Preview> previewIn(const ProjectSnapshot &from, const std::vector<Command> &commands) const
    {
        auto &room = project->services.room;
        return previewOf(from, commands, room.held(), room.plannedTransitions());
    }
    Preview previewFor(const DraftSession::Answer &answer) const
    {
        if (answer.outcome == Outcome::Applied)
            if (auto preview = previewIn(project->bus.snapshot(), answer.rest))
                return *std::move(preview);
        // What the AI wanted, for when it cannot enter.
        const auto *draft = project->request->draft();
        if (!draft || answer.outcome == Outcome::NothingChanged)
            return {};
        return previewIn(draft->origin(), draft->commands()).value_or(Preview{});
    }

    void proposed()
    {
        auto &entry = entries.back();
        if (entry.turn.automatic)
        {
            const auto *draft = project->request->draft();
            const auto mashups = project->services.tools.pendingMashups();
            const auto refusal = draft ? autoMode.whyNotDraft(*draft, mashups)
                                       : std::optional<std::string>("A fila continuou como estava.");
            if (refusal)
            {
                drop();
                become(TurnState::Done).answer = *refusal;
                autoMode.roundEnded(clock(), false, std::nullopt, {}, {}, project->bus, project->services.room);
                return;
            }
        }
        else if (const auto *draft = project->request->draft())
        {
            entry.manualAdded.clear();
            entry.manualRemoved.clear();
            for (const auto &command : draft->commands())
            {
                if (const auto *added = std::get_if<AddToQueueCommand>(&command))
                    entry.manualAdded.push_back(added->id);
                else if (const auto *removed = std::get_if<RemoveFromQueueCommand>(&command))
                    entry.manualRemoved.push_back(removed->entryId);
            }
        }
        const auto answer = project->request->rehearse();
        entry.preview = previewFor(answer);
        if (const auto *draft = project->request->draft())
            origin = draft->origin();
        const bool hasNothing = answer.outcome == Outcome::NothingChanged && project->services.tools.pending().empty();
        if (!entry.askFirst || hasNothing)
        {
            project->request->accept();
            return;
        }
        become(TurnState::Proposed);
        // Only once, so that the number on the screen never jumps.
        deadline = clock() + timeToAnswer(project->bus.snapshot(), project->transport.status());
        heardThen = heardSong();
        seen.reset();
        show();
        review();
    }

    // Another version of the proposal.
    void show()
    {
        auto &entry = entries.back();
        entry.turn.proposal = generateId();
        entry.turn.changes = entry.preview.changes;
        for (auto &action : project->services.tools.pending())
            entry.turn.changes.push_back({.what = std::move(action)});
        entry.turn.heard = entry.preview.heard;
    }

    // Looks at the proposal again when the queue or the playback changed.
    void review()
    {
        // In the middle of a drag, the values are not what the person will choose.
        if (project->bus.hasActiveTransaction())
            return;
        Seen now{.revision = project->bus.revision()};
        const auto held = project->services.room.held();
        now.started = held.started;
        std::ranges::transform(held.songs, std::back_inserter(now.held), &room::Held::Song::id);
        if (seen == now)
            return;
        seen = std::move(now);

        const auto answer = project->request->rehearse();
        switch (answer.outcome)
        {
        case Outcome::Conflict:
            drop();
            return conflict(answer);
        case Outcome::Refused:
            drop();
            return fail(answer.error.value_or(didNotEnter()));
        case Outcome::Gone:
            // The next update() of the request says so.
            return;
        case Outcome::NothingChanged:
            // The person already did the same, so there is nothing left to ask.
            if (project->services.tools.pending().empty())
            {
                become(TurnState::Working);
                project->request->accept();
                return;
            }
            break;
        case Outcome::Applied:
            break;
        }
        auto preview = previewFor(answer);
        auto &entry = entries.back();
        if (preview == entry.preview)
            return;
        entry.preview = std::move(preview);
        show();
    }

    // True when it was too late.
    bool expire()
    {
        if (clock() < deadline)
            return false;
        drop();
        become(TurnState::Expired).movedOn = heardSong() != heardThen;
        return true;
    }

    void ended(const AiRequest::Ending &ending)
    {
        using How = AiRequest::Ending::How;
        if (isDropping)
            return;
        const bool isAuto = !entries.empty() && entries.back().turn.automatic;
        switch (ending.how)
        {
        case How::Applied:
        case How::NothingChanged:
            // Nothing entered and nothing happened, so there is nothing to lose by trying again.
            if (ending.how == How::NothingChanged && ending.error && ending.happened.empty())
            {
                fail(*ending.error);
                if (isAuto && entries.back().turn.problem)
                    autoMode.failOff(*entries.back().turn.problem, &project->services.room);
                return;
            }
            finish(ending.how == How::Applied);
            if (!ending.error && !ending.couldNot)
                if (const auto activeId = effectiveActiveAccountId())
                    agents.clearQuota(*activeId);
            if (isAuto)
            {
                for (const auto &action : ending.happened)
                    entries.back().turn.changes.push_back({.what = action});
                autoMode.roundEnded(clock(), ending.how == How::Applied, entries.back().edit, ending.mashups,
                                    entries.back().turn.changes, project->bus, project->services.room);
                if (!ending.mashups.empty())
                {
                    const auto mode = autoMode.state();
                    const auto left = std::ranges::count_if(mode.mashups, [](const auto &item) {
                        using Status = AutoMode::Mashup::Status;
                        return item.status == Status::Queued || item.status == Status::Preparing;
                    });
                    if (left > 0)
                    {
                        auto &answer = entries.back().turn.answer;
                        answer += "\n\n" + std::to_string(left) +
                                  (left == 1 ? " mashup em preparo ou na fila." : " mashups em preparo ou na fila.");
                        if (static_cast<std::size_t>(left) > ending.mashups.size())
                            answer += " O total inclui outras duplas que o DJ selecionou para os próximos lotes.";
                        answer += " Veja todas as duplas em Plano de mashups, no modo automático.";
                    }
                }
            }
            else
                autoMode.absorbManualRequest(project->bus, project->services.tools.analyses(),
                                             entries.back().manualAdded, entries.back().manualRemoved);
            if (ending.couldNot)
                tellFailure(ending);
            return;
        case How::Conflict:
            conflict(ending.answer);
            if (isAuto)
                autoMode.roundEnded(clock(), false, std::nullopt, {}, {}, project->bus, project->services.room);
            return;
        case How::Failed:
            if (const auto &error = ending.agentError)
                agentFailed(*error);
            else
                fail(ending.error.value_or(didNotEnter()));
            if (isAuto && entries.back().turn.problem)
                autoMode.failOff(*entries.back().turn.problem, &project->services.room);
            return;
        case How::Stopped:
            become(TurnState::Stopped);
        }
    }

    // Why automatic mode cannot run right now due to agent/session unavailability. With `allowChecking`, a pending
    // verification is treated as a temporary wait rather than a fatal error.
    std::optional<Problem> autoModeAgentProblem(bool allowChecking = false) const
    {
        if (!project)
            return Problem{.text = "Abra um projeto para usar o modo automático."};
        if (!preferences.agent)
            return Problem{.text =
                               "Conecte o Claude Code, o Codex ou o OpenRouter no chat para usar o modo automático."};
        const auto status = statusOf(*preferences.agent);
        if (status.problem)
            return status.problem;
        if (!status.ready)
            return allowChecking
                       ? std::nullopt
                       : std::optional(Problem{.text = "Espere o deejAi verificar o " + nameOf(status.agent) + "."});
        if (status.modelProblem)
            return status.modelProblem;
        if (session.isTooLong)
            return Problem{.text = "Comece uma conversa nova para continuar.", .actions = {Action::NewConversation}};
        if (const auto failure = project->request->stopFailure())
            return Problem{.text = failure->message};
        return std::nullopt;
    }

    void tryStartAutoMode()
    {
        if (!project || !autoMode.isOn())
            return;
        if (const auto problem = autoModeAgentProblem(/*allowChecking=*/true))
        {
            autoMode.failOff(*problem, &project->services.room);
            return;
        }
        // Agent verification in progress: keep auto mode on and wait for it to finish.
        if (!statusOf(*preferences.agent).ready)
            return;
        const bool chatBusy = lastIs(TurnState::Working) || lastIs(TurnState::Proposed) || restWaits.has_value();
        auto plan = autoMode.maybeStart(clock(), project->bus, project->services.room,
                                        project->services.tools.analyses(), project->transport, chatBusy);
        if (!plan)
            return;
        Impl::Entry entry{
            .turn = {.id = generateId(), .request = {Words{kAutoLabel}}, .automatic = true},
            .askFirst = false,
        };
        entries.push_back(std::move(entry));
        if (auto error =
                project->request->start(kAutoLabel, std::move(plan->prompt), requestOf(statusOf(*preferences.agent)),
                                        std::move(plan->restrictions)))
        {
            entries.pop_back();
            autoMode.failOff(Problem{.text = error->message}, &project->services.room);
            return;
        }
        followRequest();
        if (project->request->phase() == AiRequest::Phase::Waiting && session.phase == Session::Phase::Closed)
            openSession();
        if (const auto count = entries.size(); count > 1)
            if (auto &before = entries[count - 2]; before.turn.state == TurnState::Conflict)
                become(before, TurnState::Declined);
    }

    void agentFailed(const agent::Error &error)
    {
        const auto list = allAccounts();
        const auto chosen = *preferences.agent;
        const auto activeId = effectiveActiveAccountId(list);
        const bool otherReady = std::ranges::any_of(list, [&](const Account &acc) {
            return acc.enabled && (!activeId || acc.id != *activeId) &&
                   agents.statusOfAccount(acc.id, acc.agent).ready && !agents.isQuotaExhausted(acc.id);
        });
        const bool otherAgentReady = std::ranges::any_of(
            agents.all(), [&](const AgentStatus &status) { return status.agent != chosen && status.ready; });
        fail(failureOf(error, otherReady || otherAgentReady));
        if (error.code == agent::ErrorCode::ConversationTooLong)
            session.isTooLong = true;
        if (activeId &&
            (error.code == agent::ErrorCode::UsageLimitReached || error.code == agent::ErrorCode::OutOfCredit))
            agents.markQuota(*activeId, error.resetsAt);
        if (needsPerson(error.code))
        {
            if (activeId)
                agents.lostAccount(*activeId, chosen, error);
            else
                agents.lost(chosen, error);
            // The program that is open may not notice what the person does about it.
            closeSession();
        }
    }

    // The edits stayed, so sending it again would repeat them. The answer tells what is missing.
    void tellFailure(const AiRequest::Ending &ending)
    {
        std::string told;
        for (const auto &action : ending.happened)
            told += (told.empty() ? "Já aconteceu: " : ", ") + action;
        if (!told.empty())
            told += ". ";
        told += "Não foi possível: " + *ending.couldNot + ".";
        if (ending.error)
            told += " " + ending.error->message;
        auto &answer = entries.back().turn.answer;
        answer += (answer.empty() ? "" : "\n\n") + told;
    }

    // Does nothing yet during a drag.
    void enterRest(Rest rest)
    {
        auto &drafts = project->services.drafts;
        auto &entry = entries.back();
        if (drafts.canOpen() == DraftSession::Opening::Busy)
        {
            entry.rest = std::move(rest);
            if (!restWaits)
                restWaits = project->services.room.holdOrder();
            return;
        }
        origin = std::move(rest.from);
        const auto id = drafts.open(kLabel, origin);
        if (!id)
            return fail(didNotEnter());
        if (!drafts.find(*id)->executeGroup(kLabel, rest.commands).ok)
        {
            drafts.discard(*id);
            return fail(didNotEnter());
        }
        if (const auto answer = drafts.rehearse(*id); answer.outcome == Outcome::Applied)
            entry.preview = previewIn(project->bus.snapshot(), answer.rest).value_or(std::move(entry.preview));
        // Without a drag, it answers before it returns.
        DraftSession::Answer answer;
        drafts.apply(*id, [&answer](const DraftSession::Answer &given) { answer = given; });
        drafts.discard(*id);
        switch (answer.outcome)
        {
        case Outcome::Applied:
        case Outcome::NothingChanged:
            return finish(answer.outcome == Outcome::Applied);
        case Outcome::Conflict:
            return conflict(std::move(answer));
        case Outcome::Refused:
        case Outcome::Gone:
            return fail(answer.error.value_or(didNotEnter()));
        }
    }

    // The way back.

    // The project may have been undone or done again from anywhere.
    void followHistory()
    {
        const auto &bus = project->bus;
        const auto last = bus.lastEdit();
        for (auto &entry : entries)
        {
            auto &turn = entry.turn;
            const auto &edit = entry.edit;
            if (!edit)
                continue;
            turn.state = bus.isDone(*edit) ? TurnState::Done : TurnState::Undone;
            turn.undoBlocked.reset();
            if (turn.state == TurnState::Undone)
                continue;
            if (edit != last)
                turn.undoBlocked = kOtherEdit;
            else if (skipped == Skipped{*edit, bus.revision()})
                turn.undoBlocked = kNothingToSee;
            else
                turn.undoBlocked = project->services.room.state().blocked.undo;
        }
    }

    std::optional<CommandError> undo(const Entry &entry)
    {
        followHistory();
        if (entry.turn.state != TurnState::Done || !entry.edit)
            return notNow("Este pedido não tem o que desfazer.");
        if (entry.turn.undoBlocked)
            return CommandError{ErrorCode::HistoryRefused, *entry.turn.undoBlocked};
        const auto result = project->bus.undo([&](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
            auto decision = project->services.room.review(current, proposed);
            // The bus would go on to the edit before this one, which is not of the request.
            if (decision.skip && !decision.refusal)
            {
                skipped = Skipped{*entry.edit, project->bus.revision()};
                decision = {.refusal = kNothingToSee};
            }
            return decision;
        });
        followHistory();
        return result.error;
    }
};

Chat::Chat(Clock clock, Preferences preferences, SavePreferences save, WallClock wallClock,
           std::optional<DefaultFolders> defaultFolders)
    : impl_(std::make_unique<Impl>(Impl{std::move(clock), std::move(wallClock)}))
{
    impl_->defaultFolders = defaultFolders ? std::move(*defaultFolders) : detectDefaultFolders();
    impl_->preferences = std::move(preferences);
    if (!impl_->preferences.accounts.empty())
        impl_->preferences.accounts = normalizeAccounts(impl_->preferences.accounts);
    impl_->save = std::move(save);
}
Chat::~Chat()
{
    if (impl_ && impl_->project && impl_->project->busObserver != 0)
        impl_->project->bus.removeObserver(std::exchange(impl_->project->busObserver, 0));
}

void Chat::attach(AiRequest::Services services, CommandBus &bus, const Transport &transport, agent::McpTarget tools)
{
    detach();
    auto *impl = impl_.get();
    impl->project = std::make_unique<Impl::Project>(Impl::Project{services, bus, transport, std::move(tools)});
    impl->project->request = std::make_unique<AiRequest>(
        std::move(services), AiRequest::Callbacks{[impl] { impl->proposed(); },
                                                  [impl](const AiRequest::Ending &ending) { impl->ended(ending); }});
    impl->project->request->conversationClosed();
    impl->autoMode.attach(bus, impl->project->services.tools.analyses());
    impl->project->busObserver = bus.addObserver([impl](const ChangeEvent &) {
        if (impl->project)
            impl->autoMode.onProjectChanged(impl->clock(), impl->project->bus,
                                            impl->project->services.tools.analyses());
    });
    // What is already known did not change with the project.
    if (impl->agents.isChecking())
        checkAgents();
}

void Chat::couldNotOpen(std::string why)
{
    detach();
    impl_->failed = std::move(why);
}
void Chat::detach()
{
    impl_->failed.reset();
    if (!impl_->project)
        return;
    if (impl_->lastIs(TurnState::Working) || impl_->lastIs(TurnState::Proposed) || impl_->lastIs(TurnState::Conflict))
    {
        impl_->drop();
        impl_->fail(Problem{.text = "Você abriu outro projeto antes de o pedido terminar, então nada mudou."});
    }
    for (auto &entry : impl_->entries)
        if (entry.edit)
        {
            entry.edit.reset();
            if (entry.turn.state == TurnState::Done)
                entry.turn.undoBlocked = "Este pedido foi em outro projeto.";
        }
    impl_->skipped.reset();
    if (impl_->project->busObserver != 0)
        impl_->project->bus.removeObserver(std::exchange(impl_->project->busObserver, 0));
    impl_->autoMode.detach();
    impl_->closeSession();
    impl_->project.reset();
}

void Chat::agentSaid(const agent::Event &event)
{
    // It is about the plan of the person, and not about any request.
    if (const auto *usage = std::get_if<agent::UsageWarning>(&event))
    {
        impl_->warning = Warning{usage->message, usage->resetsAt};
        return;
    }
    if (!impl_->project)
        return;
    auto &request = *impl_->project->request;
    // Anything else came late, from a request that was stopped.
    if (request.phase() == AiRequest::Phase::Working)
    {
        auto &turn = impl_->entries.back().turn;
        const auto *retrying = std::get_if<agent::Retrying>(&event);
        turn.retrying = retrying ? std::optional(Warning{retrying->message, retrying->resetsAt}) : std::nullopt;
        const auto *tool = std::get_if<agent::ToolCall>(&event);
        turn.activity = tool ? activityOf(tool->name) : "";
        if (const auto *delta = std::get_if<agent::TextDelta>(&event))
            turn.answer += delta->text;
        // It may have only the end of what was already written.
        if (const auto *completed = std::get_if<agent::TurnCompleted>(&event); completed && turn.answer.empty())
            turn.answer = completed->text;
    }
    request.agentSaid(event);
    // While another one opens, the end of the one before says nothing.
    if (std::holds_alternative<agent::SessionEnded>(event) && impl_->session.phase == Impl::Session::Phase::Open)
    {
        impl_->sessionEnded();
        if (request.phase() == AiRequest::Phase::Waiting)
            impl_->openSession();
    }
}

void Chat::tick()
{
    impl_->agents.expireQuotas(impl_->wallNow());
    if (!impl_->project)
        return;
    if (impl_->restWaits)
        if (auto rest = std::exchange(impl_->entries.back().rest, std::nullopt))
            impl_->enterRest(*std::move(rest));
    impl_->updateRequest();
    if (impl_->lastIs(TurnState::Proposed) && !impl_->expire())
        impl_->review();
    impl_->followHistory();
    impl_->autoMode.pumpMashups(impl_->project->bus, impl_->project->services.room);
    impl_->tryStartAutoMode();
}

State Chat::state() const
{
    const auto list = impl_->allAccounts();
    const auto activeId = impl_->effectiveActiveAccountId(list);
    State state{.agent = impl_->preferences.agent,
                .askFirst = impl_->preferences.askFirst,
                .autoMode = impl_->autoMode.state(),
                .blocked = impl_->blocked(),
                .warning = impl_->warning,
                .system = kSystem,
                .activeAccountId = activeId};
    for (const auto agent : kAgents)
        state.agents.push_back(impl_->statusOf(agent));
    for (const auto &acc : list)
    {
        auto status = impl_->statusOfAccount(acc);
        state.accounts.push_back({acc.id, acc.agent, acc.name, acc.color, acc.folder, acc.enabled, acc.isDefault,
                                  Agents::accountStateOf(status), status.problem, status.models, status.model,
                                  status.effort, status.modelProblem, impl_->agents.isQuotaExhausted(acc.id),
                                  impl_->agents.quotaResetsAt(acc.id)});
    }
    for (const auto &entry : impl_->entries)
        state.turns.push_back(entry.turn);
    state.failed = impl_->failed;
    if (impl_->lastIs(TurnState::Proposed))
    {
        const auto left = std::chrono::ceil<std::chrono::seconds>(impl_->deadline - impl_->clock());
        // The proposal lasts until the next tick().
        state.turns.back().timeLeft = std::max(1, int(left.count()));
    }
    return state;
}

std::optional<CommandError> Chat::chooseAgent(Agent agent)
{
    if (impl_->preferences.agent == agent)
        return {};
    impl_->switchTo(agent);
    impl_->keep();
    return {};
}
std::optional<CommandError> Chat::addAccount(Agent agent, const std::string &rawName, const std::string &rawColor,
                                             const std::string &rawFolder, bool enabled)
{
    if (agent == Agent::OpenRouter)
        return CommandError{ErrorCode::InvalidValue, "O OpenRouter usa uma conta só, com a chave deste computador."};
    const auto name = trimAccountText(rawName);
    if (name.empty())
        return CommandError{ErrorCode::InvalidValue, "Dê um nome para a conta."};
    const auto color = normalizeAccountColor(rawColor);
    if (!color)
        return CommandError{ErrorCode::InvalidValue, "Escolha uma cor válida no formato #rrggbb."};
    const auto folder = trimAccountText(rawFolder);
    if (folder.empty() || !isAbsoluteAccountPath(folder))
        return CommandError{ErrorCode::InvalidValue, "Informe o caminho completo da pasta da conta."};

    auto list = impl_->allAccounts();
    if (impl_->folderTaken(list, agent, folder))
        return CommandError{ErrorCode::InvalidValue, "Esta pasta já está sendo usada por outra conta deste programa."};

    if (impl_->preferences.accounts.empty())
        impl_->preferences.accounts = defaultAccounts();
    if (!impl_->preferences.activeAccountId && impl_->preferences.agent)
        impl_->preferences.activeAccountId = defaultAccountId(*impl_->preferences.agent);

    Account created{generateId(), agent, name, *color, folder, enabled, false};
    impl_->preferences.accounts.push_back(created);
    if (impl_->project)
        impl_->agents.checkAccount(impl_->project->services.agent, created);
    impl_->keep();
    return {};
}
std::optional<CommandError> Chat::updateAccount(const Id &id, const AccountUpdate &update)
{
    auto list = impl_->allAccounts();
    const auto found = std::ranges::find(list, id, &Account::id);
    if (found == list.end())
        return CommandError{ErrorCode::NotFound, "Conta não encontrada."};
    const auto activeId = impl_->effectiveActiveAccountId(list);
    const bool isActive = activeId && *activeId == id;

    Account next = *found;
    if (update.name)
    {
        const auto name = trimAccountText(*update.name);
        if (name.empty())
            return CommandError{ErrorCode::InvalidValue, "Dê um nome para a conta."};
        next.name = name;
    }
    if (update.color)
    {
        const auto color = normalizeAccountColor(*update.color);
        if (!color)
            return CommandError{ErrorCode::InvalidValue, "Escolha uma cor válida no formato #rrggbb."};
        next.color = *color;
    }
    bool folderChanged = false;
    if (update.folder)
    {
        const auto folder = trimAccountText(*update.folder);
        if (next.isDefault)
            return CommandError{ErrorCode::InvalidValue, "A pasta da conta padrão não pode ser alterada."};
        if (isActive && normalizeFolderKey(folder) != normalizeFolderKey(next.folder))
            return CommandError{ErrorCode::InvalidValue, "Troque para outra conta antes de mudar a pasta desta."};
        if (folder.empty() || !isAbsoluteAccountPath(folder))
            return CommandError{ErrorCode::InvalidValue, "Informe o caminho completo da pasta da conta."};
        if (impl_->folderTaken(list, next.agent, folder, id))
            return CommandError{ErrorCode::InvalidValue,
                                "Esta pasta já está sendo usada por outra conta deste programa."};
        folderChanged = normalizeFolderKey(folder) != normalizeFolderKey(next.folder);
        next.folder = folder;
    }
    if (update.enabled)
    {
        if (!*update.enabled && isActive)
            return CommandError{ErrorCode::InvalidValue, "Troque para outra conta antes de desligar esta."};
        next.enabled = *update.enabled;
    }

    if (impl_->preferences.accounts.empty())
        impl_->preferences.accounts = defaultAccounts();
    *std::ranges::find(impl_->preferences.accounts, id, &Account::id) = next;
    if (folderChanged && impl_->project)
        impl_->agents.checkAccount(impl_->project->services.agent, next);
    impl_->keep();
    return {};
}
std::optional<CommandError> Chat::removeAccount(const Id &id)
{
    auto list = impl_->allAccounts();
    const auto found = std::ranges::find(list, id, &Account::id);
    if (found == list.end())
        return CommandError{ErrorCode::NotFound, "Conta não encontrada."};
    if (found->isDefault)
        return CommandError{ErrorCode::InvalidValue, "A conta padrão não pode ser removida."};
    if (const auto activeId = impl_->effectiveActiveAccountId(list); activeId && *activeId == id)
        return CommandError{ErrorCode::InvalidValue, "Troque para outra conta antes de remover esta."};

    std::erase_if(impl_->preferences.accounts, [&](const Account &acc) { return acc.id == id; });
    impl_->preferences.accountChoices.erase(id);
    if (impl_->preferences.lastClaudeAccountId == id)
        impl_->preferences.lastClaudeAccountId.reset();
    if (impl_->preferences.lastCodexAccountId == id)
        impl_->preferences.lastCodexAccountId.reset();
    impl_->agents.removeAccount(id);
    impl_->keep();
    return {};
}
std::optional<CommandError> Chat::chooseAccount(const Id &id, bool resumeAutoMode)
{
    const auto list = impl_->allAccounts();
    const auto *account = impl_->findAccount(list, id);
    if (!account)
        return CommandError{ErrorCode::NotFound, "Conta não encontrada."};
    if (!account->enabled)
        return CommandError{ErrorCode::InvalidValue, "Ligue esta conta antes de usá-la."};

    const auto currentId = impl_->effectiveActiveAccountId(list);
    if (!currentId || *currentId != id)
    {
        impl_->switchToAccount(*account, true);
        impl_->keep();
    }
    if (resumeAutoMode)
        return setAutoMode(true);
    return {};
}
std::optional<CommandError> Chat::chooseModel(Agent agent, const std::optional<std::string> &model,
                                              std::optional<Effort> effort)
{
    const auto list = impl_->allAccounts();
    const auto activeId = impl_->effectiveActiveAccountId(list);
    const auto targetId =
        activeId && impl_->findAccount(list, *activeId) && impl_->findAccount(list, *activeId)->agent == agent
            ? *activeId
            : impl_->pickAccountForAgent(list, agent).value_or(defaultAccountId(agent));
    auto chosen = choose(impl_->agents.statusOfAccount(targetId, agent), model, effort);
    if (auto *error = std::get_if<CommandError>(&chosen))
        return std::move(*error);
    const auto before = impl_->preferences;
    if (before.agent != agent)
        impl_->switchTo(agent);
    const auto value = std::get<Preferences::Choice>(std::move(chosen));
    if (targetId == defaultAccountId(agent))
        impl_->choiceOf(agent) = value;
    else
        impl_->preferences.accountChoices[targetId] = value;
    if (impl_->preferences != before)
        impl_->keep();
    return {};
}
void Chat::checkAgents()
{
    if (impl_->project)
        impl_->agents.checkAll(impl_->project->services.agent, impl_->allAccounts());
}
void Chat::newConversation()
{
    impl_->forgetTalk(/*keepAutoMode=*/true);
}
void Chat::setAskFirst(bool on)
{
    if (std::exchange(impl_->preferences.askFirst, on) != on)
        impl_->keep();
}
std::optional<CommandError> Chat::setAutoMode(bool on)
{
    if (!on)
    {
        if (impl_->project && impl_->lastIs(TurnState::Working) && impl_->entries.back().turn.automatic)
        {
            impl_->drop();
            impl_->become(TurnState::Stopped);
        }
        impl_->autoMode.turnOff(impl_->project ? &impl_->project->services.room : nullptr);
        return {};
    }
    if (const auto problem = impl_->autoModeAgentProblem())
    {
        impl_->autoMode.failOff(*problem, impl_->project ? &impl_->project->services.room : nullptr);
        return notNow(problem->text);
    }
    if (impl_->autoMode.isOn())
        return {};
    impl_->autoMode.turnOn(impl_->clock(), impl_->project->bus, impl_->project->services.room,
                           impl_->project->services.tools.analyses());
    impl_->tryStartAutoMode();
    return {};
}

std::optional<CommandError> Chat::send(const std::vector<Piece> &request)
{
    if (auto why = impl_->blocked())
        return notNow(*std::move(why));
    auto text = promptOf(request);
    if (text.find_first_not_of(" \t\r\n") == std::string::npos)
        return CommandError{ErrorCode::InvalidValue, "Escreva o que você quer pedir."};
    // A manual request from the person preempts any in-flight automatic round.
    if (impl_->lastIs(TurnState::Working) && impl_->entries.back().turn.automatic)
    {
        impl_->drop();
        impl_->become(TurnState::Stopped);
        impl_->autoMode.roundPreempted(impl_->clock());
    }
    // The person may have undone something since the last tick().
    impl_->followHistory();
    impl_->telling.clear();
    std::vector<const Turn *> gone;
    for (const auto *entry : impl_->goneUnknown())
    {
        impl_->telling.push_back(entry->turn.id);
        gone.push_back(&entry->turn);
    }
    text = noteAbout(gone) + text;
    // Already the last one when the request starts, because it may end before start() returns. `request` may be of a
    // turn that this moves, so nothing uses it afterwards.
    Impl::Entry entry{.turn = {.id = generateId(), .request = request}, .askFirst = impl_->preferences.askFirst};
    impl_->entries.push_back(std::move(entry));
    if (auto error = impl_->project->request->start(kLabel, std::move(text),
                                                    requestOf(impl_->statusOf(*impl_->preferences.agent))))
    {
        impl_->entries.pop_back();
        return error;
    }
    impl_->followRequest();
    if (impl_->project->request->phase() == AiRequest::Phase::Waiting &&
        impl_->session.phase == Impl::Session::Phase::Closed)
        impl_->openSession();
    if (const auto count = impl_->entries.size(); count > 1)
        if (auto &before = impl_->entries[count - 2]; before.turn.state == TurnState::Conflict)
            Impl::become(before, TurnState::Declined);
    return {};
}

std::optional<CommandError> Chat::sendAgain(const Id &turn)
{
    const auto *entry = impl_->find(turn);
    if (!entry || !entry->turn.problem ||
        std::ranges::find(entry->turn.problem->actions, Action::SendAgain) == entry->turn.problem->actions.end())
        return notNow("Não dá para enviar este pedido de novo.");
    return send(entry->turn.request);
}

std::optional<CommandError> Chat::applyRest(const Id &turn)
{
    auto *entry = impl_->find(turn);
    if (!impl_->project || !entry || entry->turn.state != TurnState::Conflict || !entry->rest)
        return notNow("Não sobrou nada deste pedido para aplicar.");
    auto rest = *std::exchange(entry->rest, std::nullopt);
    impl_->become(TurnState::Working);
    impl_->enterRest(std::move(rest));
    impl_->followHistory();
    return {};
}

std::optional<CommandError> Chat::stop(const Id &turn)
{
    const auto *entry = impl_->find(turn);
    if (!entry || (entry->turn.state != TurnState::Working && entry->turn.state != TurnState::Proposed))
        return notNow(kIsOver);
    impl_->drop();
    impl_->become(TurnState::Stopped);
    return {};
}

std::optional<CommandError> Chat::accept(const Id &proposal)
{
    const auto isCurrent = [&] {
        return impl_->lastIs(TurnState::Proposed) && impl_->entries.back().turn.proposal == proposal;
    };
    if (!isCurrent() || impl_->expire())
        return notNow("Esta proposta não vale mais.");
    impl_->review();
    if (!isCurrent())
        return impl_->lastIs(TurnState::Proposed) ? std::optional(notNow("A proposta mudou. Confira antes de aceitar."))
                                                  : std::nullopt;
    impl_->become(TurnState::Working);
    auto error = impl_->project->request->accept();
    impl_->followHistory();
    return error;
}

std::optional<CommandError> Chat::decline(const Id &turn)
{
    const auto *entry = impl_->find(turn);
    if (!entry || (entry->turn.state != TurnState::Proposed && entry->turn.state != TurnState::Conflict))
        return notNow(kIsOver);
    impl_->drop();
    impl_->become(TurnState::Declined);
    return {};
}

std::optional<CommandError> Chat::undo(const Id &turn)
{
    const auto *entry = impl_->find(turn);
    if (!impl_->project || !entry)
        return notNow("Este pedido não tem o que desfazer.");
    return impl_->undo(*entry);
}
} // namespace deejai::chat
