#include "RoomTools.h"

#include "CommandBridge.h"
#include "QueueChanges.h"
#include "QueueEdits.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <variant>

namespace deejai::mcp
{
namespace
{
using room::Held;
using room::SongChange;
using wire::Array;
using wire::Json;
using wire::Object;

constexpr auto kRequestOver = "O pedido já terminou, e nada foi feito.";
constexpr auto kSongOrMedia =
    "Informe só um: songId, de uma música que já tocou, ou mediaId, de uma música do projeto.";
constexpr auto kNotNow = "Não foi possível mudar a fila agora. Tente de novo.";
constexpr auto kNoModel = "Falta baixar o modelo que separa a voz e os instrumentos. Na Sala, abra Mashup, escolha a "
                          "voz e a base e clique em Aceitar mashup. Se aceitar o download, o preparo começa assim que "
                          "ele terminar.";
constexpr auto kModelComes =
    "O modelo que separa a voz e os instrumentos ainda está sendo baixado. Acompanhe o progresso na Sala.";
constexpr auto kNoMashup = "Nenhum mashup está sendo feito.";
constexpr auto kAtTheEnd = "when the request ends and its changes enter the project";

ToolResult refusal(std::string why)
{
    return {std::move(why), true};
}
ToolResult answer(const Json &json)
{
    return {wire::encode(json)};
}

Json inputWith(Object properties, Array required)
{
    return Object{{"type", "object"},
                  {"properties", std::move(properties)},
                  {"required", std::move(required)},
                  {"additionalProperties", false}};
}
// What an action of the screen takes, so that the tool takes the same (RF-10). The agent does not have the contract,
// so the types that it refers to go along.
Json inputOf(const std::string &action)
{
    const auto &schema = wire::definitions()[action];
    auto properties = schema["properties"].object();
    properties.erase("kind");
    for (auto &[name, field] : properties)
    {
        if (!field.has("$ref"))
            continue;
        auto type = wire::definitions()[field["$ref"].str().substr(std::string("#/$defs/").size())].object();
        type["description"] = field["description"].str() + " " + type["description"].str();
        field = std::move(type);
    }
    Array required;
    for (const auto &name : schema["required"].array())
        // The tools have a default for how to change songs.
        if (name.str() != "kind" && name.str() != "change")
            required.push_back(name);
    return inputWith(std::move(properties), std::move(required));
}

// The two songs and the choice of the editor of the person, without the editor. A cut has no `beats` to say.
Json transitionInput()
{
    auto input = inputOf("RoomChosenTransition").object();
    auto properties = input["properties"].object();
    properties["songId"] = inputOf("RoomEditTransition")["properties"]["songId"];
    return inputWith(std::move(properties), {"songId", "type"});
}

const std::vector<std::pair<TransitionType, std::string>> kTypes{{TransitionType::Crossfade, "crossfade"},
                                                                 {TransitionType::BassSwap, "bassSwap"},
                                                                 {TransitionType::Fade, "fade"},
                                                                 {TransitionType::Cut, "cut"}};
Object encoded(const room::PlannedTransition &planned)
{
    return {
        {"type",
         std::ranges::find(kTypes, planned.transition.type, &std::pair<TransitionType, std::string>::first)->second},
        {"beats", planned.transition.beats},
        {"seconds", planned.transition.seconds},
        {"chosen", planned.chosen}};
}
// So that the agent can correct itself.
std::string whatFits(const std::map<TransitionType, room::TransitionEditor::Choice> &choices)
{
    std::string text;
    for (const auto &[type, name] : kTypes)
    {
        const auto choice = choices.find(type);
        if (choice == choices.end() || choice->second.blocked)
            continue;
        text += (text.empty() ? " Cabem: " : "; ") + name;
        std::string beats;
        for (const auto &duration : choice->second.durations)
            beats += (beats.empty() ? "" : ", ") + wire::encode(Json(duration.beats));
        text += beats.empty() ? " (sem beats)" : " com beats " + beats;
    }
    return text.empty() ? text : text + ".";
}

Id idIn(const Json &arguments, const char *field)
{
    return arguments[field].str();
}
std::optional<Id> optionalIdIn(const Json &arguments, const char *field)
{
    return arguments.has(field) ? std::optional(idIn(arguments, field)) : std::nullopt;
}
struct ParsedChange
{
    SongChange change = SongChange::Transition;
    std::optional<room::ImmediateTransition> transition{};
    std::optional<std::string> error{};
};
ParsedChange parseChange(const Json &arguments)
{
    const bool hasChange = arguments.has("change");
    auto change = hasChange && arguments["change"].str() == "cut" ? SongChange::Cut : SongChange::Transition;
    if (arguments.has("beats") && !arguments.has("type"))
        return {change, std::nullopt, "Informe o tipo da transição (type) junto com beats."};
    if (!arguments.has("type"))
        return {change, std::nullopt, std::nullopt};
    const auto found =
        std::ranges::find(kTypes, arguments["type"].str(), &std::pair<TransitionType, std::string>::second);
    if (found == kTypes.end())
        return {change, std::nullopt, "Tipo de transição inválido."};
    const bool isCut = found->first == TransitionType::Cut;
    if (hasChange && (change == SongChange::Cut) != isCut)
        return {change, std::nullopt,
                isCut ? "change pede transição, mas type pede corte seco (cut)."
                      : "change pede corte seco (cut), mas type pede transição."};
    if (!hasChange)
        change = isCut ? SongChange::Cut : SongChange::Transition;
    const std::optional<double> beats =
        arguments.has("beats") ? std::optional(arguments["beats"].number()) : std::nullopt;
    return {change, room::ImmediateTransition{found->first, beats}, std::nullopt};
}

const MediaItem *findMedia(const ProjectSnapshot &project, const Id &id)
{
    const auto found = std::ranges::find(project.media, id, &MediaItem::id);
    return found == project.media.end() ? nullptr : &*found;
}
bool isQueued(const ProjectSnapshot &project, const Id &song)
{
    return std::ranges::find(project.queue, song, &QueueEntry::id) != project.queue.end();
}
} // namespace

struct RoomTools::Impl
{
    // What waits for the request to enter the project.
    struct Action
    {
        // Grows with each one, so that `redo` puts it back in the order of the AI.
        std::size_t turn;
        // For the person.
        std::string text;
        // Whether the request already made a step in the project.
        std::function<std::optional<CommandError>(bool hasStep)> run;
        // The one of the queue that it plays.
        std::optional<Id> song{};
        // At most one makes a mashup, and at most one cancels the one that is being made.
        enum class Mashup
        {
            None,
            Make,
            Cancel,
        };
        Mashup mashup = Mashup::None;
        // The two songs of the one that it makes, as the tools name them.
        Object names{};
        // For automatic mode: queued neighbor mashup pair (voiceId, baseId).
        std::optional<std::pair<Id, Id>> mashupPair{};
        // Validated before DraftSession commits so a refusal leaves queue, sound, and undo untouched.
        std::optional<room::Room::ImmediateCheck> check{};
    };
    // One thing for `undo` to take back. Playing a song is both an edit and an action. The draft has no step for a song
    // that already was in its place.
    struct Step
    {
        bool inDraft = true;
        std::optional<Action> action{};
    };

