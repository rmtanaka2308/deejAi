#include "ClipTime.h"
#include "CommandBus.h"
#include "DraftConflicts.h"

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;

bool hasCycle(const std::vector<Bus> &buses)
{
    auto findBus = [&](const Id &id) -> const Bus * {
        for (const auto &b : buses)
        {
            if (b.id == id)
                return &b;
        }
        return nullptr;
    };

    for (const auto &start : buses)
    {
        std::unordered_set<Id> visited;
        Id current = start.mixer.output;
        while (current != kMasterOutputId)
        {
            if (current == start.id || !visited.insert(current).second)
                return true;
            const auto *next = findBus(current);
            if (next == nullptr)
                return true;
            current = next->mixer.output;
        }
    }
    return false;
}

struct Limits
{
    double min;
    double max;
};

Limits curveLimits(const std::string &param)
{
    if (param == "volumeDb")
        return {kMinVolumeDb, kMaxVolumeDb};
    return {param.ends_with(".lowGainDb") ? -48.0 : -24.0, 24.0};
}

bool belongsTo(const AutomationCurve &curve, const Id &effectId)
{
    return curve.param.starts_with(effectId + ".");
}

// Curves come in the order of their parameters, whatever the edits that led to them.
void assertAutomationInvariants(const std::vector<AutomationCurve> &curves, const std::vector<Effect> &effects)
{
    const std::string *previousParam = nullptr;
    for (const auto &curve : curves)
    {
        REQUIRE((previousParam == nullptr || *previousParam < curve.param));
        previousParam = &curve.param;
        if (curve.param != "volumeDb")
        {
            const auto owner = std::find_if(effects.begin(), effects.end(),
                                            [&](const Effect &effect) { return belongsTo(curve, effect.id); });
            REQUIRE(owner != effects.end());
            REQUIRE(owner->type == "eq3");
            const auto name = curve.param.substr(owner->id.size() + 1);
            REQUIRE((name == "lowGainDb" || name == "midGainDb" || name == "highGainDb"));
        }
        const auto limits = curveLimits(curve.param);
        REQUIRE_FALSE(curve.points.empty());
        double previous = -1.0;
        for (const auto &point : curve.points)
        {
            REQUIRE(point.beat > previous);
            previous = point.beat;
            REQUIRE(point.beat == quantizeDouble(point.beat));
            REQUIRE(point.value == quantizeDouble(point.value));
            REQUIRE(point.value >= limits.min);
            REQUIRE(point.value <= limits.max);
        }
    }
}

void assertModelInvariants(const ProjectSnapshot &snap)
{
    std::unordered_set<Id> ids;
    auto checkUniqueUuid = [&](const Id &id) {
        REQUIRE(isValidUuid(id));
        REQUIRE(ids.insert(id).second);
    };

    checkUniqueUuid(snap.id);
    REQUIRE(std::isfinite(snap.tempo.bpm));
    REQUIRE(snap.tempo.bpm >= kMinBpm);
    REQUIRE(snap.tempo.bpm <= kMaxBpm);
    REQUIRE(snap.tempo.timeSignature.numerator >= kMinTimeSignatureNumerator);
    REQUIRE(snap.tempo.timeSignature.numerator <= kMaxTimeSignatureNumerator);
    REQUIRE(isValidTimeSignatureDenominator(snap.tempo.timeSignature.denominator));

    std::unordered_map<Id, std::int64_t> mediaDurations;
    for (const auto &m : snap.media)
    {
        checkUniqueUuid(m.id);
        REQUIRE(m.durationSamples > 0);
        mediaDurations.emplace(m.id, m.durationSamples);
    }
    for (const auto &m : snap.media)
    {
        if (!m.mashup)
            continue;
        for (const auto &excerpt : {m.mashup->voice, m.mashup->base})
        {
            REQUIRE(isValidUuid(excerpt.mediaId));
            REQUIRE(excerpt.startSample >= 0);
            REQUIRE(excerpt.startSample < excerpt.endSample);
            // The song may be gone.
            const auto song = mediaDurations.find(excerpt.mediaId);
            REQUIRE((song == mediaDurations.end() || excerpt.endSample <= song->second));
        }
        REQUIRE(m.mashup->voiceSpeed == quantizeDouble(m.mashup->voiceSpeed));
        REQUIRE(std::abs(m.mashup->voiceSemitones) <= kMaxVoiceSemitones);
        REQUIRE(std::abs(m.mashup->voiceVolumeDb) <= kMaxMashupVolumeDb);
    }

    std::unordered_set<Id> clipIds, leaving, entering, queuedClips;
    std::unordered_map<Id, Id> mediaOfClip;
    std::unordered_set<Id> busIds;
    for (const auto &b : snap.buses)
    {
        checkUniqueUuid(b.id);
        busIds.insert(b.id);
        REQUIRE(std::isfinite(b.mixer.volumeDb));
        REQUIRE(b.mixer.volumeDb >= kMinVolumeDb);
        REQUIRE(b.mixer.volumeDb <= kMaxVolumeDb);
        REQUIRE(std::isfinite(b.mixer.pan));
        REQUIRE(b.mixer.pan >= kMinPan);
        REQUIRE(b.mixer.pan <= kMaxPan);
        for (const auto &fx : b.effects)
        {
            checkUniqueUuid(fx.id);
            const auto *spec = findEffectType(fx.type);
            REQUIRE(spec != nullptr);
            for (const auto &[k, v] : fx.params)
            {
                const auto *ps = findEffectParam(*spec, k);
                REQUIRE(ps != nullptr);
                REQUIRE(std::isfinite(v));
                REQUIRE(v >= ps->minValue);
                REQUIRE(v <= ps->maxValue);
            }
        }
    }
    REQUIRE_FALSE(hasCycle(snap.buses));
    for (const auto &b : snap.buses)
    {
        REQUIRE((b.mixer.output == kMasterOutputId || busIds.contains(b.mixer.output)));
    }

    assertAutomationInvariants(snap.master.automation, snap.master.effects);
    for (const auto &t : snap.tracks)
    {
        checkUniqueUuid(t.id);
        assertAutomationInvariants(t.automation, t.effects);
        REQUIRE(std::isfinite(t.mixer.volumeDb));
        REQUIRE(t.mixer.volumeDb >= kMinVolumeDb);
        REQUIRE(t.mixer.volumeDb <= kMaxVolumeDb);
        REQUIRE(std::isfinite(t.mixer.pan));
        REQUIRE(t.mixer.pan >= kMinPan);
        REQUIRE(t.mixer.pan <= kMaxPan);
        REQUIRE((t.mixer.output == kMasterOutputId || busIds.contains(t.mixer.output)));

        for (const auto &fx : t.effects)
        {
            checkUniqueUuid(fx.id);
            const auto *spec = findEffectType(fx.type);
            REQUIRE(spec != nullptr);
            for (const auto &[k, v] : fx.params)
            {
                const auto *ps = findEffectParam(*spec, k);
                REQUIRE(ps != nullptr);
                REQUIRE(std::isfinite(v));
                REQUIRE(v >= ps->minValue);
                REQUIRE(v <= ps->maxValue);
            }
        }
        for (const auto &c : t.clips)
        {
            checkUniqueUuid(c.id);
            clipIds.insert(c.id);
            mediaOfClip.emplace(c.id, c.mediaId);
            REQUIRE(mediaDurations.contains(c.mediaId));
            const auto dur = mediaDurations.at(c.mediaId);
            REQUIRE(std::isfinite(c.startBeat));
            REQUIRE(c.startBeat >= 0.0);
            REQUIRE(c.sourceOffsetSamples >= 0);
            REQUIRE(c.lengthSamples > 0);
            REQUIRE(c.sourceOffsetSamples <= dur);
            REQUIRE(c.lengthSamples <= dur - c.sourceOffsetSamples);
            REQUIRE(std::isfinite(c.fadeInBeats));
            REQUIRE(c.fadeInBeats >= 0.0);
            REQUIRE(std::isfinite(c.fadeOutBeats));
            REQUIRE(c.fadeOutBeats >= 0.0);
            REQUIRE(c.speed >= kMinClipSpeed);
            REQUIRE(c.speed <= kMaxClipSpeed);
            REQUIRE(c.speed == quantizeDouble(c.speed));
            REQUIRE(c.pitchSemitones >= kMinClipPitchSemitones);
            REQUIRE(c.pitchSemitones <= kMaxClipPitchSemitones);
            for (const auto &[stem, points] : c.stemLevels)
            {
                REQUIRE(std::find(kStemNames.begin(), kStemNames.end(), stem) != kStemNames.end());
                REQUIRE_FALSE(points.empty());
                REQUIRE(points.size() <= kMaxStemLevelPointsPerStem);
                const StemLevelPoint *previous = nullptr;
                for (const auto &point : points)
                {
                    REQUIRE(point.sample >= 0);
                    REQUIRE(point.sample <= dur);
                    REQUIRE(std::isfinite(point.db));
                    REQUIRE(point.db >= kMinVolumeDb);
                    REQUIRE(point.db <= kMaxVolumeDb);
                    REQUIRE(point.db == quantizeDouble(point.db));
                    if (previous != nullptr)
                        REQUIRE(point.sample > previous->sample);
                    previous = &point;
                }
            }
        }
    }

    for (const auto &t : snap.transitions)
    {
        checkUniqueUuid(t.id);
        REQUIRE(clipIds.contains(t.fromClipId));
        REQUIRE(clipIds.contains(t.toClipId));
        REQUIRE(t.fromClipId != t.toClipId);
        REQUIRE(leaving.insert(t.fromClipId).second);
        REQUIRE(entering.insert(t.toClipId).second);
        const auto beats = t.lengthBeats;
        REQUIRE(beats == quantizeDouble(beats));
        REQUIRE((t.type == TransitionType::Cut    ? beats == 0
                 : t.type == TransitionType::Fade ? beats == 2 || beats == 4 || beats == 8
                                                  : beats > 0));
    }

    std::unordered_set<Id> entryIds;
    std::unordered_map<Id, Id> replaced;
    for (const auto &entry : snap.queue)
    {
        entryIds.insert(entry.id);
        if (entry.replacesEntryId)
            replaced.emplace(entry.id, *entry.replacesEntryId);
    }
    std::unordered_set<Id> replacedOnce;
    for (const auto &[id, old] : replaced)
    {
        REQUIRE(entryIds.contains(old));
        REQUIRE(replacedOnce.insert(old).second);
        // Following the songs back always ends.
        std::size_t steps = 0;
        for (auto at = replaced.find(id); at != replaced.end(); at = replaced.find(at->second))
            REQUIRE(++steps <= replaced.size());
    }
    for (const auto &entry : snap.queue)
    {
        checkUniqueUuid(entry.id);
        REQUIRE_FALSE(entry.fileName.empty());
        // The songs of a choice may be apart, but none of them may be gone (ADR 0013).
        if (const auto &choice = entry.chosenTransition)
        {
            REQUIRE(entryIds.contains(choice->previousEntryId));
            REQUIRE(choice->previousEntryId != entry.id);
            REQUIRE(choice->beats == quantizeDouble(choice->beats));
            REQUIRE((choice->type == TransitionType::Cut ? choice->beats == 0
                     : choice->type == TransitionType::Fade
                         ? choice->beats == 2 || choice->beats == 4 || choice->beats == 8
                         : choice->beats > 0));
        }
        REQUIRE((!entry.mediaId || mediaDurations.contains(*entry.mediaId)));
        if (!entry.clipId)
            continue;
        REQUIRE(mediaOfClip.contains(*entry.clipId));
        REQUIRE(entry.mediaId == mediaOfClip.at(*entry.clipId));
        REQUIRE(queuedClips.insert(*entry.clipId).second);
    }

    REQUIRE(std::isfinite(snap.master.volumeDb));
    REQUIRE(snap.master.volumeDb >= kMinVolumeDb);
    REQUIRE(snap.master.volumeDb <= kMaxVolumeDb);
    for (const auto &fx : snap.master.effects)
    {
        checkUniqueUuid(fx.id);
        const auto *spec = findEffectType(fx.type);
        REQUIRE(spec != nullptr);
        for (const auto &[k, v] : fx.params)
        {
            const auto *ps = findEffectParam(*spec, k);
            REQUIRE(ps != nullptr);
            REQUIRE(std::isfinite(v));
            REQUIRE(v >= ps->minValue);
            REQUIRE(v <= ps->maxValue);
        }
    }
}

