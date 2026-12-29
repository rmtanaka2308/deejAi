#include "AiRequest.h"

#include <utility>
#include <variant>

namespace deejai::chat
{
namespace
{
using Outcome = DraftSession::Outcome;

CommandError alreadyAsked()
{
    return {ErrorCode::GroupAlreadyActive, "Já há um pedido em andamento. Espere ele terminar ou pare ele antes."};
}
CommandError notProposed()
{
    return {ErrorCode::NoActiveGroup, "Este pedido não está esperando resposta."};
}
CommandError notOpened()
{
    return {ErrorCode::InternalError, "Não foi possível começar o pedido. Tente de novo."};
}
CommandError projectReplaced()
{
    return {ErrorCode::InternalError, "O pedido parou porque o projeto foi trocado."};
}
agent::Error stoppedByItself()
{
    return {agent::ErrorCode::AgentError, "A IA parou antes de terminar o pedido.", "Envie o pedido de novo.", ""};
}
agent::Error conversationEnded()
{
    return {agent::ErrorCode::AgentError, "A conversa com a IA terminou antes do pedido.", "Envie o pedido de novo.",
            ""};
}
} // namespace

struct AiRequest::Impl
{
    // What a callback asked for outside of here belongs to. It is gone when nobody waits for the callback any more.
    struct Token
    {
    };

    Services services;
    Callbacks callbacks;

    Phase phase = Phase::Idle;
    std::string label, text;
    agent::ModelChoice choice{};
    mcp::RoomTools::Restrictions restrictions{};
    // Of the draft, from when it opens.
    std::optional<Id> id{};
    room::OrderHold hold{};
    bool toolsAreOpen = false;
    bool conversationIsClosed = false;
    std::shared_ptr<Token> entering{};
    // The agent has not ended this turn yet. It may be of a request that was stopped, and then the next one waits,
    // because the events do not say which turn they are of.
    std::shared_ptr<Token> turn{};
    // Why the agent did not stop that turn. Until it ends, no other text can go to the agent.
    std::optional<agent::Error> stopFailure{};

    void forgetTurn()
    {
        turn.reset();
        stopFailure.reset();
    }

    void closeTools()
    {
        if (std::exchange(toolsAreOpen, false))
            services.closeTools();
    }

    // Leaves nothing of the request, except the turn that the agent still has to end.
    void drop()
    {
        entering.reset();
        closeTools();
        if (phase == Phase::Working && turn)
            services.agent.interrupt([this, asked = std::weak_ptr(turn)](const std::optional<agent::Error> &error) {
                if (error && !asked.expired())
                    notStopped(*error);
            });
        if (const auto draft = std::exchange(id, std::nullopt))
        {
            services.drafts.discard(*draft);
            services.tools.end(Outcome::Gone);
        }
        phase = Phase::Idle;
        hold = {};
    }
    void end(const Ending &ending)
    {
        drop();
        callbacks.ended(ending);
    }
    void fail(CommandError error)
    {
        end({.how = Ending::How::Failed, .error = std::move(error)});
    }
    void fail(agent::Error error)
    {
        end({.how = Ending::How::Failed, .agentError = std::move(error)});
    }

    // While Waiting. Does nothing when it still has to wait.
    std::optional<CommandError> open()
    {
        if (turn || conversationIsClosed)
            return {};
        const auto opening = services.drafts.canOpen();
        if (opening == DraftSession::Opening::Busy)
            return {};
        if (opening == DraftSession::Opening::Free)
            id = services.drafts.open(label);
        if (!id)
            return notOpened();
        phase = Phase::Working;
        services.tools.begin(*id, restrictions);
        toolsAreOpen = true;
        services.openTools();
        turn = std::make_shared<Token>();
        services.agent.prompt(text, choice,
                              [this, asked = std::weak_ptr(turn)](const std::optional<agent::Error> &error) {
                                  if (error && !asked.expired())
                                      refused(*error);
                              });
        return {};
    }

    // The turn may go on for as long as it wants, so nobody waits for it.
    void notStopped(const agent::Error &error)
    {
        stopFailure = error;
        if (phase == Phase::Waiting)
            fail(error);
    }

    // The agent did not take the text of the turn.
    void refused(const agent::Error &error)
    {
        // Without an answer nobody knows, and the turn may still go on.
        const bool mayGoOn = error.code == agent::ErrorCode::AgentNotResponding;
        if (!mayGoOn)
            forgetTurn();
        if (phase == Phase::Working)
            fail(error);
    }

    void turnEnded(const agent::TurnCompleted &completed)
    {
        if (completed.interrupted)
            return fail(stoppedByItself());
        if (!services.drafts.find(*id))
            return fail(projectReplaced());
        closeTools();
        phase = Phase::Proposed;
        callbacks.proposed();
    }