    Services services;
    Id request{};
    Restrictions restrictions{};
    std::vector<Action> actions{};
    std::size_t turns = 0;
    std::vector<Step> done{}, undone{};
    // Held here and passed as weak_ptr to Room so Room and RoomTools can be destroyed in either order.
    std::shared_ptr<std::vector<room::Room::ImmediateCheck>> checks =
        std::make_shared<std::vector<room::Room::ImmediateCheck>>();

    bool isLockedPairMember(const Id &song) const
    {
        if (restrictions.lockedPairs.contains(song))
            return true;
        return std::ranges::any_of(restrictions.lockedPairs, [&](const auto &pair) { return pair.second == song; });
    }
    bool splitsLockedPair(const Draft &draft, const std::optional<Id> &after) const
    {
        const auto queue = draft.queue();
        const auto held = services.room.held();
        std::optional<Id> heard;
        bool alreadyPlayed = false;
        for (std::size_t i = 0; i < held.started && i < held.songs.size(); ++i)
        {
            const auto &id = held.songs[i].id;
            if (std::ranges::find(queue, id, &QueueEntry::id) == queue.end())
                continue;
            heard = id;
            alreadyPlayed = alreadyPlayed || after == id;
        }
        const auto before = after && !alreadyPlayed ? after : heard;
        if (!before)
            return false;
        return std::ranges::any_of(restrictions.lockedPairs, [&](const auto &pair) { return pair.second == *before; });
    }

    void syncChecks() const
    {
        checks->clear();
        for (const auto &action : actions)
            if (action.check)
                checks->push_back(*action.check);
    }
    void forget()
    {
        actions.clear();
        done.clear();
        undone.clear();
        syncChecks();
    }
    void keep(Step step)
    {
        done.push_back(std::move(step));
        undone.clear();
    }

    // Only what the agent can use: never where a file is, nor its hash (RNF-06).
    void describe(Object &song, const ProjectSnapshot &project, const MediaItem &media,
                  const std::string &fileName) const
    {
        song["mediaId"] = media.id;
        song["name"] = room::shownName(&media, fileName);
        if (!media.artist.empty())
            song["artist"] = media.artist;
        song["seconds"] = double(media.durationSamples) / project.sampleRate;
        const auto analysis = services.analyses.read(media.id, std::nullopt);
        if (analysis.summary && analysis.summary->bpm)
            song["bpm"] = *analysis.summary->bpm;
    }

    // `transitions` only for get_queue, because they take time that the edits do not have.
    Object queueOf(const Draft &draft, const room::PlannedTransitions &transitions = {}) const
    {
        // A request only changes the queue and its mode, and copying the rest would take most of the time of the tool.
        const auto &project = draft.origin();
        const auto entries = draft.queue();
        bool isShuffled = project.queueShuffle;
        for (const auto &command : draft.commands())
            if (const auto *mode = std::get_if<SetQueueShuffleCommand>(&command))
                isShuffled = mode->enabled;
        const auto held = services.room.held();
        const auto hidden = room::hiddenEntries(entries, held);
        Object queue;
        Array played, next;
        for (const auto &entry : entries)
        {
            if (std::ranges::find(hidden, entry.id) != hidden.end())
                continue;
            const auto *media = entry.mediaId ? findMedia(project, *entry.mediaId) : nullptr;
            Object song{
                {"id", entry.id}, {"name", room::shownName(media, entry.fileName)}, {"ready", media != nullptr}};
            if (media)
                describe(song, project, *media, entry.fileName);
            if (const auto *why = held.whyNot(entry.id))
                song["blocked"] = *why;
            const auto place =
                std::size_t(std::ranges::find(held.songs, entry.id, &Held::Song::id) - held.songs.begin());
            if (place >= held.started)
            {
                if (const auto planned = transitions.find(entry.id); planned != transitions.end())
                    song["transition"] = encoded(planned->second);
                next.push_back(std::move(song));
            }
            else if (place + 1 == held.started)
                queue["current"] = std::move(song);
            else if (place < held.over)
                played.push_back(std::move(song));
            else
                queue["leaving"] = std::move(song);
        }
        queue["played"] = std::move(played);
        queue["next"] = std::move(next);
        queue["shuffle"] = isShuffled;
        return queue;
    }

    ToolResult listMedia(const Draft &draft) const
    {
        const auto project = draft.snapshot();
        Array all;
        for (const auto &media : project.media)
        {
            Object song;
            describe(song, project, media, room::fileNameOf(project, media));
            all.push_back(std::move(song));
        }
        return answer(Object{{"media", std::move(all)}});
    }

