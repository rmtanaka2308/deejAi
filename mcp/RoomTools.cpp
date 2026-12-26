#include "RoomTools.h"

#include "CommandBridge.h"
#include "QueueEdits.h"

#include <algorithm>
#include <cstddef>
#include <functional>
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
constexpr auto kNotNow = "Não foi possível mudar a fila agora. Tente de novo.";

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

Id idIn(const Json &arguments, const char *field)
{
    return arguments[field].str();
}
std::optional<Id> optionalIdIn(const Json &arguments, const char *field)
{
    return arguments.has(field) ? std::optional(idIn(arguments, field)) : std::nullopt;
}
SongChange changeIn(const Json &arguments)
{
    return arguments.has("change") && arguments["change"].str() == "cut" ? SongChange::Cut : SongChange::Transition;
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
// Without the extension, as on the screen.
std::string shownName(const std::string &fileName)
{
    const auto dot = fileName.rfind('.');
    return dot == 0 ? fileName : fileName.substr(0, dot);
}
} // namespace

struct RoomTools::Impl
{
    using Action = std::function<std::optional<CommandError>()>;

    Services services;
    Id request{};
    // What waits for the request to enter the project.
    std::vector<Action> actions{};

    // Only what the agent can use: never where a file is, nor its hash (RNF-06).
    void describe(Object &song, const ProjectSnapshot &project, const MediaItem &media,
                  const std::string &fileName) const
    {
        song["mediaId"] = media.id;
        song["name"] = media.title.empty() ? shownName(fileName) : media.title;
        if (!media.artist.empty())
            song["artist"] = media.artist;
        song["seconds"] = double(media.durationSamples) / project.sampleRate;
        const auto analysis = services.analyses.read(media.id, std::nullopt);
        if (analysis.summary && analysis.summary->bpm)
            song["bpm"] = *analysis.summary->bpm;
    }

    Object queueOf(const Draft &draft) const
    {
        const auto project = draft.snapshot();
        const auto held = services.room.held();
        Object queue;
        Array played, next;
        for (const auto &entry : project.queue)
        {
            const auto *media = entry.mediaId ? findMedia(project, *entry.mediaId) : nullptr;
            Object song{{"id", entry.id}, {"name", shownName(entry.fileName)}, {"ready", media != nullptr}};
            if (media)
                describe(song, project, *media, entry.fileName);
            if (const auto *why = held.whyNot(entry.id))
                song["blocked"] = *why;
            const auto place =
                std::size_t(std::ranges::find(held.songs, entry.id, &Held::Song::id) - held.songs.begin());
            if (place >= held.started)
                next.push_back(std::move(song));
            else if (place + 1 == held.started)
                queue["current"] = std::move(song);
            else
                played.push_back(std::move(song));
        }
        queue["played"] = std::move(played);
        queue["next"] = std::move(next);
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

    // One step of the draft, so that one undo of the AI takes back one thing that it did. `song` is the one that
    // changed, or nothing for a song that the edit itself puts in the queue.
    ToolResult edit(Draft &draft, std::string_view label, const room::QueueEdit &edit, std::optional<Id> song = {})
    {
        if (const auto *error = std::get_if<CommandError>(&edit))
            return refusal(error->message);
        const auto &commands = std::get<std::vector<Command>>(edit);
        // The song may already be there, and the bus refuses a group without commands.
        if (!commands.empty() && !draft.executeGroup(label, commands).ok)
            return refusal(kNotNow);
        if (!song)
            song = std::get<AddToQueueCommand>(commands.front()).id;
        auto queue = queueOf(draft);
        queue["songId"] = *song;
        return answer(queue);
    }

    ToolResult later(Action action)
    {
        actions.push_back(std::move(action));
        return answer(Object{{"happens", "when the request ends and its changes enter the project"}});
    }

    ToolResult playSong(const Draft &draft, const Id &song, SongChange change)
    {
        if (!isQueued(draft.snapshot(), song))
            return refusal(room::kNotInQueue);
        const auto held = services.room.held();
        const auto end = held.songs.begin() + std::ptrdiff_t(held.started);
        if (std::ranges::find(held.songs.begin(), end, song, &Held::Song::id) != end)
            return refusal(room::kAlreadyPlayed);
        return later([this, song, change] { return services.room.playSong(song, change); });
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
    const std::string queue = " Answers with the queue as this request leaves it.";
    const std::string waits =
        " Happens only when the request ends and enters the project, in the order of the calls. If one of them cannot "
        "happen then, the ones after it do not happen either. `undo` does not take it back.";

    std::vector<Tool> tools;
    tools.push_back(impl->tool(
        "get_queue",
        "The queue of the Sala as this request leaves it: `played`, `current` (the song that plays, or that plays "
        "first; absent without one) and `next`, in order. The `id` of a song is of its place in the queue, and "
        "`mediaId` of the file, which can be there twice. A song that is not `ready` is still being read, or could not "
        "be. `blocked` says why it cannot be moved or removed.",
        nothing, [impl](Draft &draft, const Json &) { return answer(impl->queueOf(draft)); }));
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
        "Puts a song of the project in the queue, also one that already is there. `songId` in the answer is its new "
        "place." +
            queue,
        inputWith({{"mediaId", media("Id of the media of the song, not of its place in the queue.")},
                   {"afterId", media("Id of the song of the queue that will be right before it. Without it, the song "
                                     "goes to the end.")}},
                  {"mediaId"}),
        [impl](Draft &draft, const Json &arguments) {
            return impl->edit(draft, "Colocar na fila",
                              room::putSong(draft.snapshot(), impl->services.room.held(), idIn(arguments, "mediaId"),
                                            optionalIdIn(arguments, "afterId")));
        }));
    tools.push_back(impl->tool("move_in_queue",
                               "Moves a song in the queue. Fails when the song already started or is about to." + queue,
                               inputOf("RoomMoveSong"), [impl](Draft &draft, const Json &arguments) {
                                   const auto song = idIn(arguments, "songId");
                                   return impl->edit(draft, "Mudar a ordem da fila",
                                                     room::moveSong(draft.snapshot().queue, impl->services.room.held(),
                                                                    song, optionalIdIn(arguments, "afterId")),
                                                     song);
                               }));
    tools.push_back(impl->tool(
        "remove_from_queue",
        "Takes a song out of the queue. The project keeps its file. Fails when the song already started or is about "
        "to." +
            queue,
        inputOf("RoomRemoveSong"), [impl](Draft &draft, const Json &arguments) {
            const auto song = idIn(arguments, "songId");
            return impl->edit(draft, "Tirar da fila",
                              room::removeSong(draft.snapshot().queue, impl->services.room.held(), song), song);
        }));
    tools.push_back(impl->tool("undo",
                               "Takes back the last change that this request made to the queue. It never reaches what "
                               "was there before the request." +
                                   queue,
                               nothing, [impl](Draft &draft, const Json &) {
                                   if (!draft.canUndo())
                                       return refusal("Nada para desfazer.");
                                   return draft.undo().ok ? answer(impl->queueOf(draft)) : refusal(kNotNow);
                               }));
    tools.push_back(impl->tool("redo", "Does again the last change that `undo` took back." + queue, nothing,
                               [impl](Draft &draft, const Json &) {
                                   if (!draft.canRedo())
                                       return refusal("Nada para refazer.");
                                   return draft.redo().ok ? answer(impl->queueOf(draft)) : refusal(kNotNow);
                               }));

