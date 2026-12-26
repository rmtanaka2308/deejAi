#pragma once

#include "ProjectChanges.h"

#include <cstddef>
#include <juce_data_structures/juce_data_structures.h>
#include <optional>
#include <vector>

namespace deejai::internal
{
// Notes which parts of the project tree each edit touches, whatever the command, undo and redo included.
// Only read() looks at their contents, so an edit that nobody asks about costs almost nothing.
class ChangeNotes : private juce::ValueTree::Listener
{
  public:
    explicit ChangeNotes(const juce::ValueTree &root);
    ~ChangeNotes() override;
    ChangeNotes(const ChangeNotes &) = delete;
    ChangeNotes &operator=(const ChangeNotes &) = delete;

    // Drops the notes of the edit before, and of any attempt that was given up.
    void begin();
    // The edit took effect. Until then read() has no answer.
    void finish();

    std::optional<ProjectChanges> read(std::size_t maxObjects) const;
    // Looks only at what kind of object was noted, so it is cheap for any edit.
    bool onlyQueue() const;

  private:
    void touch(const juce::ValueTree &node);
    void valueTreePropertyChanged(juce::ValueTree &node, const juce::Identifier &property) override;
    void valueTreeChildAdded(juce::ValueTree &parent, juce::ValueTree &child) override;
    void valueTreeChildRemoved(juce::ValueTree &parent, juce::ValueTree &child, int index) override;
    void valueTreeChildOrderChanged(juce::ValueTree &parent, int oldIndex, int newIndex) override;

    // JUCE ties a listener to this handle, not to the tree.
    juce::ValueTree root_;
    std::vector<juce::ValueTree> touched_;
    std::vector<juce::ValueTree> added_;
    std::vector<juce::ValueTree> removed_;
    bool tempo_ = false;
    bool queueShuffle_ = false;
    // Something changed that ProjectChanges has no way to tell.
    bool untold_ = false;
    bool finished_ = false;
};
} // namespace deejai::internal
