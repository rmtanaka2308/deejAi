#pragma once

#include "QueueOrder.h"
#include "RoomControl.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace deejai::room
{
// Why the app proposes a song, in a few words for the person (RF-39). It only says what is true of the two songs, so
// it also tells when the keys clash.
std::string suggestionReason(const mix::OrderReason &reason);

// The suggestions of the app, and what the person answered. Room asks mix/ and says when a proposal may show.
// Nothing of this goes to the project, so it is gone when the app closes.
class Suggestions
{
  public:
    // All that the answer of mix/ depends on. While it is the same, nobody asks again.
    struct Question
    {
        struct Entry
        {
            Id id;
            bool fixed = false;
            // It was read and analyzed.
            bool known = false;
            // The transition that the person chose for it, maybe after the song that plays.
            std::optional<ChosenTransition> choice{};
            bool operator==(const Entry &) const = default;
        };
        // The entry of the queue that plays, which is also the place that the person answers about.
        Id playing;
        bool known = false;
        double speed = 1;
        std::int64_t offset = 0;
        // What comes after it.
        std::vector<Entry> queue;
        bool operator==(const Question &) const = default;
    };
    // One song after another, by the audioSha256 of each. The ids change when the person adds the same file again, and
    // for the person it is still the same song.
    struct Pair
    {
        std::string from, to;
        auto operator<=>(const Pair &) const = default;
    };
    struct Proposal
    {
        // Of the entry in the queue.
        Id song;
        Suggestion::Transition transition;
        std::string reason;
        Pair songs{};
        // Room does not fill these. The second one is the song that plays.
        Id id{}, playing{};
    };

    bool areOn() const
    {
        return on_;
    }
    // Off, it also forgets the proposal. What was dismissed stays dismissed.
    void turn(bool on);

    bool isAnswered(const Question &question) const
    {
        return question_ == question;
    }
    // The same song after the same one is still the same suggestion, with the same id. A dismissed one is no answer.
    void answer(Question question, std::optional<Proposal> proposal);
    // The answer to the last question.
    const std::optional<Proposal> &proposal() const
    {
        return proposal_;
    }

    void dismiss(const Id &suggestion);
    // The song of this one is now in its place in the project.
    void accept(const Proposal &proposal);
    // The queue of now, with this song playing. An accepted song that is back in the queue without its fixed place was
    // undone, and that dismisses it.
    void look(const Id &playing, const std::vector<QueueEntry> &queue);
    // No proposal shows until another song plays.
    bool isSilent(const Id &playing) const
    {
        return silent_ == playing;
    }

    struct EditorOffer
    {
        Id editorId;
        Pair songs;
        // What the pair had before it.
        ChosenTransition before;
        TransitionEditor::Suggestion suggestion;
    };
    // What the app would choose for the open editor, when the pair has a chosen transition that differs from it.
    // Keeps the same id while the editor and the proposed transition stay the same; absent when off, dismissed for
    // this editor or for these songs, blocked, not chosen by hand/AI, or already what plays.
    std::optional<TransitionEditor::Suggestion> editorSuggestion(
        const Id &editorId, const Pair &songs, TransitionType best, const std::string &reason,
        const std::map<TransitionType, TransitionEditor::Choice> &choices, const ShownTransition &there,
        const std::optional<ChosenTransition> &chosen, bool blocked);
    // The last one that it gave, while it still holds.
    const std::optional<EditorOffer> &editorOffer() const
    {
        return editor_;
    }
    // The transition into this entry of the queue is now the one of the offer.
    void accept(const Id &entry, EditorOffer offer);
    // The queue of now. An accepted transition that is back to what was there before was undone, and that dismisses it.
    void lookAtChoices(const std::vector<QueueEntry> &queue);

  private:
    // It only grows with each different suggestion that the person dismisses, with about 300 bytes.
    class Dismissed
    {
      public:
        void add(const Pair &songs, const ShownTransition &transition);
        bool has(const Pair &songs, const ShownTransition &transition) const;

      private:
        std::map<Pair, std::vector<ShownTransition>> transitions_;
    };
    struct AcceptedInEditor
    {
        Id entry;
        EditorOffer offer;
    };
    void dismissNext(const Proposal &proposal);

    bool on_ = true;
    std::optional<Question> question_;
    std::optional<Proposal> proposal_;
    std::optional<Proposal> accepted_;
    // The song that played when the person dismissed a proposal.
    std::optional<Id> silent_;
    std::optional<EditorOffer> editor_;
    // The opening of the editor whose suggestion the person dismissed.
    std::optional<Id> dismissedEditor_;
    std::vector<AcceptedInEditor> acceptedInEditor_;
    // While the project is open.
    Dismissed dismissedNext_, dismissedInEditor_;
};
} // namespace deejai::room
