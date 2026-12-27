#include "ChangeNotes.h"

#include "ValueTreeSchema.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace deejai::internal
{
namespace
{
using namespace schema;

bool isChannel(const juce::ValueTree &node)
{
    return node.hasType(kTrack) || node.hasType(kBus);
}

// Reads the noted objects as they are now, each one once.
class Reading
{
  public:
    Reading(const juce::ValueTree &root, std::size_t maxObjects) : root_(root), maxObjects_(maxObjects)
    {
    }

    // `whole` is for what the project did not have before: its contents were not noted one by one.
    void take(const juce::ValueTree &node, bool whole)
    {
        if (tooMany_ || !node.isAChildOf(root_))
            return;
        const auto list = node.getParent();
        const auto owner = list.getParent();
        const auto ownerId = owner.hasType(kMaster) ? Id(kMasterOutputId) : toStdString(owner[kId]);
        if (node.hasType(kMaster))
            changes_.masterVolumeDb = quantizeDouble(static_cast<double>(node[kVolumeDb]));
        else if (node.hasType(kCurve))
        {
            const auto param = toStdString(node[kParamName]);
            const auto &points = readPoints(node);
            if ((!whole || !points.empty()) && isNew(ownerId + "." + param))
                changes_.curves.push_back({ownerId, {param, points}});
        }
        else if (const auto id = toStdString(node[kId]); isNew(id))
        {
            const auto index = static_cast<std::size_t>(list.indexOf(node));
            if (node.hasType(kMedia))
                changes_.media.push_back({{}, index, readMedia(node)});
            else if (node.hasType(kEffect))
                changes_.effects.push_back({ownerId, index, readEffect(node)});
            else if (node.hasType(kClip))
                changes_.clips.push_back({ownerId, index, readClip(node)});
            else if (node.hasType(kTransition))
                changes_.transitions.push_back({{}, index, readTransition(node)});
            else if (node.hasType(kQueueEntry))
                changes_.queue.push_back({{}, index, readQueueEntry(node)});
            else
                takeChannel(node, id, index, whole);
        }
    }

    void takeRemoved(const juce::ValueTree &node)
    {
        const auto id = toStdString(node[kId]);
        // Moving a clip removes it and adds it again. For a track or a bus that came back, being here too
        // is what says that it starts empty.
        if (tooMany_ || (!isChannel(node) && seen_.contains(id)) || !gone_.insert(id).second)
            return;
        changes_.removed.push_back(id);
        limit();
    }

    std::optional<ProjectChanges> finish(bool tempo, bool queueShuffle)
    {
        if (tooMany_)
            return std::nullopt;
        if (tempo)
            changes_.tempo = readTempo(root_);
        if (queueShuffle)
            changes_.queueShuffle = static_cast<bool>(root_[kQueueShuffle]);
        sort(changes_.media);
        sort(changes_.tracks);
        sort(changes_.buses);
        sort(changes_.effects);
        sort(changes_.clips);
        sort(changes_.transitions);
        sort(changes_.queue);
        return std::move(changes_);
    }

  private:
    void takeChannel(const juce::ValueTree &node, const Id &id, std::size_t index, bool whole)
    {
        auto &channels = node.hasType(kTrack) ? changes_.tracks : changes_.buses;
        channels.push_back({{}, index, {id, toStdString(node[kName]), readMixer(node)}});
        if (!whole)
            return;
        for (const auto &list : node)
            for (const auto &child : list)
                take(child, true);
    }

    bool isNew(std::string key)
    {
        const bool inserted = seen_.insert(std::move(key)).second;
        limit();
        return inserted && !tooMany_;
    }

    void limit()
    {
        tooMany_ = seen_.size() + gone_.size() > maxObjects_;
    }

    template <class T> static void sort(std::vector<Placed<T>> &list)
    {
        std::ranges::stable_sort(list, {}, &Placed<T>::index);
    }

    juce::ValueTree root_;
    std::size_t maxObjects_;
    bool tooMany_ = false;
    std::unordered_set<std::string> seen_;
    std::unordered_set<Id> gone_;
    ProjectChanges changes_;
};
} // namespace

ChangeNotes::ChangeNotes(const juce::ValueTree &root) : root_(root)
{
    root_.addListener(this);
}

ChangeNotes::~ChangeNotes()
{
    root_.removeListener(this);
}

void ChangeNotes::begin()
{
    touched_.clear();
    added_.clear();
    removed_.clear();
    tempo_ = false;
    queueShuffle_ = false;
    untold_ = false;
    finished_ = false;
}

void ChangeNotes::finish()
{
    finished_ = true;
}

std::optional<ProjectChanges> ChangeNotes::read(std::size_t maxObjects) const
{
    if (!finished_ || untold_)
        return std::nullopt;
    Reading reading(root_, maxObjects);
    // First, because an object that is new and also touched must come with its contents.
    for (const auto &node : added_)
        reading.take(node, true);
    for (const auto &node : touched_)
        reading.take(node, false);
    for (const auto &node : removed_)
        reading.takeRemoved(node);
    return reading.finish(tempo_, queueShuffle_);
}

bool ChangeNotes::onlyQueue() const
{
    const auto inQueue = [](const std::vector<juce::ValueTree> &nodes) {
        return std::ranges::all_of(nodes, [](const juce::ValueTree &node) { return node.hasType(kQueueEntry); });
    };
    return finished_ && !untold_ && !tempo_ && inQueue(touched_) && inQueue(added_) && inQueue(removed_);
}

void ChangeNotes::touch(const juce::ValueTree &node)
{
    // One command often sets several properties of the same object.
    if (touched_.empty() || touched_.back() != node)
        touched_.push_back(node);
}

void ChangeNotes::valueTreePropertyChanged(juce::ValueTree &node, const juce::Identifier &property)
{
    if (node == root_ && property == kQueueShuffle)
        queueShuffle_ = true;
    else if (node == root_)
        (property == kBpm || property == kTimeSigNumerator || property == kTimeSigDenominator ? tempo_ : untold_) =
            true;
    else
        touch(node.hasType(kParam) ? node.getParent().getParent() : node);
}

void ChangeNotes::valueTreeChildAdded(juce::ValueTree &parent, juce::ValueTree &child)
{
    if (parent.hasType(kParams))
        touch(parent.getParent());
    else
        added_.push_back(child);
}

void ChangeNotes::valueTreeChildRemoved(juce::ValueTree &parent, juce::ValueTree &child, int)
{
    if (parent.hasType(kParams))
        touch(parent.getParent());
    else if (child.hasProperty(kId))
        removed_.push_back(child);
    else
        untold_ = true;
}

void ChangeNotes::valueTreeChildOrderChanged(juce::ValueTree &parent, int, int newIndex)
{
    touch(parent.getChild(newIndex));
}
} // namespace deejai::internal
