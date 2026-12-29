#include "CommandBridge.h"
#include "Json.h"
#include "Snapshot.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <juce_core/juce_core.h>
#include <memory>
#include <stdexcept>
#include <utility>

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
    case ErrorCode::SessionChanged:
        return "SessionChanged";
    case ErrorCode::MediaUnreadable:
        return "MediaUnreadable";
    case ErrorCode::MediaWriteFailed:
        return "MediaWriteFailed";
    case ErrorCode::JobUnavailable:
        return "JobUnavailable";
    case ErrorCode::AudioUnavailable:
        return "AudioUnavailable";
    case ErrorCode::AudioEngineUnavailable:
        return "AudioEngineUnavailable";
    case ErrorCode::AnalysisUnavailable:
        return "AnalysisUnavailable";
    case ErrorCode::HistoryRefused:
        return "HistoryRefused";
    case ErrorCode::InternalError:
        return "InternalError";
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
std::vector<AutomationPoint> points(const Json &c)
{
    std::vector<AutomationPoint> result;
    result.reserve(c["points"].array().size());
    for (auto &point : c["points"].array())
        result.push_back({point.array()[0].number(), point.array()[1].number()});
    return result;
}
StemLevels decodeStemLevelsCommand(const Json &levels)
{
    StemLevels result;
    for (const auto &[stem, value] : levels.object())
    {
        auto &dest = result[stem];
        dest.reserve(value.array().size());
        for (const auto &point : value.array())
            dest.push_back({static_cast<std::int64_t>(point["sample"].number()), point["db"].number()});
    }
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
        return ImportMediaCommand{c["id"].str(),
                                  c["path"].str(),
                                  c["hash"].str(),
                                  static_cast<std::int64_t>(c["durationSamples"].number()),
                                  c.has("title") ? c["title"].str() : "",
                                  c.has("artist") ? c["artist"].str() : ""};
    if (kind == "create_clip")
        return CreateClipCommand{c["id"].str(),
                                 c["trackId"].str(),
                                 c["mediaId"].str(),
                                 c["startBeat"].number(),
                                 static_cast<std::int64_t>(c["sourceOffsetSamples"].number()),
                                 static_cast<std::int64_t>(c["lengthSamples"].number()),
                                 c["fadeInBeats"].number(),
                                 c["fadeOutBeats"].number(),
                                 c.has("stretch") ? c["stretch"]["speed"].number() : 1.0};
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
    if (kind == "set_clip_speed")
        return SetClipSpeedCommand{c["clipId"].str(), c["speed"].number()};
    if (kind == "set_clip_pitch")
        return SetClipPitchCommand{c["clipId"].str(), static_cast<int>(c["pitchSemitones"].number())};
    if (kind == "set_clip_stem_levels")
        return SetClipStemLevelsCommand{c["clipId"].str(), decodeStemLevelsCommand(c["stemLevels"])};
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
    if (kind == "add_automation_points")
        return AddAutomationPointsCommand{c["targetId"].str(), c["param"].str(), points(c)};
    if (kind == "clear_automation")
        return ClearAutomationCommand{c["targetId"].str(), c["param"].str()};
    if (kind == "set_transition_info")
        return SetTransitionInfoCommand{c["id"].str(), decodeTransitionType(c["type"]), c["fromClipId"].str(),
                                        c["toClipId"].str(), c["lengthBeats"].number()};
    if (kind == "remove_transition_info")
        return RemoveTransitionInfoCommand{c["transitionId"].str()};
    if (kind == "add_to_queue")
        return AddToQueueCommand{c["id"].str(), c["fileName"].str(), optionalId(c, "replacesEntryId")};
    if (kind == "move_in_queue")
        return MoveInQueueCommand{c["entryId"].str(), optionalId(c, "afterId"),
                                  !c.has("fixed") || c["fixed"].boolean()};
    if (kind == "remove_from_queue")
        return RemoveFromQueueCommand{c["entryId"].str()};
    if (kind == "link_queue_entry")
        return LinkQueueEntryCommand{c["entryId"].str(), c["mediaId"].str(), optionalId(c, "clipId")};
    if (kind == "set_queue_shuffle")
        return SetQueueShuffleCommand{c["enabled"].boolean()};
    if (kind == "set_queue_fixed")
        return SetQueueFixedCommand{c["entryId"].str(), c["fixed"].boolean()};
    if (kind == "set_chosen_transition")
        return SetChosenTransitionCommand{c["entryId"].str(), decodeChosenTransition(c)};
    if (kind == "set_project_tempo")
        return SetProjectTempoCommand{c["bpm"].number()};
    if (kind == "set_time_signature")
        return SetTimeSignatureCommand{static_cast<int>(c["numerator"].number()),
                                       static_cast<int>(c["denominator"].number())};

    throw std::logic_error("Missing command decoder");
}