Id deterministicUuid(std::uint64_t seed, std::uint64_t &counter)
{
    char buf[37];
    std::snprintf(buf, sizeof(buf), "%08x-1111-4111-8111-%012llu", static_cast<unsigned>(seed & 0xffffffffu),
                  static_cast<unsigned long long>(counter++));
    return std::string(buf);
}

std::vector<Id> collectAllClipIds(const ProjectSnapshot &snap)
{
    std::vector<Id> ids;
    for (const auto &t : snap.tracks)
        for (const auto &c : t.clips)
            ids.push_back(c.id);
    return ids;
}

std::vector<std::pair<Id, Id>> collectAllEffects(const ProjectSnapshot &snap)
{
    std::vector<std::pair<Id, Id>> out;
    for (const auto &t : snap.tracks)
        for (const auto &fx : t.effects)
            out.emplace_back(t.id, fx.id);
    for (const auto &b : snap.buses)
        for (const auto &fx : b.effects)
            out.emplace_back(b.id, fx.id);
    for (const auto &fx : snap.master.effects)
        out.emplace_back(std::string(kMasterOutputId), fx.id);
    return out;
}

bool hasCurve(const ProjectSnapshot &snap, const Id &effectId)
{
    const auto among = [&](const std::vector<AutomationCurve> &curves) {
        return std::any_of(curves.begin(), curves.end(), [&](const auto &curve) { return belongsTo(curve, effectId); });
    };
    return among(snap.master.automation) ||
           std::any_of(snap.tracks.begin(), snap.tracks.end(), [&](const auto &t) { return among(t.automation); });
}

// An EQ and its curve in one group, as a transition adds them. Some groups take it out again, and some of
// those bring it back under the same id.
std::vector<Command> randomEqGroup(std::mt19937_64 &rng, std::uint64_t seed, std::uint64_t &idCounter,
                                   const ProjectSnapshot &snap)
{
    const auto target =
        snap.tracks.empty() || rng() % 3 == 0 ? Id{kMasterOutputId} : snap.tracks[rng() % snap.tracks.size()].id;
    const auto id = deterministicUuid(seed, idCounter);
    std::vector<Command> group;
    const auto add = [&] {
        const auto *param = rng() % 2 == 0 ? ".lowGainDb" : ".highGainDb";
        const auto beat = static_cast<double>(rng() % 32);
        group.emplace_back(AddEffectCommand{id, target, "eq3", {}});
        group.emplace_back(AddAutomationPointsCommand{target, id + param, {{beat + 1, 0}, {beat, -24}}});
    };
    add();
    // Half of the EQs stay, so that they do not pile up.
    const auto kind = rng() % 6;
    if (kind < 4)
        group.emplace_back(RemoveEffectCommand{target, id});
    if (kind == 0)
        add();
    return group;
}