    ToolResult analysisOf(const Draft &draft, const Id &mediaId) const
    {
        if (!findMedia(draft.snapshot(), mediaId))
            return refusal(room::kNotInProject);
        auto status = services.analyses.read(mediaId, std::nullopt);
        // No tool follows a job.
        status.jobId.reset();
        return answer(encodeAnalysis(mediaId, status));
    }

    // Whether these made a step in the draft. Nothing when it refused them. Commands that change nothing are accepted
    // without a step, and then there is nothing for `undo` to take back.
    static std::optional<bool> enter(Draft &draft, std::string_view label, const std::vector<Command> &commands)
    {
        if (commands.empty())
            return false;
        const auto before = draft.commands().size();
        if (!draft.executeGroup(label, commands).ok)
            return {};
        return draft.commands().size() != before;
    }

    // One step of the draft, so that one undo of the AI takes back one thing that it did. `song` is the one that
    // changed, or nothing for a song that the edit itself puts in the queue.
    ToolResult edit(Draft &draft, std::string_view label, const room::QueueEdit &edit, std::optional<Id> song = {})
    {
        if (const auto *error = std::get_if<CommandError>(&edit))
            return refusal(error->message);
        const auto &commands = std::get<std::vector<Command>>(edit);
        // The song may already be there.
        const auto stepped = enter(draft, label, commands);
        if (!stepped)
            return refusal(kNotNow);
        if (*stepped)
            keep({});
        if (!song)
            song = std::get<AddToQueueCommand>(commands.front()).id;
        auto queue = queueOf(draft);
        queue["songId"] = *song;
        return answer(queue);
    }

    ToolResult setShuffle(Draft &draft, bool on)
    {
        const auto stepped = enter(draft, on ? "Ligar o aleatório" : "Desligar o aleatório",
                                   services.room.shuffleDraft(draft.snapshot(), on));
        if (!stepped)
            return refusal(kNotNow);
        if (*stepped)
            keep({});
        return answer(queueOf(draft));
    }

    ToolResult setTransition(Draft &draft, const Json &arguments)
    {
        const auto song = idIn(arguments, "songId");
        if (restrictions.automatic &&
            (restrictions.lockedTransitions.contains(song) || restrictions.lockedPairs.contains(song)))
            return refusal("Esta transição está protegida e não pode ser mudada no modo automático.");
        const auto type =
            std::ranges::find(kTypes, arguments["type"].str(), &std::pair<TransitionType, std::string>::second)->first;
        const auto chosen = services.room.chooseTransition(
            draft.commands(), draft.queue(), song, type,
            arguments.has("beats") ? std::optional(arguments["beats"].number()) : std::nullopt);
        if (chosen.error)
            return refusal(chosen.error->message + whatFits(chosen.choices));
        if (!chosen.commands.empty())
        {
            // Without a step, the draft did not get the choice.
            if (!enter(draft, "Mudar a transição", chosen.commands).value_or(false))
                return refusal(kNotNow);
            keep({});
        }
        Object result{{"songId", song},
                      {"transition", Object{{"type", arguments["type"]},
                                            {"beats", chosen.transition.beats},
                                            {"seconds", chosen.transition.seconds}}},
                      {"soundChanges", !chosen.commands.empty()}};
        if (chosen.before)
            result["before"] = encoded(*chosen.before);
        return answer(result);
    }

    ToolResult undo(Draft &draft)
    {
        if (done.empty())
            return refusal("Nada para desfazer.");
        if (done.back().inDraft && !draft.undo().ok)
            return refusal(kNotNow);
        if (const auto &action = done.back().action)
            std::erase_if(actions, [&](const Action &other) { return other.turn == action->turn; });
        undone.push_back(std::move(done.back()));
        done.pop_back();
        syncChecks();
        return answer(queueOf(draft));
    }
    ToolResult redo(Draft &draft)
    {
        if (undone.empty())
            return refusal("Nada para refazer.");
        if (undone.back().inDraft && !draft.redo().ok)
            return refusal(kNotNow);
        if (const auto &action = undone.back().action)
            actions.insert(std::ranges::upper_bound(actions, action->turn, {}, &Action::turn), *action);
        done.push_back(std::move(undone.back()));
        undone.pop_back();
        syncChecks();
        return answer(queueOf(draft));
    }

    Action &wait(std::string text, std::function<std::optional<CommandError>(bool)> run, std::optional<Id> song = {},
                 std::optional<room::Room::ImmediateCheck> check = {})
    {
        auto &action = actions.emplace_back(Action{
            turns++, std::move(text), std::move(run), std::move(song), Action::Mashup::None, {}, {}, std::move(check)});
        syncChecks();
        return action;
    }
    static ToolResult waiting(Object about = {})
    {
        about["happens"] = kAtTheEnd;
        return answer(about);
    }