    void entered(const DraftSession::Answer &answer)
    {
        auto now = services.tools.end(answer.outcome);
        Ending ending{.answer = answer,
                      .error = std::move(now.error),
                      .happened = std::move(now.happened),
                      .couldNot = std::move(now.couldNot),
                      .mashups = std::move(now.mashups)};
        switch (answer.outcome)
        {
        case Outcome::Applied:
            ending.how = Ending::How::Applied;
            break;
        case Outcome::NothingChanged:
            ending.how = now.madeStep ? Ending::How::Applied : Ending::How::NothingChanged;
            break;
        case Outcome::Conflict:
            ending.how = Ending::How::Conflict;
            break;
        case Outcome::Refused:
            ending.error = answer.error ? answer.error : notOpened();
            break;
        case Outcome::Gone:
            ending.error = projectReplaced();
            break;
        }
        end(ending);
    }
};

AiRequest::AiRequest(Services services, Callbacks callbacks)
    : impl_(std::make_unique<Impl>(Impl{std::move(services), std::move(callbacks)}))
{
}
AiRequest::~AiRequest()
{
    impl_->drop();
}

std::optional<CommandError> AiRequest::start(std::string label, std::string text, agent::ModelChoice choice,
                                             mcp::RoomTools::Restrictions restrictions)
{
    if (impl_->phase != Phase::Idle || impl_->services.drafts.canOpen() == DraftSession::Opening::Taken)
        return alreadyAsked();
    if (impl_->stopFailure)
        return CommandError{ErrorCode::InternalError, impl_->stopFailure->message};
    impl_->phase = Phase::Waiting;
    impl_->label = std::move(label);
    impl_->text = std::move(text);
    impl_->choice = std::move(choice);
    impl_->restrictions = std::move(restrictions);
    impl_->hold = impl_->services.room.holdOrder();
    auto error = impl_->open();
    if (error)
        impl_->drop();
    return error;
}

std::optional<CommandError> AiRequest::accept()
{
    if (impl_->phase != Phase::Proposed)
        return notProposed();
    impl_->phase = Phase::Entering;
    impl_->entering = std::make_shared<Impl::Token>();
    impl_->services.drafts.apply(
        *impl_->id,
        [impl = impl_.get(), waiting = std::weak_ptr(impl_->entering)](const DraftSession::Answer &answer) {
            if (!waiting.expired())
                impl->entered(answer);
        },
        impl_->services.tools.played());
    return {};
}

bool AiRequest::stop()
{
    if (impl_->phase == Phase::Idle)
        return false;
    impl_->end({.how = Ending::How::Stopped});
    return true;
}

void AiRequest::update()
{
    impl_->services.drafts.update();
    if (impl_->phase == Phase::Waiting)
    {
        if (auto error = impl_->open())
            impl_->fail(std::move(*error));
    }
    else if ((impl_->phase == Phase::Working || impl_->phase == Phase::Proposed) && !draft())
        impl_->fail(projectReplaced());
}

bool AiRequest::agentSaid(const agent::Event &event)
{
    if (!impl_->turn)
        return false;
    const auto *completed = std::get_if<agent::TurnCompleted>(&event);
    const auto *failed = std::get_if<agent::Failed>(&event);
    const bool isOver = std::holds_alternative<agent::SessionEnded>(event);
    if (completed || failed || isOver)
        impl_->forgetTurn();
    if (impl_->phase != Phase::Working)
        return false;
    if (completed)
        impl_->turnEnded(*completed);
    else if (failed)
        impl_->fail(failed->error);
    else if (isOver)
        impl_->fail(conversationEnded());
    return true;
}

void AiRequest::conversationOpened()
{
    impl_->conversationIsClosed = false;
    impl_->forgetTurn();
    if (impl_->phase == Phase::Working)
        impl_->fail(conversationEnded());
}
void AiRequest::conversationClosed()
{
    impl_->conversationIsClosed = true;
    impl_->forgetTurn();
    if (impl_->phase == Phase::Working)
        impl_->fail(conversationEnded());
}
void AiRequest::conversationNotOpened(const agent::Error &error)
{
    if (impl_->phase == Phase::Waiting)
        impl_->fail(error);
}

std::optional<agent::Error> AiRequest::stopFailure() const
{
    return impl_->stopFailure;
}

AiRequest::Phase AiRequest::phase() const
{
    return impl_->phase;
}
const Draft *AiRequest::draft() const
{
    return impl_->id ? impl_->services.drafts.find(*impl_->id) : nullptr;
}
DraftSession::Answer AiRequest::rehearse() const
{
    if (impl_->phase != Phase::Proposed)
        return {};
    return impl_->services.drafts.rehearse(*impl_->id, impl_->services.tools.played());
}
} // namespace deejai::chat