Command randomCommand(std::mt19937_64 &rng, std::uint64_t seed, std::uint64_t &idCounter, const ProjectSnapshot &snap)
{
    // Not std::uniform_int_distribution, which gives other numbers in each standard library.
    const auto op = rng() % 52;
    const auto nextId = [&]() { return deterministicUuid(seed, idCounter); };

    const auto perturbNear = [&](double base, double minVal, double maxVal) {
        double candidate = base;
        switch (rng() % 5)
        {
        case 0:
            candidate = base + 1e-16;
            break;
        case 1:
            candidate = std::nextafter(base, maxVal);
            break;
        case 2:
            candidate = std::nextafter(base, minVal);
            break;
        case 3:
            candidate = base + 1e-10;
            break;
        default:
            candidate = base + 1e-9;
            break;
        }
        if (candidate < minVal)
            return minVal;
        if (candidate > maxVal)
            return maxVal;
        return candidate;
    };

    const auto randomSpeed = [&] {
        return std::clamp(0.65 + static_cast<double>(rng() % 900) / 1000, kMinClipSpeed, kMaxClipSpeed);
    };
    const auto pickTrack = [&]() -> Id {
        if (snap.tracks.empty())
            return nextId();
        return snap.tracks[rng() % snap.tracks.size()].id;
    };
    const auto pickBus = [&]() -> Id {
        if (snap.buses.empty())
            return nextId();
        return snap.buses[rng() % snap.buses.size()].id;
    };
    const auto pickMedia = [&]() -> Id {
        if (snap.media.empty())
            return nextId();
        return snap.media[rng() % snap.media.size()].id;
    };
    const auto pickEffectOwner = [&]() -> Id {
        std::vector<Id> owners{std::string(kMasterOutputId)};
        for (const auto &t : snap.tracks)
            owners.push_back(t.id);
        for (const auto &b : snap.buses)
            owners.push_back(b.id);
        return owners[rng() % owners.size()];
    };
    // The effect is sometimes of another channel or not an EQ, and must then be refused.
    const auto randomParam = [&](const Id &targetId) -> std::string {
        auto candidates = collectAllEffects(snap);
        if (rng() % 8 != 0)
            std::erase_if(candidates, [&](const auto &effect) { return effect.first != targetId; });
        if (candidates.empty() || rng() % 3 == 0)
            return "volumeDb";
        static constexpr const char *kNames[] = {".lowGainDb", ".midGainDb", ".highGainDb"};
        return candidates[rng() % candidates.size()].second + (rng() % 8 == 0 ? ".lowFreqHz" : kNames[rng() % 3]);
    };
    // Includes buses, which must refuse automation, and values just past either limit.
    const auto randomPoints = [&](const Id &targetId) {
        auto param = randomParam(targetId);
        const auto limits = curveLimits(param);
        const bool fromTop = rng() % 2 == 0;
        std::vector<AutomationPoint> points;
        const int count = 1 + static_cast<int>(rng() % 4);
        for (int i = 0; i < count; ++i)
        {
            const auto inwards = static_cast<double>(rng() % 48) - 1;
            points.push_back(
                {static_cast<double>(rng() % 32) * 0.25, fromTop ? limits.max - inwards : limits.min + inwards});
        }
        return AddAutomationPointsCommand{targetId, std::move(param), std::move(points)};
    };
    const auto pickChannel = [&]() -> Id {
        std::vector<Id> ch;
        for (const auto &t : snap.tracks)
            ch.push_back(t.id);
        for (const auto &b : snap.buses)
            ch.push_back(b.id);
        if (ch.empty())
            return nextId();
        return ch[rng() % ch.size()];
    };
    const auto clips = collectAllClipIds(snap);
    const auto pickClip = [&]() -> Id {
        if (clips.empty())
            return nextId();
        return clips[rng() % clips.size()];
    };
    // Sometimes the id of something else, which must be refused.
    const auto pickEntry = [&]() -> Id {
        return snap.queue.empty() || rng() % 12 == 0 ? pickClip() : snap.queue[rng() % snap.queue.size()].id;
    };
    // Mostly one that a transition joins or that is in the queue, because few clips are.
    const auto pickClipToChange = [&]() -> Id {
        if (!snap.queue.empty() && rng() % 3 == 0)
            if (const auto &clipId = snap.queue[rng() % snap.queue.size()].clipId)
                return *clipId;
        if (snap.transitions.empty() || rng() % 5 == 0)
            return pickClip();
        const auto &transition = snap.transitions[rng() % snap.transitions.size()];
        return rng() % 2 == 0 ? transition.fromClipId : transition.toClipId;
    };
    const auto effects = collectAllEffects(snap);
    // Often past the end of the song or one of the limits, and must then be refused.
    const auto randomRecipe = [&] {
        const auto excerpt = [&] {
            const auto start = static_cast<std::int64_t>(rng() % 96000);
            return MashupExcerpt{pickMedia(), start, start + static_cast<std::int64_t>(rng() % 96000)};
        };
        MashupRecipe recipe{excerpt(), excerpt()};
        recipe.voiceSpeed = randomSpeed();
        recipe.voiceSemitones = static_cast<int>(rng() % 6) - kMaxVoiceSemitones - 1;
        recipe.voiceVolumeDb = static_cast<double>(rng() % 2500) / 10 - 125;
        recipe.bridge = rng() % 2 == 0;
        return recipe;
    };

    switch (op)
    {
    case 0:
        return AddTrackCommand{nextId(), "T" + std::to_string(rng() % 1000)};
    case 1:
        return RemoveTrackCommand{pickTrack()};
    case 2:
        return RenameTrackCommand{pickTrack(), "R" + std::to_string(rng() % 1000)};
    case 3:
        return ReorderTrackCommand{pickTrack(), snap.tracks.empty() ? 0 : (rng() % snap.tracks.size())};
    case 4: {
        ImportMediaCommand media{nextId(), "media/x.wav", "sha256:x",
                                 96000 + static_cast<std::int64_t>(rng() % 480000)};
        if (rng() % 2 == 0)
            media.mashup = randomRecipe();
        return media;
    }
    case 5: {
        const auto mediaId = pickMedia();
        std::int64_t dur = 96000;
        for (const auto &m : snap.media)
            if (m.id == mediaId)
                dur = m.durationSamples;
        const auto offset = static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(dur / 2 + 1));
        const auto maxLen = dur - offset;
        const auto len = 1 + static_cast<std::int64_t>(rng() % static_cast<std::uint64_t>(maxLen));
        const double startBeat = static_cast<double>(rng() % 64) * 0.5;
        const double speed = rng() % 2 == 0 ? 1.0 : randomSpeed();
        return CreateClipCommand{nextId(), pickTrack(), mediaId, startBeat, offset, len, 0.0, 0.0, speed};
    }
    case 6:
        return MoveClipCommand{pickClip(), pickTrack(), static_cast<double>(rng() % 64) * 0.25};
    case 7: {
        const auto clipId = pickClipToChange();
        double splitBeat = static_cast<double>(rng() % 64) * 0.5;
        for (const auto &t : snap.tracks)
        {
            for (const auto &c : t.clips)
            {
                if (c.id == clipId)
                {
                    if (auto beats = samplesToBeats(heardRange(c).length(), snap.sampleRate, snap.tempo.bpm))
                        splitBeat = c.startBeat + (*beats) * 0.5;
                }
            }
        }
        return SplitClipCommand{clipId, nextId(), splitBeat};
    }
    case 8: {
        const auto clipId = pickClip();
        std::int64_t offset = 0;
        std::int64_t len = 48000;
        for (const auto &t : snap.tracks)
        {
            for (const auto &c : t.clips)
            {
                if (c.id == clipId)
                {
                    for (const auto &m : snap.media)
                    {
                        if (m.id == c.mediaId)
                        {
                            offset = static_cast<std::int64_t>(rng() %
                                                               static_cast<std::uint64_t>(m.durationSamples / 2 + 1));
                            len = 1 + static_cast<std::int64_t>(rng() %
                                                                static_cast<std::uint64_t>(m.durationSamples - offset));
                        }
                    }
                }
            }
        }
        return TrimClipCommand{clipId, static_cast<double>(rng() % 32), offset, len};
    }
    case 9:
        return DuplicateClipCommand{pickClip(), nextId(), static_cast<double>(rng() % 32),
                                    (rng() % 2 == 0) ? std::optional<Id>(pickTrack()) : std::nullopt};
    case 10:
        return DeleteClipCommand{pickClipToChange()};
    case 11:
        return SetClipFadesCommand{pickClip(), static_cast<double>(rng() % 4) * 0.25,
                                   static_cast<double>(rng() % 4) * 0.25};
    case 12:
        return SetVolumeCommand{pickEffectOwner(), -60.0 + static_cast<double>(rng() % 73)};
    case 13:
        return SetPanCommand{pickChannel(), -1.0 + static_cast<double>(rng() % 21) * 0.1};
    case 14:
        return SetMuteCommand{pickChannel(), (rng() % 2) == 0};
    case 15:
        return SetSoloCommand{pickChannel(), (rng() % 2) == 0};
    case 16:
        return AddBusCommand{nextId(), "B" + std::to_string(rng() % 1000)};
    case 17:
        return RemoveBusCommand{pickBus()};
    case 18:
        return RouteTrackCommand{pickTrack(), (rng() % 3 == 0) ? std::string(kMasterOutputId) : pickBus()};
    case 19:
        return RouteBusCommand{pickBus(), (rng() % 3 == 0) ? std::string(kMasterOutputId) : pickBus()};
    case 20: {
        const auto &types = effectTypes();
        // Half are EQs, the only effects with curves.
        const auto type = rng() % 2 == 0 ? std::string_view{"eq3"} : types[rng() % types.size()].type;
        return AddEffectCommand{nextId(), pickEffectOwner(), std::string(type), {}};
    }
    case 21:
        if (effects.empty())
            return RemoveEffectCommand{std::string(kMasterOutputId), nextId()};
        else
        {
            const auto &[owner, fxId] = effects[rng() % effects.size()];
            return RemoveEffectCommand{owner, fxId};
        }
    case 22:
        if (effects.empty())
            return ReorderEffectCommand{std::string(kMasterOutputId), nextId(), 0};
        else
        {
            const auto &[owner, fxId] = effects[rng() % effects.size()];
            return ReorderEffectCommand{owner, fxId, rng() % 4};
        }
    case 23:
        if (effects.empty())
            return SetEffectParamsCommand{std::string(kMasterOutputId), nextId(), {{"ceilingDb", -1.0}}};
        else
        {
            const auto &[owner, fxId] = effects[rng() % effects.size()];
            std::string fxType = "limiter";
            auto findIn = [&](const std::vector<Effect> &list) {
                for (const auto &fx : list)
                    if (fx.id == fxId)
                        fxType = fx.type;
            };
            for (const auto &t : snap.tracks)
                findIn(t.effects);
            for (const auto &b : snap.buses)
                findIn(b.effects);
            findIn(snap.master.effects);
            const auto *spec = findEffectType(fxType);
            const auto &p = spec->params[rng() % spec->params.size()];
            const double val = p.minValue + (p.maxValue - p.minValue) * (static_cast<double>(rng() % 101) / 100.0);
            return SetEffectParamsCommand{owner, fxId, {{std::string(p.name), val}}};
        }
    case 24:
        return SetProjectTempoCommand{60.0 + static_cast<double>(rng() % 140)};
    case 25: {
        static constexpr int kDenoms[] = {1, 2, 4, 8, 16, 32};
        return SetTimeSignatureCommand{1 + static_cast<int>(rng() % 12), kDenoms[rng() % 6]};
    }
    case 26:
        // Intentionally invalid volume (NaN / Inf / out-of-range)
        switch (rng() % 3)
        {
        case 0:
            return SetVolumeCommand{std::string(kMasterOutputId), std::numeric_limits<double>::quiet_NaN()};
        case 1:
            return SetVolumeCommand{std::string(kMasterOutputId), std::numeric_limits<double>::infinity()};
        default:
            return SetVolumeCommand{std::string(kMasterOutputId), 500.0};
        }
    case 27:
        // Near-equal double perturbations (sub-epsilon, nextafter, and 1e-9 grid steps).
        switch (rng() % 4)
        {
        case 0:
            return SetVolumeCommand{std::string(kMasterOutputId),
                                    perturbNear(snap.master.volumeDb, kMinVolumeDb, kMaxVolumeDb)};
        case 1:
            return SetProjectTempoCommand{perturbNear(snap.tempo.bpm, kMinBpm, kMaxBpm)};
        case 2:
            if (!snap.tracks.empty())
            {
                const auto &t = snap.tracks[rng() % snap.tracks.size()];
                return SetPanCommand{t.id, perturbNear(t.mixer.pan, kMinPan, kMaxPan)};
            }
            return SetVolumeCommand{std::string(kMasterOutputId),
                                    perturbNear(snap.master.volumeDb, kMinVolumeDb, kMaxVolumeDb)};
        default:
            if (!snap.tracks.empty() && !snap.tracks[0].clips.empty())
            {
                const auto &c = snap.tracks[0].clips[rng() % snap.tracks[0].clips.size()];
                return MoveClipCommand{c.id, snap.tracks[0].id, perturbNear(c.startBeat, 0.0, 1000.0)};
            }
            return SetProjectTempoCommand{perturbNear(snap.tempo.bpm, kMinBpm, kMaxBpm)};
        }
    case 28:
        // Intentionally invalid pan on master / missing track
        if (rng() % 2 == 0)
            return SetPanCommand{std::string(kMasterOutputId), 0.5};
        return RemoveTrackCommand{nextId()};
    case 29:
        return randomPoints(pickEffectOwner());
    case 30: {
        const auto owner = pickEffectOwner();
        return ClearAutomationCommand{owner, randomParam(owner)};
    }
    case 31: {
        // Sub-grid changes next to points that already exist.
        auto command = randomPoints(std::string(kMasterOutputId));
        if (!snap.master.automation.empty())
        {
            const auto &curve = snap.master.automation[rng() % snap.master.automation.size()];
            const auto &point = curve.points[rng() % curve.points.size()];
            const auto limits = curveLimits(curve.param);
            command.param = curve.param;
            command.points = {{perturbNear(point.beat, 0.0, 1000.0), perturbNear(point.value, limits.min, limits.max)}};
        }
        return command;
    }
    case 32:
        // From -3 to 3, so that some are refused.
        if (rng() % 4 == 0)
            return SetClipPitchCommand{pickClip(), static_cast<int>(rng() % 7) - 3};
        if (rng() % 4 == 1)
        {
            StemLevels levels;
            if (rng() % 3 != 0)
            {
                const auto stem = std::string(kStemNames[rng() % kStemCount]);
                const auto sample1 = static_cast<std::int64_t>(rng() % 48000);
                const auto sample2 = sample1 + 1 + static_cast<std::int64_t>(rng() % 48000);
                const double db1 = -120.0 + static_cast<double>(rng() % 133);
                const double db2 = -120.0 + static_cast<double>(rng() % 133);
                levels.emplace(stem, std::vector<StemLevelPoint>{{sample1, db1}, {sample2, db2}});
            }
            return SetClipStemLevelsCommand{pickClip(), std::move(levels)};
        }
        return SetClipSpeedCommand{pickClip(), rng() % 4 == 0 ? 1.0 : randomSpeed()};
    case 33: {
        // Invalid speeds, and changes below the grid of the model.
        double current = 1.0;
        const auto clipId = pickClip();
        for (const auto &t : snap.tracks)
            for (const auto &c : t.clips)
                if (c.id == clipId)
                    current = c.speed;
        const double speeds[] = {
            std::numeric_limits<double>::quiet_NaN(),          std::numeric_limits<double>::infinity(), 0.0, -1.0, 1.51,
            perturbNear(current, kMinClipSpeed, kMaxClipSpeed)};
        return SetClipSpeedCommand{clipId, speeds[rng() % std::size(speeds)]};
    }
    case 34:
    case 35:
    case 36: {
        // Most lengths are valid. Some transitions still join a clip to itself or repeat a side of another one.
        const auto type = static_cast<TransitionType>(rng() % 4);
        const double valid = type == TransitionType::Cut    ? 0.0
                             : type == TransitionType::Fade ? static_cast<double>(2 << rng() % 3)
                                                            : static_cast<double>(1 + rng() % 48) / 3;
        const double others[] = {0, 3, -4, 1e-10, 8 + 1e-10, std::numeric_limits<double>::infinity()};
        const bool change = !snap.transitions.empty() && rng() % 4 == 0;
        const auto id = change ? snap.transitions[rng() % snap.transitions.size()].id : nextId();
        return SetTransitionInfoCommand{id, type, pickClip(), pickClip(),
                                        rng() % 6 == 0 ? others[rng() % std::size(others)] : valid};
    }
    case 37:
        return RemoveTransitionInfoCommand{
            snap.transitions.empty() ? nextId() : snap.transitions[rng() % snap.transitions.size()].id};
    case 38:
    case 39: {
        const char *const names[] = {"a.mp3", "Música.wav", "a.mp3", "folder/a.mp3", ""};
        const auto id = nextId();
        const auto name = names[rng() % std::size(names)];
        // Some replace a song that the queue does not have, or one that was already replaced.
        return AddToQueueCommand{id, name, rng() % 2 == 0 ? std::optional(pickEntry()) : std::nullopt};
    }
    case 40:
        return MoveInQueueCommand{pickEntry(), rng() % 4 == 0 ? std::nullopt : std::optional(pickEntry()),
                                  rng() % 3 != 0};
    case 41:
        return RemoveFromQueueCommand{pickEntry()};
    case 42:
        return SetQueueFixedCommand{pickEntry(), rng() % 2 == 0};
    case 43:
    case 44:
    case 45:
    case 46: {
        // Mostly with the media that the clip plays. The clip may already belong to another entry.
        const auto clipId = pickClip();
        auto mediaId = pickMedia();
        for (const auto &track : snap.tracks)
            for (const auto &clip : track.clips)
                if (clip.id == clipId && rng() % 6 != 0)
                    mediaId = clip.mediaId;
        return LinkQueueEntryCommand{pickEntry(), mediaId, rng() % 5 == 0 ? std::nullopt : std::optional(clipId)};
    }
    case 50:
        return SetQueueShuffleCommand{!snap.queueShuffle};
    case 47:
    case 48:
    case 49: {
        // Mostly for the entry right before. Some name another one, or have a length that the type refuses.
        if (snap.queue.size() < 2 || rng() % 5 == 0)
            return SetChosenTransitionCommand{pickEntry()};
        const auto place = 1 + rng() % (snap.queue.size() - 1);
        const auto type = static_cast<TransitionType>(rng() % 4);
        const double valid = type == TransitionType::Cut    ? 0.0
                             : type == TransitionType::Fade ? static_cast<double>(2 << rng() % 3)
                                                            : static_cast<double>(1 + rng() % 48) / 3;
        const double others[] = {0, 3, -4, 1e-10, 8 + 1e-10, std::numeric_limits<double>::infinity()};
        return SetChosenTransitionCommand{
            snap.queue[place].id, ChosenTransition{type, rng() % 6 == 0 ? others[rng() % std::size(others)] : valid,
                                                   rng() % 6 == 0 ? pickEntry() : snap.queue[place - 1].id}};
    }
    default:
        // Near-zero volume perturbation around 0.0 or 0.1.
        return SetVolumeCommand{std::string(kMasterOutputId), (rng() % 2 == 0) ? 1e-16 : std::nextafter(0.1, 1.0)};
    }
}