    // The song also goes to the front in the draft, so that the person sees it there and undoes it with the rest.
    ToolResult playSong(Draft &draft, const Id &song, SongChange change,
                        const std::optional<room::ImmediateTransition> &transition)
    {
        const auto project = draft.snapshot();
        const auto entry = std::ranges::find(project.queue, song, &QueueEntry::id);
        if (entry == project.queue.end())
            return refusal(room::kNotInQueue);
        const auto held = services.room.held();
        const auto end = held.songs.begin() + std::ptrdiff_t(held.started);
        if (std::ranges::find(held.songs.begin(), end, song, &Held::Song::id) != end)
            return refusal(room::kAlreadyPlayed);
        const auto songIndex = std::size_t(entry - project.queue.begin());
        if (const auto block = room::bridgeBlock(project.queue, project.media, songIndex);
            block.isBlock() && songIndex > block.first)
            return refusal(room::kPlayInMashup);

        std::optional<room::Room::ImmediateCheck> check;
        if (transition)
        {
            check = room::Room::ImmediateCheck{song, change, transition};
            if (const auto error = services.room.checkImmediate(project, *check))
                return refusal(error->message);
        }

        // The playback may be about to start other songs, and it can only go right after them. One of these stays.
        std::vector<Command> commands;
        if (!held.whyNot(song))
        {
            std::optional<Id> last;
            for (const auto &other : held.songs)
                if (isQueued(project, other.id))
                    last = other.id;
            const auto moved = room::moveSong(project.queue, held, song, last, project.media);
            if (const auto *error = std::get_if<CommandError>(&moved))
                return refusal(error->message);
            commands = std::get<std::vector<Command>>(moved);
        }
        const auto stepped = enter(draft, "Tocar uma música da fila", commands);
        if (!stepped)
            return refusal(kNotNow);
        const auto *media = entry->mediaId ? findMedia(project, *entry->mediaId) : nullptr;
        const auto &action = wait(
            "Tocar “" + room::shownName(media, entry->fileName) + "”",
            [this, song, change, transition](bool hasStep) {
                // The song may have to move again, as when it goes before a first one that nobody heard. Without a step
                // to go along with, it is an edit like the click of the person.
                return hasStep ? services.room.playSongFromRequest(song, change, transition)
                               : services.room.playSong(song, change, transition);
            },
            song, std::move(check));
        keep({*stepped, action});
        return waiting();
    }

