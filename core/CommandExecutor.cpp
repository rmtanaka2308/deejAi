#include "CommandExecutor.h"

#include "ClipTime.h"
#include "ValueTreeSchema.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace deejai::internal
{
namespace
{
using namespace schema;

using BeforeMutate = std::function<void()>;

void notifyMutate(const BeforeMutate &beforeMutate)
{
    if (beforeMutate)
        beforeMutate();
}

bool containsNullByte(std::string_view text)
{
    return text.find('\0') != std::string_view::npos;
}

bool isValidUtf8(std::string_view text)
{
    std::size_t i = 0;
    while (i < text.size())
    {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if (b0 <= 0x7F)
        {
            ++i;
            continue;
        }
        if (b0 >= 0xC2 && b0 <= 0xDF)
        {
            if (i + 1 >= text.size())
                return false;
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            if (b1 < 0x80 || b1 > 0xBF)
                return false;
            i += 2;
            continue;
        }
        if (b0 >= 0xE0 && b0 <= 0xEF)
        {
            if (i + 2 >= text.size())
                return false;
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            if (b2 < 0x80 || b2 > 0xBF)
                return false;
            if (b0 == 0xE0 && (b1 < 0xA0 || b1 > 0xBF)) // overlong 3-byte
                return false;
            if (b0 == 0xED && (b1 < 0x80 || b1 > 0x9F)) // UTF-16 surrogates U+D800..U+DFFF
                return false;
            if (b0 != 0xE0 && b0 != 0xED && (b1 < 0x80 || b1 > 0xBF))
                return false;
            i += 3;
            continue;
        }
        if (b0 >= 0xF0 && b0 <= 0xF4)
        {
            if (i + 3 >= text.size())
                return false;
            const auto b1 = static_cast<unsigned char>(text[i + 1]);
            const auto b2 = static_cast<unsigned char>(text[i + 2]);
            const auto b3 = static_cast<unsigned char>(text[i + 3]);
            if (b2 < 0x80 || b2 > 0xBF || b3 < 0x80 || b3 > 0xBF)
                return false;
            if (b0 == 0xF0 && (b1 < 0x90 || b1 > 0xBF)) // overlong 4-byte
                return false;
            if (b0 == 0xF4 && (b1 < 0x80 || b1 > 0x8F)) // above U+10FFFF
                return false;
            if (b0 != 0xF0 && b0 != 0xF4 && (b1 < 0x80 || b1 > 0xBF))
                return false;
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

bool isValidLabel(std::string_view text)
{
    if (text.empty() || containsNullByte(text) || !isValidUtf8(text))
        return false;
    return std::any_of(text.begin(), text.end(),
                       [](unsigned char c) { return c != ' ' && c != '\t' && c != '\r' && c != '\n'; });
}

bool isFiniteInRange(double value, double minValue, double maxValue)
{
    return std::isfinite(value) && value >= minValue && value <= maxValue;
}

juce::ValueTree findChildById(const juce::ValueTree &parent, const Id &id, int *outIndex = nullptr)
{
    const auto juceId = toJuceString(id);
    for (int i = 0; i < parent.getNumChildren(); ++i)
    {
        auto child = parent.getChild(i);
        if (child[kId].toString() == juceId)
        {
            if (outIndex != nullptr)
                *outIndex = i;
            return child;
        }
    }
    if (outIndex != nullptr)
        *outIndex = -1;
    return {};
}

bool idExistsInEffects(const juce::ValueTree &effectsTree, const juce::String &juceId)
{
    for (int i = 0; i < effectsTree.getNumChildren(); ++i)
    {
        if (effectsTree.getChild(i)[kId].toString() == juceId)
            return true;
    }
    return false;
}

bool idExistsAnywhere(const juce::ValueTree &root, const Id &id)
{
    const auto juceId = toJuceString(id);
    if (root[kId].toString() == juceId)
        return true;

    const auto mediaList = root.getChildWithName(kMediaList);
    for (int i = 0; i < mediaList.getNumChildren(); ++i)
    {
        if (mediaList.getChild(i)[kId].toString() == juceId)
            return true;
    }

    const auto tracks = root.getChildWithName(kTracks);
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        const auto track = tracks.getChild(i);
        if (track[kId].toString() == juceId)
            return true;
        if (idExistsInEffects(track.getChildWithName(kEffects), juceId))
            return true;
        const auto clips = track.getChildWithName(kClips);
        for (int c = 0; c < clips.getNumChildren(); ++c)
        {
            if (clips.getChild(c)[kId].toString() == juceId)
                return true;
        }
    }

    const auto buses = root.getChildWithName(kBuses);
    for (int i = 0; i < buses.getNumChildren(); ++i)
    {
        const auto bus = buses.getChild(i);
        if (bus[kId].toString() == juceId)
            return true;
        if (idExistsInEffects(bus.getChildWithName(kEffects), juceId))
            return true;
    }

    const auto master = root.getChildWithName(kMaster);
    if (idExistsInEffects(master.getChildWithName(kEffects), juceId))
        return true;

    return root.getChildWithName(kTransitions).getChildWithProperty(kId, juceId).isValid() ||
           root.getChildWithName(kQueue).getChildWithProperty(kId, juceId).isValid();
}

std::optional<CommandError> validateNewUuid(const juce::ValueTree &root, const Id &id, std::string_view label)
{
    if (!isValidUuid(id))
        return CommandError{ErrorCode::InvalidId, std::string(label) + " must be a canonical lowercase UUID"};
    if (idExistsAnywhere(root, id))
        return CommandError{ErrorCode::DuplicateId, std::string(label) + " already exists in project"};
    return std::nullopt;
}

struct ClipLocation
{
    juce::ValueTree track;
    juce::ValueTree clips;
    juce::ValueTree clip;
    int index = -1;
};

ClipLocation findClip(const juce::ValueTree &root, const Id &clipId)
{
    const auto tracks = root.getChildWithName(kTracks);
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        auto track = tracks.getChild(i);
        auto clips = track.getChildWithName(kClips);
        int idx = -1;
        auto clip = findChildById(clips, clipId, &idx);
        if (clip.isValid())
            return {track, clips, clip, idx};
    }
    return {};
}

juce::ValueTree findEffectsOwner(const juce::ValueTree &root, const Id &targetId)
{
    if (targetId == kMasterOutputId)
        return root.getChildWithName(kMaster);
    if (auto track = findChildById(root.getChildWithName(kTracks), targetId); track.isValid())
        return track;
    if (auto bus = findChildById(root.getChildWithName(kBuses), targetId); bus.isValid())
        return bus;
    return {};
}

struct ValueRange
{
    double min;
    double max;
};

// Empty when the channel has no such parameter or it does not accept a curve. `typeOfEffect` takes the id of an
// effect and returns its type, or an empty text when it is not on the channel.
template <class TypeOfEffect>
std::optional<ValueRange> automationRange(std::string_view param, TypeOfEffect typeOfEffect)
{
    if (param == "volumeDb")
        return ValueRange{kMinVolumeDb, kMaxVolumeDb};
    const auto dot = param.find('.');
    const Id effectId(param.substr(0, dot));
    if (dot == std::string_view::npos || !isValidUuid(effectId))
        return std::nullopt;
    const auto *effect = findEffectType(typeOfEffect(effectId));
    const auto *spec = effect != nullptr ? findEffectParam(*effect, param.substr(dot + 1)) : nullptr;
    if (spec == nullptr || !spec->acceptsCurve)
        return std::nullopt;
    return ValueRange{spec->minValue, spec->maxValue};
}

std::optional<CommandError> validateAutomationPoint(const AutomationPoint &point, const ValueRange &range)
{
    if (!std::isfinite(point.beat) || point.beat < 0.0)
        return CommandError{ErrorCode::InvalidValue, "points must have finite non-negative beats"};
    if (!isFiniteInRange(point.value, range.min, range.max))
        return CommandError{ErrorCode::OutOfRange, "points must have finite values within the parameter limits"};
    return std::nullopt;
}

struct AutomationTarget
{
    juce::ValueTree curves;
    // Invalid when the parameter never had a curve, and without points after it is cleared.
    juce::ValueTree curve;
    ValueRange range{};
    std::optional<CommandError> error;
};

AutomationTarget findAutomation(const juce::ValueTree &root, const Id &targetId, const std::string &param)
{
    AutomationTarget out;
    if (targetId != kMasterOutputId && !isValidUuid(targetId))
    {
        out.error = CommandError{ErrorCode::InvalidId, "targetId must be a track UUID or 'master'"};
        return out;
    }
    if (findChildById(root.getChildWithName(kBuses), targetId).isValid())
    {
        out.error = CommandError{ErrorCode::InvalidTarget, "targetId is a bus, which does not support automation"};
        return out;
    }
    const auto owner = findEffectsOwner(root, targetId);
    if (!owner.isValid())
    {
        out.error = CommandError{ErrorCode::NotFound, "targetId was not found"};
        return out;
    }
    const auto effects = owner.getChildWithName(kEffects);
    const auto range = automationRange(
        param, [&](const Id &effectId) { return toStdString(findChildById(effects, effectId)[kType]); });
    if (!range)
    {
        out.error = CommandError{ErrorCode::InvalidValue, "param cannot be automated on this channel"};
        return out;
    }
    out.range = *range;
    out.curves = owner.getChildWithName(kAutomation);
    out.curve = out.curves.getChildWithProperty(kParamName, toJuceString(param));
    return out;
}

// The value of a beat on each side of an edit. Empty means the curve has no point there.
struct AutomationChange
{
    std::optional<double> before;
    std::optional<double> after;
};
using AutomationChanges = std::map<double, AutomationChange>;

bool isBeforeBeat(const AutomationPoint &point, double beat)
{
    return point.beat < beat;
}

std::optional<double> valueAt(const std::vector<AutomationPoint> &points, double beat)
{
    const auto it = std::lower_bound(points.begin(), points.end(), beat, isBeforeBeat);
    if (it == points.end() || it->beat != beat)
        return std::nullopt;
    return it->value;
}

// Undo step of one curve. It keeps only the points that changed, because the history has no
// limit and a whole version of the curve per edit could exhaust the memory.
class AutomationEdit final : public juce::UndoableAction
{
  public:
    AutomationEdit(juce::ValueTree curveToEdit, AutomationChanges initialChanges)
        : curve(std::move(curveToEdit)), changes(std::move(initialChanges))
    {
    }

    bool perform() override
    {
        apply(changes, &AutomationChange::after);
        return true;
    }

    bool undo() override
    {
        apply(changes, &AutomationChange::before);
        return true;
    }

    bool edits(const juce::ValueTree &other) const
    {
        return curve == other;
    }

    // Applies a later edit of the same step and folds it into this one.
    void extend(const AutomationChanges &newer)
    {
        apply(newer, &AutomationChange::after);
        for (const auto &[beat, change] : newer)
        {
            const auto [it, added] = changes.try_emplace(beat, change);
            if (added)
                continue;
            it->second.after = change.after;
            if (it->second.before == it->second.after)
                changes.erase(it);
        }
    }

  private:
    void apply(const AutomationChanges &edit, std::optional<double> AutomationChange::*side)
    {
        const auto &current = readPoints(curve);
        std::vector<AutomationPoint> next;
        next.reserve(current.size() + edit.size());
        auto from = current.begin();
        for (const auto &[beat, change] : edit)
        {
            const auto to = std::lower_bound(from, current.end(), beat, isBeforeBeat);
            next.insert(next.end(), from, to);
            from = to != current.end() && to->beat == beat ? to + 1 : to;
            if (const auto &value = change.*side)
                next.push_back({beat, *value});
        }
        next.insert(next.end(), from, current.end());
        curve.setProperty(kPoints, toPointsVar(std::move(next)), nullptr);
    }

    juce::ValueTree curve;
    AutomationChanges changes;
};

// JUCE only merges an action with the one right before it, so edits that alternate curves
// would pile up. All edits of a curve in the same undo step go into one action instead. The
// order among actions does not matter, because no other action reads or changes the points.
void editCurve(const juce::ValueTree &curve, AutomationChanges changes, juce::UndoManager *um)
{
    if (um == nullptr)
    {
        AutomationEdit(curve, std::move(changes)).perform();
        return;
    }
    juce::Array<const juce::UndoableAction *> step;
    um->getActionsInCurrentTransaction(step);
    for (const auto *action : step)
    {
        const auto *edit = dynamic_cast<const AutomationEdit *>(action);
        if (edit != nullptr && edit->edits(curve))
        {
            // JUCE owns the action and only exposes it as const.
            const_cast<AutomationEdit *>(edit)->extend(changes);
            return;
        }
    }
    um->perform(new AutomationEdit(curve, std::move(changes)));
}

// Takes only the points. For readers a curve without points does not exist, and the undo needs its node.
void clearCurve(const juce::ValueTree &curve, juce::UndoManager *um)
{
    AutomationChanges changes;
    for (const auto &point : readPoints(curve))
        changes.emplace_hint(changes.end(), point.beat, AutomationChange{point.value, std::nullopt});
    if (!changes.empty())
        editCurve(curve, std::move(changes), um);
}

juce::ValueTree findMixerChannel(const juce::ValueTree &root, const Id &targetId)
{
    if (auto track = findChildById(root.getChildWithName(kTracks), targetId); track.isValid())
        return track;
    if (auto bus = findChildById(root.getChildWithName(kBuses), targetId); bus.isValid())
        return bus;
    return {};
}

bool validateClipSampleRange(std::int64_t sourceOffsetSamples, std::int64_t lengthSamples,
                             std::int64_t mediaDurationSamples, ErrorCode &outCode, std::string &outMessage)
{
    if (sourceOffsetSamples < 0)
    {
        outCode = ErrorCode::OutOfRange;
        outMessage = "sourceOffsetSamples must be non-negative";
        return false;
    }
    if (lengthSamples <= 0)
    {
        outCode = ErrorCode::OutOfRange;
        outMessage = "lengthSamples must be positive";
        return false;
    }
    if (sourceOffsetSamples > mediaDurationSamples || lengthSamples > mediaDurationSamples - sourceOffsetSamples)
    {
        outCode = ErrorCode::OutOfRange;
        outMessage = "Clip sample range exceeds media duration";
        return false;
    }
    return true;
}

std::optional<CommandError> validateClipSpeed(double speed)
{
    if (!isFiniteInRange(speed, kMinClipSpeed, kMaxClipSpeed))
        return CommandError{ErrorCode::OutOfRange, "speed must be finite and within [2/3, 3/2]"};
    return std::nullopt;
}

std::optional<CommandError> validateClipPitch(int semitones)
{
    if (semitones < kMinClipPitchSemitones || semitones > kMaxClipPitchSemitones)
        return CommandError{ErrorCode::OutOfRange, "pitchSemitones must be within [-2, 2]"};
    return std::nullopt;
}

bool isValidStemName(std::string_view name) noexcept
{
    return std::find(kStemNames.begin(), kStemNames.end(), name) != kStemNames.end();
}

std::optional<CommandError> validateClipStemLevels(const StemLevels &levels, std::int64_t mediaDurationSamples)
{
    for (const auto &[stem, points] : levels)
    {
        if (!isValidStemName(stem))
            return CommandError{ErrorCode::InvalidValue, "Unknown stem name '" + stem + "'"};
        if (points.size() > kMaxStemLevelPointsPerStem)
            return CommandError{ErrorCode::OutOfRange, "stemLevels." + stem + " exceeds maximum of " +
                                                           std::to_string(kMaxStemLevelPointsPerStem) + " points"};
        const StemLevelPoint *previous = nullptr;
        for (const auto &point : points)
        {
            if (point.sample < 0 || point.sample > mediaDurationSamples)
                return CommandError{ErrorCode::OutOfRange,
                                    "stemLevels." + stem + ": sample must be within [0, media duration]"};
            if (!isFiniteInRange(point.db, kMinVolumeDb, kMaxVolumeDb))
                return CommandError{ErrorCode::OutOfRange,
                                    "stemLevels." + stem + ": db must be finite and within [-120, 12]"};
            if (previous != nullptr && point.sample <= previous->sample)
                return CommandError{ErrorCode::InvalidValue,
                                    "stemLevels." + stem + ": points must be in sample order without duplicates"};
            previous = &point;
        }
    }
    return std::nullopt;
}

StemLevels normalizeStemLevels(const StemLevels &levels)
{
    StemLevels out;
    for (const auto &[stem, points] : levels)
    {
        if (points.empty())
            continue;
        auto &dest = out[stem];
        dest.reserve(points.size());
        for (const auto &point : points)
            dest.push_back({point.sample, quantizeDouble(point.db)});
    }
    return out;
}

// `durationOf` is empty for a song that the project does not have. That is no reason to refuse, because the mashup
// plays without its songs.
template <class DurationOf>
std::optional<CommandError> validateMashupRecipe(const MashupRecipe &recipe, DurationOf durationOf)
{
    for (const auto *excerpt : {&recipe.voice, &recipe.base})
    {
        if (!isValidUuid(excerpt->mediaId))
            return CommandError{ErrorCode::InvalidId, "mashup mediaId must be a canonical lowercase UUID"};
        const std::optional<std::int64_t> duration = durationOf(excerpt->mediaId);
        if (excerpt->startSample < 0 || excerpt->startSample >= excerpt->endSample ||
            (duration && excerpt->endSample > *duration))
            return CommandError{ErrorCode::OutOfRange, "mashup excerpt must be a part of its song"};
    }
    if (auto err = validateClipSpeed(recipe.voiceSpeed))
        return CommandError{err->code, "mashup voiceSpeed: " + err->message};
    if (recipe.voiceSemitones < -kMaxVoiceSemitones || recipe.voiceSemitones > kMaxVoiceSemitones)
        return CommandError{ErrorCode::OutOfRange, "mashup voiceSemitones must be within [-2, 2]"};
    for (const double volume : {recipe.voiceVolumeDb, recipe.baseVolumeDb})
        if (!isFiniteInRange(volume, -kMaxMashupVolumeDb, kMaxMashupVolumeDb))
            return CommandError{ErrorCode::OutOfRange, "mashup volumes must be finite and within [-120, 120]"};
    return std::nullopt;
}

bool validateClipFades(double fadeInBeats, double fadeOutBeats, const HeardRange &heard, double speed, int sampleRate,
                       double bpm, ErrorCode &outCode, std::string &outMessage)
{
    if (!std::isfinite(fadeInBeats) || fadeInBeats < 0.0)
    {
        outCode = ErrorCode::InvalidValue;
        outMessage = "fadeInBeats must be a finite non-negative number";
        return false;
    }
    if (!std::isfinite(fadeOutBeats) || fadeOutBeats < 0.0)
    {
        outCode = ErrorCode::InvalidValue;
        outMessage = "fadeOutBeats must be a finite non-negative number";
        return false;
    }
    // Whoever sends the fades divides the length by the speed, without rounding the edges as heardRange() does.
    // The two results are less than one sample apart.
    const auto durationBeats = samplesToBeats(heard.length() + (speed == 1.0 ? 0 : 1), sampleRate, bpm);
    if (!durationBeats.has_value())
    {
        outCode = ErrorCode::Overflow;
        outMessage = "Clip duration overflows beat calculation";
        return false;
    }
    const double qIn = quantizeDouble(fadeInBeats);
    const double qOut = quantizeDouble(fadeOutBeats);
    // Each stored fade may round up by half a grid step, so two fades that exactly
    // fill the clip can end one full step past its duration. The extra half step
    // absorbs binary rounding in the sum. Validating the quantized values keeps
    // stored fades valid when they are sent back. Check each fade individually
    // first so qIn + qOut cannot overflow.
    // On huge clips the double spacing exceeds the grid, so scale with the duration.
    const double tolerance =
        std::max(1.5 * kDoubleQuantizationStep, 4.0 * std::numeric_limits<double>::epsilon() * *durationBeats);
    const double allowed = *durationBeats + tolerance;
    if (qIn > allowed || qOut > allowed || (qIn + qOut) > allowed)
    {
        outCode = ErrorCode::OutOfRange;
        outMessage = "Combined fade durations exceed clip duration";
        return false;
    }
    return true;
}

// `field` starts the message, because the contract finds there which field is wrong.
std::optional<CommandError> validateTransitionLength(TransitionType type, double lengthBeats,
                                                     const std::string &field = "lengthBeats")
{
    const auto fail = [&](const char *problem) { return CommandError{ErrorCode::InvalidValue, field + problem}; };
    if (!std::isfinite(lengthBeats))
        return fail(" must be a finite number");
    // What counts is the value that would be stored.
    const auto beats = quantizeDouble(lengthBeats);
    switch (type)
    {
    case TransitionType::Cut:
        return beats == 0.0 ? std::nullopt : std::optional(fail(" must be 0 in a cut"));
    case TransitionType::Fade:
        return beats == 2.0 || beats == 4.0 || beats == 8.0 ? std::nullopt
                                                            : std::optional(fail(" must be 2, 4 or 8 in a fade"));
    case TransitionType::Crossfade:
    case TransitionType::BassSwap:
        return beats > 0.0 ? std::nullopt : std::optional(fail(" must be greater than 0"));
    }
    return CommandError{ErrorCode::InvalidValue, "type is unknown"};
}

// Everything but the id. `hasClip`, `leaves` and `enters` take the id of a clip. The last two say whether another
// transition already joins that clip on the same side.
template <class HasClip, class Leaves, class Enters>
std::optional<CommandError> validateTransition(const Transition &transition, HasClip hasClip, Leaves leaves,
                                               Enters enters)
{
    if (!isValidUuid(transition.fromClipId))
        return CommandError{ErrorCode::InvalidId, "fromClipId must be a canonical lowercase UUID"};
    if (!isValidUuid(transition.toClipId))
        return CommandError{ErrorCode::InvalidId, "toClipId must be a canonical lowercase UUID"};
    if (!hasClip(transition.fromClipId))
        return CommandError{ErrorCode::NotFound, "fromClipId is not a clip of the project"};
    if (!hasClip(transition.toClipId))
        return CommandError{ErrorCode::NotFound, "toClipId is not a clip of the project"};
    if (transition.fromClipId == transition.toClipId)
        return CommandError{ErrorCode::InvalidValue, "toClipId must be another clip"};
    if (auto err = validateTransitionLength(transition.type, transition.lengthBeats))
        return err;
    if (leaves(transition.fromClipId))
        return CommandError{ErrorCode::InvalidValue, "fromClipId already leaves through another transition"};
    if (enters(transition.toClipId))
        return CommandError{ErrorCode::InvalidValue, "toClipId already enters through another transition"};
    return std::nullopt;
}

// A transition needs both of its clips. Takes the transitions of the clips that `isLeaving` accepts, by id, in the same
// undo step, and adds them to `affectedIds`.
template <class IsLeaving>
void removeTransitions(const juce::ValueTree &root, juce::UndoManager *um, IsLeaving isLeaving,
                       std::vector<Id> &affectedIds)
{
    auto transitions = root.getChildWithName(kTransitions);
    for (int i = transitions.getNumChildren(); --i >= 0;)
    {
        const auto transition = readTransition(transitions.getChild(i));
        if (!isLeaving(transition.fromClipId) && !isLeaving(transition.toClipId))
            continue;
        transitions.removeChild(i, um);
        affectedIds.push_back(transition.id);
    }
}

// Samples of the project, [start, end).
struct Passage
{
    double start, end;
};

// Where the two clips sound together now. Moving or trimming them may have changed it since the transition was made,
// and it is empty when they no longer meet. In a fade the first song falls from before it and the second rises until
// after it, by the beats in the table of ADR 0009.
Passage passageOf(const Transition &transition, const Clip &from, const Clip &to, int sampleRate, double bpm)
{
    const auto start = [&](const Clip &clip) { return startSample(clip.startBeat, sampleRate, bpm); };
    const auto end = [&](const Clip &clip) { return start(clip) + static_cast<double>(heardRange(clip).length()); };
    Passage passage{std::max(start(from), start(to)), std::min(end(from), end(to))};
    if (transition.type != TransitionType::Fade || passage.start >= passage.end)
        return passage;
    const double fall = transition.lengthBeats == 2.0 ? 3 : transition.lengthBeats == 4.0 ? 5 : 10;
    const double rise = 1.5 * transition.lengthBeats;
    const auto beat = 60.0 * sampleRate / bpm;
    return {std::min(passage.start, passage.end - fall * beat), std::max(passage.end, passage.start + rise * beat)};
}

// Call it before the cut, which is a sample of the project. The transition into the clip stays with the left part,
// which keeps the id, and the one out of it goes to the right part. A cut inside a transition undoes what it describes,
// so it leaves.
void divideTransitions(const juce::ValueTree &root, juce::UndoManager *um, const Clip &clip, double cut,
                       const Id &rightClipId, std::vector<Id> &affectedIds)
{
    // Whoever cuts on the edge of a transition means the edge. The cut lands up to 2 samples from the beat asked, and
    // both it and the edge are rounded to whole samples.
    constexpr double kEdge = 4;
    auto transitions = root.getChildWithName(kTransitions);
    for (int i = transitions.getNumChildren(); --i >= 0;)
    {
        auto tree = transitions.getChild(i);
        const auto transition = readTransition(tree);
        const bool leaves = transition.fromClipId == clip.id;
        if (!leaves && transition.toClipId != clip.id)
            continue;
        const auto other = readClip(findClip(root, leaves ? transition.toClipId : transition.fromClipId).clip);
        const auto passage = passageOf(transition, leaves ? clip : other, leaves ? other : clip,
                                       static_cast<int>(root[kSampleRate]), static_cast<double>(root[kBpm]));
        if (cut > passage.start + kEdge && cut < passage.end - kEdge)
            transitions.removeChild(i, um);
        else if (leaves)
            tree.setProperty(kFromClipId, toJuceString(rightClipId), um);
        else
            continue;
        affectedIds.push_back(transition.id);
    }
}

std::optional<CommandError> validateFileName(std::string_view fileName)
{
    // Both separators on any system, because a project may be opened on the other one.
    if (!isValidLabel(fileName) || fileName.find_first_of("/\\") != std::string_view::npos)
        return CommandError{ErrorCode::InvalidValue,
                            "fileName must be non-empty valid UTF-8, without NUL bytes and without a folder"};
    return std::nullopt;
}

// What a queue entry points to. `mediaOf` takes the id of a clip and returns the id of its media, or nothing when there
// is no such clip. `isTaken` says whether another entry already has that clip.
template <class HasMedia, class MediaOf, class IsTaken>
std::optional<CommandError> validateQueueLink(const std::optional<Id> &mediaId, const std::optional<Id> &clipId,
                                              HasMedia hasMedia, MediaOf mediaOf, IsTaken isTaken)
{
    if (mediaId && !isValidUuid(*mediaId))
        return CommandError{ErrorCode::InvalidId, "mediaId must be a canonical lowercase UUID"};
    if (mediaId && !hasMedia(*mediaId))
        return CommandError{ErrorCode::NotFound, "mediaId is not a media of the project"};
    if (!clipId)
        return std::nullopt;
    if (!isValidUuid(*clipId))
        return CommandError{ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID"};
    const std::optional<Id> played = mediaOf(*clipId);
    if (!played)
        return CommandError{ErrorCode::NotFound, "clipId is not a clip of the project"};
    if (played != mediaId)
        return CommandError{ErrorCode::InvalidValue, "clipId must play the media of the entry"};
    if (isTaken(*clipId))
        return CommandError{ErrorCode::InvalidValue, "clipId already belongs to another entry"};
    return std::nullopt;
}

// Everything but whether the two entries are neighbours, because a saved choice may be waiting for that. `isQueued`
// takes the id of an entry. Every message starts with the field of the command.
template <class IsQueued>
std::optional<CommandError> validateChosenTransition(const Id &entryId, const ChosenTransition &choice,
                                                     IsQueued isQueued)
{
    if (!isValidUuid(choice.previousEntryId))
        return CommandError{ErrorCode::InvalidId,
                            "chosenTransition needs a canonical lowercase UUID in previousEntryId"};
    if (!isQueued(choice.previousEntryId))
        return CommandError{ErrorCode::NotFound, "chosenTransition has a previousEntryId that is not in the queue"};
    if (choice.previousEntryId == entryId)
        return CommandError{ErrorCode::InvalidValue, "chosenTransition needs another entry in previousEntryId"};
    return validateTransitionLength(choice.type, choice.beats, "chosenTransition beats");
}

// The entry that a new one replaces. `isQueued` and `isReplaced` take its id. Every message starts with the field of
// the command.
template <class IsQueued, class IsReplaced>
std::optional<CommandError> validateReplacement(const Id &entryId, const Id &replacedId, IsQueued isQueued,
                                                IsReplaced isReplaced)
{
    if (!isValidUuid(replacedId))
        return CommandError{ErrorCode::InvalidId, "replacesEntryId must be a canonical lowercase UUID"};
    if (replacedId == entryId)
        return CommandError{ErrorCode::InvalidValue, "replacesEntryId must be another entry"};
    if (!isQueued(replacedId))
        return CommandError{ErrorCode::NotFound, "replacesEntryId is not in the queue"};
    if (isReplaced(replacedId))
        return CommandError{ErrorCode::InvalidValue, "replacesEntryId was already replaced by another entry"};
    return std::nullopt;
}

// An entry of a circle of replacements, or nothing. A command never makes one, because it only replaces what is already
// there, but a file may have it. Each entry must be replaced once at most, so the entries form lines and circles.
std::optional<Id> findReplacementCycle(const std::vector<QueueEntry> &queue)
{
    std::unordered_map<std::string_view, std::string_view> newerOf;
    for (const auto &entry : queue)
        if (entry.replacesEntryId)
            newerOf.emplace(*entry.replacesEntryId, entry.id);
    // Every line starts at an entry that replaces nothing. What no line reaches is in a circle.
    std::unordered_set<std::string_view> reached;
    for (const auto &entry : queue)
        if (!entry.replacesEntryId)
        {
            reached.insert(entry.id);
            for (auto newer = newerOf.find(entry.id); newer != newerOf.end(); newer = newerOf.find(newer->second))
                reached.insert(newer->second);
        }
    for (const auto &entry : queue)
        if (!reached.contains(entry.id))
            return entry.id;
    return std::nullopt;
}

struct QueuePlace
{
    juce::ValueTree entry;
    int index = -1;
    std::optional<CommandError> error;
};

// `field` is the one of the command that has the id.
QueuePlace findQueueEntry(const juce::ValueTree &root, const Id &id, const std::string &field)
{
    QueuePlace place;
    if (!isValidUuid(id))
        place.error = CommandError{ErrorCode::InvalidId, field + " must be a canonical lowercase UUID"};
    else if (place.entry = findChildById(root.getChildWithName(kQueue), id, &place.index); !place.entry.isValid())
        place.error = CommandError{ErrorCode::NotFound, field + " is not in the queue"};
    return place;
}

// Call it after the entry left. No entry may point to one that the queue does not have, neither in a choice (ADR 0013)
// nor as the one it replaces (ADR 0014). More than one song may have a choice for the same entry, because a choice
// waits while the two are apart.
void clearReferencesTo(const juce::ValueTree &root, juce::UndoManager *um, const Id &goneId,
                       std::vector<Id> &affectedIds)
{
    for (auto entry : root.getChildWithName(kQueue))
    {
        const bool losesChoice = readOptionalId(entry, kPreviousEntryId) == goneId,
                   losesReplaced = readOptionalId(entry, kReplacesEntryId) == goneId;
        if (losesChoice)
            writeChosenTransition(entry, std::nullopt, um);
        if (losesReplaced)
            entry.removeProperty(kReplacesEntryId, um);
        // An entry may point to two that leave together.
        if (auto id = toStdString(entry[kId]);
            (losesChoice || losesReplaced) && std::ranges::find(affectedIds, id) == affectedIds.end())
            affectedIds.push_back(std::move(id));
    }
}

// Without its clip, the song is no longer in the mix, so it leaves the queue too. Otherwise the Sala would put back
// what the person has just deleted. Takes the entries of the clips that `isLeaving` accepts, by id, in the same undo
// step, and adds them to `affectedIds`, with the ones that pointed to them.
template <class IsLeaving>
void removeQueueEntries(const juce::ValueTree &root, juce::UndoManager *um, IsLeaving isLeaving,
                        std::vector<Id> &affectedIds)
{
    auto queue = root.getChildWithName(kQueue);
    std::vector<Id> gone;
    for (int i = queue.getNumChildren(); --i >= 0;)
    {
        const auto entry = readQueueEntry(queue.getChild(i));
        if (!entry.clipId || !isLeaving(*entry.clipId))
            continue;
        queue.removeChild(i, um);
        affectedIds.push_back(entry.id);
        gone.push_back(entry.id);
    }
    for (const auto &id : gone)
        clearReferencesTo(root, um, id, affectedIds);
}

bool createsBusCycle(const juce::ValueTree &buses, const Id &sourceBusId, const Id &destinationId)
{
    if (destinationId == kMasterOutputId)
        return false;
    if (destinationId == sourceBusId)
        return true;

    std::unordered_set<std::string> visited;
    Id current = destinationId;
    while (current != kMasterOutputId)
    {
        if (current == sourceBusId)
            return true;
        if (!visited.insert(current).second)
            return true;
        const auto bus = findChildById(buses, current);
        if (!bus.isValid())
            return false;
        current = toStdString(bus[kOutput]);
    }
    return false;
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const AddTrackCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (auto err = validateNewUuid(root, cmd.id, "Track id"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (!isValidLabel(cmd.name))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                         "Track name must be non-empty valid UTF-8 and contain no NUL bytes");

    notifyMutate(beforeMutate);
    juce::ValueTree track(kTrack);
    track.setProperty(kId, toJuceString(cmd.id), nullptr);
    track.setProperty(kName, toJuceString(cmd.name), nullptr);
    track.setProperty(kVolumeDb, 0.0, nullptr);
    track.setProperty(kPan, 0.0, nullptr);
    track.setProperty(kMute, false, nullptr);
    track.setProperty(kSolo, false, nullptr);
    track.setProperty(kOutput, toJuceString(kMasterOutputId), nullptr);
    track.appendChild(juce::ValueTree(kEffects), nullptr);
    track.appendChild(juce::ValueTree(kClips), nullptr);
    track.appendChild(juce::ValueTree(kAutomation), nullptr);

    root.getChildWithName(kTracks).appendChild(track, um);
    return ExecutionOutcome::mutated({cmd.id});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RemoveTrackCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.trackId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "trackId must be a canonical lowercase UUID");

    auto tracks = root.getChildWithName(kTracks);
    int idx = -1;
    auto track = findChildById(tracks, cmd.trackId, &idx);
    if (!track.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track not found");

    notifyMutate(beforeMutate);
    std::vector<Id> affectedIds{cmd.trackId};
    const auto clips = track.getChildWithName(kClips);
    const auto isLeaving = [&](const Id &clipId) { return findChildById(clips, clipId).isValid(); };
    removeTransitions(root, um, isLeaving, affectedIds);
    removeQueueEntries(root, um, isLeaving, affectedIds);
    tracks.removeChild(idx, um);
    return ExecutionOutcome::mutated(std::move(affectedIds));
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RenameTrackCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.trackId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "trackId must be a canonical lowercase UUID");
    if (!isValidLabel(cmd.name))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                         "Track name must be non-empty valid UTF-8 and contain no NUL bytes");

    auto track = findChildById(root.getChildWithName(kTracks), cmd.trackId);
    if (!track.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track not found");

    if (toStdString(track[kName]) == cmd.name)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    track.setProperty(kName, toJuceString(cmd.name), um);
    return ExecutionOutcome::mutated({cmd.trackId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const ReorderTrackCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.trackId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "trackId must be a canonical lowercase UUID");

    auto tracks = root.getChildWithName(kTracks);
    int oldIndex = -1;
    auto track = findChildById(tracks, cmd.trackId, &oldIndex);
    if (!track.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track not found");

    const auto count = static_cast<std::size_t>(tracks.getNumChildren());
    if (cmd.newIndex >= count)
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "Track newIndex is out of range");

    const auto targetIndex = static_cast<int>(cmd.newIndex);
    if (targetIndex == oldIndex)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    tracks.moveChild(oldIndex, targetIndex, um);
    return ExecutionOutcome::mutated({toStdString(root[kId]), cmd.trackId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const ImportMediaCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (auto err = validateNewUuid(root, cmd.id, "Media id"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (!isValidLabel(cmd.path))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                         "Media path must be non-empty valid UTF-8 and contain no NUL bytes");
    if (containsNullByte(cmd.hash) || !isValidUtf8(cmd.hash))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                         "Media hash must be valid UTF-8 and contain no NUL bytes");
    if (!isValidUtf8Text(cmd.title) || !isValidUtf8Text(cmd.artist))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "Invalid media tags");
    if (cmd.durationSamples <= 0)
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "Media durationSamples must be positive");
    auto mediaList = root.getChildWithName(kMediaList);
    const auto durationOf = [&](const Id &mediaId) -> std::optional<std::int64_t> {
        if (mediaId == cmd.id)
            return cmd.durationSamples;
        const auto song = findChildById(mediaList, mediaId);
        return song.isValid() ? std::optional(toInt64(song[kDurationSamples])) : std::nullopt;
    };
    if (cmd.mashup)
        if (auto err = validateMashupRecipe(*cmd.mashup, durationOf))
            return ExecutionOutcome::failure(err->code, std::move(err->message));
    // A mashup may already name this song, which the project did not have until now.
    for (const auto &other : mediaList)
        if (const auto recipe = readMashup(other); recipe && validateMashupRecipe(*recipe, durationOf))
            return ExecutionOutcome::failure(ErrorCode::OutOfRange,
                                             "Media durationSamples does not reach the part that a mashup uses");

    notifyMutate(beforeMutate);
    mediaList.appendChild(
        createMediaTree({cmd.id, cmd.path, cmd.hash, cmd.durationSamples, cmd.title, cmd.artist, cmd.mashup}), um);
    return ExecutionOutcome::mutated({cmd.id});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetMediaMetadataCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.mediaId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "mediaId must be a canonical lowercase UUID");
    auto media = findChildById(root.getChildWithName(kMediaList), cmd.mediaId);
    if (!media.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Media not found");
    if (!isValidUtf8Text(cmd.title) || !isValidUtf8Text(cmd.artist))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "Invalid media tags");
    if (toStdString(media[kTitle]) == cmd.title && toStdString(media[kArtist]) == cmd.artist)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    media.setProperty(kTitle, toJuceString(cmd.title), um);
    media.setProperty(kArtist, toJuceString(cmd.artist), um);
    return ExecutionOutcome::mutated({cmd.mediaId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const CreateClipCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (auto err = validateNewUuid(root, cmd.id, "Clip id"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (!isValidUuid(cmd.trackId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "trackId must be a canonical lowercase UUID");
    if (!isValidUuid(cmd.mediaId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "mediaId must be a canonical lowercase UUID");
    if (!std::isfinite(cmd.startBeat) || cmd.startBeat < 0.0)
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "startBeat must be a finite non-negative number");

    auto track = findChildById(root.getChildWithName(kTracks), cmd.trackId);
    if (!track.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track not found");

    const auto media = findChildById(root.getChildWithName(kMediaList), cmd.mediaId);
    if (!media.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Media not found");

    const auto mediaDuration = toInt64(media[kDurationSamples]);
    ErrorCode code = ErrorCode::InvalidValue;
    std::string msg;
    if (!validateClipSampleRange(cmd.sourceOffsetSamples, cmd.lengthSamples, mediaDuration, code, msg))
        return ExecutionOutcome::failure(code, std::move(msg));

    if (auto err = validateClipSpeed(cmd.speed))
        return ExecutionOutcome::failure(err->code, std::move(err->message));

    const auto sampleRate = static_cast<int>(root[kSampleRate]);
    const auto bpm = static_cast<double>(root[kBpm]);
    const auto speed = quantizeDouble(cmd.speed);
    const auto heard = heardRange(cmd.sourceOffsetSamples, cmd.lengthSamples, speed);
    if (!validateClipFades(cmd.fadeInBeats, cmd.fadeOutBeats, heard, speed, sampleRate, bpm, code, msg))
        return ExecutionOutcome::failure(code, std::move(msg));

    notifyMutate(beforeMutate);
    juce::ValueTree clip(kClip);
    clip.setProperty(kId, toJuceString(cmd.id), nullptr);
    clip.setProperty(kMediaId, toJuceString(cmd.mediaId), nullptr);
    clip.setProperty(kStartBeat, quantizeDouble(cmd.startBeat), nullptr);
    clip.setProperty(kLengthSamples, static_cast<juce::int64>(cmd.lengthSamples), nullptr);
    clip.setProperty(kSourceOffsetSamples, static_cast<juce::int64>(cmd.sourceOffsetSamples), nullptr);
    clip.setProperty(kFadeInBeats, quantizeDouble(cmd.fadeInBeats), nullptr);
    clip.setProperty(kFadeOutBeats, quantizeDouble(cmd.fadeOutBeats), nullptr);
    clip.setProperty(kSpeed, speed, nullptr);
    clip.setProperty(kPitchSemitones, 0, nullptr);

    track.getChildWithName(kClips).appendChild(clip, um);
    return ExecutionOutcome::mutated({cmd.trackId, cmd.id});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const MoveClipCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");
    if (!isValidUuid(cmd.targetTrackId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetTrackId must be a canonical lowercase UUID");
    if (!std::isfinite(cmd.startBeat) || cmd.startBeat < 0.0)
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "startBeat must be a finite non-negative number");

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    auto targetTrack = findChildById(root.getChildWithName(kTracks), cmd.targetTrackId);
    if (!targetTrack.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Target track not found");

    const auto sourceTrackId = toStdString(loc.track[kId]);
    const auto normalizedStart = quantizeDouble(cmd.startBeat);
    const auto currentStart = quantizeDouble(static_cast<double>(loc.clip[kStartBeat]));

    if (sourceTrackId == cmd.targetTrackId)
    {
        if (currentStart == normalizedStart)
            return ExecutionOutcome::noOp();
        notifyMutate(beforeMutate);
        loc.clip.setProperty(kStartBeat, normalizedStart, um);
        return ExecutionOutcome::mutated({sourceTrackId, cmd.clipId});
    }

    notifyMutate(beforeMutate);
    auto movedClip = loc.clip;
    loc.clips.removeChild(loc.index, um);
    movedClip.setProperty(kStartBeat, normalizedStart, um);
    targetTrack.getChildWithName(kClips).appendChild(movedClip, um);

    return ExecutionOutcome::mutated({sourceTrackId, cmd.targetTrackId, cmd.clipId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SplitClipCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");
    if (auto err = validateNewUuid(root, cmd.rightClipId, "rightClipId"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (!std::isfinite(cmd.splitBeat))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "splitBeat must be a finite number");

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    const auto clip = readClip(loc.clip);
    const auto clipStart = clip.startBeat;
    const auto heard = heardRange(clip);

    if (cmd.splitBeat <= clipStart)
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "splitBeat must be strictly inside the clip");

    const auto sampleRate = static_cast<int>(root[kSampleRate]);
    const auto bpm = static_cast<double>(root[kBpm]);
    const long double deltaBeats = static_cast<long double>(cmd.splitBeat) - static_cast<long double>(clipStart);
    const long double deltaSamplesLong =
        deltaBeats * (60.0L / static_cast<long double>(bpm)) * static_cast<long double>(sampleRate);
    if (!std::isfinite(deltaSamplesLong))
        return ExecutionOutcome::failure(ErrorCode::Overflow, "Split position overflows sample calculation");

    const long double rounded = std::round(deltaSamplesLong);
    if (rounded < 1.0L || rounded >= static_cast<long double>(heard.length()))
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "splitBeat must be strictly inside the clip");

    // The cut is an edge of both parts, so it has to be a whole sample of the original. A slower clip has more samples
    // as heard than in the original, so the nearest one to a cut close to an end may be that end.
    const auto rightOffset = sourceSample(heard.start + static_cast<std::int64_t>(rounded), clip.speed);
    const auto leftLength = rightOffset - clip.sourceOffsetSamples;
    const auto heardCut = heardSample(rightOffset, clip.speed);
    if (leftLength < 1 || leftLength >= clip.lengthSamples)
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "splitBeat must be strictly inside the clip");

    const auto splitBeats = samplesToBeats(heardCut - heard.start, sampleRate, bpm);
    if (!splitBeats.has_value())
        return ExecutionOutcome::failure(ErrorCode::Overflow, "Split position overflows beat calculation");
    double rightStartBeat = quantizeDouble(clipStart + *splitBeats);
    // A clip may start halfway between two samples. The grid of the model could then round the right part to the
    // sample before or after the end of the left one, so it starts on that sample instead.
    const auto rightStart =
        startSample(clipStart, sampleRate, bpm) + static_cast<double>(heardCut) - static_cast<double>(heard.start);
    if (startSample(rightStartBeat, sampleRate, bpm) != rightStart)
        rightStartBeat = quantizeDouble(rightStart * bpm / (60.0 * sampleRate));
    if (!std::isfinite(rightStartBeat))
        return ExecutionOutcome::failure(ErrorCode::Overflow, "Split position overflows beat calculation");

    notifyMutate(beforeMutate);
    // The right clip keeps everything that is not about the cut, such as the speed.
    auto rightClip = loc.clip.createCopy();
    rightClip.setProperty(kId, toJuceString(cmd.rightClipId), nullptr);
    rightClip.setProperty(kStartBeat, rightStartBeat, nullptr);
    rightClip.setProperty(kLengthSamples, static_cast<juce::int64>(clip.lengthSamples - leftLength), nullptr);
    rightClip.setProperty(kSourceOffsetSamples, static_cast<juce::int64>(rightOffset), nullptr);
    rightClip.setProperty(kFadeInBeats, 0.0, nullptr);

    std::vector<Id> affectedIds{toStdString(loc.track[kId]), cmd.clipId, cmd.rightClipId};
    divideTransitions(root, um, clip, rightStart, cmd.rightClipId, affectedIds);

    // Update left clip in place and insert the right one immediately after it.
    loc.clip.setProperty(kLengthSamples, static_cast<juce::int64>(leftLength), um);
    loc.clip.setProperty(kFadeOutBeats, 0.0, um);
    loc.clips.addChild(rightClip, loc.index + 1, um);

    return ExecutionOutcome::mutated(std::move(affectedIds));
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const TrimClipCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");
    if (!std::isfinite(cmd.startBeat) || cmd.startBeat < 0.0)
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "startBeat must be a finite non-negative number");

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    const auto mediaId = toStdString(loc.clip[kMediaId]);
    const auto media = findChildById(root.getChildWithName(kMediaList), mediaId);
    if (!media.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip media not found");

    const auto mediaDuration = toInt64(media[kDurationSamples]);
    ErrorCode code = ErrorCode::InvalidValue;
    std::string msg;
    if (!validateClipSampleRange(cmd.sourceOffsetSamples, cmd.lengthSamples, mediaDuration, code, msg))
        return ExecutionOutcome::failure(code, std::move(msg));

    const auto normalizedStart = quantizeDouble(cmd.startBeat);
    const auto currentStart = quantizeDouble(static_cast<double>(loc.clip[kStartBeat]));
    const auto currentOffset = toInt64(loc.clip[kSourceOffsetSamples]);
    const auto currentLength = toInt64(loc.clip[kLengthSamples]);

    if (currentStart == normalizedStart && currentOffset == cmd.sourceOffsetSamples &&
        currentLength == cmd.lengthSamples)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    loc.clip.setProperty(kStartBeat, normalizedStart, um);
    loc.clip.setProperty(kSourceOffsetSamples, static_cast<juce::int64>(cmd.sourceOffsetSamples), um);
    loc.clip.setProperty(kLengthSamples, static_cast<juce::int64>(cmd.lengthSamples), um);

    return ExecutionOutcome::mutated({toStdString(loc.track[kId]), cmd.clipId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const DuplicateClipCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");
    if (auto err = validateNewUuid(root, cmd.newClipId, "newClipId"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (!std::isfinite(cmd.startBeat) || cmd.startBeat < 0.0)
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "startBeat must be a finite non-negative number");

    const auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    juce::ValueTree targetTrack = loc.track;
    if (cmd.targetTrackId.has_value())
    {
        if (!isValidUuid(*cmd.targetTrackId))
            return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetTrackId must be a canonical lowercase UUID");
        targetTrack = findChildById(root.getChildWithName(kTracks), *cmd.targetTrackId);
        if (!targetTrack.isValid())
            return ExecutionOutcome::failure(ErrorCode::NotFound, "Target track not found");
    }

    notifyMutate(beforeMutate);
    auto copy = loc.clip.createCopy();
    copy.setProperty(kId, toJuceString(cmd.newClipId), nullptr);
    copy.setProperty(kStartBeat, quantizeDouble(cmd.startBeat), nullptr);
    targetTrack.getChildWithName(kClips).appendChild(copy, um);

    return ExecutionOutcome::mutated({toStdString(targetTrack[kId]), cmd.newClipId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const DeleteClipCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    notifyMutate(beforeMutate);
    const auto trackId = toStdString(loc.track[kId]);
    std::vector<Id> affectedIds{trackId, cmd.clipId};
    const auto isLeaving = [&](const Id &clipId) { return clipId == cmd.clipId; };
    removeTransitions(root, um, isLeaving, affectedIds);
    removeQueueEntries(root, um, isLeaving, affectedIds);
    loc.clips.removeChild(loc.index, um);
    return ExecutionOutcome::mutated(std::move(affectedIds));
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetClipFadesCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    const auto clip = readClip(loc.clip);
    const auto sampleRate = static_cast<int>(root[kSampleRate]);
    const auto bpm = static_cast<double>(root[kBpm]);
    ErrorCode code = ErrorCode::InvalidValue;
    std::string msg;
    if (!validateClipFades(cmd.fadeInBeats, cmd.fadeOutBeats, heardRange(clip), clip.speed, sampleRate, bpm, code, msg))
        return ExecutionOutcome::failure(code, std::move(msg));

    const auto normIn = quantizeDouble(cmd.fadeInBeats);
    const auto normOut = quantizeDouble(cmd.fadeOutBeats);
    if (clip.fadeInBeats == normIn && clip.fadeOutBeats == normOut)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    loc.clip.setProperty(kFadeInBeats, normIn, um);
    loc.clip.setProperty(kFadeOutBeats, normOut, um);
    return ExecutionOutcome::mutated({toStdString(loc.track[kId]), cmd.clipId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetClipSpeedCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");
    if (auto err = validateClipSpeed(cmd.speed))
        return ExecutionOutcome::failure(err->code, std::move(err->message));

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    const auto speed = quantizeDouble(cmd.speed);
    if (readClip(loc.clip).speed == speed)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    loc.clip.setProperty(kSpeed, speed, um);
    return ExecutionOutcome::mutated({toStdString(loc.track[kId]), cmd.clipId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetClipPitchCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");
    if (auto err = validateClipPitch(cmd.pitchSemitones))
        return ExecutionOutcome::failure(err->code, std::move(err->message));

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    if (readClip(loc.clip).pitchSemitones == cmd.pitchSemitones)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    loc.clip.setProperty(kPitchSemitones, cmd.pitchSemitones, um);
    return ExecutionOutcome::mutated({toStdString(loc.track[kId]), cmd.clipId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetClipStemLevelsCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.clipId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "clipId must be a canonical lowercase UUID");

    auto loc = findClip(root, cmd.clipId);
    if (!loc.clip.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip not found");

    const auto mediaId = toStdString(loc.clip[kMediaId]);
    const auto media = findChildById(root.getChildWithName(kMediaList), mediaId);
    if (!media.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Clip media not found");

    if (auto err = validateClipStemLevels(cmd.stemLevels, toInt64(media[kDurationSamples])))
        return ExecutionOutcome::failure(err->code, std::move(err->message));

    auto normalized = normalizeStemLevels(cmd.stemLevels);
    if (readStemLevels(loc.clip) == normalized)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    if (normalized.empty())
        loc.clip.removeProperty(kStemLevels, um);
    else
        loc.clip.setProperty(kStemLevels, toStemLevelsVar(std::move(normalized)), um);
    return ExecutionOutcome::mutated({toStdString(loc.track[kId]), cmd.clipId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetVolumeCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.targetId != kMasterOutputId && !isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a UUID or 'master'");
    if (!isFiniteInRange(cmd.volumeDb, kMinVolumeDb, kMaxVolumeDb))
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "volumeDb must be finite and within [-120, 12]");

    auto target = findEffectsOwner(root, cmd.targetId);
    if (!target.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Volume target not found");

    const auto normVol = quantizeDouble(cmd.volumeDb);
    if (quantizeDouble(static_cast<double>(target[kVolumeDb])) == normVol)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    target.setProperty(kVolumeDb, normVol, um);
    return ExecutionOutcome::mutated({cmd.targetId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetPanCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.targetId == kMasterOutputId)
        return ExecutionOutcome::failure(ErrorCode::InvalidTarget, "Master channel does not support pan");
    if (!isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a canonical lowercase UUID");
    if (!isFiniteInRange(cmd.pan, kMinPan, kMaxPan))
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "pan must be finite and within [-1, 1]");

    auto channel = findMixerChannel(root, cmd.targetId);
    if (!channel.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track or bus not found");

    const auto normPan = quantizeDouble(cmd.pan);
    if (quantizeDouble(static_cast<double>(channel[kPan])) == normPan)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    channel.setProperty(kPan, normPan, um);
    return ExecutionOutcome::mutated({cmd.targetId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetMuteCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.targetId == kMasterOutputId)
        return ExecutionOutcome::failure(ErrorCode::InvalidTarget, "Master channel does not support mute");
    if (!isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a canonical lowercase UUID");

    auto channel = findMixerChannel(root, cmd.targetId);
    if (!channel.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track or bus not found");

    if (static_cast<bool>(channel[kMute]) == cmd.mute)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    channel.setProperty(kMute, cmd.mute, um);
    return ExecutionOutcome::mutated({cmd.targetId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetSoloCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.targetId == kMasterOutputId)
        return ExecutionOutcome::failure(ErrorCode::InvalidTarget, "Master channel does not support solo");
    if (!isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a canonical lowercase UUID");

    auto channel = findMixerChannel(root, cmd.targetId);
    if (!channel.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track or bus not found");

    if (static_cast<bool>(channel[kSolo]) == cmd.solo)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    channel.setProperty(kSolo, cmd.solo, um);
    return ExecutionOutcome::mutated({cmd.targetId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const AddBusCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (auto err = validateNewUuid(root, cmd.id, "Bus id"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (!isValidLabel(cmd.name))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                         "Bus name must be non-empty valid UTF-8 and contain no NUL bytes");

    notifyMutate(beforeMutate);
    juce::ValueTree bus(kBus);
    bus.setProperty(kId, toJuceString(cmd.id), nullptr);
    bus.setProperty(kName, toJuceString(cmd.name), nullptr);
    bus.setProperty(kVolumeDb, 0.0, nullptr);
    bus.setProperty(kPan, 0.0, nullptr);
    bus.setProperty(kMute, false, nullptr);
    bus.setProperty(kSolo, false, nullptr);
    bus.setProperty(kOutput, toJuceString(kMasterOutputId), nullptr);
    bus.appendChild(juce::ValueTree(kEffects), nullptr);

    root.getChildWithName(kBuses).appendChild(bus, um);
    return ExecutionOutcome::mutated({cmd.id});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RemoveBusCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.busId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "busId must be a canonical lowercase UUID");

    auto buses = root.getChildWithName(kBuses);
    int idx = -1;
    auto bus = findChildById(buses, cmd.busId, &idx);
    if (!bus.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Bus not found");

    notifyMutate(beforeMutate);
    const auto busIdJuce = toJuceString(cmd.busId);
    const auto masterJuce = toJuceString(kMasterOutputId);
    std::vector<Id> affected{cmd.busId};

    // Re-route any tracks or buses feeding the removed bus back to master.
    auto tracks = root.getChildWithName(kTracks);
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        auto track = tracks.getChild(i);
        if (track[kOutput].toString() == busIdJuce)
        {
            track.setProperty(kOutput, masterJuce, um);
            appendUniqueId(affected, toStdString(track[kId]));
        }
    }
    for (int i = 0; i < buses.getNumChildren(); ++i)
    {
        if (i == idx)
            continue;
        auto otherBus = buses.getChild(i);
        if (otherBus[kOutput].toString() == busIdJuce)
        {
            otherBus.setProperty(kOutput, masterJuce, um);
            appendUniqueId(affected, toStdString(otherBus[kId]));
        }
    }

    buses.removeChild(idx, um);
    return ExecutionOutcome::mutated(std::move(affected));
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RouteTrackCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.trackId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "trackId must be a canonical lowercase UUID");
    if (cmd.outputId != kMasterOutputId && !isValidUuid(cmd.outputId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "outputId must be a bus UUID or 'master'");

    auto track = findChildById(root.getChildWithName(kTracks), cmd.trackId);
    if (!track.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Track not found");

    if (cmd.outputId != kMasterOutputId && !findChildById(root.getChildWithName(kBuses), cmd.outputId).isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Output bus not found");

    if (toStdString(track[kOutput]) == cmd.outputId)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    track.setProperty(kOutput, toJuceString(cmd.outputId), um);
    return ExecutionOutcome::mutated({cmd.trackId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RouteBusCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.busId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "busId must be a canonical lowercase UUID");
    if (cmd.outputId != kMasterOutputId && !isValidUuid(cmd.outputId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "outputId must be a bus UUID or 'master'");

    const auto buses = root.getChildWithName(kBuses);
    auto bus = findChildById(buses, cmd.busId);
    if (!bus.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Bus not found");

    if (cmd.outputId != kMasterOutputId && !findChildById(buses, cmd.outputId).isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Output bus not found");

    if (createsBusCycle(buses, cmd.busId, cmd.outputId))
        return ExecutionOutcome::failure(ErrorCode::CircularRoute, "Bus routing would create a cycle");

    if (toStdString(bus[kOutput]) == cmd.outputId)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    bus.setProperty(kOutput, toJuceString(cmd.outputId), um);
    return ExecutionOutcome::mutated({cmd.busId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const AddEffectCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (auto err = validateNewUuid(root, cmd.id, "Effect id"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (cmd.targetId != kMasterOutputId && !isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a UUID or 'master'");

    const auto *spec = findEffectType(cmd.type);
    if (spec == nullptr)
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "Unknown effect type: " + cmd.type);

    auto owner = findEffectsOwner(root, cmd.targetId);
    if (!owner.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Effect target not found");

    // Start from defaults and validate overrides.
    std::map<std::string, double> resolvedParams;
    for (const auto &param : spec->params)
        resolvedParams.emplace(std::string(param.name), quantizeDouble(param.defaultValue));

    for (const auto &[name, value] : cmd.params)
    {
        const auto *paramSpec = findEffectParam(*spec, name);
        if (paramSpec == nullptr)
            return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                             "Unknown parameter '" + name + "' for effect '" + cmd.type + "'");
        if (!isFiniteInRange(value, paramSpec->minValue, paramSpec->maxValue))
            return ExecutionOutcome::failure(ErrorCode::OutOfRange, "Parameter '" + name + "' is out of range");
        resolvedParams[name] = quantizeDouble(value);
    }

    notifyMutate(beforeMutate);
    juce::ValueTree fx(kEffect);
    fx.setProperty(kId, toJuceString(cmd.id), nullptr);
    fx.setProperty(kType, toJuceString(cmd.type), nullptr);
    juce::ValueTree paramsTree(kParams);
    for (const auto &[name, value] : resolvedParams)
    {
        juce::ValueTree p(kParam);
        p.setProperty(kName, toJuceString(name), nullptr);
        p.setProperty(kValue, value, nullptr);
        paramsTree.appendChild(p, nullptr);
    }
    fx.appendChild(paramsTree, nullptr);

    owner.getChildWithName(kEffects).appendChild(fx, um);
    return ExecutionOutcome::mutated({cmd.targetId, cmd.id});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RemoveEffectCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.targetId != kMasterOutputId && !isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a UUID or 'master'");
    if (!isValidUuid(cmd.effectId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "effectId must be a canonical lowercase UUID");

    auto owner = findEffectsOwner(root, cmd.targetId);
    if (!owner.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Effect target not found");

    auto effects = owner.getChildWithName(kEffects);
    int idx = -1;
    if (!findChildById(effects, cmd.effectId, &idx).isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Effect not found on target");

    notifyMutate(beforeMutate);
    effects.removeChild(idx, um);
    // Without the effect, its curves would point at nothing and the project would not open again.
    for (const auto &curve : owner.getChildWithName(kAutomation))
        if (toStdString(curve[kParamName]).starts_with(cmd.effectId + "."))
            clearCurve(curve, um);
    return ExecutionOutcome::mutated({cmd.targetId, cmd.effectId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const ReorderEffectCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.targetId != kMasterOutputId && !isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a UUID or 'master'");
    if (!isValidUuid(cmd.effectId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "effectId must be a canonical lowercase UUID");

    auto owner = findEffectsOwner(root, cmd.targetId);
    if (!owner.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Effect target not found");

    auto effects = owner.getChildWithName(kEffects);
    int oldIndex = -1;
    if (!findChildById(effects, cmd.effectId, &oldIndex).isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Effect not found on target");

    const auto count = static_cast<std::size_t>(effects.getNumChildren());
    if (cmd.newIndex >= count)
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "Effect newIndex is out of range");

    const auto targetIndex = static_cast<int>(cmd.newIndex);
    if (targetIndex == oldIndex)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    effects.moveChild(oldIndex, targetIndex, um);
    return ExecutionOutcome::mutated({cmd.targetId, cmd.effectId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetEffectParamsCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.targetId != kMasterOutputId && !isValidUuid(cmd.targetId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "targetId must be a UUID or 'master'");
    if (!isValidUuid(cmd.effectId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "effectId must be a canonical lowercase UUID");
    if (cmd.params.empty())
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "params must contain at least one parameter");

    auto owner = findEffectsOwner(root, cmd.targetId);
    if (!owner.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Effect target not found");

    auto fx = findChildById(owner.getChildWithName(kEffects), cmd.effectId);
    if (!fx.isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "Effect not found on target");

    const auto fxType = toStdString(fx[kType]);
    const auto *spec = findEffectType(fxType);
    if (spec == nullptr)
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "Unknown effect type stored on effect: " + fxType);

    for (const auto &[name, value] : cmd.params)
    {
        const auto *paramSpec = findEffectParam(*spec, name);
        if (paramSpec == nullptr)
            return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                             "Unknown parameter '" + name + "' for effect '" + fxType + "'");
        if (!isFiniteInRange(value, paramSpec->minValue, paramSpec->maxValue))
            return ExecutionOutcome::failure(ErrorCode::OutOfRange, "Parameter '" + name + "' is out of range");
    }

    auto paramsTree = fx.getChildWithName(kParams);
    bool willChange = false;
    for (const auto &[name, value] : cmd.params)
    {
        const auto normValue = quantizeDouble(value);
        const auto nameJuce = toJuceString(name);
        bool found = false;
        for (int i = 0; i < paramsTree.getNumChildren(); ++i)
        {
            const auto paramTree = paramsTree.getChild(i);
            if (paramTree[kName].toString() == nameJuce)
            {
                found = true;
                if (quantizeDouble(static_cast<double>(paramTree[kValue])) != normValue)
                    willChange = true;
                break;
            }
        }
        if (!found)
            willChange = true;
    }

    if (!willChange)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    for (const auto &[name, value] : cmd.params)
    {
        const auto normValue = quantizeDouble(value);
        const auto nameJuce = toJuceString(name);
        juce::ValueTree paramTree;
        for (int i = 0; i < paramsTree.getNumChildren(); ++i)
        {
            if (paramsTree.getChild(i)[kName].toString() == nameJuce)
            {
                paramTree = paramsTree.getChild(i);
                break;
            }
        }
        if (paramTree.isValid())
        {
            if (quantizeDouble(static_cast<double>(paramTree[kValue])) != normValue)
                paramTree.setProperty(kValue, normValue, um);
        }
        else
        {
            juce::ValueTree newParam(kParam);
            newParam.setProperty(kName, nameJuce, nullptr);
            newParam.setProperty(kValue, normValue, nullptr);
            paramsTree.appendChild(newParam, um);
        }
    }

    return ExecutionOutcome::mutated({cmd.targetId, cmd.effectId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const AddAutomationPointsCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto target = findAutomation(root, cmd.targetId, cmd.param);
    if (target.error)
        return ExecutionOutcome::failure(target.error->code, std::move(target.error->message));
    if (cmd.points.empty())
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "points must contain at least one point");

    auto points = cmd.points;
    for (auto &point : points)
    {
        if (auto err = validateAutomationPoint(point, target.range))
            return ExecutionOutcome::failure(err->code, std::move(err->message));
        point = {quantizeDouble(point.beat), quantizeDouble(point.value)};
    }
    std::sort(points.begin(), points.end(),
              [](const AutomationPoint &a, const AutomationPoint &b) { return a.beat < b.beat; });
    // Two values for one beat may be an attempt at a jump. Keeping one would silently drop the other.
    if (std::adjacent_find(points.begin(), points.end(), [](const AutomationPoint &a, const AutomationPoint &b) {
            return a.beat == b.beat;
        }) != points.end())
        return ExecutionOutcome::failure(ErrorCode::InvalidValue, "points must not repeat a beat");

    AutomationChanges changes;
    for (const auto &point : points)
    {
        const auto current = target.curve.isValid() ? valueAt(readPoints(target.curve), point.beat) : std::nullopt;
        if (current != point.value)
            changes.emplace_hint(changes.end(), point.beat, AutomationChange{current, point.value});
    }
    if (changes.empty())
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    if (!target.curve.isValid())
    {
        // An empty curve does not exist for readers, so only its points need to be undoable.
        target.curve = createCurveTree(cmd.param, {});
        target.curves.appendChild(target.curve, nullptr);
    }
    editCurve(target.curve, std::move(changes), um);
    return ExecutionOutcome::mutated({cmd.targetId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const ClearAutomationCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto target = findAutomation(root, cmd.targetId, cmd.param);
    if (target.error)
        return ExecutionOutcome::failure(target.error->code, std::move(target.error->message));
    if (!target.curve.isValid() || readPoints(target.curve).empty())
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    clearCurve(target.curve, um);
    return ExecutionOutcome::mutated({cmd.targetId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetTransitionInfoCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto transitions = root.getChildWithName(kTransitions);
    auto tree = findChildById(transitions, cmd.id);
    if (!tree.isValid())
    {
        if (auto err = validateNewUuid(root, cmd.id, "id"))
            return ExecutionOutcome::failure(err->code, std::move(err->message));
    }
    const Transition transition{cmd.id, cmd.type, cmd.fromClipId, cmd.toClipId, quantizeDouble(cmd.lengthBeats)};
    const auto isTaken = [&](const juce::Identifier &side) {
        return [&](const Id &clipId) {
            const auto other = transitions.getChildWithProperty(side, toJuceString(clipId));
            return other.isValid() && other != tree;
        };
    };
    if (auto err = validateTransition(
            transition, [&](const Id &clipId) { return findClip(root, clipId).clip.isValid(); }, isTaken(kFromClipId),
            isTaken(kToClipId)))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (tree.isValid() && readTransition(tree) == transition)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    if (tree.isValid())
        writeTransition(tree, transition, um);
    else
    {
        tree = juce::ValueTree(kTransition);
        writeTransition(tree, transition, nullptr);
        transitions.appendChild(tree, um);
    }
    return ExecutionOutcome::mutated({cmd.id});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RemoveTransitionInfoCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isValidUuid(cmd.transitionId))
        return ExecutionOutcome::failure(ErrorCode::InvalidId, "transitionId must be a canonical lowercase UUID");
    auto transitions = root.getChildWithName(kTransitions);
    int index = -1;
    if (!findChildById(transitions, cmd.transitionId, &index).isValid())
        return ExecutionOutcome::failure(ErrorCode::NotFound, "transitionId was not found");

    notifyMutate(beforeMutate);
    transitions.removeChild(index, um);
    return ExecutionOutcome::mutated({cmd.transitionId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const AddToQueueCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (auto err = validateNewUuid(root, cmd.id, "id"))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    if (auto err = validateFileName(cmd.fileName))
        return ExecutionOutcome::failure(err->code, std::move(err->message));
    auto queue = root.getChildWithName(kQueue);
    if (cmd.replacesEntryId)
        if (auto err = validateReplacement(
                cmd.id, *cmd.replacesEntryId, [&](const Id &id) { return findChildById(queue, id).isValid(); },
                [&](const Id &id) { return queue.getChildWithProperty(kReplacesEntryId, toJuceString(id)).isValid(); }))
            return ExecutionOutcome::failure(err->code, std::move(err->message));

    QueueEntry entry{cmd.id, cmd.fileName};
    entry.replacesEntryId = cmd.replacesEntryId;
    notifyMutate(beforeMutate);
    queue.appendChild(createQueueEntryTree(entry), um);
    return ExecutionOutcome::mutated({cmd.id});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const MoveInQueueCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto [entry, from, error] = findQueueEntry(root, cmd.entryId, "entryId");
    if (error)
        return ExecutionOutcome::failure(error->code, std::move(error->message));
    int to = 0;
    if (cmd.afterId)
    {
        auto after = findQueueEntry(root, *cmd.afterId, "afterId");
        if (after.error)
            return ExecutionOutcome::failure(after.error->code, std::move(after.error->message));
        if (after.index == from)
            return ExecutionOutcome::failure(ErrorCode::InvalidValue, "afterId must be another entry");
        // The ones after the entry move back when it leaves its place.
        to = after.index < from ? after.index + 1 : after.index;
    }
    if (to == from && static_cast<bool>(entry[kFixed]) == cmd.fixed)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    root.getChildWithName(kQueue).moveChild(from, to, um);
    entry.setProperty(kFixed, cmd.fixed, um);
    return ExecutionOutcome::mutated({cmd.entryId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const RemoveFromQueueCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto place = findQueueEntry(root, cmd.entryId, "entryId");
    if (place.error)
        return ExecutionOutcome::failure(place.error->code, std::move(place.error->message));

    notifyMutate(beforeMutate);
    root.getChildWithName(kQueue).removeChild(place.index, um);
    std::vector<Id> affectedIds{cmd.entryId};
    clearReferencesTo(root, um, cmd.entryId, affectedIds);
    return ExecutionOutcome::mutated(std::move(affectedIds));
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const LinkQueueEntryCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto place = findQueueEntry(root, cmd.entryId, "entryId");
    if (!place.error)
        place.error = validateQueueLink(
            cmd.mediaId, cmd.clipId,
            [&](const Id &mediaId) { return findChildById(root.getChildWithName(kMediaList), mediaId).isValid(); },
            [&](const Id &clipId) { return readOptionalId(findClip(root, clipId).clip, kMediaId); },
            [&](const Id &clipId) {
                const auto other = root.getChildWithName(kQueue).getChildWithProperty(kClipId, toJuceString(clipId));
                return other.isValid() && other != place.entry;
            });
    if (place.error)
        return ExecutionOutcome::failure(place.error->code, std::move(place.error->message));
    if (readOptionalId(place.entry, kMediaId) == cmd.mediaId && readOptionalId(place.entry, kClipId) == cmd.clipId)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    writeOptionalId(place.entry, kMediaId, cmd.mediaId, um);
    writeOptionalId(place.entry, kClipId, cmd.clipId, um);
    return ExecutionOutcome::mutated({cmd.entryId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetQueueShuffleCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (static_cast<bool>(root[kQueueShuffle]) == cmd.enabled)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    root.setProperty(kQueueShuffle, cmd.enabled, um);
    return ExecutionOutcome::mutated({toStdString(root[kId])});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetQueueFixedCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto [entry, index, error] = findQueueEntry(root, cmd.entryId, "entryId");
    if (error)
        return ExecutionOutcome::failure(error->code, std::move(error->message));
    if (static_cast<bool>(entry[kFixed]) == cmd.fixed)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    entry.setProperty(kFixed, cmd.fixed, um);
    return ExecutionOutcome::mutated({cmd.entryId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetChosenTransitionCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    auto place = findQueueEntry(root, cmd.entryId, "entryId");
    auto choice = cmd.chosenTransition;
    if (!place.error && choice)
    {
        choice->beats = quantizeDouble(choice->beats);
        const auto queue = root.getChildWithName(kQueue);
        place.error = validateChosenTransition(cmd.entryId, *choice,
                                               [&](const Id &id) { return findChildById(queue, id).isValid(); });
        // Without an entry before, the id read here is empty.
        if (!place.error && toStdString(queue.getChild(place.index - 1)[kId]) != choice->previousEntryId)
            place.error = CommandError{ErrorCode::InvalidValue,
                                       "chosenTransition needs the entry right before this one in previousEntryId"};
    }
    if (place.error)
        return ExecutionOutcome::failure(place.error->code, std::move(place.error->message));
    if (readChosenTransition(place.entry) == choice)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    writeChosenTransition(place.entry, choice, um);
    return ExecutionOutcome::mutated({cmd.entryId});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetProjectTempoCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (!isFiniteInRange(cmd.bpm, kMinBpm, kMaxBpm))
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "bpm must be finite and within [20, 300]");

    const auto normBpm = quantizeDouble(cmd.bpm);
    if (quantizeDouble(static_cast<double>(root[kBpm])) == normBpm)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    root.setProperty(kBpm, normBpm, um);
    return ExecutionOutcome::mutated({toStdString(root[kId])});
}

ExecutionOutcome execute(juce::ValueTree &root, juce::UndoManager *um, const SetTimeSignatureCommand &cmd,
                         const BeforeMutate &beforeMutate)
{
    if (cmd.numerator < kMinTimeSignatureNumerator || cmd.numerator > kMaxTimeSignatureNumerator)
        return ExecutionOutcome::failure(ErrorCode::OutOfRange, "Time signature numerator must be within [1, 32]");
    if (!isValidTimeSignatureDenominator(cmd.denominator))
        return ExecutionOutcome::failure(ErrorCode::InvalidValue,
                                         "Time signature denominator must be a power of 2 in [1, 32]");

    if (static_cast<int>(root[kTimeSigNumerator]) == cmd.numerator &&
        static_cast<int>(root[kTimeSigDenominator]) == cmd.denominator)
        return ExecutionOutcome::noOp();

    notifyMutate(beforeMutate);
    root.setProperty(kTimeSigNumerator, cmd.numerator, um);
    root.setProperty(kTimeSigDenominator, cmd.denominator, um);
    return ExecutionOutcome::mutated({toStdString(root[kId])});
}
} // namespace

bool isValidUtf8Text(std::string_view text)
{
    return !containsNullByte(text) && isValidUtf8(text);
}

std::optional<CommandError> validateProjectInit(const ProjectInit &init)
{
    if (!isValidUuid(init.id))
        return CommandError{ErrorCode::InvalidId, "Project id must be a canonical lowercase UUID"};
    if (!isValidLabel(init.name))
        return CommandError{ErrorCode::InvalidValue,
                            "Project name must be non-empty valid UTF-8 and contain no NUL bytes"};
    if (init.sampleRate < kMinSampleRate || init.sampleRate > kMaxSampleRate)
        return CommandError{ErrorCode::OutOfRange, "sampleRate must be within [8000, 384000]"};
    if (!isFiniteInRange(init.bpm, kMinBpm, kMaxBpm))
        return CommandError{ErrorCode::OutOfRange, "bpm must be finite and within [20, 300]"};
    if (init.timeSignature.numerator < kMinTimeSignatureNumerator ||
        init.timeSignature.numerator > kMaxTimeSignatureNumerator)
        return CommandError{ErrorCode::OutOfRange, "Time signature numerator must be within [1, 32]"};
    if (!isValidTimeSignatureDenominator(init.timeSignature.denominator))
        return CommandError{ErrorCode::InvalidValue, "Time signature denominator must be a power of 2 in [1, 32]"};
    return std::nullopt;
}

std::optional<CommandError> validateProjectSnapshot(const ProjectSnapshot &snapshot)
{
    if (snapshot.formatVersion != deejai::kFormatVersion)
        return CommandError{ErrorCode::InvalidValue, "Unsupported snapshot formatVersion"};

    ProjectInit init{snapshot.id, snapshot.name, snapshot.sampleRate, snapshot.tempo.bpm, snapshot.tempo.timeSignature};
    if (auto err = validateProjectInit(init))
        return err;

    std::unordered_set<Id> seenIds;
    auto registerUniqueId = [&](const Id &id, std::string_view label) -> std::optional<CommandError> {
        if (!isValidUuid(id))
            return CommandError{ErrorCode::InvalidId, std::string(label) + " must be a canonical lowercase UUID"};
        if (!seenIds.insert(id).second)
            return CommandError{ErrorCode::DuplicateId, std::string(label) + " already exists in project"};
        return std::nullopt;
    };

    seenIds.insert(snapshot.id);

    auto validateEffects = [&](const std::vector<Effect> &effects) -> std::optional<CommandError> {
        for (const auto &fx : effects)
        {
            if (auto err = registerUniqueId(fx.id, "Effect id"))
                return err;
            const auto *spec = findEffectType(fx.type);
            if (spec == nullptr)
                return CommandError{ErrorCode::InvalidValue, "Unknown effect type: " + fx.type};
            for (const auto &[name, value] : fx.params)
            {
                const auto *paramSpec = findEffectParam(*spec, name);
                if (paramSpec == nullptr)
                    return CommandError{ErrorCode::InvalidValue,
                                        "Unknown parameter '" + name + "' for effect '" + fx.type + "'"};
                if (!isFiniteInRange(value, paramSpec->minValue, paramSpec->maxValue))
                    return CommandError{ErrorCode::OutOfRange, "Parameter '" + name + "' is out of range"};
            }
        }
        return std::nullopt;
    };

    auto validateAutomation = [](const std::vector<AutomationCurve> &curves, const std::vector<Effect> &effects,
                                 const std::string &channel) -> std::optional<CommandError> {
        const auto typeOfEffect = [&](const Id &id) {
            const auto effect =
                std::find_if(effects.begin(), effects.end(), [&](const Effect &fx) { return fx.id == id; });
            return effect != effects.end() ? effect->type : std::string{};
        };
        std::unordered_set<std::string_view> params;
        for (const auto &curve : curves)
        {
            const auto range = automationRange(curve.param, typeOfEffect);
            if (!range)
                return CommandError{ErrorCode::InvalidValue,
                                    "Unknown automation parameter on " + channel + ": " + curve.param};
            const auto fail = [&](ErrorCode code, const std::string &message) {
                return CommandError{code, "Automation of '" + curve.param + "' on " + channel + ": " + message};
            };
            if (!params.insert(curve.param).second)
                return fail(ErrorCode::InvalidValue, "the parameter has more than one curve");
            if (curve.points.empty())
                return fail(ErrorCode::InvalidValue, "points must contain at least one point");
            const AutomationPoint *previous = nullptr;
            for (const auto &point : curve.points)
            {
                if (auto err = validateAutomationPoint(point, *range))
                    return fail(err->code, err->message);
                if (quantizeDouble(point.beat) != point.beat || quantizeDouble(point.value) != point.value)
                    return fail(ErrorCode::InvalidValue, "points must have at most nine decimal places");
                if (previous != nullptr && point.beat <= previous->beat)
                    return fail(ErrorCode::InvalidValue, "points must be in beat order, without repeated beats");
                previous = &point;
            }
        }
        return std::nullopt;
    };

    auto validateMixerScalars = [](const Mixer &mixer) -> std::optional<CommandError> {
        if (!isFiniteInRange(mixer.volumeDb, kMinVolumeDb, kMaxVolumeDb))
            return CommandError{ErrorCode::OutOfRange, "volumeDb must be finite and within [-120, 12]"};
        if (!isFiniteInRange(mixer.pan, kMinPan, kMaxPan))
            return CommandError{ErrorCode::OutOfRange, "pan must be finite and within [-1, 1]"};
        if (mixer.output != kMasterOutputId && !isValidUuid(mixer.output))
            return CommandError{ErrorCode::InvalidId, "output must be a bus UUID or 'master'"};
        return std::nullopt;
    };

    std::unordered_map<Id, std::int64_t> mediaDurations;
    mediaDurations.reserve(snapshot.media.size());
    for (const auto &media : snapshot.media)
    {
        if (auto err = registerUniqueId(media.id, "Media id"))
            return err;
        if (!isValidLabel(media.path))
            return CommandError{ErrorCode::InvalidValue,
                                "Media path must be non-empty valid UTF-8 and contain no NUL bytes"};
        if (containsNullByte(media.hash) || !isValidUtf8(media.hash))
            return CommandError{ErrorCode::InvalidValue, "Media hash must be valid UTF-8 and contain no NUL bytes"};
        if (!isValidUtf8Text(media.title) || !isValidUtf8Text(media.artist))
            return CommandError{ErrorCode::InvalidValue, "Invalid media tags"};
        if (media.durationSamples <= 0)
            return CommandError{ErrorCode::OutOfRange, "Media durationSamples must be positive"};
        mediaDurations.emplace(media.id, media.durationSamples);
    }
    for (const auto &media : snapshot.media)
        if (media.mashup)
            if (auto err = validateMashupRecipe(*media.mashup, [&](const Id &mediaId) {
                    const auto duration = mediaDurations.find(mediaId);
                    return duration == mediaDurations.end() ? std::nullopt : std::optional(duration->second);
                }))
                return CommandError{err->code, "Media " + media.id + ": " + err->message};

    std::unordered_map<std::string_view, std::size_t> busIndices;
    busIndices.reserve(snapshot.buses.size());
    for (std::size_t i = 0; i < snapshot.buses.size(); ++i)
    {
        const auto &bus = snapshot.buses[i];
        if (auto err = registerUniqueId(bus.id, "Bus id"))
            return err;
        if (!isValidLabel(bus.name))
            return CommandError{ErrorCode::InvalidValue,
                                "Bus name must be non-empty valid UTF-8 and contain no NUL bytes"};
        if (auto err = validateMixerScalars(bus.mixer))
            return err;
        if (auto err = validateEffects(bus.effects))
            return err;
        busIndices.emplace(bus.id, i);
    }

    // Build direct adjacency indices and check that every bus output exists.
    constexpr std::size_t kMasterIndex = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> nextBus(snapshot.buses.size(), kMasterIndex);
    for (std::size_t i = 0; i < snapshot.buses.size(); ++i)
    {
        const auto &out = snapshot.buses[i].mixer.output;
        if (out == kMasterOutputId)
            continue;
        const auto it = busIndices.find(out);
        if (it == busIndices.end())
            return CommandError{ErrorCode::NotFound, "Output bus not found"};
        nextBus[i] = it->second;
    }

    // Linear O(N) 3-color cycle detection (0 = unvisited, 1 = visiting, 2 = verified acyclic).
    std::vector<std::uint8_t> color(snapshot.buses.size(), 0);
    std::vector<std::size_t> trail;
    trail.reserve(snapshot.buses.size());
    for (std::size_t start = 0; start < snapshot.buses.size(); ++start)
    {
        if (color[start] == 2)
            continue;
        trail.clear();
        std::size_t cur = start;
        while (cur != kMasterIndex)
        {
            if (color[cur] == 1)
                return CommandError{ErrorCode::CircularRoute, "Bus routing contains a cycle"};
            if (color[cur] == 2)
                break;
            color[cur] = 1;
            trail.push_back(cur);
            cur = nextBus[cur];
        }
        for (std::size_t node : trail)
            color[node] = 2;
    }

    std::unordered_map<std::string_view, std::string_view> mediaOfClip;
    for (const auto &track : snapshot.tracks)
    {
        if (auto err = registerUniqueId(track.id, "Track id"))
            return err;
        if (!isValidLabel(track.name))
            return CommandError{ErrorCode::InvalidValue,
                                "Track name must be non-empty valid UTF-8 and contain no NUL bytes"};
        if (auto err = validateMixerScalars(track.mixer))
            return err;
        if (track.mixer.output != kMasterOutputId && !busIndices.contains(track.mixer.output))
            return CommandError{ErrorCode::NotFound, "Output bus not found"};
        if (auto err = validateEffects(track.effects))
            return err;
        if (auto err = validateAutomation(track.automation, track.effects, "track " + track.id))
            return err;

        for (const auto &clip : track.clips)
        {
            if (auto err = registerUniqueId(clip.id, "Clip id"))
                return err;
            mediaOfClip.emplace(clip.id, clip.mediaId);
            if (!isValidUuid(clip.mediaId))
                return CommandError{ErrorCode::InvalidId, "mediaId must be a canonical lowercase UUID"};
            const auto mediaIt = mediaDurations.find(clip.mediaId);
            if (mediaIt == mediaDurations.end())
                return CommandError{ErrorCode::NotFound, "Media not found"};
            if (!std::isfinite(clip.startBeat) || clip.startBeat < 0.0)
                return CommandError{ErrorCode::InvalidValue, "startBeat must be a finite non-negative number"};
            ErrorCode code = ErrorCode::InvalidValue;
            std::string msg;
            if (!validateClipSampleRange(clip.sourceOffsetSamples, clip.lengthSamples, mediaIt->second, code, msg))
                return CommandError{code, std::move(msg)};
            if (!std::isfinite(clip.fadeInBeats) || clip.fadeInBeats < 0.0)
                return CommandError{ErrorCode::InvalidValue, "fadeInBeats must be a finite non-negative number"};
            if (!std::isfinite(clip.fadeOutBeats) || clip.fadeOutBeats < 0.0)
                return CommandError{ErrorCode::InvalidValue, "fadeOutBeats must be a finite non-negative number"};
            if (auto err = validateClipSpeed(clip.speed))
                return err;
            if (auto err = validateClipPitch(clip.pitchSemitones))
                return err;
            if (auto err = validateClipStemLevels(clip.stemLevels, mediaIt->second))
                return CommandError{err->code, "Clip " + clip.id + ": " + err->message};
        }
    }

    if (!isFiniteInRange(snapshot.master.volumeDb, kMinVolumeDb, kMaxVolumeDb))
        return CommandError{ErrorCode::OutOfRange, "Master volumeDb must be finite and within [-120, 12]"};
    if (auto err = validateEffects(snapshot.master.effects))
        return err;
    if (auto err = validateAutomation(snapshot.master.automation, snapshot.master.effects, "master"))
        return err;

    std::unordered_set<std::string_view> leaving, entering;
    for (const auto &transition : snapshot.transitions)
    {
        auto err = registerUniqueId(transition.id, "id");
        if (!err)
            err = validateTransition(
                transition, [&](const Id &clipId) { return mediaOfClip.contains(clipId); },
                [&](const Id &clipId) { return !leaving.insert(clipId).second; },
                [&](const Id &clipId) { return !entering.insert(clipId).second; });
        if (err)
            return CommandError{err->code, "Transition " + transition.id + ": " + err->message};
    }

    // An entry may point to one that is further ahead in the queue.
    std::unordered_set<std::string_view> queued, queuedClips, replaced;
    for (const auto &entry : snapshot.queue)
        queued.insert(entry.id);
    for (const auto &entry : snapshot.queue)
    {
        auto err = registerUniqueId(entry.id, "id");
        if (!err)
            err = validateFileName(entry.fileName);
        if (!err)
            err = validateQueueLink(
                entry.mediaId, entry.clipId, [&](const Id &mediaId) { return mediaDurations.contains(mediaId); },
                [&](const Id &clipId) {
                    const auto clip = mediaOfClip.find(clipId);
                    return clip == mediaOfClip.end() ? std::nullopt : std::optional<Id>(clip->second);
                },
                [&](const Id &clipId) { return !queuedClips.insert(clipId).second; });
        if (!err && entry.chosenTransition)
            err = validateChosenTransition(entry.id, *entry.chosenTransition,
                                           [&](const Id &id) { return queued.contains(id); });
        if (!err && entry.replacesEntryId)
            err = validateReplacement(
                entry.id, *entry.replacesEntryId, [&](const Id &id) { return queued.contains(id); },
                [&](const Id &id) { return !replaced.insert(id).second; });
        if (err)
            return CommandError{err->code, "Queue entry " + entry.id + ": " + err->message};
    }
    if (const auto id = findReplacementCycle(snapshot.queue))
        return CommandError{ErrorCode::InvalidValue,
                            "Queue entry " + *id + ": replacesEntryId leads back to the entry itself"};

    return std::nullopt;
}

ExecutionOutcome applyCommand(juce::ValueTree &root, juce::UndoManager *undoManager, const Command &command,
                              const std::function<void()> &beforeMutate)
{
    return std::visit([&](const auto &cmd) { return execute(root, undoManager, cmd, beforeMutate); }, command);
}

void appendUniqueId(std::vector<Id> &target, const Id &id)
{
    if (std::find(target.begin(), target.end(), id) == target.end())
        target.push_back(id);
}
} // namespace deejai::internal