// Commands whose effect goes beyond the object that they name, or that need two entries in the queue. Random ones
// seldom find such an object. Nothing when the project has none.
std::optional<Command> commandThatReachesFurther(std::mt19937_64 &rng, std::uint64_t seed, std::uint64_t &idCounter,
                                                 const ProjectSnapshot &snap)
{
    std::vector<Command> found;
    switch (rng() % 5)
    {
    case 0:
        for (const auto &[owner, id] : collectAllEffects(snap))
            if (hasCurve(snap, id))
                found.emplace_back(RemoveEffectCommand{owner, id});
        break;
    case 1:
        for (const auto &entry : snap.queue)
            if (entry.clipId)
                found.emplace_back(DeleteClipCommand{*entry.clipId});
        for (const auto &transition : snap.transitions)
            found.emplace_back(DeleteClipCommand{transition.toClipId});
        break;
    case 2:
        for (const auto &transition : snap.transitions)
            for (const auto &track : snap.tracks)
                for (const auto &clip : track.clips)
                    if (clip.id == transition.fromClipId)
                        if (const auto beats =
                                samplesToBeats(heardRange(clip).length(), snap.sampleRate, snap.tempo.bpm))
                            found.emplace_back(SplitClipCommand{clip.id, deterministicUuid(seed, idCounter),
                                                                clip.startBeat + *beats * 0.5});
        break;
    case 3:
        for (const auto &entry : snap.queue)
            if (entry.chosenTransition)
                found.emplace_back(RemoveFromQueueCommand{entry.chosenTransition->previousEntryId});
        break;
    default:
        for (std::size_t i = 1; i < snap.queue.size(); ++i)
            found.emplace_back(MoveInQueueCommand{snap.queue[i - 1].id, snap.queue[i].id});
        if (found.empty())
            return AddToQueueCommand{deterministicUuid(seed, idCounter), "a.mp3"};
        break;
    }
    return found.empty() ? std::nullopt : std::optional(found[rng() % found.size()]);
}

// The reference for two sides that edit at the same time: the project as a plain list of objects, each one a text. The
// keys start with the kind of the object, in the order of ConflictKind.
constexpr std::string_view kObjectKinds[] = {"tempo", "master", "media ",      "track ", "bus ",   "effect ",
                                             "clip ", "curve ", "transition ", "entry ", "shuffle"};
using Objects = std::map<std::string, std::string>;
using Lists = std::map<Id, std::vector<Id>>;

template <class... Fields> std::string asText(const Fields &...fields)
{
    std::ostringstream text;
    text.precision(17);
    ((text << fields << '|'), ...);
    return text.str();
}

