#include "Suggestions.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace deejai::room
{
namespace
{
// Below this difference the screen usually shows the same BPM for both songs. A song at half or double the speed
// already comes from mix/ as 1.
constexpr double kSameSpeed = 0.005;
} // namespace

std::string suggestionReason(const mix::OrderReason &reason)
{
    // The gain is in the songs after it, and the keys do not count.
    if (reason.meeting != mix::Meeting::Together)
        return "A fila combina melhor com ela agora.";
    const bool isSame = std::abs(reason.speed.value_or(1) - 1) < kSameSpeed;
    const std::string speed = isSame ? "Mesma velocidade" : "Velocidade parecida";
    switch (reason.key)
    {
    case mix::KeyMatch::Compatible:
        return speed + " e tons que combinam.";
    case mix::KeyMatch::Clashing:
        return speed + ", mas os tons não combinam.";
    case mix::KeyMatch::Unknown:
        break;
    }
    return speed + ".";
}

void Suggestions::Dismissed::add(const Pair &songs, const ShownTransition &transition)
{
    if (!has(songs, transition))
        transitions_[songs].push_back(transition);
}

bool Suggestions::Dismissed::has(const Pair &songs, const ShownTransition &transition) const
{
    const auto found = transitions_.find(songs);
    // The short crossfade lasts the same seconds, which are what the screen shows, but its beats change with the speed
    // of the song that leaves. In the others it is the seconds that change.
    return found != transitions_.end() && std::ranges::any_of(found->second, [&](const ShownTransition &dismissed) {
               return dismissed.type == transition.type &&
                      (dismissed.beats == transition.beats || dismissed.seconds == transition.seconds);
           });
}

void Suggestions::turn(bool on)
{
    on_ = on;
    if (on)
        return;
    question_.reset();
    proposal_.reset();
    editor_.reset();
}

void Suggestions::answer(Question question, std::optional<Proposal> proposal)
{
    if (proposal && dismissedNext_.has(proposal->songs, proposal->transition))
        proposal.reset();
    if (proposal)
    {
        const bool isSame = proposal_ && proposal_->song == proposal->song && proposal_->playing == question.playing;
        proposal->id = isSame ? proposal_->id : generateId();
        proposal->playing = question.playing;
    }
    question_ = std::move(question);
    proposal_ = std::move(proposal);
}

void Suggestions::dismiss(const Id &suggestion)
{
    if (proposal_ && proposal_->id == suggestion)
        dismissNext(Proposal(*proposal_));
    if (editor_ && editor_->suggestion.id == suggestion)
    {
        dismissedEditor_ = editor_->editorId;
        dismissedInEditor_.add(editor_->songs, editor_->suggestion.transition);
        editor_.reset();
    }
}

void Suggestions::dismissNext(const Proposal &proposal)
{
    silent_ = proposal.playing;
    dismissedNext_.add(proposal.songs, proposal.transition);
    // The answer was given before this.
    question_.reset();
    proposal_.reset();
}

void Suggestions::accept(const Proposal &proposal)
{
    accepted_ = proposal;
}

void Suggestions::accept(const Id &entry, EditorOffer offer)
{
    acceptedInEditor_.push_back({entry, std::move(offer)});
}

void Suggestions::lookAtChoices(const std::vector<QueueEntry> &queue)
{
    std::erase_if(acceptedInEditor_, [&](const AcceptedInEditor &accepted) {
        const auto entry = std::ranges::find(queue, accepted.entry, &QueueEntry::id);
        if (entry == queue.end() || entry->chosenTransition != accepted.offer.before)
            return false;
        dismissedInEditor_.add(accepted.offer.songs, accepted.offer.suggestion.transition);
        return true;
    });
}

void Suggestions::look(const Id &playing, const std::vector<QueueEntry> &queue)
{
    if (!accepted_ || accepted_->playing != playing)
        return;
    const auto song = std::ranges::find(queue, accepted_->song, &QueueEntry::id);
    if (song == queue.end() || song->fixed)
        return;
    dismissNext(*accepted_);
    accepted_.reset();
}

std::optional<TransitionEditor::Suggestion> Suggestions::editorSuggestion(
    const Id &editorId, const Pair &songs, TransitionType best, const std::string &reason,
    const std::map<TransitionType, TransitionEditor::Choice> &choices, const ShownTransition &there,
    const std::optional<ChosenTransition> &chosen, bool blocked)
{
    if (!on_ || !chosen || blocked || dismissedEditor_ == editorId)
    {
        editor_.reset();
        return std::nullopt;
    }
    const auto found = choices.find(best);
    if (found == choices.end() || found->second.blocked || !found->second.usual)
    {
        editor_.reset();
        return std::nullopt;
    }
    const auto duration =
        std::ranges::find(found->second.durations, *found->second.usual, &TransitionEditor::Choice::Duration::beats);
    if (duration == found->second.durations.end())
    {
        editor_.reset();
        return std::nullopt;
    }
    const ShownTransition proposed{best, duration->beats, duration->seconds};
    if (proposed == there || dismissedInEditor_.has(songs, proposed))
    {
        editor_.reset();
        return std::nullopt;
    }
    if (editor_ && editor_->editorId == editorId && editor_->suggestion.transition == proposed &&
        editor_->suggestion.reason == reason)
        return editor_->suggestion;
    editor_ = EditorOffer{editorId, songs, *chosen, TransitionEditor::Suggestion{generateId(), proposed, reason}};
    return editor_->suggestion;
}
} // namespace deejai::room
