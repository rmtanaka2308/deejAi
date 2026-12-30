#include "AutoMode.h"

#include "AutoOrder.h"
#include "QueueChanges.h"
#include "QueueEdits.h"
#include "QueueOrder.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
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

} // namespace

void AutoModeController::attach(const CommandBus &bus, const SongAnalyses &analyses)
{
    detach();
    const auto snap = bus.snapshot();
    std::size_t pending = 0;
    pendingKey_ = triggerOf(snap, analyses, pending);
}

void AutoModeController::detach()
{
    state_ = {};
    orderHold_ = {};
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
    preparingJob_.reset();
    planEdit_.reset();
    plannedChoices_.clear();
    triedMashups_.clear();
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
    state_.mashups.clear();
    preparingJob_.reset();
    planEdit_.reset();
    plannedChoices_.clear();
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
}

void AutoModeController::onProjectChanged(Time now, const CommandBus &bus, const SongAnalyses &analyses)
{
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
                                                                   const room::Held &held) const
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

    // What the person placed or chose before the round is free for the DJ (RF-31). An edit made while the mashups are
    // being prepared is checked by pumpMashups().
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
                  "Não tente mexer na música que toca, em passagens prestes a tocar nem em mashups prontos. As "
                  "transições que a pessoa escolheu antes também podem mudar. Responda em português do Brasil, em 1 ou "
                  "2 frases curtas, dizendo o que mudou."
            : "[Modo automático do deejAi] Analise toda a fila que ainda falta tocar usando `get_queue` e "
              "`suggest_mashups`. Reordene as músicas com `move_in_queue` para melhorar a sequência (andamento, tom, "
              "energia e mashups), inclusive as que a pessoa já tinha organizado. Não adicione nem apague músicas. "
              "Escolha transições com `set_transition` onde fizer diferença e peça até " +
                  std::to_string(kMaxMashupsPerRound) +
                  " mashups entre músicas vizinhas com `make_mashup` quando combinarem bem. "
                  "Não tente mexer na música que toca, em passagens prestes a tocar nem em mashups prontos. Os "
                  "lugares e as transições que a pessoa escolheu antes também podem mudar. Responda em português do "
                  "Brasil, em 1 ou 2 frases curtas, dizendo o que mudou.";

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

    active.restrictions = buildRestrictions(project, held);
    auto prompt = buildPrompt(project, room, active);
    auto restrictions = active.restrictions;
    active_ = std::move(active);
    return Plan{std::move(prompt), std::move(restrictions)};
}