Objects objectsOf(const ProjectSnapshot &project)
{
    const auto &[bpm, signature] = project.tempo;
    Objects all{{"shuffle", asText(project.queueShuffle)},
                {"tempo", asText(bpm, signature.numerator, signature.denominator)},
                {"master", asText(project.master.volumeDb)}};
    const auto addChannel = [&](const std::string &kind, const auto &channel) {
        const auto &mixer = channel.mixer;
        all[kind + channel.id] = asText(channel.name, mixer.volumeDb, mixer.pan, mixer.mute, mixer.solo, mixer.output);
    };
    const auto addEffects = [&](const Id &owner, const std::vector<Effect> &effects) {
        for (const auto &effect : effects)
        {
            auto &text = all["effect " + effect.id] = asText(owner, effect.type);
            for (const auto &[name, value] : effect.params)
                text += asText(name, value);
        }
    };
    const auto addCurves = [&](const Id &owner, const std::vector<AutomationCurve> &curves) {
        for (const auto &curve : curves)
            for (const auto &point : curve.points)
                all["curve " + owner + " " + curve.param] += asText(point.beat, point.value);
    };
    for (const auto &media : project.media)
    {
        auto &text = all["media " + media.id] =
            asText(media.path, media.hash, media.durationSamples, media.title, media.artist);
        if (const auto &recipe = media.mashup)
        {
            for (const auto &excerpt : {recipe->voice, recipe->base})
                text += asText(excerpt.mediaId, excerpt.startSample, excerpt.endSample);
            text += asText(recipe->voiceSpeed, recipe->voiceSemitones, recipe->voiceVolumeDb, recipe->baseVolumeDb,
                           recipe->bridge);
        }
    }
    for (const auto &track : project.tracks)
    {
        addChannel("track ", track);
        addEffects(track.id, track.effects);
        addCurves(track.id, track.automation);
        for (const auto &clip : track.clips)
            all["clip " + clip.id] = asText(track.id, clip.mediaId, clip.startBeat, clip.lengthSamples,
                                            clip.sourceOffsetSamples, clip.fadeInBeats, clip.fadeOutBeats, clip.speed);
    }
    for (const auto &bus : project.buses)
    {
        addChannel("bus ", bus);
        addEffects(bus.id, bus.effects);
    }
    addEffects(Id{kMasterOutputId}, project.master.effects);
    addCurves(Id{kMasterOutputId}, project.master.automation);
    for (const auto &transition : project.transitions)
        all["transition " + transition.id] = asText(static_cast<int>(transition.type), transition.fromClipId,
                                                    transition.toClipId, transition.lengthBeats);
    for (const auto &entry : project.queue)
    {
        auto &text = all["entry " + entry.id] =
            asText(entry.fileName, entry.fixed, entry.mediaId.value_or("none"), entry.clipId.value_or("none"));
        if (const auto &choice = entry.chosenTransition)
            text += asText(static_cast<int>(choice->type), choice->beats, choice->previousEntryId);
        text += asText(entry.replacesEntryId.value_or("none"));
    }
    return all;
}

// The lists where the order means something: how the tracks and the queue are shown, and what each effect receives.
Lists listsOf(const ProjectSnapshot &project)
{
    Lists lists;
    const auto add = [&](const Id &name, const auto &items) {
        for (const auto &item : items)
            lists[name].push_back(item.id);
    };
    add("tracks", project.tracks);
    add("queue", project.queue);
    add(Id{kMasterOutputId}, project.master.effects);
    for (const auto &track : project.tracks)
        add(track.id, track.effects);
    for (const auto &bus : project.buses)
        add(bus.id, bus.effects);
    return lists;
}

// Whether each pair that `side` put in another order is still in that order in `result`.
bool keepsOrder(Lists origin, const Lists &side, Lists result)
{
    const auto placeIn = [](const std::vector<Id> &list, const Id &id) {
        return std::find(list.begin(), list.end(), id) - list.begin();
    };
    for (const auto &[name, items] : side)
        for (std::size_t i = 0; i < items.size(); ++i)
            for (std::size_t j = i + 1; j < items.size(); ++j)
            {
                // What is not in a list has its size as place, so a new item counts as added at the end.
                const auto &before = origin[name], &after = result[name];
                const auto left = placeIn(after, items[i]), right = placeIn(after, items[j]);
                const auto missing = static_cast<std::ptrdiff_t>(after.size());
                if (placeIn(before, items[i]) >= placeIn(before, items[j]) && left > right && left != missing)
                    return false;
            }
    return true;
}

const QueueEntry *entryIn(const ProjectSnapshot &project, const Id &id)
{
    const auto found = std::find_if(project.queue.begin(), project.queue.end(),
                                    [&](const QueueEntry &entry) { return entry.id == id; });
    return found == project.queue.end() ? nullptr : &*found;
}

using Link = std::pair<std::optional<Id>, std::optional<Id>>;
Link linkOf(const QueueEntry &entry)
{
    return {entry.mediaId, entry.clipId};
}

// What happened to the link of a song while the request was open, when it is something that the app does by itself:
// linking the file that was read, and putting the same song in the mix, taking it out or giving it another clip.
// Empty for any other change, and when the AI changed the link too.
std::string linkedByApp(const QueueEntry &before, const ProjectSnapshot &current, const ProjectSnapshot &draft)
{
    const auto *now = entryIn(current, before.id), *ai = entryIn(draft, before.id);
    if (now == nullptr || linkOf(*now) == linkOf(before) || (ai != nullptr && linkOf(*ai) != linkOf(before)))
        return "";
    if (!before.mediaId)
        return "read";
    if (now->mediaId != before.mediaId)
        return "";
    return !before.clipId ? "clip filled" : !now->clipId ? "clip cleared" : "clip changed";
}

// Whether a song that the person put in its place was moved out of there by the AI, even if both moved it to the same
// side. It takes two pairs: one that the person turned around by moving this song, and one that the request turned
// around again without having moved the other song of it.
bool takesOverPlace(const ProjectSnapshot &origin, const ProjectSnapshot &current, const ProjectSnapshot &result,
                    const std::vector<Command> &commands, const std::vector<Id> &held)
{
    const auto isMoved = [&](const Id &id) {
        return std::any_of(commands.begin(), commands.end(), [&](const Command &command) {
            const auto *move = std::get_if<MoveInQueueCommand>(&command);
            return move != nullptr && move->entryId == id;
        });
    };
    const auto counts = [&](const Id &id) {
        return entryIn(origin, id) != nullptr && entryIn(result, id) != nullptr &&
               std::find(held.begin(), held.end(), id) == held.end();
    };
    // Both are in the queue, and a later entry has a higher address.
    const auto turned = [](const ProjectSnapshot &from, const ProjectSnapshot &to, const Id &a, const Id &b) {
        return (entryIn(from, a) < entryIn(from, b)) != (entryIn(to, a) < entryIn(to, b));
    };
    for (const auto &song : current.queue)
    {
        // The app never moves a fixed song, and what the person moves becomes fixed.
        if (!song.fixed || !isMoved(song.id) || !counts(song.id))
            continue;
        const bool justFixed = !entryIn(origin, song.id)->fixed;
        bool byPerson = false, again = false;
        for (const auto &other : current.queue)
        {
            if (!counts(other.id))
                continue;
            // If only the other one was fixed meanwhile, the person moved that one.
            const bool otherWasMoved = !justFixed && other.fixed && !entryIn(origin, other.id)->fixed;
            byPerson = byPerson || (!otherWasMoved && turned(origin, current, song.id, other.id));
            again = again || (!isMoved(other.id) && turned(current, result, song.id, other.id));
        }
        if (byPerson && again)
            return true;
    }
    return false;
}

struct Clash
{
    // Empty when the edits of both sides fit together.
    std::vector<std::string> reasons;
    // The keys of the objects that ended up different on each side.
    std::vector<std::string> both;
};

// `result` is the project after the request, or nothing when a command of it is no longer valid. The playback keeps the
// `held` songs in their place, so their order is not a choice of any side.
Clash clashOf(const ProjectSnapshot &origin, const ProjectSnapshot &current, const ProjectSnapshot &draft,
              const std::optional<ProjectSnapshot> &result, const std::vector<Command> &commands,
              const std::vector<Id> &held)
{
    Clash clash;
    // What the app linked by itself is an edit of nobody, so for the objects it did not happen.
    auto edited = current;
    auto merged = result;
    for (const auto &entry : origin.queue)
        if (!linkedByApp(entry, current, draft).empty())
        {
            const auto link = linkOf(*entryIn(current, entry.id));
            for (auto *project : {&edited, merged ? &*merged : nullptr})
                if (project != nullptr)
                    for (auto &other : project->queue)
                        if (other.id == entry.id && linkOf(other) == link)
                            std::tie(other.mediaId, other.clipId) = linkOf(entry);
        }
    // A choice leaves with the song that it was made for, and so does the link to a replaced song. When both sides took
    // that song out, nobody edited the entry that pointed to it.
    auto start = origin;
    const auto isGone = [&](const Id &id) { return entryIn(current, id) == nullptr && entryIn(draft, id) == nullptr; };
    for (auto &entry : start.queue)
    {
        if (entry.chosenTransition && isGone(entry.chosenTransition->previousEntryId))
            entry.chosenTransition.reset();
        if (entry.replacesEntryId && isGone(*entry.replacesEntryId))
            entry.replacesEntryId.reset();
    }
    auto before = objectsOf(start), person = objectsOf(edited), ai = objectsOf(draft);
    auto after = merged ? objectsOf(*merged) : Objects{};
    std::unordered_set<std::string> keys;
    for (const auto *objects : {&before, &person, &ai, &after})
        for (const auto &[key, text] : *objects)
            keys.insert(key);
    bool lost = false, timed = false;
    for (const auto &key : keys)
    {
        // An object that does not exist reads as an empty text.
        const bool byPerson = person[key] != before[key], byAi = ai[key] != before[key];
        if (byPerson && byAi && person[key] != ai[key])
            clash.both.push_back(key);
        else
            lost |= after[key] != (byPerson ? person[key] : ai[key]);
        timed |= byAi && (key.starts_with("clip ") || key.starts_with("curve ") || key.starts_with("transition "));
    }
    const auto bpm = current.tempo.bpm;
    const auto because = [&](bool applies, const std::string &reason) {
        if (applies)
            clash.reasons.push_back(reason);
    };
    because(!clash.both.empty(), "both");
    because(timed && bpm != origin.tempo.bpm && bpm != draft.tempo.bpm, "tempo");
    because(!result, "invalid");
    if (result)
    {
        const auto lists = listsOf(origin), final = listsOf(*result);
        auto ofPerson = listsOf(current), ofAi = listsOf(draft);
        for (auto *side : {&ofPerson, &ofAi})
            std::erase_if((*side)["queue"],
                          [&](const Id &id) { return std::find(held.begin(), held.end(), id) != held.end(); });
        because(lost, "lost");
        because(!keepsOrder(lists, ofPerson, final) || !keepsOrder(lists, ofAi, final), "order");
        because(takesOverPlace(origin, current, *result, commands, held), "place");
    }
    return clash;
}
} // namespace