    // Why an automatic round cannot join these two neighbors, or null. Without looking for a mashup of the same music
    // in the queue, which `mashupCandidates` already leaves out.
    const char *whyNotInRound(const std::map<Id, std::size_t> &sections, const Id &voice, const Id &base) const
    {
        if (restrictions.lockedTransitions.contains(base))
            return "A transição entre estas músicas foi escolhida pela pessoa.";
        if (const auto pair = restrictions.lockedPairs.find(base);
            pair != restrictions.lockedPairs.end() && pair->second == voice)
            return "A passagem entre estas músicas está protegida.";
        if (restrictions.triedMashups.contains({voice, base}))
            return "O modo automático já tentou este mashup. Escolha outro par de `suggest_mashups`.";
        const auto section = sections.find(voice);
        std::size_t count = 0;
        for (const auto &action : actions)
        {
            if (action.mashup != Action::Mashup::Make || !action.mashupPair)
                continue;
            ++count;
            const auto &[otherVoice, otherBase] = *action.mashupPair;
            if (otherVoice == voice || otherBase == base || otherVoice == base || otherBase == voice)
                return "Uma destas músicas já está em outro mashup desta rodada.";
            const auto other = sections.find(otherVoice);
            if (section != sections.end() && other != sections.end() && section->second == other->second)
                return "Esta parte da fila já tem um mashup nesta rodada. Escolha com `suggest_mashups` um par de "
                       "outra parte.";
        }
        return count >= restrictions.maxMashups ? "Esta rodada já atingiu o limite de mashups." : nullptr;
    }
    // Up to four of these, which come from the best on. First the ones that can all be asked for in this round, one for
    // each section of the queue, and then other options.
    std::vector<room::Mashup::Pair> spreadPairs(const std::vector<QueueEntry> &queue,
                                                std::vector<room::Mashup::Pair> candidates) const
    {
        constexpr std::size_t kShown = 4;
        const auto sections = restrictions.mashupSections(queue);
        std::vector<room::Mashup::Pair> spread, others;
        std::set<std::size_t> taken;
        std::set<Id> used;
        for (auto &pair : candidates)
        {
            const auto section = sections.find(pair.voice);
            if (section == sections.end() || whyNotInRound(sections, pair.voice, pair.base))
                continue;
            if (taken.contains(section->second) || used.contains(pair.voice) || used.contains(pair.base))
            {
                if (others.size() < kShown)
                    others.push_back(std::move(pair));
                continue;
            }
            taken.insert(section->second);
            used.insert(pair.voice);
            used.insert(pair.base);
            spread.push_back(std::move(pair));
        }
        for (auto &pair : others)
            spread.push_back(std::move(pair));
        if (spread.size() > kShown)
            spread.erase(spread.begin() + std::ptrdiff_t(kShown), spread.end());
        return spread;
    }
    ToolResult suggestMashups(const Draft &draft) const
    {
        const auto queue = draft.queue();
        const auto nameOf = [&](const Id &song) {
            const auto entry = std::ranges::find(queue, song, &QueueEntry::id);
            const auto *media = entry->mediaId ? findMedia(draft.origin(), *entry->mediaId) : nullptr;
            return room::shownName(media, entry->fileName);
        };
        room::Room::MashupPairs found;
        if (restrictions.automatic)
            found.pairs = spreadPairs(queue, services.room.mashupCandidates(queue, &found.stillAnalyzing));
        else
            found = services.room.mashupPairs(queue);
        Array pairs;
        for (const auto &[voice, base, reason] : found.pairs)
            pairs.push_back(Object{{"voiceId", voice},
                                   {"voice", nameOf(voice)},
                                   {"baseId", base},
                                   {"base", nameOf(base)},
                                   {"reason", reason}});
        return answer(Object{{"pairs", std::move(pairs)}, {"stillAnalyzing", double(found.stillAnalyzing)}});
    }
    // The person downloads the model on the screen, where they read its terms.
    const char *whyNoModel() const
    {
        if (!services.stemModel)
            return nullptr;
        switch (services.stemModel().state)
        {
        case StemModelStatus::State::Missing:
            return kNoModel;
        case StemModelStatus::State::Downloading:
            return kModelComes;
        case StemModelStatus::State::Ready:
            break;
        }
        return nullptr;
    }
    void forget(Action::Mashup mashup)
    {
        std::erase_if(actions, [&](const Action &action) { return action.mashup == mashup; });
    }
    // All is checked now, but the work waits like the rest, because it takes long and the person may still say no.
    ToolResult makeMashup(const Draft &draft, const Id &voice, const Id &base, const room::MashupLimits &limits)
    {
        if (const auto *why = whyNoModel())
            return refusal(why);
        const auto queue = draft.queue();
        if (restrictions.automatic)
        {
            // Each one starts later, when its turn comes, and only knows its two songs.
            if (limits != room::MashupLimits{})
                return refusal("No modo automático, o app escolhe o trecho do mashup. Peça sem `voiceEndSeconds` nem "
                               "`short`.");
            const auto first = std::ranges::find(queue, voice, &QueueEntry::id);
            if (first == queue.end() || std::next(first) == queue.end() || std::next(first)->id != base)
                return refusal("No modo automático, o mashup só pode ligar duas músicas vizinhas na fila.");
            if (const auto *why = whyNotInRound(restrictions.mashupSections(queue), voice, base))
                return refusal(why);
            // Never spend an automatic mashup on a pair whose mashup is already in the queue (#555, #556).
            const auto &project = draft.origin();
            const auto hashOf = [&](const Id &mediaId) {
                const auto *media = findMedia(project, mediaId);
                return !media || media->hash.empty() ? mediaId : media->hash;
            };
            if (first->mediaId && std::next(first)->mediaId)
            {
                const auto voiceHash = hashOf(*first->mediaId), baseHash = hashOf(*std::next(first)->mediaId);
                for (const auto &entry : queue)
                {
                    if (!entry.mediaId)
                        continue;
                    const auto *media = findMedia(project, *entry.mediaId);
                    if (media && media->mashup && hashOf(media->mashup->voice.mediaId) == voiceHash &&
                        hashOf(media->mashup->base.mediaId) == baseHash)
                        return refusal("Estas duas músicas já têm um mashup na fila.");
                }
            }
        }
        const bool replaces = restrictions.automatic ||
                              std::ranges::find(actions, Action::Mashup::Cancel, &Action::mashup) != actions.end();
        auto planned = services.room.planMashup(queue, voice, base, replaces, limits);
        if (const auto *error = std::get_if<CommandError>(&planned))
            return refusal(error->message);
        auto &mashup = std::get<room::Room::PlannedMashup>(planned);
        if (!restrictions.automatic)
            // This one takes the place of the one that the same request asked for before.
            forget(Action::Mashup::Make);
        // With a step to go along with, the move of the base is one more change of the request.
        auto run = restrictions.automatic
                       ? std::function<std::optional<CommandError>(bool)>([](bool) { return std::nullopt; })
                       : std::move(mashup.start);
        auto text = "Fazer um mashup com a voz de “" + mashup.voice + "” e a base de “" + mashup.base + "”";
        if (mashup.movesBase)
            text += ", levando “" + mashup.base + "” para depois de “" + mashup.voice + "”";
        auto &action = wait(std::move(text), std::move(run));
        action.mashup = Action::Mashup::Make;
        action.names = {{"voice", mashup.voice}, {"base", mashup.base}};
        if (restrictions.automatic)
            action.mashupPair = {voice, base};
        auto about = action.names;
        about["reason"] = mashup.reason;
        if (mashup.movesBase)
            about["movesBase"] = true;
        return waiting(std::move(about));
    }
    ToolResult cancelMashup()
    {
        if (const auto own = std::ranges::find(actions, Action::Mashup::Make, &Action::mashup); own != actions.end())
        {
            auto about = own->names;
            actions.erase(own);
            about["happens"] = "now, before it started";
            return answer(about);
        }
        if (restrictions.automatic)
            return refusal("No modo automático, a IA não pode cancelar um mashup em andamento.");
        const auto last = services.room.lastMashup();
        if (!last || !std::holds_alternative<room::Mashup>(last->now))
            return refusal(kNoMashup);
        // The one of an earlier call may have ended since.
        forget(Action::Mashup::Cancel);
        auto &action =
            wait("Cancelar o mashup", [this, id = last->id](bool) { return services.room.cancelMashup(id); });
        action.mashup = Action::Mashup::Cancel;
        return waiting({{"voice", last->voice}, {"base", last->base}});
    }
    // How the last mashup goes, or how it ended.
    std::optional<Object> lastMashup() const
    {
        const auto last = services.room.lastMashup();
        if (!last)
            return {};
        Object mashup{{"voice", last->voice}, {"base", last->base}};
        if (const auto *now = std::get_if<room::Mashup>(&last->now))
        {
            mashup["step"] = now->step == room::Mashup::Step::Building ? "building" : "separating";
            mashup["progress"] = now->progress;
            return mashup;
        }
        const auto &end = std::get<room::Notice>(last->now);
        using Tone = room::Notice::Tone;
        mashup["step"] = end.tone == Tone::Success ? "done" : end.tone == Tone::Error ? "failed" : "cancelled";
        mashup["message"] = end.text;
        return mashup;
    }