CommandResult dispatch(CommandBus &bus, const Json &request, const HistoryReview &reviewHistory)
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
        return bus.undo(reviewHistory);
    if (op == "redo")
        return bus.redo(reviewHistory);
    if (op == "readProject")
        return CommandResult::success(bus.revision());
    throw std::logic_error("Missing operation handler");
}
JobRequest decodeJob(const Json &job)
{
    if (job["kind"].str() == "import_media")
        return ImportJob{job["path"].str()};
    if (job["kind"].str() == "analyze_media")
        return AnalyzeJob{job["mediaId"].str()};
    if (job["kind"].str() == "stretch_media")
        return StretchJob{job["mediaId"].str(), job["speed"].number()};
    if (job["kind"].str() == "separate_stems")
        return StemJob{job["mediaId"].str()};
    if (job["kind"].str() == "download_stem_model")
        return DownloadStemModelJob{job.has("accepted")};
    if (job["kind"].str() == "self_test")
        return SelfTestJob{static_cast<int>(job["steps"].number()), static_cast<int>(job["stepMs"].number()),
                           job["fail"].boolean()};
    throw std::logic_error("Missing job decoder");
}
const char *stateName(JobState state)
{
    switch (state)
    {
    case JobState::Queued:
        return "queued";
    case JobState::Running:
        return "running";
    case JobState::Done:
        return "done";
    case JobState::Failed:
        return "failed";
    case JobState::Cancelled:
        return "cancelled";
    }
    throw std::logic_error("Unmapped job state");
}
const char *kindName(JobKind kind)
{
    switch (kind)
    {
    case JobKind::ImportMedia:
        return "import_media";
    case JobKind::AnalyzeMedia:
        return "analyze_media";
    case JobKind::StretchMedia:
        return "stretch_media";
    case JobKind::MeasureMedia:
        return "measure_media";
    case JobKind::SeparateStems:
        return "separate_stems";
    case JobKind::DownloadStemModel:
        return "download_stem_model";
    case JobKind::SelfTest:
        return "self_test";
    }
    throw std::logic_error("Unmapped job kind");
}
Json encodeResult(const JobResult &result)
{
    struct Encode
    {
        Json operator()(const ImportResult &r) const
        {
            return Object{{"kind", "import_media"}, {"mediaId", r.mediaId}, {"warning", r.warning}};
        }
        Json operator()(const AnalyzeJobResult &r) const
        {
            return Object{{"kind", "analyze_media"}, {"mediaId", r.mediaId}};
        }
        Json operator()(const StretchJobResult &r) const
        {
            return Object{{"kind", "stretch_media"}, {"mediaId", r.mediaId}, {"speed", r.speed}};
        }
        Json operator()(const MeasureJobResult &r) const
        {
            return Object{{"kind", "measure_media"}, {"mediaId", r.mediaId}};
        }
        Json operator()(const StemJobResult &r) const
        {
            return Object{{"kind", "separate_stems"}, {"mediaId", r.mediaId}};
        }
        Json operator()(const DownloadStemModelResult &) const
        {
            return Object{{"kind", "download_stem_model"}};
        }
        Json operator()(const SelfTestResult &r) const
        {
            return Object{{"kind", "self_test"}, {"steps", r.steps}};
        }
    };
    return std::visit(Encode{}, result);
}
Json encodeError(const std::string &code, const std::string &path, const std::string &message)
{
    return Object{{"code", code}, {"path", path.empty() ? "$" : path}, {"message", message}};
}
Json jobObject(const JobStatus &status)
{
    Object job{{"id", status.id},
               {"revision", status.revision},
               {"kind", kindName(status.kind)},
               {"state", stateName(status.state)},
               {"cancellable", status.cancellable}};
    if (status.subject)
    {
        Object subject{{"mediaId", status.subject->mediaId}};
        if (status.subject->speed)
            subject.emplace("speed", *status.subject->speed);
        job.emplace("subject", std::move(subject));
    }
    if (status.progress)
        job.emplace("progress", *status.progress);
    if (status.result)
        job.emplace("result", encodeResult(*status.result));
    if (status.error)
        job.emplace("error", encodeError(codeName(status.error->code), status.error->path, status.error->message));
    return job;
}
// Returns false when the request is not about jobs.
bool dispatchJob(JobManager *jobs, const Json &request, Object &response)
{
    auto &op = request["op"].str();
    if (op != "startJob" && op != "listJobs" && op != "cancelJob")
        return false;
    if (jobs == nullptr)
        throw Error{codeName(ErrorCode::JobUnavailable), "op", "Jobs are not available here"};
    if (op == "startJob")
    {
        auto started = jobs->start(decodeJob(request["job"]));
        if (auto *error = std::get_if<JobError>(&started))
            throw Error{codeName(error->code), error->path, error->message};
        response.emplace("jobId", std::get<Id>(started));
    }
    else if (op == "cancelJob")
    {
        if (!jobs->cancel(request["jobId"].str()))
            throw Error{codeName(ErrorCode::NotFound), "jobId", "Unknown job"};
    }
    else
    {
        Array list;
        for (auto &status : jobs->list())
            list.push_back(jobObject(status));
        response.emplace("jobs", std::move(list));
        response.emplace("jobsRevision", jobs->revision());
    }
    return true;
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
const char *transportState(Transport::State state)
{
    switch (state)
    {
    case Transport::State::stopped:
        return "stopped";
    case Transport::State::playing:
        return "playing";
    case Transport::State::paused:
        return "paused";
    }
    throw std::logic_error("Unmapped transport state");
}
// Returns false when the request is not about the transport.
bool dispatchTransport(Transport *transport, const Json &request, Object &response)
{
    auto &op = request["op"].str();
    if (op != "play" && op != "pause" && op != "stop" && op != "seek" && op != "readTransport")
        return false;
    if (transport == nullptr)
        throw Error{codeName(ErrorCode::AudioEngineUnavailable), "op", "Playback is not available here"};
    std::optional<CommandError> error;
    if (op == "play")
        error = transport->play();
    else if (op == "pause")
        error = transport->pause();
    else if (op == "stop")
        error = transport->stop();
    else if (op == "seek")
        error = transport->seek(static_cast<std::int64_t>(request["sample"].number()));
    if (error)
        throw Error{codeName(error->code), "op", error->message};
    const auto status = transport->status();
    response.emplace("transport", Object{{"state", transportState(status.state)},
                                         {"sample", status.sample},
                                         {"sampleRate", status.sampleRate},
                                         {"output", status.outputReady ? "ready" : "unavailable"}});
    return true;
}
const char *analysisState(SongAnalyses::State state)
{
    switch (state)
    {
    case SongAnalyses::State::None:
        return "none";
    case SongAnalyses::State::Pending:
        return "pending";
    case SongAnalyses::State::Ready:
        return "ready";
    case SongAnalyses::State::Failed:
        return "failed";
    }
    throw std::logic_error("Unmapped analysis state");
}
Json encodeSummary(const SongAnalyses::Summary &summary)
{
    Object result{{"sampleRate", summary.sampleRate},
                  {"durationSamples", summary.durationSamples},
                  {"beatPattern", summary.beatPattern},
                  {"steadyShare", summary.steadyShare}};
    if (summary.bpm)
        result.emplace("bpm", *summary.bpm);
    if (summary.beatsPerBar)
        result.emplace("beatsPerBar", *summary.beatsPerBar);
    if (const auto &key = summary.key)
    {
        Object described{{"tonic", key->tonic},
                         {"mode", key->mode},
                         {"camelot", key->camelot},
                         {"matches", Array(key->matches.begin(), key->matches.end())}};
        if (key->agreement)
            described.emplace("agreement", *key->agreement);
        result.emplace("key", std::move(described));
    }
    return result;
}
Json encodeDetail(const SongAnalyses::Detail &detail)
{
    const auto numbers = [](const std::vector<std::int64_t> &values) { return Array(values.begin(), values.end()); };
    const auto pairs = [](const auto &values) {
        Array result;
        for (const auto &[first, second] : values)
            result.push_back(Array{first, second});
        return result;
    };
    return Object{{"beats", numbers(detail.beats)},     {"downbeats", numbers(detail.downbeats)},
                  {"blocks8", pairs(detail.blocks8)},   {"blocks16", pairs(detail.blocks16)},
                  {"blocks32", pairs(detail.blocks32)}, {"energy", pairs(detail.energy)}};
}
Json encodeSpectrum(const Id &mediaId, const SongAnalyses::Spectrum &spectrum)
{
    Object result{{"mediaId", mediaId}, {"state", analysisState(spectrum.state)}};
    if (spectrum.state == SongAnalyses::State::Ready)
    {
        result.emplace("stepsPerSecond", spectrum.stepsPerSecond);
        result.emplace("firstStep", spectrum.firstStep);
        result.emplace("edgesHz", Array(spectrum.edgesHz.begin(), spectrum.edgesHz.end()));
        result.emplace("unitDb", spectrum.unitDb);
        // Thousands of small numbers: as a list they would take over twice as much, and longer to read.
        result.emplace("levels", juce::Base64::toBase64(spectrum.levels.data(), spectrum.levels.size()).toStdString());
    }
    return result;
}
// Returns false when the request is not about analyses.
bool dispatchAnalysis(const CommandBus &bus, SongAnalyses *analyses, const Json &request, Object &response)
{
    const auto &op = request["op"].str();
    if (op != "readAnalysis" && op != "readSpectrum")
        return false;
    if (analyses == nullptr)
        throw Error{"Unavailable", "op", "Analyses are not available here"};
    const auto &mediaId = request["mediaId"].str();
    const auto project = bus.snapshot();
    if (std::ranges::find(project.media, mediaId, &MediaItem::id) == project.media.end())
        throw Error{codeName(ErrorCode::NotFound), "mediaId", "Unknown media"};
    std::optional<SongAnalyses::Range> range;
    if (request.has("range"))
    {
        range = SongAnalyses::Range{static_cast<std::int64_t>(request["range"]["startSample"].number()),
                                    static_cast<std::int64_t>(request["range"]["endSample"].number())};
        if (range->startSample >= range->endSample)
            throw Error{codeName(ErrorCode::InvalidValue), "range", "The range must end after it starts"};
    }
    if (op == "readSpectrum")
    {
        response.emplace("spectrum", encodeSpectrum(mediaId, analyses->readSpectrum(mediaId, *range)));
        return true;
    }
    response.emplace("analysis", encodeAnalysis(mediaId, analyses->read(mediaId, range)));
    return true;
}
Json encodeBridge(const room::Bridge &bridge)
{
    return Object{{"voice", bridge.voice}, {"base", bridge.base}};
}
Json encodeTransition(const room::ShownTransition &transition)
{
    return Object{
        {"type", transitionTypeName(transition.type)}, {"beats", transition.beats}, {"seconds", transition.seconds}};
}
Json encodeSongWaveform(const room::TransitionEditor::SongWaveform &song)
{
    return Object{
        {"mediaId", song.mediaId}, {"minSample", song.minSample}, {"maxSample", song.maxSample}, {"speed", song.speed}};
}
Json encodeEditor(const room::TransitionEditor &editor, bool orderWaits)
{
    Object choices;
    for (const auto &[type, choice] : editor.choices)
    {
        Array durations;
        for (const auto &[beats, seconds, window] : choice.durations)
        {
            Object item{{"beats", beats}, {"seconds", seconds}};
            if (window)
            {
                Object encoded{{"outgoingStartSample", window->outgoingStartSample},
                               {"outgoingEndSample", window->outgoingEndSample},
                               {"outgoingSpeed", window->outgoingSpeed},
                               {"incomingStartSample", window->incomingStartSample},
                               {"incomingEndSample", window->incomingEndSample},
                               {"incomingSpeed", window->incomingSpeed},
                               {"durationSeconds", window->durationSeconds}};
                if (window->bars)
                    encoded.emplace("bars", *window->bars);
                item.emplace("window", std::move(encoded));
            }
            durations.push_back(std::move(item));
        }
        Object offered{{"durations", std::move(durations)}};
        if (choice.usual)
            offered.emplace("usual", *choice.usual);
        if (choice.reason)
            offered.emplace("reason", *choice.reason);
        if (choice.blocked)
            offered.emplace("blocked", *choice.blocked);
        choices.emplace(transitionTypeName(type), std::move(offered));
    }
    Object result{{"id", editor.id},
                  {"songId", editor.song},
                  {"from", editor.from},
                  {"transition", encodeTransition(editor.transition)},
                  {"choices", std::move(choices)},
                  {"orderWaits", orderWaits}};
    if (const auto &suggestion = editor.suggestion)
        result.emplace("suggestion", Object{{"id", suggestion->id},
                                            {"transition", encodeTransition(suggestion->transition)},
                                            {"reason", suggestion->reason}});
    if (const auto &mashup = editor.mashup)
    {
        Object choice{{"voiceId", mashup->voice}};
        if (mashup->bridge)
            choice.emplace("bridgeId", *mashup->bridge);
        if (mashup->reason)
            choice.emplace("reason", *mashup->reason);
        if (mashup->blocked)
            choice.emplace("blocked", *mashup->blocked);
        result.emplace("mashup", std::move(choice));
    }
    if (const auto &waveforms = editor.waveforms)
        result.emplace("waveforms", Object{{"sampleRate", waveforms->sampleRate},
                                           {"outgoing", encodeSongWaveform(waveforms->outgoing)},
                                           {"incoming", encodeSongWaveform(waveforms->incoming)}});
    if (const auto &preview = editor.preview)
    {
        const auto name = preview->state == room::TransitionEditor::Preview::State::Preparing ? "preparing"
                          : preview->state == room::TransitionEditor::Preview::State::Playing ? "playing"
                                                                                              : "failed";
        Object encoded{{"state", name},
                       {"type", transitionTypeName(preview->type)},
                       {"beats", preview->beats},
                       {"durationSeconds", preview->durationSeconds},
                       {"contextBeforeSeconds", preview->contextBeforeSeconds},
                       {"contextAfterSeconds", preview->contextAfterSeconds}};
        if (preview->reason)
            encoded.emplace("reason", *preview->reason);
        result.emplace("preview", std::move(encoded));
    }
    return result;
}
Json encodeSong(const room::Song &song)
{
    Object result{{"id", song.id}, {"name", song.name}};
    if (!song.artist.empty())
        result.emplace("artist", song.artist);
    if (song.seconds)
        result.emplace("seconds", *song.seconds);
    if (song.bpm)
        result.emplace("bpm", *song.bpm);
    return result;
}
Json encodeSound(const room::SongSound &sound)
{
    const auto points = [](const std::vector<room::SongSound::Point> &from) {
        Array result;
        for (const auto &[sample, db] : from)
            result.push_back(Array{sample, db});
        return result;
    };
    Object result{{"mediaId", sound.mediaId},
                  {"startSample", sound.startSample},
                  {"sourceOffsetSamples", sound.sourceOffsetSamples},
                  {"speed", sound.speed},
                  {"volume", points(sound.volume)}};
    if (sound.bass)
        result.emplace("bass", Object{{"belowHz", sound.bass->belowHz}, {"points", points(sound.bass->points)}});
    return result;
}
const char *toneName(room::Notice::Tone tone)
{
    switch (tone)
    {
    case room::Notice::Tone::Info:
        return "info";
    case room::Notice::Tone::Success:
        return "success";
    case room::Notice::Tone::Warning:
        return "warning";
    case room::Notice::Tone::Error:
        return "error";
    }
    throw std::logic_error("Unmapped notice tone");
}
Array noticeActions(const room::Notice &notice)
{
    Array actions;
    if (notice.canUndo)
        actions.push_back("undo");
    if (notice.canRetry)
        actions.push_back("retry");
    actions.push_back("dismiss");
    return actions;
}
Json encodeMashup(const room::Mashup &mashup)
{
    if (mashup.step == room::Mashup::Step::Choosing)
    {
        Array pairs;
        for (const auto &[voice, base, reason] : mashup.pairs)
            pairs.push_back(Object{{"voiceId", voice}, {"baseId", base}, {"reason", reason}});
        Object choice{{"kind", "choosing"}, {"pairs", std::move(pairs)}};
        if (!mashup.mashups.empty())
            choice.emplace("mashups", Array(mashup.mashups.begin(), mashup.mashups.end()));
        return choice;
    }
    return Object{{"kind", "making"},
                  {"voice", mashup.voice},
                  {"base", mashup.base},
                  {"step", mashup.step == room::Mashup::Step::Separating ? "separating" : "building"},
                  {"progress", mashup.progress}};
}
// A ring cannot show more than one part in a hundred.
std::optional<double> readingProgress(const BridgeServices &services)
{
    const auto progress = services.room->readingProgress();
    return progress ? std::optional(std::round(*progress * 100) / 100) : std::nullopt;
}
Object roomObject(BridgeServices &services)
{
    // Shared by all sessions: a page that stays open must see it grow from one to the next.
    static std::uint64_t revisions = 0;
    auto &[sent, project, output, revision] = services.roomSent;
    auto now = services.room->state();
    auto projectNow = services.project != nullptr ? std::optional(services.project->state()) : std::nullopt;
    const auto outputNow = services.outputVolume ? std::optional(services.outputVolume()) : std::nullopt;
    if (revision == 0 || now != sent || projectNow != project || outputNow != output)
    {
        sent = std::move(now);
        project = std::move(projectNow);
        output = outputNow;
        revision = ++revisions;
    }
    Object blocked;
    for (const auto &[action, reason] : {std::pair{"play", &sent.blocked.play}, std::pair{"next", &sent.blocked.next},
                                         std::pair{"undo", &sent.blocked.undo}, std::pair{"redo", &sent.blocked.redo}})
        if (*reason)
            blocked.emplace(action, **reason);
    Array played, queue, notices;
    for (const auto &past : sent.played)
    {
        auto song = encodeSong(past).object();
        if (past.blocked)
            song.emplace("blocked", *past.blocked);
        played.push_back(std::move(song));
    }
    const auto progress = readingProgress(services);
    for (const auto &queued : sent.queue)
    {
        auto song = encodeSong(queued.song).object();
        song.emplace("ready", queued.ready);
        if (queued.blocked)
            song.emplace("blocked", *queued.blocked);
        if (queued.playBlocked)
            song.emplace("playBlocked", *queued.playBlocked);
        if (queued.reading)
            song.emplace("reading", progress ? Object{{"progress", *progress}} : Object{});
        if (queued.transition)
            song.emplace("transition", encodeTransition(*queued.transition));
        if (queued.transitionBlocked)
            song.emplace("transitionBlocked", *queued.transitionBlocked);
        if (queued.replaces)
            song.emplace("replacesId", *queued.replaces);
        if (queued.bridge)
            song.emplace("bridge", encodeBridge(*queued.bridge));
        queue.push_back(std::move(song));
    }
    for (const auto &notice : sent.notices)
        notices.push_back(Object{{"id", notice.id},
                                 {"tone", toneName(notice.tone)},
                                 {"text", notice.text},
                                 {"actions", noticeActions(notice)}});
    Object result{{"revision", revision},
                  {"blocked", std::move(blocked)},
                  {"queue", std::move(queue)},
                  {"notices", std::move(notices)}};
    if (project)
    {
        Object known{{"unsaved", project->unsaved}, {"saving", project->saving}};
        if (project->name)
            known.emplace("name", *project->name);
        if (project->asking)
            known.emplace("asking", true);
        if (project->copyProblem)
            known.emplace("copyProblem", *project->copyProblem);
        if (!project->missing.empty())
            known.emplace("missing", Array(project->missing.begin(), project->missing.end()));
        if (project->allMissing)
            known.emplace("allMissing", true);
        if (const auto &offer = project->offer)
        {
            if (offer->kind == ProjectControl::Offer::Kind::Recovery)
                known.emplace("offer", Object{{"id", offer->id},
                                              {"kind", "recovery"},
                                              {"songCount", static_cast<std::int64_t>(offer->songCount)},
                                              {"copiedAt", offer->copiedAt}});
            else
                known.emplace("offer", Object{{"id", offer->id},
                                              {"kind", "version"},
                                              {"name", offer->name},
                                              {"copiedAt", offer->copiedAt},
                                              {"savedAt", offer->savedAt}});
        }
        result.emplace("project", std::move(known));
    }
    if (output)
        result.emplace("output", Object{{"volumeDb", output->volumeDb}, {"muted", output->muted}});
    if (!played.empty())
        result.emplace("played", std::move(played));
    if (sent.automaticOrder)
        result.emplace("automaticOrder", true);
    if (sent.shuffle)
        result.emplace("shuffle", true);
    result.emplace("suggestionsOn", sent.suggestionsOn);
    if (const auto &suggestion = sent.suggestion)
        result.emplace("suggestion", Object{{"id", suggestion->id},
                                            {"song", encodeSong(suggestion->song)},
                                            {"transition", encodeTransition(suggestion->transition)},
                                            {"reason", suggestion->reason}});
    if (sent.editor)
        result.emplace("editor", encodeEditor(*sent.editor, sent.orderWaitsForEditor));
    if (sent.mashup)
        result.emplace("mashup", encodeMashup(*sent.mashup));
    if (const auto &playback = sent.playback)
    {
        Object playing{{"state", transportState(playback->state)},
                       {"song", encodeSong(playback->song)},
                       {"startSample", playback->startSample},
                       {"endSample", playback->endSample},
                       {"changeSample", playback->changeSample}};
        playing.emplace("sound", encodeSound(playback->sound));
        if (const auto &mix = playback->mix)
            playing.emplace("mix", Object{{"to", encodeSong(mix->to)},
                                          {"type", transitionTypeName(mix->type)},
                                          {"startSample", mix->startSample},
                                          {"endSample", mix->endSample},
                                          {"sound", encodeSound(mix->sound)}});
        if (playback->bridge)
            playing.emplace("bridge", encodeBridge(*playback->bridge));
        result.emplace("playback", std::move(playing));
    }
    return result;
}
// Errors about the Sala are shown to the person as they are, so they are in Portuguese.
// The only reason for the app to have no Sala.
constexpr auto noRoom = "O motor de som não abriu. Reinicie o deejAi e tente de novo.";
constexpr auto noSongChooser = "Não dá para escolher músicas agora.";
constexpr auto noVolume = "Não dá para mudar o volume agora.";
constexpr auto noProject = "Não dá para salvar agora.";
constexpr auto noOpening = "Não dá para abrir projetos agora.";
constexpr auto noWarning = "Não dá para dispensar o aviso agora.";
constexpr auto noChat = "O chat com a IA não está disponível agora.";
Error unavailable(const char *message)
{
    return {"Unavailable", "action", message};
}
// Returns false when the request is not this one. Nothing in the project changes, so there is nothing to wait for.
bool dismissMissing(BridgeServices &services, const Json &request, Object &response)
{
    if (request["op"].str() != "dismissMissingSongs")
        return false;
    if (services.project == nullptr)
        throw unavailable(noWarning);
    services.project->dismissMissing();
    if (services.room != nullptr)
        response.emplace("room", roomObject(services));
    return true;
}
// Returns false when the request is not about the Sala.
bool dispatchRoom(BridgeServices &services, const Json &request, Object &response)
{
    const auto &op = request["op"].str();
    if (op != "readRoom" && op != "room" && op != "setOutputVolume")
        return false;
    if (services.room == nullptr)
        throw unavailable(noRoom);
    if (op == "setOutputVolume")
    {
        if (!services.setOutputVolume)
            throw unavailable(noVolume);
        services.setOutputVolume({request["volumeDb"].number(), request["muted"].boolean()});
    }
    auto &room = *services.room;
    if (op == "room")
    {
        const auto &action = request["action"];
        const auto &kind = action["kind"].str();
        const auto hasChange = action.has("change");
        auto change =
            hasChange && action["change"].str() == "cut" ? room::SongChange::Cut : room::SongChange::Transition;
        std::optional<room::ImmediateTransition> immediate;
        std::optional<CommandError> error;
        if (kind == "next" || kind == "playSong")
        {
            if (action.has("beats") && !action.has("type"))
                error = CommandError{ErrorCode::InvalidValue, "Informe o tipo da transição (type) junto com beats."};
            else if (action.has("type"))
            {
                const auto type = decodeTransitionType(action["type"]);
                const bool isCut = type == TransitionType::Cut;
                if (hasChange && (change == room::SongChange::Cut) != isCut)
                    error = CommandError{ErrorCode::InvalidValue,
                                         isCut ? "change pede transição, mas type pede corte seco (cut)."
                                               : "change pede corte seco (cut), mas type pede transição."};
                else
                {
                    if (!hasChange)
                        change = isCut ? room::SongChange::Cut : room::SongChange::Transition;
                    immediate = room::ImmediateTransition{
                        type, action.has("beats") ? std::optional(action["beats"].number()) : std::nullopt};
                }
            }
        }
        if (error)
            ;
        else if (kind == "play")
            error = room.play();
        else if (kind == "pause")
            error = room.pause();
        else if (kind == "next")
            error = room.next(change, immediate);
        else if (kind == "previous")
            error = room.previous();
        else if (kind == "playSong")
            error = room.playSong(action["songId"].str(), change, immediate);
        else if (kind == "moveSong")
            error = room.move(action["songId"].str(),
                              action.has("afterId") ? std::optional(action["afterId"].str()) : std::nullopt);
        else if (kind == "requeueSong")
            error = room.requeueSong(action["songId"].str(),
                                     action.has("afterId") ? std::optional(action["afterId"].str()) : std::nullopt);
        else if (kind == "removeSong")
            error = room.remove(action["songId"].str());
        else if (kind == "retryNotice")
            room.retryNotice(action["noticeId"].str());
        else if (kind == "dismissNotice")
            room.dismissNotice(action["noticeId"].str());
        else if (kind == "acceptSuggestion")
            error = room.acceptSuggestion(action["suggestionId"].str());
        else if (kind == "dismissSuggestion")
            room.dismissSuggestion(action["suggestionId"].str());
        else if (kind == "setSuggestions")
            room.setSuggestions(action["on"].boolean());
        else if (kind == "editTransition")
            error = room.editTransition(action["songId"].str());
        else if (kind == "cancelTransition")
            room.cancelTransition();
        else if (kind == "applyTransition")
            error = room.applyTransition(action["editorId"].str(), decodeTransitionType(action["transition"]["type"]),
                                         action["transition"]["beats"].number());
        else if (kind == "previewTransition")
            error = room.previewTransition(action["editorId"].str(), decodeTransitionType(action["transition"]["type"]),
                                           action["transition"]["beats"].number());
        else if (kind == "stopPreview")
            room.stopPreview();
        else if (kind == "setOrderWaits")
        {
            const bool on = action["on"].boolean();
            room.setOrderWaits(on);
            if (services.keepOrderWaits)
                services.keepOrderWaits(on);
        }
        else if (kind == "setShuffle")
            error = room.setShuffle(action["on"].boolean());
        else if (kind == "chooseMashup")
            room.chooseMashup();
        else if (kind == "makeMashup")
            error = room.makeMashup(action["voiceId"].str(), action["baseId"].str());
        else if (kind == "cancelMashup")
            room.cancelMashup();
        else
            throw std::logic_error("Missing room handler");
        if (error)
            throw Error{codeName(error->code), "action", error->message};
    }
    response.emplace("room", roomObject(services));
    return true;
}
const char *agentName(chat::Agent agent)
{
    switch (agent)
    {
    case chat::Agent::Claude:
        return "claude";
    case chat::Agent::Codex:
        return "codex";
    }
    throw std::logic_error("Unmapped agent");
}
const char *problemAction(chat::Problem::Action action)
{
    using Action = chat::Problem::Action;
    switch (action)
    {
    case Action::SendAgain:
        return "sendAgain";
    case Action::ApplyRest:
        return "applyRest";
    case Action::CheckAgents:
        return "checkAgents";
    case Action::SwitchAgent:
        return "switchAgent";
    case Action::ChooseModel:
        return "chooseModel";
    case Action::NewConversation:
        return "newConversation";
    }
    throw std::logic_error("Unmapped problem action");
}
const char *problemCode(chat::Problem::Code code)
{
    using Code = chat::Problem::Code;
    switch (code)
    {
    case Code::AgentNotInstalled:
        return "agent_not_installed";
    case Code::AgentNotReleased:
        return "agent_not_released";
    case Code::AgentOutdated:
        return "agent_outdated";
    case Code::AgentNotResponding:
        return "agent_not_responding";
    case Code::WindowsCmdUnsupported:
        return "windows_cmd_unsupported";
    case Code::WindowsShellMissing:
        return "windows_shell_missing";
    case Code::NotLoggedIn:
        return "not_logged_in";
    case Code::AccountFolderMissing:
        return "account_folder_missing";
    case Code::AccountBlocked:
        return "account_blocked";
    case Code::UsageLimitReached:
        return "usage_limit_reached";
    case Code::OutOfCredit:
        return "out_of_credit";
    case Code::NoConnection:
        return "no_connection";
    case Code::ServiceUnavailable:
        return "service_unavailable";
    case Code::ConversationTooLong:
        return "conversation_too_long";
    case Code::IsolationRejected:
        return "isolation_rejected";
    case Code::IsolationBlocked:
        return "isolation_blocked";
    case Code::BridgeCrashed:
        return "bridge_crashed";
    case Code::BridgeNotContained:
        return "bridge_not_contained";
    case Code::BridgeNotOpened:
        return "bridge_not_opened";
    case Code::BridgeMissing:
        return "bridge_missing";
    case Code::ModelRefused:
        return "model_refused";
    case Code::AgentError:
        return "agent_error";
    }
    throw std::logic_error("Unmapped cause of a problem");
}
const char *systemName(chat::System system)
{
    switch (system)
    {
    case chat::System::Windows:
        return "windows";
    case chat::System::Linux:
        return "linux";
    }
    throw std::logic_error("Unmapped operating system");
}
constexpr std::array<std::pair<const char *, chat::Effort>, 5> efforts{{
    {"low", chat::Effort::Low},
    {"medium", chat::Effort::Medium},
    {"high", chat::Effort::High},
    {"xhigh", chat::Effort::VeryHigh},
    {"max", chat::Effort::Max},
}};
const char *effortName(chat::Effort effort)
{
    for (const auto &[name, known] : efforts)
        if (known == effort)
            return name;
    throw std::logic_error("Unmapped effort");
}
chat::Effort effortOf(const std::string &name)
{
    for (const auto &[known, effort] : efforts)
        if (name == known)
            return effort;
    throw std::logic_error("Missing effort");
}
const char *turnState(chat::Turn::State state)
{
    using State = chat::Turn::State;
    switch (state)
    {
    case State::Working:
        return "working";
    case State::Proposed:
        return "proposed";
    case State::Done:
        return "done";
    case State::Undone:
        return "undone";
    case State::Stopped:
        return "stopped";
    case State::Declined:
        return "declined";
    case State::Expired:
        return "expired";
    case State::Conflict:
        return "conflict";
    case State::Failed:
        return "failed";
    }
    throw std::logic_error("Unmapped state of a request");
}
// The contract leaves out what is empty.
void addText(Object &object, const char *field, const std::string &text)
{
    if (!text.empty())
        object.emplace(field, text);
}
Json encodeWarning(const chat::Warning &warning)
{
    Object result{{"text", warning.text}};
    addText(result, "resetsAt", warning.resetsAt);
    return result;
}
Json encodeProblem(const chat::Problem &problem)
{
    Array actions;
    for (const auto action : problem.actions)
        actions.push_back(problemAction(action));
    Object result{{"text", problem.text}, {"actions", std::move(actions)}};
    if (problem.code)
        result.emplace("code", problemCode(*problem.code));
    addText(result, "hint", problem.hint);
    addText(result, "resetsAt", problem.resetsAt);
    return result;
}
Json encodePiece(const chat::Piece &piece)
{
    if (const auto *song = std::get_if<chat::SongMention>(&piece))
        return Object{{"kind", "song"}, {"id", song->id}, {"name", song->name}};
    if (const auto *change = std::get_if<chat::TransitionMention>(&piece))
        return Object{{"kind", "transition"}, {"fromId", change->from}, {"toId", change->to}, {"name", change->name}};
    return Object{{"kind", "text"}, {"text", std::get<chat::Words>(piece).text}};
}
chat::Piece decodePiece(const Json &piece)
{
    const auto &kind = piece["kind"].str();
    if (kind == "song")
        return chat::SongMention{piece["id"].str(), piece["name"].str()};
    if (kind == "transition")
        return chat::TransitionMention{piece["fromId"].str(), piece["toId"].str(), piece["name"].str()};
    if (kind == "text")
        return chat::Words{piece["text"].str()};
    throw std::logic_error("Missing part of a request to the AI");
}
Json encodeTurn(const chat::Turn &turn)
{
    Array request, changes;
    for (const auto &piece : turn.request)
        request.push_back(encodePiece(piece));
    for (const auto &change : turn.changes)
    {
        Object line{{"what", change.what}};
        addText(line, "before", change.before);
        addText(line, "after", change.after);
        changes.push_back(std::move(line));
    }
    Object result{{"id", turn.id},
                  {"request", std::move(request)},
                  {"state", turnState(turn.state)},
                  {"answer", turn.answer},
                  {"changes", std::move(changes)}};
    if (turn.automatic)
        result.emplace("automatic", true);
    addText(result, "activity", turn.activity);
    addText(result, "proposalId", turn.proposal);
    // Each of these belongs to one state, even if the chat did not clean it.
    using State = chat::Turn::State;
    if (turn.state == State::Proposed && turn.timeLeft)
        result.emplace("timeLeft", *turn.timeLeft);
    if (turn.state == State::Expired)
        result.emplace("movedOn", turn.movedOn);
    if (turn.state == State::Conflict && !turn.started.empty())
    {
        Array started;
        for (const auto &song : turn.started)
            started.push_back(Object{{"id", song.id}, {"name", song.name}});
        result.emplace("started", std::move(started));
    }
    addText(result, "question", turn.question);
    addText(result, "heard", turn.heard);
    if (turn.retrying)
        result.emplace("retrying", encodeWarning(*turn.retrying));
    if (turn.undoBlocked)
        result.emplace("undoBlocked", *turn.undoBlocked);
    if (turn.problem)
        result.emplace("problem", encodeProblem(*turn.problem));
    return result;
}
Json encodeModel(const chat::Model &model)
{
    Array names;
    for (const auto effort : model.efforts)
        names.push_back(effortName(effort));
    return Object{{"id", model.id},
                  {"name", model.name},
                  {"efforts", std::move(names)},
                  {"isDefault", model.isDefault},
                  {"isOld", model.isOld}};
}
const char *accountStateName(chat::AccountState state)
{
    using State = chat::AccountState;
    switch (state)
    {
    case State::Checking:
        return "checking";
    case State::Connected:
        return "connected";
    case State::NotLoggedIn:
        return "not_logged_in";
    case State::AgentMissing:
        return "agent_missing";
    case State::FolderMissing:
        return "folder_missing";
    case State::Error:
        return "error";
    }
    throw std::logic_error("Unmapped account state");
}
Json encodeAccount(const chat::AccountStatus &account)
{
    Object result{{"id", account.id},
                  {"agent", agentName(account.agent)},
                  {"name", account.name},
                  {"color", account.color},
                  {"enabled", account.enabled},
                  {"isDefault", account.isDefault},
                  {"state", accountStateName(account.state)}};
    addText(result, "folder", account.folder);
    if (account.problem)
        result.emplace("problem", encodeProblem(*account.problem));
    if (!account.models.empty())
    {
        Array models;
        for (const auto &model : account.models)
            models.push_back(encodeModel(model));
        result.emplace("models", std::move(models));
    }
    if (account.model)
        result.emplace("model", Object{{"id", account.model->id}, {"name", account.model->name}});
    if (account.effort)
        result.emplace("effort", effortName(*account.effort));
    if (account.modelProblem)
        result.emplace("modelProblem", encodeProblem(*account.modelProblem));
    if (account.quotaExhausted)
        result.emplace("quotaExhausted", true);
    addText(result, "quotaResetsAt", account.quotaResetsAt);
    return result;
}
Json encodeAgent(const chat::AgentStatus &status)
{
    Object agent{{"agent", agentName(status.agent)}, {"ready", status.ready}};
    if (status.problem)
        agent.emplace("problem", encodeProblem(*status.problem));
    if (!status.models.empty())
    {
        Array models;
        for (const auto &model : status.models)
            models.push_back(encodeModel(model));
        agent.emplace("models", std::move(models));
    }
    if (status.model)
        agent.emplace("model", Object{{"id", status.model->id}, {"name", status.model->name}});
    if (status.effort)
        agent.emplace("effort", effortName(*status.effort));
    if (status.modelProblem)
        agent.emplace("modelProblem", encodeProblem(*status.modelProblem));
    return agent;
}
Json encodeLayout(const ChatLayout &layout)
{
    Object result{{"place", layout.beside ? "side" : "bottom"}};
    if (layout.height)
        result.emplace("height", *layout.height);
    if (layout.width)
        result.emplace("width", *layout.width);
    return result;
}
ChatLayout decodeLayout(const Json &layout)
{
    const auto size = [&](const char *name) {
        return layout.has(name) ? std::optional(static_cast<int>(layout[name].number())) : std::nullopt;
    };
    return {.beside = layout["place"].str() == "side", .height = size("height"), .width = size("width")};
}
Json chatObject(const BridgeServices &services)
{
    const auto &[state, revision] = services.chatSent;
    Array agents, turns;
    for (const auto &status : state.agents)
        agents.push_back(encodeAgent(status));
    for (const auto &turn : state.turns)
        turns.push_back(encodeTurn(turn));
    Object result{{"revision", revision},
                  {"agents", std::move(agents)},
                  {"askFirst", state.askFirst},
                  {"turns", std::move(turns)}};
    const auto &mode = state.autoMode;
    if (mode.on || mode.problem)
    {
        Object automatic{{"on", mode.on}};
        if (mode.waiting)
            automatic.emplace("waiting", *mode.waiting);
        if (mode.problem)
            automatic.emplace("problem", encodeProblem(*mode.problem));
        result.emplace("autoMode", std::move(automatic));
    }
    if (state.system)
        result.emplace("system", systemName(*state.system));
    if (state.agent)
        result.emplace("agent", agentName(*state.agent));
    if (!state.accounts.empty())
    {
        Array accounts;
        for (const auto &account : state.accounts)
            accounts.push_back(encodeAccount(account));
        result.emplace("accounts", std::move(accounts));
    }
    if (state.activeAccountId)
        result.emplace("activeAccountId", *state.activeAccountId);
    if (state.blocked)
        result.emplace("blocked", *state.blocked);
    if (state.warning)
        result.emplace("warning", encodeWarning(*state.warning));
    if (state.failed)
        result.emplace("failed", *state.failed);
    if (services.chatLayout)
        result.emplace("layout", encodeLayout(services.chatLayout()));
    return result;
}
// Keeps the state that is about to leave, with a new number if it changed. Returns whether it did.
bool keepChat(BridgeServices &services, chat::State now)
{
    // Shared by all sessions, as in roomObject.
    static std::uint64_t revisions = 0;
    auto &[sent, revision] = services.chatSent;
    if (revision != 0 && now == sent)
        return false;
    sent = std::move(now);
    revision = ++revisions;
    return true;
}
// What the AI wrote in the last request since the state that left, when that is all that changed.
std::optional<std::string> newText(const chat::State &sent, const chat::State &now)
{
    if (sent.turns.empty() || now.turns.size() != sent.turns.size())
        return std::nullopt;
    const auto &before = sent.turns.back().answer;
    const auto &after = now.turns.back().answer;
    if (after.size() <= before.size() || !after.starts_with(before))
        return std::nullopt;
    auto same = now;
    same.turns.back().answer = before;
    return same == sent ? std::optional(after.substr(before.size())) : std::nullopt;
}
std::optional<CommandError> actOnChat(chat::Control &chat, const Json &action)
{
    const auto &kind = action["kind"].str();
    const auto agent = [&] { return action["agent"].str() == "claude" ? chat::Agent::Claude : chat::Agent::Codex; };
    if (kind == "chooseAgent")
        return chat.chooseAgent(agent());
    if (kind == "addAccount")
        return chat.addAccount(agent(), action["name"].str(), action["color"].str(), action["folder"].str(),
                               !action.has("enabled") || action["enabled"].boolean());
    if (kind == "updateAccount")
    {
        chat::Control::AccountUpdate update;
        if (action.has("name"))
            update.name = action["name"].str();
        if (action.has("color"))
            update.color = action["color"].str();
        if (action.has("folder"))
            update.folder = action["folder"].str();
        if (action.has("enabled"))
            update.enabled = action["enabled"].boolean();
        return chat.updateAccount(action["id"].str(), update);
    }
    if (kind == "removeAccount")
        return chat.removeAccount(action["id"].str());
    if (kind == "chooseAccount")
        return chat.chooseAccount(action["id"].str(),
                                  action.has("resumeAutoMode") && action["resumeAutoMode"].boolean());
    if (kind == "chooseModel")
        return chat.chooseModel(agent(), action.has("model") ? std::optional(action["model"].str()) : std::nullopt,
                                action.has("effort") ? std::optional(effortOf(action["effort"].str())) : std::nullopt);
    if (kind == "setAutoMode")
        return chat.setAutoMode(action["on"].boolean());
    if (kind == "send")
    {
        std::vector<chat::Piece> request;
        for (const auto &piece : action["request"].array())
            request.push_back(decodePiece(piece));
        return chat.send(request);
    }
    if (kind == "sendAgain")
        return chat.sendAgain(action["turnId"].str());
    if (kind == "applyRest")
        return chat.applyRest(action["turnId"].str());
    if (kind == "stop")
        return chat.stop(action["turnId"].str());
    if (kind == "accept")
        return chat.accept(action["proposalId"].str());
    if (kind == "decline")
        return chat.decline(action["turnId"].str());
    if (kind == "undo")
        return chat.undo(action["turnId"].str());
    if (kind == "checkAgents")
        chat.checkAgents();
    else if (kind == "setAskFirst")
        chat.setAskFirst(action["on"].boolean());
    else if (kind == "newConversation")
        chat.newConversation();
    else
        throw std::logic_error("Missing chat handler");
    return std::nullopt;
}
// Returns false when the request is not about the chat.
bool dispatchChat(BridgeServices &services, const Json &request, Object &response)
{
    const auto &op = request["op"].str();
    if (op != "readChat" && op != "chat")
        return false;
    if (services.chat == nullptr)
        throw unavailable(noChat);
    if (op == "chat")
    {
        if (services.chat->state().failed)
            throw unavailable(noChat);
        const auto &action = request["action"];
        if (action["kind"].str() == "setLayout")
        {
            if (!services.keepChatLayout)
                throw unavailable(noChat);
            services.keepChatLayout(decodeLayout(action["layout"]));
        }
        else if (const auto error = actOnChat(*services.chat, action))
            throw Error{codeName(error->code), "action", error->message};
    }
    keepChat(services, services.chat->state());
    response.emplace("chat", chatObject(services));
    return true;
}
Json parseRequest(std::string_view text)
{
    if (text.size() > 1024 * 1024)
        throw Error{"TooLarge", "$", "Request exceeds 1 MiB"};
    auto request = parse(text);
    validate(request, definitions()["Request"]);
    return request;
}
std::string failure(const CommandBus &bus, const Error &e)
{
    auto response = state(bus);
    response.emplace("ok", false);
    response.emplace("error", encodeError(e.code, e.path, e.message));
    return encode(std::move(response));
}
// Returns false when the request is not about the model that separates songs.
bool readStemModel(const BridgeServices &services, const Json &request, Object &response)
{
    if (request["op"].str() != "readStemModel")
        return false;
    if (!services.stemModel)
        throw Error{"Unavailable", "op", "Songs cannot be separated here"};
    const auto model = services.stemModel();
    using enum StemModelStatus::State;
    Object result{{"state", model.state == Ready         ? "ready"
                            : model.state == Downloading ? "downloading"
                                                         : "missing"},
                  {"accepted", model.accepted},
                  {"downloadBytes", model.downloadBytes}};
    if (model.state == Downloading)
        result.emplace("jobId", model.jobId);
    response.emplace("stemModel", std::move(result));
    return true;
}
std::string respond(CommandBus &bus, const Json &request, BridgeServices &services)
{
    Object fields;
    if (!dispatchJob(services.jobs, request, fields) && !dispatchTransport(services.transport, request, fields) &&
        !dispatchAnalysis(bus, services.analyses, request, fields) && !dispatchRoom(services, request, fields) &&
        !dispatchChat(services, request, fields) && !dismissMissing(services, request, fields) &&
        !readStemModel(services, request, fields))
    {
        auto result = dispatch(bus, request, services.reviewHistory);
        if (services.jobs != nullptr && !bus.hasActiveTransaction())
            services.jobs->transactionClosed();
        if (result.error)
            throw Error{codeName(result.error->code), errorPath(request, *result.error), result.error->message};
    }
    auto response = state(bus);
    response.merge(fields);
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
// What the page hears when the person chose nothing.
std::string cancelled(const CommandBus &bus)
{
    auto response = state(bus);
    response.emplace("cancelled", true);
    response.emplace("ok", true);
    return encode(std::move(response));
}
void openPicker(CommandBus &bus, BridgeServices &services, const std::function<void(std::string)> &reply)
{
    if (!services.chooseMediaFile)
        throw Error{"Unavailable", "op", "There is no file picker here"};
    auto &picker = *services.picker;
    // A second dialog would compete with the first for the window.
    if (picker.file)
        throw Error{"Unavailable", "op", "The file picker is already open"};
    const auto pending = picker.file = std::make_shared<BridgeServices::Reply>(reply);
    const std::weak_ptr<BridgeServices::PickerState> weak = services.picker;
    try
    {
        services.chooseMediaFile([weak, pending, &bus](std::optional<std::string> path) {
            // Once the services are gone, the bus may be gone too.
            const auto live = weak.lock();
            if (!live || live->file != pending)
                return;
            live->file = nullptr;
            if (!path)
                return (*pending)(cancelled(bus));
            auto response = state(bus);
            response.emplace("path", std::move(*path));
            response.emplace("ok", true);
            (*pending)(encode(std::move(response)));
        });
    }
    catch (const std::exception &e)
    {
        const auto live = weak.lock();
        if (!live || live->file != pending)
            return;
        live->file = nullptr;
        throw Error{codeName(ErrorCode::InternalError), "op", e.what()};
    }
}
std::optional<BridgeServices::SongSource> songSource(const Json &request)
{
    if (request["op"].str() != "room")
        return std::nullopt;
    const auto &kind = request["action"]["kind"].str();
    using Source = BridgeServices::SongSource;
    return kind == "addSongs"     ? std::optional(Source::Files)
           : kind == "addFolder"  ? std::optional(Source::Folder)
           : kind == "addDragged" ? std::optional(Source::Drag)
                                  : std::nullopt;
}
// What the page hears after the person chooses. Without paths, they gave up.
std::string songsChosen(CommandBus &bus, BridgeServices &services, const std::optional<std::vector<std::string>> &paths)
{
    try
    {
        auto response = state(bus);
        if (!paths)
            response.emplace("cancelled", true);
        else if (services.room == nullptr)
            throw unavailable(noRoom);
        else if (paths->empty())
            throw Error{codeName(ErrorCode::NotFound), "action",
                        "Não encontramos nenhuma música no que você escolheu."};
        else
        {
            services.room->add(*paths);
            // Each song was an edit.
            response = state(bus);
            response.emplace("room", roomObject(services));
        }
        response.emplace("ok", true);
        return encode(std::move(response));
    }
    catch (const Error &e)
    {
        return failure(bus, e);
    }
    catch (const std::exception &)
    {
        // The person sees this message, so what the system said does not go in it.
        return failure(bus, {codeName(ErrorCode::InternalError), "action", "Algo deu errado. Tente de novo."});
    }
}
void chooseSongs(CommandBus &bus, BridgeServices &services, BridgeServices::SongSource source,
                 std::function<void(std::string)> reply)
{
    if (services.room == nullptr)
        throw unavailable(noRoom);
    if (!services.chooseSongs)
        throw unavailable(noSongChooser);
    // Each request keeps its own answer, because others may wait at the same time. Empty once it was given.
    const auto pending = std::make_shared<BridgeServices::Reply>(std::move(reply));
    std::erase_if(services.picker->songs, [](const auto &other) { return other.expired(); });
    services.picker->songs.push_back(pending);
    const std::weak_ptr<BridgeServices::PickerState> session = services.picker;
    const auto finish = [&bus, &services, session, pending](const std::optional<std::vector<std::string>> &paths) {
        // Once the session is gone, the bus and the services may be gone too.
        if (!session.expired() && *pending)
            std::exchange(*pending, nullptr)(songsChosen(bus, services, paths));
    };
    try
    {
        services.chooseSongs(source, finish);
    }
    catch (const std::exception &)
    {
        // The person sees this message, so what the system said does not go in it.
        if (!session.expired() && std::exchange(*pending, nullptr))
            throw Error{codeName(ErrorCode::InternalError), "action", noSongChooser};
    }
}
// Returns false when the request is not this one. For Version, how the opening ended is in the answer to openProject;
// for Recovery, this request carries the outcome (including any failure message).
bool answerOffer(CommandBus &bus, BridgeServices &services, const Json &request,
                 const std::function<void(std::string)> &reply)
{
    if (request["op"].str() != "answerProjectOffer")
        return false;
    if (services.project == nullptr)
        throw unavailable(noOpening);
    services.picker->bus = &bus;
    using Version = ProjectControl::Version;
    const auto &answer = request["answer"].str();
    const auto choice = answer == "copy"      ? Version::Copy
                        : answer == "saved"   ? Version::Saved
                        : answer == "cancel"  ? Version::Cancel
                        : answer == "recover" ? Version::Recover
                        : answer == "delete"  ? Version::Delete
                                              : Version::Later;
    const auto session = std::weak_ptr(services.picker);
    const auto done = [&services, session, reply](const ProjectControl::Saved &saved) {
        if (session.expired())
            return;
        using Outcome = ProjectControl::Saved::Outcome;
        // With the music stopped, the other project may already be there and the previous `bus` gone.
        auto &current = *services.picker->bus;
        if (saved.outcome == Outcome::Failed)
            return reply(failure(current, Error{"OpenFailed", "op", saved.message}));
        auto response = state(current);
        if (saved.outcome == Outcome::GaveUp)
            response.emplace("cancelled", true);
        else if (services.room != nullptr)
            response.emplace("room", roomObject(services));
        response.emplace("ok", true);
        reply(encode(std::move(response)));
    };
    const bool answered = services.project->answerOffer(request["id"].str(), choice, done);
    if (!answered)
    {
        auto response = state(*services.picker->bus);
        response.emplace("cancelled", true);
        response.emplace("ok", true);
        reply(encode(std::move(response)));
    }
    return true;
}
// Returns false when the request is not about the project as something that the person keeps.
bool saveProject(CommandBus &bus, BridgeServices &services, const Json &request,
                 const std::function<void(std::string)> &reply)
{
    const auto &op = request["op"].str();
    const bool changes = op == "newProject" || op == "openProject";
    if (!changes && op != "saveProject" && op != "saveProjectAs" && op != "answerSaveQuestion")
        return false;
    if (services.project == nullptr)
        throw unavailable(noProject);
    services.picker->bus = &bus;
    const std::weak_ptr<BridgeServices::PickerState> session = services.picker;
    auto done = [&services, session, reply, changes](const ProjectControl::Saved &saved) {
        // Once the session is gone, the bus and the services may be gone too.
        const auto live = session.lock();
        if (!live)
            return;
        // Another project may have taken the place of the one that was open when the page asked.
        const auto &bus = *live->bus;
        using Outcome = ProjectControl::Saved::Outcome;
        if (saved.outcome == Outcome::Failed)
            return reply(failure(bus, {changes ? "OpenFailed" : "SaveFailed", "op", saved.message}));
        auto response = state(bus);
        if (saved.outcome == Outcome::GaveUp)
            response.emplace("cancelled", true);
        else if (services.room != nullptr)
            response.emplace("room", roomObject(services));
        response.emplace("ok", true);
        reply(encode(std::move(response)));
    };
    using Choice = ProjectControl::Choice;
    if (op == "saveProject")
        services.project->save(std::move(done));
    else if (op == "saveProjectAs")
        services.project->saveAs(std::move(done));
    else if (op == "newProject")
        services.project->newProject(std::move(done));
    else if (op == "openProject")
        services.project->openProject(std::move(done));
    else
    {
        const auto &answer = request["answer"].str();
        services.project->answerQuestion(answer == "save"      ? Choice::Save
                                         : answer == "discard" ? Choice::Discard
                                                               : Choice::Cancel,
                                         std::move(done));
    }
    return true;
}
} // namespace
void projectReplaced(CommandBus &bus, BridgeServices &services)
{
    auto &picker = *services.picker;
    picker.bus = &bus;
    auto waiting = std::exchange(picker.songs, {});
    waiting.push_back(std::exchange(picker.file, nullptr));
    for (const auto &weak : waiting)
        if (const auto pending = weak.lock(); pending && *pending)
            std::exchange(*pending, nullptr)(cancelled(bus));
}
std::string handleRequest(CommandBus &bus, std::string_view text, JobManager *jobs)
{
    BridgeServices services;
    services.jobs = jobs;
    std::string answer;
    handleRequest(bus, text, services, [&](std::string value) { answer = std::move(value); });
    return answer;
}
void handleRequest(CommandBus &bus, std::string_view text, BridgeServices &services,
                   std::function<void(std::string)> reply)
{
    std::string answer;
    try
    {
        const auto request = parseRequest(text);
        if (request["op"].str() == "chooseMediaFile")
        {
            openPicker(bus, services, reply);
            return;
        }
        if (answerOffer(bus, services, request, reply) || saveProject(bus, services, request, reply))
            return;
        if (const auto source = songSource(request))
        {
            chooseSongs(bus, services, *source, reply);
            return;
        }
        answer = respond(bus, request, services);
    }
    catch (const wire::Error &e)
    {
        answer = failure(bus, e);
    }
    reply(std::move(answer));
}
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event, std::string_view projectId)
{
    // Beyond this, the event could be longer than the whole project.
    constexpr std::size_t maxObjects = 500;
    auto change = state(bus);
    change.emplace("projectId", projectId.empty() ? bus.snapshot().id : std::string(projectId));
    change.emplace("affectedIds", wire::Array(event.affectedIds.begin(), event.affectedIds.end()));
    if (const auto changes = event.revision == bus.revision() ? bus.changes(maxObjects) : std::nullopt)
    {
        try
        {
            auto encoded = wire::changes(*changes);
            wire::validate(encoded, wire::definitions()["ProjectChanges"], "changes");
            change.emplace("changes", std::move(encoded));
        }
        catch (const wire::Error &)
        {
            // Without `changes`, the interface reads the project, and that request reports the error.
        }
    }
    return wire::encode(std::move(change));
}
wire::Json encodeAnalysis(const Id &mediaId, const SongAnalyses::Status &status)
{
    Object analysis{{"mediaId", mediaId}, {"state", analysisState(status.state)}};
    if (status.jobId)
        analysis.emplace("jobId", *status.jobId);
    if (status.error)
        analysis.emplace("error", encodeError(codeName(status.error->code), status.error->path, status.error->message));
    if (status.summary)
        analysis.emplace("summary", encodeSummary(*status.summary));
    if (status.detail)
        analysis.emplace("detail", encodeDetail(*status.detail));
    return analysis;
}
std::string encodeJob(const JobStatus &status)
{
    return wire::encode(jobObject(status));
}
std::string encodeRoom(BridgeServices &services)
{
    return wire::encode(roomObject(services));
}
std::string encodeRoomReading(BridgeServices &services)
{
    const auto &sent = services.roomSent.state;
    const auto song = std::ranges::find(sent.queue, true, &room::QueuedSong::reading);
    const auto progress = readingProgress(services);
    if (song == sent.queue.end() || !progress)
        return {};
    return wire::encode(
        Object{{"revision", services.roomSent.revision}, {"songId", song->song.id}, {"progress", *progress}});
}
std::string encodeRoomPreview(BridgeServices &services)
{
    if (services.room == nullptr || !services.roomSent.state.editor || !services.roomSent.state.editor->preview ||
        services.roomSent.state.editor->preview->state != room::TransitionEditor::Preview::State::Playing)
        return {};
    const auto elapsed = services.room->previewElapsedSeconds();
    if (!elapsed)
        return {};
    return wire::encode(
        Object{{"revision", services.roomSent.revision}, {"elapsedSeconds", std::round(*elapsed * 100) / 100}});
}
std::optional<PageEvent> encodeChat(BridgeServices &services)
{
    auto now = services.chat->state();
    const auto text = newText(services.chatSent.state, now);
    if (!keepChat(services, std::move(now)))
        return std::nullopt;
    const auto &[sent, revision] = services.chatSent;
    if (!text)
        return PageEvent{"chatChanged", wire::encode(chatObject(services))};
    return PageEvent{"chatText",
                     wire::encode(Object{{"revision", revision}, {"turnId", sent.turns.back().id}, {"text", *text}})};
}
} // namespace deejai