TEST_CASE("Randomized command sequences round-trip through undo and redo", "[command_bus]")
{
    constexpr std::uint64_t kSeeds[] = {42ULL, 1337ULL, 20261219ULL, 99999ULL, 314159ULL};
    int curvesRemovedWithEffect = 0, transitionsRemovedWithClip = 0, transitionsDivided = 0;
    int entriesRemovedWithClip = 0, entriesMoved = 0, choicesMade = 0, choicesRemovedWithSong = 0;
    int entriesReplaced = 0, replacedRemoved = 0;

    for (const auto seed : kSeeds)
    {
        INFO("seed=" << seed);
        std::mt19937_64 rng(seed);
        std::uint64_t idCounter = 1;
        CommandBus bus;

        // history[cursor] == current snapshot; history[0] == initial snapshot.
        std::vector<ProjectSnapshot> history{bus.snapshot()};
        std::size_t cursor = 0;

        auto recordRevision = [&](std::uint64_t revBefore, std::uint64_t revAfter, const ProjectSnapshot &after) {
            if (revAfter != revBefore)
            {
                history.resize(cursor + 1);
                history.push_back(after);
                ++cursor;
            }
        };

        // One long sequence goes far past JUCE's default undo limit.
        const int steps = seed == *std::begin(kSeeds) ? 1500 : 200;
        for (int step = 0; step < steps; ++step)
        {
            INFO("step=" << step << " cursor=" << cursor << " historySize=" << history.size());
            const auto before = bus.snapshot();
            const int mode = static_cast<int>(rng() % 20);

            if (mode == 0 && cursor > 0)
            {
                // Undo then execute a new command (discarding redo branch).
                REQUIRE(bus.undo().ok);
                --cursor;
                REQUIRE(bus.snapshot() == history[cursor]);

                const auto revBefore = bus.revision();
                const auto cmd = AddTrackCommand{deterministicUuid(seed, idCounter), "BranchTrack"};
                const auto res = bus.execute(cmd);
                REQUIRE(res.ok);
                REQUIRE_FALSE(bus.canRedo());
                recordRevision(revBefore, res.revision, bus.snapshot());
            }
            else if (mode == 1)
            {
                // Atomic group (either valid or containing a failing tail command).
                const auto revBefore = bus.revision();
                const bool hadRedo = bus.canRedo();
                std::vector<Command> group;
                const int n = 1 + static_cast<int>(rng() % 3);
                for (int j = 0; j < n; ++j)
                    group.push_back(randomCommand(rng, seed, idCounter, before));
                if (rng() % 3 == 0)
                    for (auto &command : randomEqGroup(rng, seed, idCounter, before))
                        group.push_back(std::move(command));
                if (rng() % 3 == 0)
                    group.push_back(SetProjectTempoCommand{999.0}); // force rollback

                const auto res = bus.executeGroup("RandomGroup", group);
                const auto after = bus.snapshot();
                if (!res.ok)
                {
                    REQUIRE(after == before);
                    REQUIRE(bus.revision() == revBefore);
                    REQUIRE(bus.canRedo() == hadRedo);
                }
                else
                {
                    recordRevision(revBefore, res.revision, after);
                }
            }
            else if (mode == 2)
            {
                // Interactive drag transaction coalesced into one undo step.
                const auto revBefore = bus.revision();
                {
                    ScopedTransaction drag(bus, "RandomDrag");
                    REQUIRE(drag);
                    const int n = 2 + static_cast<int>(rng() % 4);
                    for (int j = 0; j < n; ++j)
                    {
                        if (rng() % 8 == 0)
                            for (const auto &command : randomEqGroup(rng, seed, idCounter, bus.snapshot()))
                                REQUIRE(bus.execute(command).ok);
                        const auto cmd =
                            SetVolumeCommand{std::string(kMasterOutputId), -40.0 + static_cast<double>(rng() % 50)};
                        (void)bus.execute(cmd);
                        if (rng() % 8 == 0)
                            (void)bus.execute(ClearAutomationCommand{std::string(kMasterOutputId), "volumeDb"});
                        else
                            (void)bus.execute(AddAutomationPointsCommand{
                                std::string(kMasterOutputId),
                                "volumeDb",
                                {{static_cast<double>(rng() % 8), -40.0 + static_cast<double>(rng() % 50)}}});
                    }
                }
                recordRevision(revBefore, bus.revision(), bus.snapshot());
            }
            else
            {
                const auto revBefore = bus.revision();
                const bool hadRedo = bus.canRedo();
                const auto further =
                    rng() % 6 == 0 ? commandThatReachesFurther(rng, seed, idCounter, before) : std::nullopt;
                const auto cmd = further ? *further : randomCommand(rng, seed, idCounter, before);
                const auto res = bus.execute(cmd);
                const auto after = bus.snapshot();
                if (!res.ok)
                {
                    REQUIRE(after == before);
                    REQUIRE(bus.revision() == revBefore);
                    REQUIRE(bus.canRedo() == hadRedo);
                }
                else
                {
                    if (const auto *removal = std::get_if<RemoveEffectCommand>(&cmd))
                        curvesRemovedWithEffect += hasCurve(before, removal->effectId) ? 1 : 0;
                    if (std::holds_alternative<DeleteClipCommand>(cmd) ||
                        std::holds_alternative<RemoveTrackCommand>(cmd))
                    {
                        transitionsRemovedWithClip += before.transitions != after.transitions ? 1 : 0;
                        entriesRemovedWithClip += before.queue != after.queue ? 1 : 0;
                    }
                    if (std::holds_alternative<MoveInQueueCommand>(cmd))
                        entriesMoved += before.queue != after.queue ? 1 : 0;
                    if (const auto *addition = std::get_if<AddToQueueCommand>(&cmd))
                        entriesReplaced += after.queue.back().id == addition->id && after.queue.back().replacesEntryId;
                    if (const auto *removal = std::get_if<RemoveFromQueueCommand>(&cmd))
                        replacedRemoved +=
                            std::any_of(before.queue.begin(), before.queue.end(), [&](const QueueEntry &entry) {
                                return entry.replacesEntryId == removal->entryId;
                            });
                    if (std::holds_alternative<SetChosenTransitionCommand>(cmd))
                        choicesMade += before.queue != after.queue ? 1 : 0;
                    if (const auto *removal = std::get_if<RemoveFromQueueCommand>(&cmd))
                        choicesRemovedWithSong +=
                            std::any_of(before.queue.begin(), before.queue.end(), [&](const QueueEntry &entry) {
                                return entry.chosenTransition &&
                                       entry.chosenTransition->previousEntryId == removal->entryId;
                            });
                    if (std::holds_alternative<SplitClipCommand>(cmd))
                        transitionsDivided += before.transitions != after.transitions ? 1 : 0;
                    recordRevision(revBefore, res.revision, after);
                }
            }

            assertModelInvariants(bus.snapshot());
            REQUIRE(bus.snapshot() == history[cursor]);
        }

        // Undo all the way to the initial state, verifying every intermediate snapshot.
        while (cursor > 0)
        {
            INFO("undoing to cursor=" << (cursor - 1));
            REQUIRE(bus.canUndo());
            REQUIRE(bus.undo().ok);
            --cursor;
            REQUIRE(bus.snapshot() == history[cursor]);
        }
        REQUIRE_FALSE(bus.canUndo());
        REQUIRE(bus.snapshot() == history.front());

        // Redo all the way to the final state, verifying every intermediate snapshot.
        while (cursor + 1 < history.size())
        {
            INFO("redoing to cursor=" << (cursor + 1));
            REQUIRE(bus.canRedo());
            REQUIRE(bus.redo().ok);
            ++cursor;
            REQUIRE(bus.snapshot() == history[cursor]);
        }
        REQUIRE_FALSE(bus.canRedo());
        REQUIRE(bus.snapshot() == history.back());
    }
    // Guards against sequences that stop exercising the rule.
    CHECK(curvesRemovedWithEffect > 10);
    CHECK(transitionsRemovedWithClip > 5);
    CHECK(transitionsDivided > 2);
    CHECK(entriesRemovedWithClip > 5);
    CHECK(entriesMoved > 10);
    CHECK(choicesMade > 10);
    CHECK(choicesRemovedWithSong > 5);
    CHECK(entriesReplaced > 5);
    CHECK(replacedRemoved > 0);
}