    // A tool that only runs while the request has a draft.
    Tool tool(std::string name, std::string description, Json input,
              std::function<ToolResult(Draft &, const Json &)> run)
    {
        return {std::move(name), std::move(description), std::move(input),
                [this, run = std::move(run)](const Json &arguments) {
                    auto *draft = services.drafts.find(request);
                    return draft ? run(*draft, arguments) : refusal(kRequestOver);
                }};
    }
};

RoomTools::RoomTools(Services services) : impl_(std::make_unique<Impl>(Impl{services}))
{
}
RoomTools::~RoomTools() = default;

std::vector<Tool> RoomTools::tools()
{
    auto *impl = impl_.get();
    const auto nothing = inputWith({}, {});
    const auto media = [](const char *description) { return Object{{"type", "string"}, {"description", description}}; };
    const std::string queue = " Answers with the queue as this request leaves it, without the "
                              "transitions and the mashup, which only `get_queue` has.";
    const std::string waits =
        " Happens only when the request ends and enters the project, in the order of the calls. If one of them cannot "
        "happen then, the ones after it do not happen either.";
    const std::string stays = " `undo` does not take it back.";

    std::vector<Tool> tools;
    tools.push_back(impl->tool(
        "get_queue",
        "The queue of the Sala as this request leaves it: `played` (finished songs), `leaving` (only during a "
        "transition), `current` (the song playing, the incoming one during a transition, or the first one before "
        "playback) and `next`, in order. "
        "The `id` of a song is of its place in the queue, and "
        "`mediaId` of the file, which can be there twice. A song that is not `ready` is still being read, or could not "
        "be. `blocked` says why it cannot be moved or removed. `shuffle` says whether the order is a drawn one. In "
        "`next`, `transition` is how the song before gives way to this one: `chosen` says whether someone chose it, or "
        "else it is the automatic one. It is absent while the app does not know it, and before and after a mashup that "
        "joins its two songs, because the sound just goes on. `mashup` is the last one that started, here or on the "
        "screen: `step` is `separating` and then `building`, with a `progress` from 0 to 1, or "
        "`done`, `failed` or `cancelled`, with the `message` that the person got.",
        nothing, [impl](Draft &draft, const Json &) {
            auto now = impl->queueOf(draft, impl->services.room.plannedTransitions(draft.commands(), draft.queue()));
            if (auto mashup = impl->lastMashup())
                now["mashup"] = *std::move(mashup);
            return answer(now);
        }));
    tools.push_back(
        impl->tool("list_media",
                   "The songs that the project has, also the ones that are not in the queue. Only these can "
                   "be added to it.",
                   nothing, [impl](Draft &draft, const Json &) { return impl->listMedia(draft); }));
    tools.push_back(impl->tool(
        "get_analysis",
        "What the app found out about a song: tempo, how far to trust its beat, and key. It is in `summary`, only when "
        "`state` is `ready`. This never starts an analysis.",
        inputWith({{"mediaId", media("Id of the media of the song, not of its place in the queue.")}}, {"mediaId"}),
        [impl](Draft &draft, const Json &arguments) { return impl->analysisOf(draft, idIn(arguments, "mediaId")); }));

    tools.push_back(impl->tool(
        "add_to_queue",
        "Puts a song in the queue. Takes `songId` or `mediaId`, never both. With `songId`, a song of `played` goes "
        "back "
        "to the queue and leaves `played`. With `mediaId`, a song of the project enters once more, also one that "
        "already is there. Without `afterId`, it goes to the end, or to a drawn place while shuffle is on. `songId` in "
        "the answer is its new place." +
            queue,
        inputWith({{"songId", media("Id of a song of `played`, which is of its place in the queue.")},
                   {"mediaId", media("Id of the media of a song of the project, not of its place in the queue.")},
                   {"afterId", media("Id of the song of the queue that will be right before it. Without it, the song "
                                     "goes to the end, or to a drawn place while shuffle is on.")}},
                  {}),
        [impl](Draft &draft, const Json &arguments) {
            if (impl->restrictions.automatic)
                return refusal("No modo automático, a IA não pode adicionar músicas à fila.");
            const auto song = optionalIdIn(arguments, "songId"), mediaId = optionalIdIn(arguments, "mediaId");
            if (song.has_value() == mediaId.has_value())
                return refusal(kSongOrMedia);
            const auto after = optionalIdIn(arguments, "afterId");
            const auto project = draft.snapshot();
            const auto held = impl->services.room.held();
            auto edit =
                song ? room::putBack(project, held, *song, after) : room::putSong(project, held, *mediaId, after);
            // As a song that the person adds.
            if (!after)
                edit = impl->services.room.drawPlace(project, std::move(edit));
            return impl->edit(draft, song ? "Colocar na fila de novo" : "Colocar na fila", edit);
        }));
    tools.push_back(impl->tool(
        "move_in_queue", "Moves a song in the queue. Fails when the song already started or is about to." + queue,
        inputOf("RoomMoveSong"), [impl](Draft &draft, const Json &arguments) {
            const auto song = idIn(arguments, "songId");
            const auto after = optionalIdIn(arguments, "afterId");
            if (impl->restrictions.automatic)
            {
                if (impl->restrictions.lockOrder)
                    return refusal("Com o aleatório ligado, o modo automático não muda a ordem da fila.");
                if (impl->restrictions.lockedSongs.contains(song) || impl->isLockedPairMember(song))
                    return refusal("Esta música está em um lugar protegido e não pode ser movida no modo automático.");
                if (impl->splitsLockedPair(draft, after))
                    return refusal("Não dá para inserir uma música no meio de uma passagem ou mashup protegido.");
            }
            return impl->edit(
                draft, "Mudar a ordem da fila",
                room::moveSong(draft.snapshot().queue, impl->services.room.held(), song, after, draft.snapshot().media),
                song);
        }));
    tools.push_back(impl->tool(
        "remove_from_queue",
        "Takes a song out of the queue. The project keeps its file. Fails when the song already started or is about "
        "to." +
            queue,
        inputOf("RoomRemoveSong"), [impl](Draft &draft, const Json &arguments) {
            if (impl->restrictions.automatic)
                return refusal("No modo automático, a IA não pode remover músicas da fila.");
            const auto song = idIn(arguments, "songId");
            return impl->edit(
                draft, "Tirar da fila",
                room::removeSong(draft.snapshot().queue, impl->services.room.held(), song, draft.snapshot().media),
                song);
        }));
    tools.push_back(impl->tool(
        "set_shuffle",
        "Turns shuffle on or off. On, it draws a new order at once for the songs to come, but not for the ones that "
        "someone put in their place, and the songs added later without a chosen place take drawn ones. Off, the app "
        "goes "
        "back to choosing the order by itself, after the request ends. Without a change, it draws nothing." +
            queue,
        inputOf("RoomSetShuffle"), [impl](Draft &draft, const Json &arguments) {
            if (impl->restrictions.automatic)
                return refusal("No modo automático, a IA não pode mudar o modo aleatório.");
            return impl->setShuffle(draft, arguments["on"].boolean());
        }));
    tools.push_back(
        impl->tool("set_transition",
                   "Changes how the song right before this one in the queue gives way to it. The two then "
                   "stay together in the automatic order. Say `beats` for every type but `cut`. When it does "
                   "not fit, the answer says what does. `before` is what there was right before this call, absent when "
                   "the app does not know it. When `soundChanges` is false, that transition was already there "
                   "and nothing changed: tell the person so, and never say that you applied it.",
                   transitionInput(),
                   [impl](Draft &draft, const Json &arguments) { return impl->setTransition(draft, arguments); }));
    tools.push_back(impl->tool("undo",
                               "Takes back the last change that this request made to the queue. It never reaches what "
                               "was there before the request." +
                                   queue,
                               nothing, [impl](Draft &draft, const Json &) { return impl->undo(draft); }));
    tools.push_back(impl->tool("redo", "Does again the last change that `undo` took back." + queue, nothing,
                               [impl](Draft &draft, const Json &) { return impl->redo(draft); }));

    tools.push_back(
        impl->tool("play", "Plays the queue." + waits + stays, inputOf("RoomPlay"), [impl](Draft &, const Json &) {
            if (impl->restrictions.automatic)
                return refusal("No modo automático, a IA não pode controlar a reprodução.");
            impl->wait("Tocar", [impl](bool) { return impl->services.room.play(); });
            return impl->waiting();
        }));
    tools.push_back(
        impl->tool("pause", "Pauses the queue." + waits + stays, inputOf("RoomPause"), [impl](Draft &, const Json &) {
            if (impl->restrictions.automatic)
                return refusal("No modo automático, a IA não pode controlar a reprodução.");
            impl->wait("Pausar", [impl](bool) { return impl->services.room.pause(); });
            return impl->waiting();
        }));
    tools.push_back(
        impl->tool("play_next",
                   "Changes to the next song. With the sound paused, it comes back. Something must have "
                   "played before. Without `type`, behaves as before (`transition` without `change`). "
                   "With `type`, picks that transition from now on; `beats` is optional and requires "
                   "`type`, and `change` cannot contradict `type`. When it does not fit, nothing changes "
                   "and the answer says what fits." +
                       waits + stays,
                   inputOf("RoomNext"), [impl](Draft &draft, const Json &arguments) {
                       if (impl->restrictions.automatic)
                           return refusal("No modo automático, a IA não pode controlar a reprodução.");
                       const auto parsed = parseChange(arguments);
                       if (parsed.error)
                           return refusal(*parsed.error);
                       std::optional<room::Room::ImmediateCheck> check;
                       if (parsed.transition)
                       {
                           check = room::Room::ImmediateCheck{std::nullopt, parsed.change, parsed.transition};
                           if (const auto error = impl->services.room.checkImmediate(draft.snapshot(), *check))
                               return refusal(error->message);
                       }
                       impl->wait(
                           "Ir para a próxima",
                           [impl, change = parsed.change, transition = parsed.transition](bool) {
                               return impl->services.room.next(change, transition);
                           },
                           {}, std::move(check));
                       return impl->waiting();
                   }));
    tools.push_back(impl->tool("play_previous",
                               "Goes back to the start of a song, playing or paused: the one that leaves during a "
                               "change, the one that plays after its first 3 s, and before that the one that played "
                               "before it." +
                                   waits + stays,
                               inputOf("RoomPrevious"), [impl](Draft &, const Json &) {
                                   if (impl->restrictions.automatic)
                                       return refusal("No modo automático, a IA não pode controlar a reprodução.");
                                   impl->wait("Voltar ao começo",
                                              [impl](bool) { return impl->services.room.previous(); });
                                   return impl->waiting();
                               }));
    tools.push_back(
        impl->tool("play_song",
                   "Plays a song of the queue. It goes to the front, and the ones that were before it come "
                   "right after. Without `type`, behaves as before (`transition` without `change`). "
                   "With `type`, picks that transition from now on; `beats` is optional and requires "
                   "`type`, and `change` cannot contradict `type`. When it does not fit, nothing changes "
                   "and the answer says what fits." +
                       waits + " `undo` takes back all of it: the song does not play, and returns to its place.",
                   inputOf("RoomPlaySong"), [impl](Draft &draft, const Json &arguments) {
                       if (impl->restrictions.automatic)
                           return refusal("No modo automático, a IA não pode controlar a reprodução.");
                       const auto parsed = parseChange(arguments);
                       if (parsed.error)
                           return refusal(*parsed.error);
                       return impl->playSong(draft, idIn(arguments, "songId"), parsed.change, parsed.transition);
                   }));

    tools.push_back(impl->tool(
        "suggest_mashups",
        "Up to four pairs of songs of the queue that fit, the voice of one over the base of the other, each with a "
        "`reason` in words for the person. The mashup always plays between the two and joins them. First the songs "
        "in a row in the queue. Prefer clean matches that keep the voice in key and spread similar matches across the "
        "set. Then the best of the others, whose base moves to right after the voice when the mashup starts. "
        "Never a pair whose mashup is in the queue already, nor a mashup as one of the two songs. Found by tempo, "
        "beat and key: nobody listened to them. Opens nothing on the screen and starts nothing. `stillAnalyzing` "
        "counts the songs that may still bring other pairs. In automatic mode there are only songs in a row: first "
        "pairs from different parts of the queue, to spread the mashups over the set, and then other options. The "
        "person may also ask for two other songs, and `make_mashup` says whether they fit.",
        nothing, [impl](Draft &draft, const Json &) { return impl->suggestMashups(draft); }));
    tools.push_back(impl->tool(
        "make_mashup",
        "Makes a new song with the voice of one song of the queue over the base of another, out of a passage of 20 to "
        "30 s of each. Only when the person asks for one, or between neighboring songs during automatic mode, never on "
        "your own in manual chat nor just because the person asked which songs fit: it may keep their computer busy "
        "for two minutes. Answers at once with the `reason` why the two fit, or with why they do not, to tell the "
        "person. It starts when the request ends and goes on after it, so never wait for it: `mashup` of `get_queue` "
        "says how it goes. The new song always goes between the two and joins them: the voice goes on over the base of "
        "the next song, which then goes on from there. When the base is somewhere else in the queue, it moves to right "
        "after the voice when the mashup starts, and `movesBase` in the answer is true: tell the person that the order "
        "changes. The voice comes from the song that plays or from one that is still to play, and the base from one "
        "that did not start. Neither of the two can be a mashup. It stays out if the first one plays past that point "
        "meanwhile. It is an undo step of its own. `voiceEndSeconds` and `short` only when the person says where the "
        "mashup ends or asks for a short one, and never in automatic mode. One at a time in manual chat, or up to a "
        "few neighbor pairs in automatic mode, each in a different part of the queue and never one that was tried "
        "before. Until the request ends, call it again to change the songs, or `cancel_mashup` to give up; `undo` does "
        "not take it back.",
        inputOf("RoomMakeMashup"), [impl](Draft &draft, const Json &arguments) {
            room::MashupLimits limits;
            if (arguments.has("voiceEndSeconds"))
                limits.voiceEndSeconds = arguments["voiceEndSeconds"].number();
            limits.isShort = arguments.has("short") && arguments["short"].boolean();
            return impl->makeMashup(draft, idIn(arguments, "voiceId"), idIn(arguments, "baseId"), limits);
        }));
    tools.push_back(impl->tool(
        "cancel_mashup",
        "Gives up the mashup that this request asked for. Without one, stops the one that is being made, when the "
        "request ends, and nothing of it stays in the project. A mashup that is ready is a song of the queue: use "
        "`remove_from_queue`.",
        inputOf("RoomCancelMashup"), [impl](Draft &, const Json &) { return impl->cancelMashup(); }));
    return tools;
}

void RoomTools::Restrictions::countForMashups(const ProjectSnapshot &project, const room::Held &held)
{
    outsideSections.clear();
    // The last one that started is heard, and its voice may still go on over the next song.
    for (std::size_t i = 0; i + 1 < held.started && i < held.songs.size(); ++i)
        outsideSections.insert(held.songs[i].id);
    for (const auto &entry : project.queue)
        if (const auto *media = entry.mediaId ? findMedia(project, *entry.mediaId) : nullptr; media && media->mashup)
            outsideSections.insert(entry.id);
}

std::map<Id, std::size_t> RoomTools::Restrictions::mashupSections(const std::vector<QueueEntry> &queue) const
{
    std::vector<Id> songs;
    for (const auto &entry : queue)
        if (!outsideSections.contains(entry.id))
            songs.push_back(entry.id);
    std::map<Id, std::size_t> sections;
    const auto count = std::min(maxMashups, songs.size() / 2);
    if (count == 0)
        return sections;
    // The last song has no other one to join, so what is split are the passages.
    const auto passages = songs.size() - 1;
    for (std::size_t i = 0; i < songs.size(); ++i)
        sections[songs[i]] = std::min(i * count / passages, count - 1);
    return sections;
}

bool RoomTools::Restrictions::sameMashupSection(const std::vector<QueueEntry> &queue, const Id &firstVoice,
                                                const Id &secondVoice) const
{
    const auto sections = mashupSections(queue);
    const auto first = sections.find(firstVoice), second = sections.find(secondVoice);
    return first != sections.end() && second != sections.end() && first->second == second->second;
}

void RoomTools::begin(const Id &request, Restrictions restrictions)
{
    impl_->request = request;
    impl_->restrictions = std::move(restrictions);
    impl_->services.room.setImmediateChecks(impl_->checks);
    impl_->forget();
}

RoomTools::Ending RoomTools::end(DraftSession::Outcome outcome)
{
    using Outcome = DraftSession::Outcome;
    if (outcome == Outcome::Conflict || outcome == Outcome::Refused)
        return {};
    const auto actions = std::exchange(impl_->actions, {});
    impl_->forget();
    impl_->restrictions = {};
    if (outcome == Outcome::Gone)
        return {};
    Ending ending;
    const auto before = impl_->services.drafts.lastEdit();
    for (const auto &action : actions)
    {
        if (action.mashupPair)
        {
            ending.mashups.push_back(*action.mashupPair);
            ending.happened.push_back(action.text);
            continue;
        }
        ending.error = action.run(outcome == Outcome::Applied || ending.madeStep);
        // Also when it fails, because the song may have moved before the sound could not start.
        ending.madeStep = impl_->services.drafts.lastEdit() != before;
        if (ending.error)
        {
            ending.couldNot = action.text;
            break;
        }
        ending.happened.push_back(action.text);
    }
    return ending;
}

std::vector<std::string> RoomTools::pending() const
{
    std::vector<std::string> texts;
    for (const auto &action : impl_->actions)
        texts.push_back(action.text);
    return texts;
}

std::vector<Id> RoomTools::played() const
{
    std::vector<Id> songs;
    for (const auto &action : impl_->actions)
        if (action.song)
            songs.push_back(*action.song);
    return songs;
}

std::vector<RoomTools::PendingMashup> RoomTools::pendingMashups() const
{
    std::vector<PendingMashup> pairs;
    for (const auto &action : impl_->actions)
        if (action.mashupPair)
            pairs.push_back({action.mashupPair->first, action.mashupPair->second, action.text});
    return pairs;
}

const SongAnalyses &RoomTools::analyses() const
{
    return impl_->services.analyses;
}
} // namespace deejai::mcp