    tools.push_back(impl->tool("play", "Plays the queue." + waits, inputOf("RoomPlay"), [impl](Draft &, const Json &) {
        return impl->later([impl] { return impl->services.room.play(); });
    }));
    tools.push_back(
        impl->tool("pause", "Pauses the queue." + waits, inputOf("RoomPause"), [impl](Draft &, const Json &) {
            return impl->later([impl] { return impl->services.room.pause(); });
        }));
    tools.push_back(impl->tool("play_next",
                               "Changes to the next song. With the sound paused, it comes back. Something must have "
                               "played before. Without `change`, `transition`." +
                                   waits,
                               inputOf("RoomNext"), [impl](Draft &, const Json &arguments) {
                                   return impl->later([impl, change = changeIn(arguments)] {
                                       return impl->services.room.next(change);
                                   });
                               }));
    // It moves the song in the queue of the project when it happens, as the click of the person does. So it makes an
    // undo step of its own, after the one of the request.
    tools.push_back(impl->tool("play_song",
                               "Plays a song of the queue. It goes to the front, and the ones that were before it come "
                               "right after. Without `change`, `transition`." +
                                   waits,
                               inputOf("RoomPlaySong"), [impl](Draft &draft, const Json &arguments) {
                                   return impl->playSong(draft, idIn(arguments, "songId"), changeIn(arguments));
                               }));
    return tools;
}

void RoomTools::begin(const Id &request)
{
    impl_->request = request;
    impl_->actions.clear();
}

std::optional<CommandError> RoomTools::end(DraftSession::Outcome outcome)
{
    using Outcome = DraftSession::Outcome;
    if (outcome == Outcome::Conflict || outcome == Outcome::Refused)
        return {};
    const auto actions = std::exchange(impl_->actions, {});
    if (outcome == Outcome::Gone)
        return {};
    for (const auto &action : actions)
        if (auto error = action())
            return error;
    return {};
}

// Only declared for the acceptance tests (#77). The words come after these are approved.
std::vector<std::string> RoomTools::pending() const
{
    return {};
}
} // namespace deejai::mcp