// The reference is two projects per edit of the person: the one right before it, which undo must give
// back, and the one with it plus what the app assembled behind it, which redo must give back.
TEST_CASE("Random automatic steps never cost the person an undo or a redo", "[command_bus][history]")
{
    struct Edit
    {
        ProjectSnapshot before;
        ProjectSnapshot after;
    };
    int travels = 0, assembledOverRedo = 0, refusals = 0, additions = 0, skips = 0, skippedAll = 0;

    for (const std::uint64_t seed : {7ULL, 1984ULL, 20261223ULL, 271828ULL, 777777ULL})
    {
        INFO("seed=" << seed);
        std::mt19937_64 rng(seed);
        std::uint64_t idCounter = 1;
        CommandBus bus;
        std::vector<Edit> edits;
        std::size_t done = 0;
        auto current = bus.snapshot();
        int notifications = 0;
        ProjectSnapshot heard;
        bus.addObserver([&](const ChangeEvent &) {
            ++notifications;
            heard = bus.snapshot();
        });

        const auto randomGroup = [&] {
            std::vector<Command> group;
            if (rng() % 4 == 0)
                group = randomEqGroup(rng, seed, idCounter, current);
            for (auto left = 1 + rng() % 2; left > 0; --left)
                group.push_back(randomCommand(rng, seed, idCounter, current));
            return group;
        };
        // What the group does to a project, worked out by a bus without any history.
        const auto applied = [](const ProjectSnapshot &project,
                                const std::vector<Command> &group) -> std::optional<ProjectSnapshot> {
            auto other = CommandBus::fromSnapshot(project);
            REQUIRE(other);
            if (!other.bus->executeGroup("Reference", group).ok)
                return std::nullopt;
            return other.bus->snapshot();
        };
        const auto travel = [&](bool undo) {
            const auto left = undo ? done : edits.size() - done;
            const auto kind = rng() % 4;
            const bool reviews = kind != 3;
            // Now and then the review skips some steps, or all that are left.
            const auto skipping = reviews && rng() % 4 == 0 ? 1 + static_cast<std::size_t>(rng() % 2) : 0;
            const bool possible = left > skipping;
            const auto resultOf = [&](std::size_t skipped) {
                return undo ? edits[done - 1 - skipped].before : edits[done + skipped].after;
            };
            const auto proposed = possible ? resultOf(skipping) : current;
            auto expected = std::optional(proposed);
            HistoryDecision decision;
            if (kind == 0)
            {
                decision.refusal = "No";
                expected.reset();
            }
            else if (kind == 1)
            {
                decision.automaticCommands = randomGroup();
                expected = applied(proposed, decision.automaticCommands);
            }
            std::size_t asked = 0;
            const HistoryReview review = [&](const ProjectSnapshot &from, const ProjectSnapshot &to) {
                REQUIRE(from == current);
                REQUIRE(to == resultOf(asked));
                return asked++ < skipping ? HistoryDecision{std::nullopt, {}, true} : decision;
            };
            const auto result =
                undo ? bus.undo(reviews ? review : HistoryReview{}) : bus.redo(reviews ? review : HistoryReview{});
            REQUIRE(asked == (reviews ? std::min(left, skipping + 1) : 0));
            REQUIRE(result.ok == (possible && expected.has_value()));
            if (!result.ok)
            {
                refusals += possible ? 1 : 0;
                skippedAll += left > 0 && !possible ? 1 : 0;
                return;
            }
            skips += skipping > 0 ? 1 : 0;
            ++travels;
            additions += *expected != proposed ? 1 : 0;
            current = *expected;
            done = undo ? done - 1 - skipping : done + 1 + skipping;
            // On the newest edit, what was added on top is behind that edit from now on.
            if (!undo && done == edits.size())
                edits.back().after = current;
        };

        for (int step = 0; step < 750; ++step)
        {
            INFO("step=" << step << " done=" << done << " edits=" << edits.size());
            const auto revision = bus.revision();
            notifications = 0;
            switch (rng() % 8)
            {
            case 0:
            case 1:
            case 2: {
                const auto group = randomGroup();
                const auto expected = applied(current, group);
                const auto result = bus.executeAutomaticGroup("Automatic", group);
                REQUIRE(result.ok == expected.has_value());
                if (expected && *expected != current)
                {
                    current = *expected;
                    if (done < edits.size())
                        ++assembledOverRedo;
                    else if (done > 0)
                        edits.back().after = current;
                }
                break;
            }
            case 3:
            case 4: {
                if (rng() % 4 == 0)
                {
                    ScopedTransaction drag(bus, "Drag");
                    for (int move = 0; move < 3; ++move)
                        REQUIRE(bus.execute(SetProjectTempoCommand{60.0 + static_cast<double>(rng() % 140)}).ok);
                    REQUIRE_FALSE(bus.executeAutomaticGroup("Automatic", randomGroup()).ok);
                }
                else
                    (void)bus.execute(randomCommand(rng, seed, idCounter, current));
                if (bus.revision() != revision)
                {
                    edits.resize(done);
                    // What was assembled over the redo is behind the edit before from now on.
                    if (done > 0)
                        edits.back().after = current;
                    edits.push_back({current, bus.snapshot()});
                    ++done;
                    current = edits.back().after;
                }
                break;
            }
            default:
                travel(rng() % 5 < 3);
                break;
            }
            REQUIRE(bus.snapshot() == current);
            REQUIRE(bus.canUndo() == (done > 0));
            REQUIRE(bus.canRedo() == (done < edits.size()));
            REQUIRE(notifications == static_cast<int>(bus.revision() - revision));
            if (notifications > 0)
                REQUIRE(heard == current);
        }

        // The person still reaches every edit, with the app assembling at each step.
        const auto assemble = [&] {
            REQUIRE(
                bus.executeAutomaticGroup("Automatic", {AddTrackCommand{deterministicUuid(seed, idCounter), "A"}}).ok);
        };
        while (done > 0)
        {
            REQUIRE(bus.undo().ok);
            REQUIRE(bus.snapshot() == edits[--done].before);
            assemble();
        }
        REQUIRE_FALSE(bus.canUndo());
        while (done < edits.size())
        {
            REQUIRE(bus.redo().ok);
            REQUIRE(bus.snapshot() == edits[done++].after);
            if (done < edits.size())
                assemble();
        }
        REQUIRE_FALSE(bus.canRedo());
    }

    // Guards against sequences that stop exercising the rules.
    CHECK(travels > 200);
    CHECK(assembledOverRedo > 50);
    CHECK(refusals > 50);
    CHECK(additions > 20);
    CHECK(skips > 20);
    CHECK(skippedAll > 5);
}

