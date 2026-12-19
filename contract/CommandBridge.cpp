#include "CommandBridge.h"
#include "Json.h"
#include "Snapshot.h"
#include <stdexcept>

namespace deejai
{
namespace
{
using namespace wire;
const char *codeName(ErrorCode code)
{
    switch (code)
    {
    case ErrorCode::InvalidId:
        return "InvalidId";
    case ErrorCode::DuplicateId:
        return "DuplicateId";
    case ErrorCode::NotFound:
        return "NotFound";
    case ErrorCode::InvalidValue:
        return "InvalidValue";
    case ErrorCode::OutOfRange:
        return "OutOfRange";
    case ErrorCode::Overflow:
        return "Overflow";
    case ErrorCode::InvalidTarget:
        return "InvalidTarget";
    case ErrorCode::CircularRoute:
        return "CircularRoute";
    case ErrorCode::EmptyGroup:
        return "EmptyGroup";
    case ErrorCode::GroupAlreadyActive:
        return "GroupAlreadyActive";
    case ErrorCode::NoActiveGroup:
        return "NoActiveGroup";
    case ErrorCode::ReentrancyNotAllowed:
        return "ReentrancyNotAllowed";
    }
    throw std::logic_error("Unmapped engine error");
}
std::map<std::string, double> params(const Json &c)
{
    std::map<std::string, double> result;
    for (auto &[name, value] : c["params"].object())
        result.emplace(name, value.number());
    return result;
}
Command decode(const Json &c)
{
    auto &kind = c["kind"].str();
    if (kind == "add_track")
        return AddTrackCommand{c["id"].str(), c["name"].str()};
    if (kind == "remove_track")
        return RemoveTrackCommand{c["trackId"].str()};
    if (kind == "rename_track")
        return RenameTrackCommand{c["trackId"].str(), c["name"].str()};
    if (kind == "reorder_track")
        return ReorderTrackCommand{c["trackId"].str(), static_cast<std::size_t>(c["newIndex"].number())};
    if (kind == "import_media")
        return ImportMediaCommand{c["id"].str(), c["path"].str(), c["hash"].str(),
                                  static_cast<std::int64_t>(c["durationSamples"].number())};
    if (kind == "create_clip")
        return CreateClipCommand{c["id"].str(),
                                 c["trackId"].str(),
                                 c["mediaId"].str(),
                                 c["startBeat"].number(),
                                 static_cast<std::int64_t>(c["sourceOffsetSamples"].number()),
                                 static_cast<std::int64_t>(c["lengthSamples"].number()),
                                 c["fadeInBeats"].number(),
                                 c["fadeOutBeats"].number()};
    if (kind == "move_clip")
        return MoveClipCommand{c["clipId"].str(), c["targetTrackId"].str(), c["startBeat"].number()};
    if (kind == "split_clip")
        return SplitClipCommand{c["clipId"].str(), c["rightClipId"].str(), c["splitBeat"].number()};
    if (kind == "trim_clip")
        return TrimClipCommand{c["clipId"].str(), c["startBeat"].number(),
                               static_cast<std::int64_t>(c["sourceOffsetSamples"].number()),
                               static_cast<std::int64_t>(c["lengthSamples"].number())};
    if (kind == "duplicate_clip")
        return DuplicateClipCommand{c["clipId"].str(), c["newClipId"].str(), c["startBeat"].number(),
                                    c.has("targetTrackId") ? std::optional<Id>(c["targetTrackId"].str())
                                                           : std::nullopt};
    if (kind == "delete_clip")
        return DeleteClipCommand{c["clipId"].str()};
    if (kind == "set_clip_fades")
        return SetClipFadesCommand{c["clipId"].str(), c["fadeInBeats"].number(), c["fadeOutBeats"].number()};
    if (kind == "set_volume")
        return SetVolumeCommand{c["targetId"].str(), c["volumeDb"].number()};
    if (kind == "set_pan")
        return SetPanCommand{c["targetId"].str(), c["pan"].number()};
    if (kind == "set_mute")
        return SetMuteCommand{c["targetId"].str(), c["mute"].boolean()};
    if (kind == "set_solo")
        return SetSoloCommand{c["targetId"].str(), c["solo"].boolean()};
    if (kind == "add_bus")
        return AddBusCommand{c["id"].str(), c["name"].str()};
    if (kind == "remove_bus")
        return RemoveBusCommand{c["busId"].str()};
    if (kind == "route_track")
        return RouteTrackCommand{c["trackId"].str(), c["outputId"].str()};
    if (kind == "route_bus")
        return RouteBusCommand{c["busId"].str(), c["outputId"].str()};
    if (kind == "add_effect")
        return AddEffectCommand{c["id"].str(), c["targetId"].str(), c["type"].str(), params(c)};
    if (kind == "remove_effect")
        return RemoveEffectCommand{c["targetId"].str(), c["effectId"].str()};
    if (kind == "reorder_effect")
        return ReorderEffectCommand{c["targetId"].str(), c["effectId"].str(),
                                    static_cast<std::size_t>(c["newIndex"].number())};
    if (kind == "set_effect_params")
        return SetEffectParamsCommand{c["targetId"].str(), c["effectId"].str(), params(c)};
    if (kind == "set_project_tempo")
        return SetProjectTempoCommand{c["bpm"].number()};
    if (kind == "set_time_signature")
        return SetTimeSignatureCommand{static_cast<int>(c["numerator"].number()),
                                       static_cast<int>(c["denominator"].number())};

    throw std::logic_error("Missing command decoder");
}

CommandResult dispatch(CommandBus &bus, const Json &request)
{
    auto &op = request["op"].str();
    if (op == "execute")
        return bus.execute(decode(request["command"]));
    if (op == "executeGroup")
    {
        std::vector<Command> group;
        for (auto &c : request["commands"].array())
            group.emplace_back(decode(c));
        return bus.executeGroup(request["label"].str(), group);
    }
    if (op == "beginTransaction")
        return bus.beginTransaction(request["label"].str());
    if (op == "commitTransaction")
        return bus.commitTransaction();
    if (op == "undo")
        return bus.undo();
    if (op == "redo")
        return bus.redo();
    if (op == "readProject")
        return CommandResult::success(bus.revision());
    throw std::logic_error("Missing operation handler");
}
Object state(const CommandBus &bus)
{
    return {{"revision", bus.revision()}, {"canUndo", bus.canUndo()}, {"canRedo", bus.canRedo()}};
}
std::string errorPath(const Json &request, const CommandError &error)
{
    if (request.has("commands"))
        return "commands";
    if (!request.has("command"))
        return "op";
    // The bus only reports a message. Use an explicit field prefix when available.
    auto key = error.message.substr(0, error.message.find(' '));
    return request["command"].has(key) ? "command." + key : "command";
}
} // namespace
std::string handleRequest(CommandBus &bus, std::string_view text)
{
    using namespace wire;
    try
    {
        if (text.size() > 1024 * 1024)
            throw Error{"TooLarge", "$", "Request exceeds 1 MiB"};
        auto request = parse(text);
        validate(request, definitions()["Request"]);
        auto result = dispatch(bus, request);
        if (result.error)
            throw Error{codeName(result.error->code), errorPath(request, *result.error), result.error->message};
        auto response = state(bus);
        response.emplace("ok", true);
        if (request["op"].str() == "readProject")
        {
            // Other bus clients may have supplied sample counts beyond JS precision.
            auto project = snapshot(bus.snapshot());
            validate(project, definitions()["ProjectSnapshot"], "project");
            response.emplace("project", std::move(project));
        }
        return encode(std::move(response));
    }
    catch (const Error &e)
    {
        auto response = state(bus);
        response.emplace("ok", false);
        response.emplace("error",
                         Object{{"code", e.code}, {"path", e.path.empty() ? "$" : e.path}, {"message", e.message}});
        return encode(std::move(response));
    }
}
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event, std::string_view projectId)
{
    auto change = state(bus);
    change.emplace("projectId", projectId.empty() ? bus.snapshot().id : std::string(projectId));
    change.emplace("affectedIds", wire::Array(event.affectedIds.begin(), event.affectedIds.end()));
    return wire::encode(std::move(change));
}
} // namespace deejai
