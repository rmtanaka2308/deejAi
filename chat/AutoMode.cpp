#include "AutoMode.h"

#include "AutoOrder.h"
#include "QueueChanges.h"
#include "QueueEdits.h"
#include "QueueOrder.h"
#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <set>
#include <utility>
#include <variant>

namespace deejai::chat
{
namespace
{
using namespace std::chrono_literals;

constexpr auto kDebounce = 2s;
constexpr auto kMaxBatchWait = 60s;
constexpr auto kCooldown = 15s;
constexpr auto kCapWindow = 30min;
constexpr std::size_t kMaxRoundsInWindow = 10;
constexpr std::size_t kMaxMashupsPerRound = 3;
// Start a partial round before Room's 30 s imminent-transition lock freezes the next transition.
constexpr double kTransitionUrgencySeconds = 35.0;
// Minimum fluency cost improvement required to accept a pure reorder without pointless churn.
constexpr double kFluencyMargin = 1.0;

constexpr auto kWaitingCap =
    "Limite de rodadas atingido. O modo automático continua ligado e retoma assim que a janela liberar.";

const MediaItem *findMedia(const ProjectSnapshot &project, const Id &id)
{
    const auto found = std::ranges::find(project.media, id, &MediaItem::id);
    return found == project.media.end() ? nullptr : &*found;
}

bool isMashupEntry(const ProjectSnapshot &project, const QueueEntry &entry)
{
    if (!entry.mediaId)
        return false;
    const auto *media = findMedia(project, *entry.mediaId);
    return media && media->mashup.has_value();
}

bool isBridgeEntry(const ProjectSnapshot &project, const QueueEntry &entry)
{
    if (!entry.mediaId)
        return false;
    const auto *media = findMedia(project, *entry.mediaId);
    return media && media->mashup && media->mashup->bridge;
}

std::vector<Id> nonBridgeIds(const ProjectSnapshot &project, const std::vector<QueueEntry> &queue)
{
    std::vector<Id> ids;
    ids.reserve(queue.size());
    for (const auto &entry : queue)
        if (!isBridgeEntry(project, entry))
            ids.push_back(entry.id);
    return ids;
}

std::optional<Id> predecessorIn(const std::vector<Id> &ids, const Id &target)
{
    const auto found = std::ranges::find(ids, target);
    if (found == ids.end() || found == ids.begin())
        return std::nullopt;
    return *std::prev(found);
}

// Fluency cost of a queue order using the same weights and rules as mix::orderQueue (mix/QueueOrder.h).
// Returns nullopt when fewer than two entries have audio analyses to compare.
std::optional<double> fluencyCost(const std::vector<QueueEntry> &queue, const room::Room &room)
{
    const mix::OrderWeights w{};
    std::vector<std::optional<mix::SongTraits>> traits;
    traits.reserve(queue.size());
    std::size_t analyzed = 0;
    double weakest = 0.0;
    for (const auto &entry : queue)
    {
        std::optional<mix::SongTraits> t;
        if (entry.mediaId)
            if (const auto analysis = room.analysisOf(*entry.mediaId))
            {
                t = mix::describeSong(*analysis);
                weakest = std::min(weakest, t->energyDbfs);
                ++analyzed;
            }
        traits.push_back(std::move(t));
    }
    if (analyzed < 2)
        return std::nullopt;

    const auto dropCost = [&](double drop) {
        const double sharp = std::max(0.0, drop - w.sharpDropDb);
        const double felt = std::max(0.0, drop) + (w.sharpDropFactor - 1.0) * sharp;
        return std::min(w.maxDrop, w.dropPerDb * felt);
    };

    double total = 0.0;
    double groupBpm = 0.0;
    for (std::size_t i = 0; i < queue.size(); ++i)
    {
        const auto &cur = traits[i];
        if (i == 0)
        {
            if (cur)
            {
                total += dropCost(cur->energyDbfs - weakest);
                groupBpm = cur->bpm.value_or(0.0);
            }
            continue;
        }
        const auto &prev = traits[i - 1];
        if (!prev || !cur)
        {
            total += w.groupChange;
            groupBpm = cur ? cur->bpm.value_or(0.0) : 0.0;
            continue;
        }
        const double energy = dropCost(prev->energyDbfs - cur->energyDbfs);
        double keyCost = 0.0;
        if (!prev->key || !cur->key)
            keyCost = w.keyUnknown;
        else if (!media::keysCompatible(*prev->key, *cur->key))
            keyCost = w.keyClash;

        bool canMeet = false;
        if (prev->bpm && cur->bpm)
        {
            const double ratio = *cur->bpm / *prev->bpm;
            canMeet = ratio < 3.0 && ratio > 1.0 / 3.0;
        }
        const double curBpm = cur->bpm.value_or(0.0);
        const bool hasBeat = groupBpm > 0.0 && curBpm > 0.0;
        const double speed = hasBeat ? mix::speedToFollow(groupBpm, curBpm, 10) : 1.0;
        const bool fits = canMeet && hasBeat && speed >= mix::kMinSpeed && speed <= mix::kMaxSpeed;
        if (fits)
        {
            const double stretch = (speed - 1.0) / (mix::kMaxSpeed - 1.0);
            total += energy + keyCost + w.stretch * stretch * stretch;
        }
        else
        {
            const double jump = hasBeat ? std::min(1.0, std::abs(std::log2(speed)) / 0.5) * w.speedJump : 0.0;
            const double change = w.groupChange + (prev->bpm && cur->bpm ? 0.0 : keyCost);
            total += energy + change + jump;
            groupBpm = curBpm;
        }

        // Repeat penalty matching mix::OrderWeights::repeat.
        for (int between = 0; between < w.repeatGap && static_cast<std::size_t>(between) < i; ++between)
        {
            const auto &earlier = traits[i - 1 - static_cast<std::size_t>(between)];
            if (earlier && earlier->audioSha256 == cur->audioSha256)
            {
                total += w.repeat * (1.0 - static_cast<double>(between) / w.repeatGap);
                break;
            }
        }
    }
    return total;
}

std::string summarizeChanges(const std::vector<Change> &changes)
{
    std::string out;
    for (const auto &change : changes)
    {
        if (!out.empty())
            out += "; ";
        out += change.what;
        if (!change.before.empty() && !change.after.empty())
            out += " (de " + change.before + " para " + change.after + ")";
        else if (!change.after.empty())
            out += ": " + change.after;
    }
    return out;
}

std::optional<double> secondsUntilNextChange(const room::Room &room, const Transport &transport)
{
    const auto status = transport.status();
    if (status.state != Transport::State::playing || status.sampleRate <= 0)
        return std::nullopt;
    const auto state = room.state();
    if (!state.playback)
        return std::nullopt;
    return double(state.playback->changeSample - status.sample) / double(status.sampleRate);
}

bool areNeighbors(const std::vector<QueueEntry> &queue, const Id &voice, const Id &base)
{
    const auto first = std::ranges::find(queue, voice, &QueueEntry::id);
    return first != queue.end() && std::next(first) != queue.end() && std::next(first)->id == base;
}

// Longest common subsequence of surviving entries, preferring to keep songs not in `movedHints` on ties so only the
// dragged song(s) leave the subsequence rather than every song shifted across by the drag.
std::set<Id> stableOrderEntries(const std::vector<Id> &oldCommon, const std::vector<Id> &newCommon,
                                const std::set<Id> &movedHints)
{
    const auto n = oldCommon.size(), m = newCommon.size();
    // Score = length * (n + 1) + keptUnhinted, so maximum length always wins and ties prefer unhinted songs.
    const std::size_t weight = n + 1;
    std::vector<std::vector<std::size_t>> dp(n + 1, std::vector<std::size_t>(m + 1, 0));
    for (std::size_t i = n; i-- > 0;)
        for (std::size_t j = m; j-- > 0;)
        {
            if (oldCommon[i] == newCommon[j])
                dp[i][j] = dp[i + 1][j + 1] + weight + (movedHints.contains(oldCommon[i]) ? 0 : 1);
            else
                dp[i][j] = std::max(dp[i + 1][j], dp[i][j + 1]);
        }
    std::set<Id> kept;
    std::size_t i = 0, j = 0;
    while (i < n && j < m)
    {
        if (oldCommon[i] == newCommon[j] &&
            dp[i][j] == dp[i + 1][j + 1] + weight + (movedHints.contains(oldCommon[i]) ? 0 : 1))
        {
            kept.insert(oldCommon[i]);
            ++i;
            ++j;
        }
        else if (dp[i + 1][j] >= dp[i][j + 1])
            ++i;
        else
            ++j;
    }
    return kept;
}
} // namespace

void AutoModeController::attach(const CommandBus &bus, const SongAnalyses &analyses)
{
    detach();
    const auto snap = bus.snapshot();
    lastObservedEdit_ = bus.lastEdit();
    lastObservedQueue_ = snap.queue;
    std::size_t pending = 0;
    pendingKey_ = triggerOf(snap, analyses, pending);
}

void AutoModeController::detach()
{
    state_ = {};
    orderHold_ = {};
    aiMoved_.clear();
    aiTransitions_.clear();
    lastObservedEdit_.reset();
    lastObservedQueue_.clear();
    pendingAffectedIds_.clear();
    appliedRounds_.clear();
    undoneRounds_.clear();
    lastTriggered_.reset();
    pendingKey_.reset();
    batchStartedAt_.reset();
    lastChangeAt_.reset();
    triggerImmediately_ = false;
    retryAfterPreempt_ = false;
    lastRoundEndedAt_.reset();
    roundStarts_.clear();
    active_.reset();
    pendingMashups_.clear();
    triedMashups_.clear();
    continueMashups_ = false;
}

AutoMode AutoModeController::state() const
{
    return state_;
}

void AutoModeController::turnOn(Time, const CommandBus &bus, room::Room &room, const SongAnalyses &analyses)
{
    state_.on = true;
    state_.problem.reset();
    state_.waiting.reset();
    orderHold_ = room.holdOrder();
    observeHistory(bus);
    std::size_t pending = 0;
    pendingKey_ = triggerOf(bus.snapshot(), analyses, pending);
    batchStartedAt_.reset();
    lastChangeAt_.reset();
    triggerImmediately_ = true;
    retryAfterPreempt_ = false;
}

void AutoModeController::turnOff(room::Room *room)
{
    if (room)
        room->acceptCurrentOrder();
    state_.on = false;
    state_.waiting.reset();
    orderHold_ = {};
    active_.reset();
    pendingMashups_.clear();
    continueMashups_ = false;
    triggerImmediately_ = false;
    retryAfterPreempt_ = false;
    batchStartedAt_.reset();
    lastChangeAt_.reset();
}

void AutoModeController::failOff(Problem problem, room::Room *room)
{
    turnOff(room);
    state_.problem = std::move(problem);
}

void AutoModeController::observeHistory(const CommandBus &bus)
{
    // Detect undone automatic rounds first.
    for (auto it = appliedRounds_.begin(); it != appliedRounds_.end();)
    {
        if (!bus.isDone(it->edit))
        {
            undoneRounds_.push_back(std::move(*it));
            it = appliedRounds_.erase(it);
        }
        else
            ++it;
    }

    const auto currentEdit = bus.lastEdit();
    if (currentEdit == lastObservedEdit_)
        return;

    const auto currentQueue = bus.queue();
    // Subsequence of surviving entries in old vs new queue: any entry whose relative position changed was moved by the
    // person (not merely shifted by an add/remove/bridge-mashup elsewhere).
    std::set<Id> currentIds, oldIds;
    for (const auto &entry : currentQueue)
        currentIds.insert(entry.id);
    for (const auto &entry : lastObservedQueue_)
        oldIds.insert(entry.id);

    std::vector<Id> oldCommon, newCommon;
    for (const auto &entry : lastObservedQueue_)
        if (currentIds.contains(entry.id))
            oldCommon.push_back(entry.id);
    for (const auto &entry : currentQueue)
        if (oldIds.contains(entry.id))
            newCommon.push_back(entry.id);

    const auto stable = stableOrderEntries(oldCommon, newCommon, pendingAffectedIds_);

    for (const auto &entry : currentQueue)
    {
        bool personTouched = false;
        if (const auto aiTrans = aiTransitions_.find(entry.id); aiTrans != aiTransitions_.end())
        {
            if (!entry.chosenTransition || *entry.chosenTransition != aiTrans->second)
            {
                aiTransitions_.erase(aiTrans);
                personTouched = true;
            }
        }
        if (aiMoved_.contains(entry.id))
        {
            if (!entry.fixed)
                aiMoved_.erase(entry.id);
            else if (oldIds.contains(entry.id) && !stable.contains(entry.id))
                personTouched = true;
        }
        if (personTouched)
        {
            aiMoved_.erase(entry.id);
            aiTransitions_.erase(entry.id);
        }
    }

    // Prune deleted entries.
    std::erase_if(aiMoved_, [&](const Id &id) { return !currentIds.contains(id); });
    std::erase_if(aiTransitions_, [&](const auto &pair) { return !currentIds.contains(pair.first); });

    lastObservedEdit_ = currentEdit;
    lastObservedQueue_ = currentQueue;
    pendingAffectedIds_.clear();
}

void AutoModeController::onProjectChanged(Time now, const CommandBus &bus, const SongAnalyses &analyses,
                                          const std::vector<Id> &affectedIds)
{
    if (bus.lastEdit() != lastObservedEdit_)
        pendingAffectedIds_.insert(affectedIds.begin(), affectedIds.end());
    if (!state_.on)
        return;
    std::size_t pending = 0;
    const auto key = triggerOf(bus.snapshot(), analyses, pending);
    if (!pendingKey_ || *pendingKey_ != key)
    {
        pendingKey_ = key;
        if (!batchStartedAt_)
            batchStartedAt_ = now;
        lastChangeAt_ = now;
    }
}

void AutoModeController::absorbManualRequest(const CommandBus &bus, const SongAnalyses &analyses,
                                             const std::vector<Id> &addedSongs, const std::vector<Id> &removedSongs)
{
    observeHistory(bus);
    if (!lastTriggered_)
        return;
    const auto project = bus.snapshot();
    std::erase_if(lastTriggered_->entries,
                  [&](const auto &item) { return std::ranges::find(removedSongs, item.first) != removedSongs.end(); });
    for (const auto &added : addedSongs)
    {
        const auto entry = std::ranges::find(project.queue, added, &QueueEntry::id);
        if (entry == project.queue.end() || isMashupEntry(project, *entry))
            continue;
        const bool isPending =
            !entry->mediaId || analyses.read(*entry->mediaId, std::nullopt).state == SongAnalyses::State::Pending;
        const auto existing = std::ranges::find(lastTriggered_->entries, added, &std::pair<Id, int>::first);
        if (existing != lastTriggered_->entries.end())
            existing->second = isPending ? 0 : 1;
        else
            lastTriggered_->entries.emplace_back(added, isPending ? 0 : 1);
    }
    std::ranges::sort(lastTriggered_->entries);
}

AutoModeController::TriggerKey AutoModeController::triggerOf(const ProjectSnapshot &project,
                                                             const SongAnalyses &analyses, std::size_t &pendingOut)
{
    pendingOut = 0;
    TriggerKey key;
    for (const auto &entry : project.queue)
    {
        if (isMashupEntry(project, entry))
            continue;
        const bool isPending =
            !entry.mediaId || analyses.read(*entry.mediaId, std::nullopt).state == SongAnalyses::State::Pending;
        if (isPending)
            ++pendingOut;
        key.entries.emplace_back(entry.id, isPending ? 0 : 1);
    }
    std::ranges::sort(key.entries);
    return key;
}

AutoModeController::RoundDiff AutoModeController::diffOf(const ProjectSnapshot &before, const ProjectSnapshot &after,
                                                         const std::vector<Command> &commands)
{
    RoundDiff diff;
    const auto afterIds = nonBridgeIds(after, after.queue);
    const auto beforeIds = nonBridgeIds(before, before.queue);
    std::set<Id> movedSongs;
    for (const auto &command : commands)
    {
        if (const auto *move = std::get_if<MoveInQueueCommand>(&command); move && move->fixed)
            movedSongs.insert(move->entryId);
        else if (const auto *choice = std::get_if<SetChosenTransitionCommand>(&command))
        {
            const auto *afterEntry = room::pairedChoice(after.queue, choice->entryId);
            const auto *beforeEntry = room::pairedChoice(before.queue, choice->entryId);
            if (afterEntry && afterEntry->chosenTransition &&
                (!beforeEntry || beforeEntry->chosenTransition != afterEntry->chosenTransition))
                diff.transitions[choice->entryId] = *afterEntry->chosenTransition;
        }
    }
    for (const auto &song : movedSongs)
    {
        const auto afterPred = predecessorIn(afterIds, song);
        const auto beforePred = predecessorIn(beforeIds, song);
        if (afterPred != beforePred)
            diff.movedAfter[song] = afterPred;
    }
    return diff;
}

mcp::RoomTools::Restrictions AutoModeController::buildRestrictions(const ProjectSnapshot &project,
                                                                   const room::Held &held, ActiveRound &active) const
{
    mcp::RoomTools::Restrictions r;
    r.automatic = true;
    r.lockOrder = project.queueShuffle;
    r.maxMashups = kMaxMashupsPerRound;
    r.triedMashups = triedMashups_;
    r.countForMashups(project, held);

    const auto &queue = project.queue;
    for (const auto &song : held.songs)
        r.lockedSongs.insert(song.id);
    for (const auto &id : held.undrawn)
        r.lockedSongs.insert(id);

    // Imminent transitions (contiguous prefix of held.songs + held.undrawn from index 0, covering keptByOrder's 30 s
    // window) cannot have songs inserted into them or their transitions overwritten.
    const auto isHeldOrUndrawn = [&](const Id &id) {
        return held.whyNot(id) != nullptr || std::ranges::find(held.undrawn, id) != held.undrawn.end();
    };
    for (std::size_t i = 1; i < queue.size(); ++i)
    {
        if (!isHeldOrUndrawn(queue[i].id))
            break;
        if (held.whyNot(queue[i].id) == nullptr)
            r.lockedPairs[queue[i].id] = queue[i - 1].id;
    }

    // Ready bridge mashups: keep (voice, mashup, base) contiguous and untouched.
    for (std::size_t i = 0; i < queue.size(); ++i)
    {
        if (!isBridgeEntry(project, queue[i]))
            continue;
        const auto *media = findMedia(project, *queue[i].mediaId);
        r.lockedSongs.insert(queue[i].id);
        if (i > 0 && queue[i - 1].mediaId && *queue[i - 1].mediaId == media->mashup->voice.mediaId)
        {
            r.lockedSongs.insert(queue[i - 1].id);
            r.lockedPairs[queue[i].id] = queue[i - 1].id;
        }
        if (i + 1 < queue.size() && queue[i + 1].mediaId && *queue[i + 1].mediaId == media->mashup->base.mediaId)
        {
            r.lockedSongs.insert(queue[i + 1].id);
            r.lockedPairs[queue[i + 1].id] = queue[i].id;
        }
    }

    // Person-fixed songs (in non-bridge slot coordinates) and person-chosen transitions.
    std::size_t nonBridgeIndex = 0;
    for (std::size_t i = 0; i < queue.size(); ++i)
    {
        const auto &entry = queue[i];
        const bool bridge = isBridgeEntry(project, entry);
        if (!bridge)
        {
            if (entry.fixed && !aiMoved_.contains(entry.id) && held.whyNot(entry.id) == nullptr)
            {
                r.lockedSongs.insert(entry.id);
                active.personFixedSlots[entry.id] = nonBridgeIndex;
            }
            ++nonBridgeIndex;
        }
        if (const auto *paired = room::pairedChoice(queue, entry.id); paired && paired->chosenTransition)
        {
            const auto aiChoice = aiTransitions_.find(entry.id);
            const bool isAiOwned = aiChoice != aiTransitions_.end() && aiChoice->second == *paired->chosenTransition;
            if (!isAiOwned)
            {
                r.lockedTransitions.insert(entry.id);
                r.lockedPairs[entry.id] = paired->chosenTransition->previousEntryId;
                r.lockedSongs.insert(entry.id);
                r.lockedSongs.insert(paired->chosenTransition->previousEntryId);
                active.personTransitions[entry.id] = *paired->chosenTransition;
            }
        }
    }
    return r;
}

std::string AutoModeController::buildPrompt(const ProjectSnapshot &project, const room::Room &room,
                                            const ActiveRound &active) const
{
    std::string text =
        project.queueShuffle
            ? "[Modo automático do deejAi] O aleatório está ligado: mantenha a ordem atual da fila (não use "
              "`move_in_queue`). Analise a fila com `get_queue` e `suggest_mashups`, escolha transições com "
              "`set_transition` onde fizer diferença e peça até " +
                  std::to_string(kMaxMashupsPerRound) +
                  " mashups entre músicas vizinhas com `make_mashup` quando combinarem bem. "
                  "Não tente mexer na música que toca, em passagens prestes a tocar, em mashups prontos nem no que a "
                  "pessoa escolheu à mão. Responda em português do Brasil, em 1 ou 2 frases curtas, dizendo o que "
                  "mudou."
            : "[Modo automático do deejAi] Analise toda a fila que ainda falta tocar usando `get_queue` e "
              "`suggest_mashups`. Reordene músicas livres com `move_in_queue` apenas quando melhorar a fluidez entre "
              "vizinhas (andamento, tom e energia), escolha transições com `set_transition` onde fizer diferença e "
              "peça até " +
                  std::to_string(kMaxMashupsPerRound) +
                  " mashups entre músicas vizinhas com `make_mashup` quando combinarem bem. "
                  "Não tente mexer na música que toca, em passagens prestes a tocar, em mashups prontos nem no que a "
                  "pessoa fixou ou escolheu à mão. Responda em português do Brasil, em 1 ou 2 frases curtas, dizendo o "
                  "que mudou.";

    text += " Distribua os mashups pelo começo, meio e fim da fila restante. Depois de reordenar, consulte "
            "as sugestões de novo. O app continua o preparo em lotes com as outras duplas compatíveis.";

    // Provide fluency order guidance from mix::orderQueue when analyses are available and shuffle is off.
    const auto &queue = project.queue;
    std::size_t keep = 0;
    const auto held = room.held();
    for (std::size_t i = 0; i < queue.size(); ++i)
        if (held.whyNot(queue[i].id) != nullptr || std::ranges::find(held.undrawn, queue[i].id) != held.undrawn.end())
            keep = i + 1;
        else
            break;
    if (!project.queueShuffle && keep < queue.size())
    {
        auto copy = queue;
        for (auto &entry : copy)
            entry.fixed = active.restrictions.lockedSongs.contains(entry.id);
        const auto ordered = mix::orderQueue(room::queueToOrder(
            copy, keep, keep, std::nullopt, [&](const Id &mediaId) -> std::optional<mix::SongTraits> {
                const auto analysis = room.analysisOf(mediaId);
                return analysis ? std::optional(mix::describeSong(*analysis)) : std::nullopt;
            }));
        bool differs = false;
        for (std::size_t i = 0; i < ordered.size() && keep + i < queue.size(); ++i)
            if (ordered[i].id != queue[keep + i].id)
            {
                differs = true;
                break;
            }
        if (differs)
        {
            text += "\n[Referência de fluidez (andamento, tom, energia) para as próximas músicas: ";
            for (std::size_t i = 0; i < ordered.size(); ++i)
            {
                const auto entry = std::ranges::find(queue, ordered[i].id, &QueueEntry::id);
                const auto *media =
                    entry != queue.end() && entry->mediaId ? findMedia(project, *entry->mediaId) : nullptr;
                const auto name = entry != queue.end() ? room::shownName(media, entry->fileName) : ordered[i].id;
                text += (i == 0 ? "" : " → ") + name + " (" + ordered[i].id + ")";
            }
            text += ".]";
        }
    }

    if (!undoneRounds_.empty())
    {
        text += "\n[Nota do deejAi: a pessoa desfez estas mudanças de rodadas automáticas anteriores: ";
        for (std::size_t i = 0; i < undoneRounds_.size(); ++i)
            text += (i == 0 ? "" : "; ") + undoneRounds_[i].summary;
        text += ". Não repita as mesmas mudanças.]";
    }
    return text;
}

bool AutoModeController::onlyRepeatsUndone(const RoundDiff &diff) const
{
    if (undoneRounds_.empty())
        return false;
    if (diff.movedAfter.empty() && diff.transitions.empty())
        return false;

    const auto moveWasUndone = [&](const Id &song, const std::optional<Id> &after) {
        return std::ranges::any_of(undoneRounds_, [&](const RoundRecord &record) {
            const auto found = record.diff.movedAfter.find(song);
            return found != record.diff.movedAfter.end() && found->second == after;
        });
    };
    const auto transitionWasUndone = [&](const Id &song, const ChosenTransition &choice) {
        return std::ranges::any_of(undoneRounds_, [&](const RoundRecord &record) {
            const auto found = record.diff.transitions.find(song);
            return found != record.diff.transitions.end() && found->second == choice;
        });
    };
    for (const auto &[song, after] : diff.movedAfter)
        if (!moveWasUndone(song, after))
            return false;
    for (const auto &[song, choice] : diff.transitions)
        if (!transitionWasUndone(song, choice))
            return false;
    return true;
}

void AutoModeController::pruneWindow(Time now)
{
    while (!roundStarts_.empty() && now - roundStarts_.front() >= kCapWindow)
        roundStarts_.pop_front();
}

std::optional<AutoModeController::Plan> AutoModeController::maybeStart(Time now, const CommandBus &bus,
                                                                       room::Room &room, const SongAnalyses &analyses,
                                                                       const Transport &transport, bool chatBusy)
{
    observeHistory(bus);
    if (!state_.on || chatBusy)
        return std::nullopt;

    pruneWindow(now);
    const auto project = bus.snapshot();
    std::size_t pendingCount = 0;
    const auto key = triggerOf(project, analyses, pendingCount);

    // Need at least 2 songs in the queue (and at least 1 unplayed) to reorder, transition, or mashup.
    const auto held = room.held();
    const bool hasEnough = project.queue.size() >= 2 && room::songsToCome(project.queue, held) >= 1;
    if (!hasEnough)
    {
        if (roundStarts_.size() < kMaxRoundsInWindow)
            state_.waiting.reset();
        return std::nullopt;
    }

    if (!pendingKey_ || *pendingKey_ != key)
    {
        pendingKey_ = key;
        if (!batchStartedAt_)
            batchStartedAt_ = now;
        lastChangeAt_ = now;
    }

    const bool isDirty = triggerImmediately_ || retryAfterPreempt_ || !lastTriggered_ || key != *lastTriggered_;
    if (!isDirty)
    {
        if (roundStarts_.size() < kMaxRoundsInWindow)
            state_.waiting.reset();
        return std::nullopt;
    }

    if (!triggerImmediately_)
    {
        if (pendingCount > 0)
        {
            // Wait for the batch's pending analyses unless max batch wait elapsed or the next transition is approaching
            // with at least one newly ready song.
            const bool maxWaited = batchStartedAt_ && (now - *batchStartedAt_ >= kMaxBatchWait);
            bool anyNewlyReady = false;
            for (const auto &[id, ready] : key.entries)
            {
                if (ready != 1)
                    continue;
                const bool wasReady =
                    lastTriggered_ && std::ranges::any_of(lastTriggered_->entries, [&](const auto &old) {
                        return old.first == id && old.second == 1;
                    });
                if (!wasReady)
                {
                    anyNewlyReady = true;
                    break;
                }
            }
            const auto untilChange = secondsUntilNextChange(room, transport);
            const bool urgent = untilChange && *untilChange <= kTransitionUrgencySeconds && anyNewlyReady;
            if (!maxWaited && !urgent)
                return std::nullopt;
        }
        else if (lastChangeAt_ && now - *lastChangeAt_ < kDebounce)
            return std::nullopt;

        if (lastRoundEndedAt_ && now - *lastRoundEndedAt_ < kCooldown)
            return std::nullopt;
    }

    if (roundStarts_.size() >= kMaxRoundsInWindow)
    {
        state_.waiting = kWaitingCap;
        return std::nullopt;
    }

    ActiveRound active{.origin = project,
                       .previousLastTriggered = lastTriggered_,
                       .wasImmediate = triggerImmediately_ || retryAfterPreempt_};
    state_.waiting.reset();
    roundStarts_.push_back(now);
    triggerImmediately_ = false;
    retryAfterPreempt_ = false;
    lastTriggered_ = key;
    batchStartedAt_.reset();
    lastChangeAt_.reset();

    active.restrictions = buildRestrictions(project, held, active);
    auto prompt = buildPrompt(project, room, active);
    auto restrictions = active.restrictions;
    active_ = std::move(active);
    return Plan{std::move(prompt), std::move(restrictions)};
}

AutoModeController::DraftCheck AutoModeController::validateDraft(
    const Draft &draft, const std::vector<mcp::RoomTools::PendingMashup> &mashups, const room::Room &room) const
{
    const auto reject = [](std::string note) {
        return DraftCheck{.result = DraftCheck::Result::Reject, .note = std::move(note)};
    };
    if (!active_)
        return reject("A fila continuou como estava.");
    const auto &commands = draft.commands();
    // 1. Only MoveInQueueCommand and SetChosenTransitionCommand are permitted (and no moves when shuffle is on).
    for (const auto &command : commands)
    {
        if (std::holds_alternative<MoveInQueueCommand>(command))
        {
            if (active_->restrictions.lockOrder)
                return reject("Com o aleatório ligado, a fila continuou como estava.");
        }
        else if (!std::holds_alternative<SetChosenTransitionCommand>(command))
            return reject("A fila continuou como estava para respeitar as regras do modo automático.");
    }

    const auto after = draft.snapshot();
    // A move after make_mashup can bring previously distant pairs together.
    for (auto it = mashups.begin(); it != mashups.end(); ++it)
        for (auto prev = mashups.begin(); prev != it; ++prev)
            if (active_->restrictions.sameMashupSection(after.queue, prev->voice, it->voice))
                return reject("Mantive a fila para evitar concentrar os mashups no mesmo trecho.");
    // 2. Person-fixed songs keep their exact non-bridge slot index (bridge mashups do not count).
    const auto afterNonBridge = nonBridgeIds(after, after.queue);
    for (const auto &[song, expectedIndex] : active_->personFixedSlots)
    {
        const auto found = std::ranges::find(afterNonBridge, song);
        if (found == afterNonBridge.end() || static_cast<std::size_t>(found - afterNonBridge.begin()) != expectedIndex)
            return reject("A fila continuou como estava para respeitar os lugares que você escolheu.");
    }

    // 3. Locked pairs remain adjacent and person-chosen transitions remain unchanged.
    for (const auto &[to, from] : active_->restrictions.lockedPairs)
        if (!areNeighbors(after.queue, from, to))
            return reject("A fila continuou como estava para não mexer nas passagens protegidas.");
    for (const auto &[song, expectedChoice] : active_->personTransitions)
    {
        const auto *paired = room::pairedChoice(after.queue, song);
        if (!paired || paired->chosenTransition != expectedChoice)
            return reject("A fila continuou como estava para respeitar as transições que você escolheu.");
    }

    // 4. Refuse a result that only repeats edits the person previously undid.
    const auto diff = diffOf(active_->origin, after, commands);
    if (mashups.empty() && onlyRepeatsUndone(diff))
        return reject("A fila continuou como estava para não repetir o que você desfez.");

    // 5. Fluency anti-churn: if loose order changed without being justified by a newly adjacent mashup pair in this
    // round, require strictly better fluency cost. Mashups whose songs are already neighbors in `origin` still run.
    const auto beforeNonBridge = nonBridgeIds(active_->origin, active_->origin.queue);
    if (afterNonBridge != beforeNonBridge)
    {
        const bool enablesMashup = std::ranges::any_of(mashups, [&](const auto &m) {
            return areNeighbors(after.queue, m.voice, m.base) && !areNeighbors(active_->origin.queue, m.voice, m.base);
        });
        if (!enablesMashup)
        {
            const auto beforeCost = fluencyCost(active_->origin.queue, room);
            const auto afterCost = fluencyCost(after.queue, room);
            if (beforeCost && afterCost && !(*afterCost + kFluencyMargin < *beforeCost))
            {
                DraftCheck partial{.result = DraftCheck::Result::MashupsOnly};
                for (const auto &m : mashups)
                    if (areNeighbors(active_->origin.queue, m.voice, m.base) &&
                        !active_->restrictions.lockedTransitions.contains(m.base))
                    {
                        partial.keptMashups.emplace_back(m.voice, m.base);
                        partial.keptMashupTexts.push_back(m.text);
                    }
                if (!partial.keptMashups.empty())
                {
                    partial.note = "Mantive a ordem da fila como estava e pedi os mashups abaixo.";
                    return partial;
                }
                return reject("A fila continuou como estava porque a nova ordem não deixava a sequência mais fluida.");
            }
        }
    }
    return {};
}

void AutoModeController::roundEnded(Time now, bool applied, const std::optional<Id> &edit,
                                    const std::vector<std::pair<Id, Id>> &mashups, const std::vector<Change> &changes,
                                    const CommandBus &bus, room::Room &room)
{
    lastRoundEndedAt_ = now;
    const auto finished = std::exchange(active_, std::nullopt);
    const auto after = bus.snapshot();
    if (applied && finished)
    {
        // Update in-memory AI ownership for songs/transitions changed by this round.
        const auto beforeNonBridge = nonBridgeIds(finished->origin, finished->origin.queue);
        const auto afterNonBridge = nonBridgeIds(after, after.queue);
        for (const auto &entry : after.queue)
        {
            const auto was = std::ranges::find(finished->origin.queue, entry.id, &QueueEntry::id);
            if (was == finished->origin.queue.end())
                continue;
            if (entry.fixed && (!was->fixed || aiMoved_.contains(entry.id)))
            {
                if (predecessorIn(beforeNonBridge, entry.id) != predecessorIn(afterNonBridge, entry.id) || !was->fixed)
                    aiMoved_.insert(entry.id);
            }
            if (entry.chosenTransition && entry.chosenTransition != was->chosenTransition)
                aiTransitions_[entry.id] = *entry.chosenTransition;
        }

        if (edit)
        {
            RoundDiff diff;
            for (const auto &entry : after.queue)
            {
                const auto was = std::ranges::find(finished->origin.queue, entry.id, &QueueEntry::id);
                if (was == finished->origin.queue.end())
                    continue;
                const auto afterPred = predecessorIn(afterNonBridge, entry.id);
                const auto beforePred = predecessorIn(beforeNonBridge, entry.id);
                if (entry.fixed && afterPred != beforePred && !finished->personFixedSlots.contains(entry.id))
                    diff.movedAfter[entry.id] = afterPred;
                if (entry.chosenTransition && entry.chosenTransition != was->chosenTransition)
                    diff.transitions[entry.id] = *entry.chosenTransition;
            }
            if (!diff.movedAfter.empty() || !diff.transitions.empty())
                appliedRounds_.push_back({*edit, std::move(diff), summarizeChanges(changes)});
        }
        room.acceptCurrentOrder();
    }

    lastObservedEdit_ = bus.lastEdit();
    lastObservedQueue_ = after.queue;
    pendingAffectedIds_.clear();

    if (state_.on && !mashups.empty())
    {
        continueMashups_ = true;
        for (const auto &pair : mashups)
            if (pendingMashups_.size() < kMaxMashupsPerRound && !triedMashups_.contains(pair) &&
                std::ranges::find(pendingMashups_, pair) == pendingMashups_.end())
                pendingMashups_.push_back(pair);
        pumpMashups(bus, room);
    }
}

void AutoModeController::roundPreempted(Time now)
{
    if (const auto active = std::exchange(active_, std::nullopt))
    {
        lastTriggered_ = active->previousLastTriggered;
        retryAfterPreempt_ = active->wasImmediate;
        triggerImmediately_ = false;
        if (!batchStartedAt_)
            batchStartedAt_ = now;
        lastChangeAt_ = now;
    }
}

void AutoModeController::pumpMashups(const CommandBus &bus, room::Room &room)
{
    if (!state_.on || !continueMashups_ || active_)
        return;

    const auto roomState = room.state();
    // Wait while any mashup work, the mashup picker, or the transition editor is open so the person is not interrupted.
    if (roomState.mashup || roomState.editor)
        return;

    const auto project = bus.snapshot();
    const auto &queue = project.queue;
    const auto held = room.held();
    ActiveRound current{};
    const auto limits = buildRestrictions(project, held, current);
    const auto indexOf = [&](const Id &id) -> std::size_t {
        const auto found = std::ranges::find(queue, id, &QueueEntry::id);
        return found == queue.end() ? std::numeric_limits<std::size_t>::max()
                                    : static_cast<std::size_t>(found - queue.begin());
    };
    const auto eligible = [&](const Id &voice, const Id &base) {
        return !triedMashups_.contains({voice, base}) && !limits.outsideSections.contains(voice) &&
               !limits.outsideSections.contains(base) && areNeighbors(queue, voice, base) &&
               !limits.lockedPairs.contains(base) && !limits.lockedTransitions.contains(base) &&
               !limits.lockedSongs.contains(base);
    };
    std::erase_if(pendingMashups_, [&](const auto &pair) { return !eligible(pair.first, pair.second); });
    if (pendingMashups_.empty())
    {
        // Refill locally only after a batch drains. Count original songs, not the inserted bridge clips.
        std::vector<std::size_t> occupied;
        std::map<Id, std::size_t> places;
        for (const auto &entry : queue)
            if (isBridgeEntry(project, entry))
            {
                if (!places.empty())
                    occupied.push_back(places.size() - 1);
            }
            else if (!limits.outsideSections.contains(entry.id))
                places.emplace(entry.id, places.size());

        // Leave room between bridges on long sets, while allowing three disjoint pairs on six songs.
        const auto spacing = std::clamp<std::size_t>(places.size() / 4, 2, 5);
        for (const auto &[voice, base, reason] : room.mashupCandidates(queue))
        {
            if (!eligible(voice, base) || limits.lockedSongs.contains(voice))
                continue;
            const auto place = places.at(voice);
            if (std::ranges::any_of(
                    occupied, [&](auto other) { return std::max(other, place) - std::min(other, place) < spacing; }))
                continue;
            pendingMashups_.emplace_back(voice, base);
            occupied.push_back(place);
            if (pendingMashups_.size() == kMaxMashupsPerRound)
                break;
        }
        if (pendingMashups_.empty())
        {
            continueMashups_ = false;
            return;
        }
    }
    std::ranges::stable_sort(pendingMashups_,
                             [&](const auto &a, const auto &b) { return indexOf(a.first) < indexOf(b.first); });

    while (!pendingMashups_.empty())
    {
        const auto [voice, base] = pendingMashups_.front();
        pendingMashups_.erase(pendingMashups_.begin());
        triedMashups_.emplace(voice, base);
        if (const auto error = room.makeMashup(voice, base); !error)
            return;
    }
}
} // namespace deejai::chat