std::optional<std::string> AutoModeController::whyNotDraft(
    const Draft &draft, const std::vector<mcp::RoomTools::PendingMashup> &mashups) const
{
    if (!active_)
        return "A fila continuou como estava.";
    const auto &commands = draft.commands();
    // 1. Only MoveInQueueCommand and SetChosenTransitionCommand are permitted (and no moves when shuffle is on).
    for (const auto &command : commands)
    {
        if (std::holds_alternative<MoveInQueueCommand>(command))
        {
            if (active_->restrictions.lockOrder)
                return "Com o aleatório ligado, a fila continuou como estava.";
        }
        else if (!std::holds_alternative<SetChosenTransitionCommand>(command))
            return "A fila continuou como estava para respeitar as regras do modo automático.";
    }

    const auto after = draft.snapshot();
    // A move after make_mashup can bring previously distant pairs together.
    for (auto it = mashups.begin(); it != mashups.end(); ++it)
        for (auto prev = mashups.begin(); prev != it; ++prev)
            if (active_->restrictions.sameMashupSection(after.queue, prev->voice, it->voice))
                return "Mantive a fila para evitar concentrar os mashups no mesmo trecho.";
    // 2. Imminent transitions and ready mashups stay together.
    for (const auto &[to, from] : active_->restrictions.lockedPairs)
        if (!areNeighbors(after.queue, from, to))
            return "A fila continuou como estava para não mexer nas passagens protegidas.";

    // 3. Refuse a result that only repeats edits the person previously undid.
    const auto diff = diffOf(active_->origin, after, commands);
    if (mashups.empty() && onlyRepeatsUndone(diff))
        return "A fila continuou como estava para não repetir o que você desfez.";

    return std::nullopt;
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
        const auto beforeNonBridge = nonBridgeIds(finished->origin, finished->origin.queue);
        const auto afterNonBridge = nonBridgeIds(after, after.queue);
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
                if (entry.fixed && afterPred != beforePred)
                    diff.movedAfter[entry.id] = afterPred;
                if (entry.chosenTransition && entry.chosenTransition != was->chosenTransition)
                    diff.transitions[entry.id] = *entry.chosenTransition;
            }
            if (!diff.movedAfter.empty() || !diff.transitions.empty())
                appliedRounds_.push_back({*edit, std::move(diff), summarizeChanges(changes)});
        }
        room.acceptCurrentOrder();
    }

    if (state_.on && !mashups.empty())
    {
        planMashups(after, mashups, room);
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

void AutoModeController::planMashups(const ProjectSnapshot &project, const std::vector<std::pair<Id, Id>> &requested,
                                     const room::Room &room)
{
    using Status = AutoMode::Mashup::Status;
    const auto &queue = project.queue;
    const auto limits = buildRestrictions(project, room.held());
    std::map<Id, std::size_t> places;
    std::vector<std::size_t> occupied;
    std::map<Id, const QueueEntry *> entries;
    for (const auto &entry : queue)
    {
        entries.emplace(entry.id, &entry);
        if (isBridgeEntry(project, entry))
        {
            if (!places.empty())
                occupied.push_back(places.size() - 1);
        }
        else if (!limits.outsideSections.contains(entry.id))
            places.emplace(entry.id, places.size());
    }
    auto &plan = state_.mashups;
    // Keep completed attempts and any job already running. A new AI round supersedes the old forecast.
    std::erase_if(plan,
                  [](const auto &item) { return item.status == Status::Queued || item.status == Status::Skipped; });
    plannedChoices_.clear();
    for (const auto &item : plan)
        if (item.status == Status::Preparing && places.contains(item.voiceId))
            occupied.push_back(places.at(item.voiceId));

    const auto nameOf = [&](const Id &id) {
        const auto &entry = *entries.at(id);
        return room::shownName(entry.mediaId ? findMedia(project, *entry.mediaId) : nullptr, entry.fileName);
    };
    const auto spacing = std::clamp<std::size_t>(places.size() / 4, 2, 5);
    const auto add = [&](const Id &voice, const Id &base, bool local) {
        if (!places.contains(voice) || !places.contains(base) || triedMashups_.contains({voice, base}) ||
            !areNeighbors(queue, voice, base) || limits.lockedPairs.contains(base) ||
            limits.lockedTransitions.contains(base) || limits.lockedSongs.contains(base))
            return;
        const auto place = places.at(voice);
        if (local && (limits.lockedSongs.contains(voice) || std::ranges::any_of(occupied, [&](auto other) {
                          return std::max(other, place) - std::min(other, place) < spacing;
                      })))
            return;
        occupied.push_back(place);
        plannedChoices_[base] = entries.at(base)->chosenTransition;
        plan.push_back({voice, base, nameOf(voice), nameOf(base)});
    };
    // Materialize every batch before starting. Only these announced pairs can enter the job queue.
    auto start = plan.size();
    const auto sortBatch = [&] {
        std::ranges::stable_sort(plan.begin() + std::ptrdiff_t(start), plan.end(), {},
                                 [&](const auto &item) { return places.at(item.voiceId); });
        start = plan.size();
    };
    for (const auto &[voice, base] : requested)
        add(voice, base, false);
    sortBatch();
    for (const auto &pair : room.mashupCandidates(queue))
    {
        add(pair.voice, pair.base, true);
        if (plan.size() - start == kMaxMashupsPerRound)
            sortBatch();
    }
    sortBatch();
}

void AutoModeController::pumpMashups(const CommandBus &bus, room::Room &room)
{
    using Status = AutoMode::Mashup::Status;
    auto &plan = state_.mashups;
    if (!state_.on || plan.empty())
        return;
    const auto edit = bus.lastEdit();
    if (preparingJob_)
    {
        const auto last = room.lastMashup();
        const auto *notice = last && last->id == *preparingJob_ ? std::get_if<room::Notice>(&last->now) : nullptr;
        if (notice || !last || last->id != *preparingJob_)
        {
            using Tone = room::Notice::Tone;
            for (auto &item : plan)
                if (item.status == Status::Preparing)
                    item.status = !notice                         ? Status::Skipped
                                  : notice->tone == Tone::Success ? Status::Ready
                                  : notice->tone == Tone::Info    ? Status::Cancelled
                                                                  : Status::Failed;
            preparingJob_.reset();
        }
        else if (edit == planEdit_)
            return;
    }
    if (std::ranges::none_of(plan, [](const auto &item) { return item.status == Status::Queued; }))
        return;
    const auto state = room.state();
    const bool busy = active_ || preparingJob_ || state.mashup || state.editor;
    if (busy && edit == planEdit_)
        return;
    planEdit_ = edit;
    const auto project = bus.snapshot();
    const auto limits = buildRestrictions(project, room.held());
    for (auto &item : plan)
    {
        if (item.status != Status::Queued)
            continue;
        const auto &voice = item.voiceId;
        const auto &base = item.baseId;
        const auto next = std::ranges::find(project.queue, base, &QueueEntry::id);
        // An edit after the forecast takes precedence until a new round explicitly changes it.
        if (next == project.queue.end() || next->chosenTransition != plannedChoices_.at(base) ||
            !areNeighbors(project.queue, voice, base) || limits.outsideSections.contains(voice) ||
            limits.lockedPairs.contains(base) || limits.lockedSongs.contains(base) ||
            limits.lockedTransitions.contains(base))
        {
            item.status = Status::Skipped;
            continue;
        }
        if (busy || preparingJob_)
            continue;
        triedMashups_.emplace(voice, base);
        if (room.makeMashup(voice, base))
            item.status = Status::Failed;
        else if (const auto job = room.lastMashup())
        {
            preparingJob_ = job->id;
            item.status = Status::Preparing;
        }
        else
            item.status = Status::Skipped;
    }
}
} // namespace deejai::chat