TEST_CASE("Random edits of the person and of a request either conflict or are all in the result", "[draft]")
{
    std::map<std::string, int> outcomes;
    // The changes of the app to a song that the AI moved or took out, in the requests that still enter.
    std::map<std::string, int> links;
    int freedByHeld = 0, linkedByBoth = 0;
    for (const std::uint64_t seed : {11ULL, 2001ULL, 20261225ULL, 161803ULL})
    {
        INFO("seed=" << seed);
        std::mt19937_64 rng(seed);
        std::uint64_t idCounter = 1;
        const auto newId = [&] { return deterministicUuid(seed, idCounter); };
        // A small project, so that the two sides meet often.
        CommandBus first;
        const auto send = newId();
        std::vector<Command> songs{AddBusCommand{send, "Send"}};
        for (double beat = 0; beat < 48; beat += 16)
        {
            const auto media = newId(), track = newId(), clip = newId(), entry = newId();
            songs.insert(songs.end(),
                         {ImportMediaCommand{media, "media/x.wav", "", 480000}, AddTrackCommand{track, "Song"},
                          CreateClipCommand{clip, track, media, beat, 0, 480000},
                          AddEffectCommand{newId(), track, "eq3", {}}, AddEffectCommand{newId(), track, "delay", {}},
                          AddEffectCommand{newId(), track, "limiter", {}}, AddToQueueCommand{entry, "x.mp3"},
                          LinkQueueEntryCommand{entry, media, clip}});
            // For the app to give the song another clip.
            songs.push_back(CreateClipCommand{newId(), track, media, beat + 64, 0, 480000});
        }
        // One that was not read yet, and one that is not in the mix yet.
        const auto far = newId(), farMedia = newId(), farTrack = newId();
        songs.insert(songs.end(),
                     {AddToQueueCommand{newId(), "late.mp3"}, AddToQueueCommand{far, "far.mp3"},
                      ImportMediaCommand{farMedia, "media/far.wav", "", 480000}, AddTrackCommand{farTrack, "Far"},
                      CreateClipCommand{newId(), farTrack, farMedia, 48, 0, 480000},
                      LinkQueueEntryCommand{far, farMedia}});
        REQUIRE(first.executeGroup("Songs", songs).ok);
        const auto small = first.snapshot();

        for (int round = 0; round < 180; ++round)
        {
            INFO("round=" << round);
            const auto person = CommandBus::fromSnapshot(small);
            REQUIRE(person);
            auto &bus = *person.bus;
            // The song that both sides want to change, when there is one.
            std::optional<Id> shared;
            // Any edit, or one of the few that the other side is probably doing too. Otherwise they would seldom meet.
            const auto randomEdit = [&](const CommandBus &project, std::uint64_t kind) -> Command {
                const auto now = project.snapshot();
                const auto pick = [&](const auto &items) { return items[rng() % items.size()]; };
                const auto pickSong = [&] {
                    const auto *entry = shared && rng() % 4 != 0 ? entryIn(now, *shared) : nullptr;
                    return entry != nullptr ? *entry : pick(now.queue);
                };
                if (kind == 0 && !now.tracks.empty())
                    return ReorderTrackCommand{pick(now.tracks).id, rng() % now.tracks.size()};
                if (kind == 1 && !now.tracks.empty() && !now.tracks.front().effects.empty())
                {
                    const auto &[id, name, mixer, effects, clips, curves] = now.tracks.front();
                    return ReorderEffectCommand{id, pick(effects).id, rng() % effects.size()};
                }
                if (kind == 2 && !now.queue.empty())
                {
                    // Mostly fixed, as whoever chooses a place does. The app keeps it as it was.
                    const auto entry = pickSong();
                    return MoveInQueueCommand{entry.id, pick(now.queue).id, entry.fixed || rng() % 4 != 0};
                }
                if (kind == 6 && !now.queue.empty())
                {
                    // What the app does by itself: only the clip changes, unless the song was not read yet.
                    const auto entry = pickSong();
                    std::vector<std::pair<Id, Id>> clips;
                    for (const auto &track : now.tracks)
                        for (const auto &clip : track.clips)
                            if (!entry.mediaId || clip.mediaId == *entry.mediaId)
                                clips.emplace_back(clip.mediaId, clip.id);
                    if (entry.mediaId && (clips.empty() || rng() % 3 == 0))
                        return LinkQueueEntryCommand{entry.id, *entry.mediaId};
                    if (!clips.empty())
                    {
                        const auto [media, clip] = pick(clips);
                        return LinkQueueEntryCommand{entry.id, media,
                                                     rng() % 4 == 0 ? std::nullopt : std::optional(clip)};
                    }
                }
                if (kind == 7 && !now.queue.empty())
                    return RemoveFromQueueCommand{pickSong().id};
                if (kind == 3 && !now.tracks.empty())
                    return RemoveTrackCommand{pick(now.tracks).id};
                if ((kind == 4 || kind == 5) && rng() % 2 == 0)
                    return SetProjectTempoCommand{100.0 + static_cast<double>(rng() % 3)};
                if (const auto clips = collectAllClipIds(now); (kind == 4 || kind == 5) && !clips.empty())
                    return MoveClipCommand{pick(clips), pick(now.tracks).id, static_cast<double>(rng() % 64)};
                return randomCommand(rng, seed, idCounter, now);
            };
            for (int step = 0; step < 4; ++step)
                (void)bus.execute(randomCommand(rng, seed, idCounter, bus.snapshot()));

            auto personKind = rng() % 10, aiKind = rng() % 2 == 0 ? personKind : rng() % 10;
            // In half of the rounds both sides are at the queue, as in the Sala.
            if (rng() % 2 == 0)
            {
                personKind = rng() % 2 == 0 ? 2 : 6;
                aiKind = std::array{2, 2, 6, 7}[rng() % 4];
            }
            const auto origin = bus.snapshot();
            if (!origin.queue.empty() && rng() % 2 == 0)
                shared = origin.queue[rng() % origin.queue.size()].id;
            const auto ai = CommandBus::fromSnapshot(origin);
            REQUIRE(ai);
            std::vector<Command> commands;
            const auto ask = [&](const Command &command) {
                const auto revision = ai.bus->revision();
                if (ai.bus->execute(command).ok && ai.bus->revision() != revision)
                    commands.push_back(command);
            };
            // Random edits seldom meet in these ways, so in some rounds each side does only what it takes.
            std::vector<Command> meeting;
            const auto scene = rng() % 16;
            if (const auto &queue = origin.queue; scene < 2 && queue.size() > 2)
            {
                // Three places, in their order.
                const auto count = queue.size();
                const auto i = rng() % (count - 2), j = i + 1 + rng() % (count - 2 - i),
                           k = j + 1 + rng() % (count - 1 - j);
                const auto justBefore = [&](std::size_t place) {
                    return place == 0 ? std::nullopt : std::optional(queue[place - 1].id);
                };
                // The app brings a song to the front, where the held ones are, and the AI puts another one before the
                // place that it had.
                if (scene == 0)
                    meeting = {MoveInQueueCommand{queue[j].id, std::nullopt, queue[j].fixed},
                               MoveInQueueCommand{queue[k].id, justBefore(j)}};
                // Both move the same song to the same side, and the AI moves it further.
                else if (rng() % 2 == 0)
                    meeting = {MoveInQueueCommand{queue[k].id, justBefore(j)},
                               MoveInQueueCommand{queue[k].id, justBefore(i)}};
                else
                    meeting = {MoveInQueueCommand{queue[i].id, queue[j].id},
                               MoveInQueueCommand{queue[i].id, queue[k].id}};
            }
            else if (scene < 5 && !queue.empty())
            {
                // The app links a song that the AI moves, links or takes out. First which of the four changes it is,
                // because few songs may have some of them.
                const auto change = rng() % 4;
                std::vector<LinkQueueEntryCommand> choices;
                for (const auto &entry : queue)
                {
                    const bool isRead = entry.mediaId.has_value(), isInMix = entry.clipId.has_value();
                    if (change == 3 && isInMix)
                        choices.push_back({entry.id, *entry.mediaId});
                    if (change == 3 || isRead != (change > 0) || isInMix != (change > 1))
                        continue;
                    for (const auto &track : origin.tracks)
                        for (const auto &clip : track.clips)
                            if ((!isRead || clip.mediaId == *entry.mediaId) &&
                                std::none_of(queue.begin(), queue.end(),
                                             [&](const QueueEntry &other) { return other.clipId == clip.id; }))
                                choices.push_back({entry.id, clip.mediaId, clip.id});
                }
                if (!choices.empty())
                {
                    const auto link = choices[rng() % choices.size()];
                    shared = link.entryId;
                    meeting = {link, randomEdit(*ai.bus, std::array{2, 2, 6, 7}[rng() % 4])};
                }
            }
            else if (const auto clips = collectAllClipIds(origin); scene == 5 && !clips.empty())
                // The person changes the tempo, and the AI something that is placed in beats.
                meeting = {SetProjectTempoCommand{origin.tempo.bpm < 120 ? 140.0 : 90.0},
                           MoveClipCommand{clips[rng() % clips.size()], origin.tracks[rng() % origin.tracks.size()].id,
                                           100.0 + static_cast<double>(rng() % 64)}};
            if (!meeting.empty())
            {
                (void)bus.execute(meeting[0]);
                ask(meeting[1]);
            }
            else
            {
                for (auto left = 1 + rng() % 4; left > 0; --left)
                    ask(randomEdit(*ai.bus, aiKind));
                const auto master = origin.master.volumeDb;
                const bool cameBack = rng() % 4 == 0;
                // Leaves no trace in the draft, but applying it takes back what the person did to the same volume.
                if (cameBack)
                    for (const auto change : {-1.0, 0.0})
                        ask(SetVolumeCommand{Id{kMasterOutputId}, master + change});

                for (auto left = 1 + rng() % 4; left > 0; --left)
                {
                    const auto kind = rng() % 6;
                    if (kind > 1)
                        (void)bus.execute(randomEdit(bus, personKind));
                    else if (bus.undo().ok && kind == 1)
                        REQUIRE(bus.redo().ok);
                }

                if (cameBack && rng() % 2 == 0)
                    (void)bus.execute(SetVolumeCommand{Id{kMasterOutputId}, master - 3});
            }

            const auto current = bus.snapshot(), draft = ai.bus->snapshot();
            const auto applied = CommandBus::fromSnapshot(current);
            const bool valid = commands.empty() || applied.bus->executeGroup("Request", commands).ok;
            const auto result = valid ? std::optional(applied.bus->snapshot()) : std::nullopt;
            // The songs that already played are the first ones of the queue.
            std::vector<Id> held;
            if (rng() % 2 == 0)
                for (std::size_t i = 0, count = 1 + rng() % 2; i < std::min(count, current.queue.size()); ++i)
                    held.push_back(current.queue[i].id);
            const auto clash = clashOf(origin, current, draft, result, commands, held);
            const auto conflicts = findDraftConflicts(origin, current, draft, commands, held);
            INFO("reasons=" << Catch::StringMaker<std::vector<std::string>>::convert(clash.reasons));
            REQUIRE(conflicts.empty() == clash.reasons.empty());
            // Only a reason that comes alone shows that nothing else covers for it.
            if (clash.reasons.size() < 2)
                ++outcomes[clash.reasons.empty() ? "together" : clash.reasons.front()];

            if (clash.reasons.empty() && !clashOf(origin, current, draft, result, commands, {}).reasons.empty())
                ++freedByHeld;
            for (const auto &entry : origin.queue)
            {
                const auto *now = entryIn(current, entry.id), *wanted = entryIn(draft, entry.id);
                const bool isAsked = std::any_of(commands.begin(), commands.end(), [&](const Command &command) {
                    const auto *move = std::get_if<MoveInQueueCommand>(&command);
                    return wanted == nullptr || (move != nullptr && move->entryId == entry.id);
                });
                if (const auto change = linkedByApp(entry, current, draft);
                    !change.empty() && isAsked && clash.reasons.empty())
                    ++links[change];
                if (now != nullptr && wanted != nullptr && linkOf(*now) != linkOf(entry) &&
                    linkOf(*wanted) != linkOf(entry) && linkOf(*now) != linkOf(*wanted))
                    ++linkedByBoth;
            }

            // Whatever both sides changed is named, and by something that a person can read.
            for (const auto &key : clash.both)
                REQUIRE(std::any_of(conflicts.begin(), conflicts.end(), [&](const DraftConflict &conflict) {
                    const auto kind = static_cast<std::size_t>(conflict.kind);
                    if (kind >= std::size(kObjectKinds))
                        return false;
                    const bool single = conflict.kind == ConflictKind::QueueShuffle ||
                                        conflict.kind == ConflictKind::Tempo || conflict.kind == ConflictKind::Master;
                    return key.starts_with(std::string(kObjectKinds[kind]) + (single ? "" : conflict.id));
                }));
            for (const auto &conflict : conflicts)
            {
                const bool ofProject = conflict.id == origin.id || conflict.id == kMasterOutputId;
                const bool ofMaster = conflict.kind == ConflictKind::Effect;
                REQUIRE((ofProject || ofMaster || !conflict.name.empty()));
                REQUIRE_FALSE(isValidUuid(conflict.name));
            }
        }
    }
    // Guards against sequences that stop exercising the rules.
    CHECK(outcomes["together"] > 80);
    CHECK(outcomes["invalid"] > 5);
    CHECK(outcomes["both"] > 5);
    CHECK(outcomes["lost"] > 5);
    CHECK(outcomes["tempo"] > 2);
    CHECK(outcomes["order"] > 2);
    CHECK(outcomes["place"] > 2);
    CHECK(freedByHeld > 2);
    CHECK(linkedByBoth > 2);
    CHECK(links["read"] > 2);
    CHECK(links["clip filled"] > 2);
    CHECK(links["clip changed"] > 2);
    CHECK(links["clip cleared"] > 2);
}
