#include "Snapshot.h"
#include "Json.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>
namespace deejai::wire
{
namespace
{
constexpr double kMaxSafeJsonInt = 9007199254740991.0;
constexpr std::pair<TransitionType, const char *> kTransitionTypes[] = {
    {TransitionType::Cut, "cut"},
    {TransitionType::Fade, "fade"},
    {TransitionType::Crossfade, "crossfade"},
    {TransitionType::BassSwap, "bassSwap"},
};

int checkedInt(const Json &value, const std::string &path)
{
    const double n = value.number();
    if (!std::isfinite(n) || value.fractional || n < static_cast<double>(std::numeric_limits<int>::min()) ||
        n > static_cast<double>(std::numeric_limits<int>::max()))
        throw Error{"OutOfRange", path, "Integer outside 32-bit signed range"};
    return static_cast<int>(n);
}

std::int64_t checkedSafeInt64(const Json &value, const std::string &path)
{
    const double n = value.number();
    if (!std::isfinite(n) || value.fractional || n < -kMaxSafeJsonInt || n > kMaxSafeJsonInt)
        throw Error{"OutOfRange", path, "Integer outside safe JSON range"};
    return static_cast<std::int64_t>(n);
}

Effect decodeEffect(const Json &v)
{
    Effect fx;
    fx.id = v["id"].str();
    fx.type = v["type"].str();
    for (const auto &[name, val] : v["params"].object())
        fx.params.emplace(name, val.number());
    return fx;
}

std::vector<Effect> decodeEffects(const Json &v)
{
    std::vector<Effect> out;
    out.reserve(v.array().size());
    for (const auto &item : v.array())
        out.push_back(decodeEffect(item));
    return out;
}

// Optional in the file. A missing field means the channel has no curves.
std::vector<AutomationCurve> decodeAutomation(const Json &channel)
{
    std::vector<AutomationCurve> out;
    if (!channel.has("automation"))
        return out;
    for (const auto &v : channel["automation"].array())
    {
        AutomationCurve curve{v["param"].str(), {}};
        curve.points.reserve(v["points"].array().size());
        for (const auto &point : v["points"].array())
            curve.points.push_back({point.array()[0].number(), point.array()[1].number()});
        out.push_back(std::move(curve));
    }
    return out;
}

MashupExcerpt decodeExcerpt(const Json &v, const std::string &path)
{
    return {v["mediaId"].str(), checkedSafeInt64(v["startSample"], path + ".startSample"),
            checkedSafeInt64(v["endSample"], path + ".endSample")};
}

// Optional in the file. A missing field means that the media is not a mashup, or that it was made without a recipe.
std::optional<MashupRecipe> decodeMashup(const Json &media, const std::string &path)
{
    if (!media.has("mashup"))
        return std::nullopt;
    const auto &v = media["mashup"];
    return MashupRecipe{decodeExcerpt(v["voice"], path + ".mashup.voice"),
                        decodeExcerpt(v["base"], path + ".mashup.base"),
                        v["voiceSpeed"].number(),
                        checkedInt(v["voiceSemitones"], path + ".mashup.voiceSemitones"),
                        v["voiceVolumeDb"].number(),
                        v["baseVolumeDb"].number(),
                        v["bridge"].boolean()};
}

Mixer decodeMixer(const Json &v)
{
    Mixer m;
    m.volumeDb = v["volumeDb"].number();
    m.pan = v["pan"].number();
    m.mute = v["mute"].boolean();
    m.solo = v["solo"].boolean();
    m.output = v["output"].str();
    return m;
}

Clip decodeClip(const Json &v, const std::string &path)
{
    Clip c;
    c.id = v["id"].str();
    c.mediaId = v["mediaId"].str();
    c.startBeat = v["startBeat"].number();
    c.lengthSamples = checkedSafeInt64(v["lengthSamples"], path + ".lengthSamples");
    c.sourceOffsetSamples = checkedSafeInt64(v["sourceOffsetSamples"], path + ".sourceOffsetSamples");
    c.fadeInBeats = v["fadeInBeats"].number();
    c.fadeOutBeats = v["fadeOutBeats"].number();
    // Optional in the file. A missing field means the original speed.
    if (v.has("stretch"))
        c.speed = v["stretch"]["speed"].number();
    if (v.has("pitchSemitones"))
        c.pitchSemitones = checkedInt(v["pitchSemitones"], path + ".pitchSemitones");
    if (v.has("stemLevels"))
    {
        for (const auto &[stem, list] : v["stemLevels"].object())
        {
            if (list.array().empty())
                continue;
            const std::string sp = path + ".stemLevels." + stem;
            auto &dest = c.stemLevels[stem];
            dest.reserve(list.array().size());
            for (std::size_t i = 0; i < list.array().size(); ++i)
            {
                const auto &point = list.array()[i];
                dest.push_back(
                    {checkedSafeInt64(point["sample"], sp + "[" + std::to_string(i) + "].sample"),
                     point["db"].number()});
            }
        }
    }
    return c;
}

Object item(const MashupExcerpt &e)
{
    return {{"mediaId", e.mediaId}, {"startSample", e.startSample}, {"endSample", e.endSample}};
}
Object item(const MediaItem &m)
{
    Object media{{"id", m.id},       {"path", m.path},    {"hash", m.hash}, {"durationSamples", m.durationSamples},
                 {"title", m.title}, {"artist", m.artist}};
    if (const auto &recipe = m.mashup)
        media.emplace("mashup", Object{{"voice", item(recipe->voice)},
                                       {"base", item(recipe->base)},
                                       {"voiceSpeed", recipe->voiceSpeed},
                                       {"voiceSemitones", recipe->voiceSemitones},
                                       {"voiceVolumeDb", recipe->voiceVolumeDb},
                                       {"baseVolumeDb", recipe->baseVolumeDb},
                                       {"bridge", recipe->bridge}});
    return media;
}
Object item(const Clip &c)
{
    Object clip{{"id", c.id},
                {"mediaId", c.mediaId},
                {"startBeat", c.startBeat},
                {"lengthSamples", c.lengthSamples},
                {"sourceOffsetSamples", c.sourceOffsetSamples},
                {"fadeInBeats", c.fadeInBeats},
                {"fadeOutBeats", c.fadeOutBeats}};
    if (c.speed != 1.0)
        clip.emplace("stretch", Object{{"speed", c.speed}});
    if (c.pitchSemitones != 0)
        clip.emplace("pitchSemitones", c.pitchSemitones);
    if (!c.stemLevels.empty())
    {
        Object levels;
        for (const auto &[stem, points] : c.stemLevels)
        {
            if (points.empty())
                continue;
            Array list;
            list.reserve(points.size());
            for (const auto &point : points)
                list.emplace_back(Object{{"sample", point.sample}, {"db", point.db}});
            levels.emplace(stem, std::move(list));
        }
        if (!levels.empty())
            clip.emplace("stemLevels", std::move(levels));
    }
    return clip;
}
Object item(const Effect &e)
{
    Object params;
    for (auto &[name, value] : e.params)
        params.emplace(name, value);
    return {{"id", e.id}, {"type", e.type}, {"params", std::move(params)}};
}
Object item(const AutomationCurve &c)
{
    Array points;
    points.reserve(c.points.size());
    for (auto &point : c.points)
        points.emplace_back(Array{point.beat, point.value});
    // An initializer list would copy every point.
    Object curve{{"param", c.param}};
    curve.emplace("points", std::move(points));
    return curve;
}
Object item(const Transition &t)
{
    return {{"id", t.id},
            {"type", transitionTypeName(t.type)},
            {"fromClipId", t.fromClipId},
            {"toClipId", t.toClipId},
            {"lengthBeats", t.lengthBeats}};
}
Object item(const QueueEntry &q)
{
    Object entry{{"id", q.id}, {"fileName", q.fileName}, {"fixed", q.fixed}};
    if (q.mediaId)
        entry.emplace("mediaId", *q.mediaId);
    if (q.clipId)
        entry.emplace("clipId", *q.clipId);
    if (const auto &choice = q.chosenTransition)
        entry.emplace("chosenTransition", Object{{"type", transitionTypeName(choice->type)},
                                                 {"beats", choice->beats},
                                                 {"previousEntryId", choice->previousEntryId}});
    if (q.replacesEntryId)
        entry.emplace("replacesEntryId", *q.replacesEntryId);
    return entry;
}
Object item(const Tempo &t)
{
    return {{"bpm", t.bpm}, {"timeSignature", Array{t.timeSignature.numerator, t.timeSignature.denominator}}};
}
template <class T> Array items(const std::vector<T> &values);
template <class T> Object head(const T &t)
{
    auto &m = t.mixer;
    Object mixer{{"volumeDb", m.volumeDb}, {"pan", m.pan}, {"mute", m.mute}, {"solo", m.solo}, {"output", m.output}};
    return {{"id", t.id}, {"name", t.name}, {"mixer", std::move(mixer)}};
}
Object item(const ChannelHead &c)
{
    return head(c);
}
template <class T> Object channel(const T &t)
{
    auto o = head(t);
    o.emplace("effects", items(t.effects));
    return o;
}
Object item(const Track &t)
{
    auto o = channel(t);
    o.emplace("clips", items(t.clips));
    if (!t.automation.empty())
        o.emplace("automation", items(t.automation));
    return o;
}
Object item(const Bus &b)
{
    return channel(b);
}
template <class T> Array items(const std::vector<T> &values)
{
    Array a;
    a.reserve(values.size());
    for (auto &v : values)
        a.emplace_back(item(v));
    return a;
}
template <class T> Array placed(const std::vector<Placed<T>> &values, const char *ownerKey = nullptr)
{
    Array a;
    a.reserve(values.size());
    for (auto &v : values)
    {
        Object entry{{"index", v.index}, {"item", item(v.item)}};
        if (ownerKey != nullptr)
            entry.emplace(ownerKey, v.ownerId);
        a.emplace_back(std::move(entry));
    }
    return a;
}
} // namespace
Json snapshot(const ProjectSnapshot &p)
{
    Object master{{"volumeDb", p.master.volumeDb}, {"effects", items(p.master.effects)}};
    if (!p.master.automation.empty())
        master.emplace("automation", items(p.master.automation));
    Object project{{"formatVersion", p.formatVersion},
                   {"id", p.id},
                   {"name", p.name},
                   {"sampleRate", p.sampleRate},
                   {"tempo", item(p.tempo)},
                   {"media", items(p.media)},
                   {"tracks", items(p.tracks)},
                   {"buses", items(p.buses)},
                   {"master", std::move(master)}};
    if (!p.transitions.empty())
        project.emplace("transitions", items(p.transitions));
    if (p.queueShuffle)
        project.emplace("queueShuffle", true);
    if (!p.queue.empty())
        project.emplace("queue", items(p.queue));
    return project;
}

const char *transitionTypeName(TransitionType type)
{
    const auto found = std::ranges::find(kTransitionTypes, type, &std::pair<TransitionType, const char *>::first);
    if (found == std::end(kTransitionTypes))
        throw std::logic_error("Unmapped transition type");
    return found->second;
}

TransitionType decodeTransitionType(const Json &value)
{
    for (const auto &[type, name] : kTransitionTypes)
        if (value.str() == name)
            return type;
    throw std::logic_error("Unmapped transition type");
}

std::optional<Id> optionalId(const Json &object, const char *field)
{
    return object.has(field) ? std::optional(object[field].str()) : std::nullopt;
}

std::optional<ChosenTransition> decodeChosenTransition(const Json &object)
{
    if (!object.has("chosenTransition"))
        return std::nullopt;
    const auto &choice = object["chosenTransition"];
    return ChosenTransition{decodeTransitionType(choice["type"]), choice["beats"].number(),
                            choice["previousEntryId"].str()};
}

Json changes(const ProjectChanges &c)
{
    Array curves;
    curves.reserve(c.curves.size());
    for (auto &changed : c.curves)
    {
        auto curve = item(changed.curve);
        curve.emplace("targetId", changed.ownerId);
        curves.emplace_back(std::move(curve));
    }
    Object o{{"removed", Array(c.removed.begin(), c.removed.end())},
             {"media", placed(c.media)},
             {"tracks", placed(c.tracks)},
             {"buses", placed(c.buses)},
             {"effects", placed(c.effects, "targetId")},
             {"clips", placed(c.clips, "trackId")},
             {"curves", std::move(curves)},
             {"transitions", placed(c.transitions)},
             {"queue", placed(c.queue)}};
    if (c.queueShuffle)
        o.emplace("queueShuffle", *c.queueShuffle);
    if (c.tempo)
        o.emplace("tempo", item(*c.tempo));
    if (c.masterVolumeDb)
        o.emplace("masterVolumeDb", *c.masterVolumeDb);
    return o;
}

ProjectSnapshot decodeSnapshot(const Json &value)
{
    ProjectSnapshot p;
    p.formatVersion = checkedInt(value["formatVersion"], "formatVersion");
    p.id = value["id"].str();
    p.name = value["name"].str();
    p.sampleRate = checkedInt(value["sampleRate"], "sampleRate");

    const auto &tempo = value["tempo"];
    p.tempo.bpm = tempo["bpm"].number();
    const auto &sig = tempo["timeSignature"].array();
    p.tempo.timeSignature.numerator = checkedInt(sig[0], "tempo.timeSignature[0]");
    p.tempo.timeSignature.denominator = checkedInt(sig[1], "tempo.timeSignature[1]");

    const auto &mediaArr = value["media"].array();
    p.media.reserve(mediaArr.size());
    for (std::size_t i = 0; i < mediaArr.size(); ++i)
    {
        const auto &m = mediaArr[i];
        const auto path = "media[" + std::to_string(i) + "]";
        MediaItem item;
        item.id = m["id"].str();
        item.path = m["path"].str();
        item.hash = m["hash"].str();
        item.durationSamples = checkedSafeInt64(m["durationSamples"], path + ".durationSamples");
        if (m.has("title"))
            item.title = m["title"].str();
        if (m.has("artist"))
            item.artist = m["artist"].str();
        item.mashup = decodeMashup(m, path);
        p.media.push_back(std::move(item));
    }

    const auto &tracksArr = value["tracks"].array();
    p.tracks.reserve(tracksArr.size());
    for (std::size_t i = 0; i < tracksArr.size(); ++i)
    {
        const auto &t = tracksArr[i];
        Track track;
        track.id = t["id"].str();
        track.name = t["name"].str();
        track.mixer = decodeMixer(t["mixer"]);
        track.effects = decodeEffects(t["effects"]);
        const auto &clipsArr = t["clips"].array();
        track.clips.reserve(clipsArr.size());
        for (std::size_t c = 0; c < clipsArr.size(); ++c)
            track.clips.push_back(
                decodeClip(clipsArr[c], "tracks[" + std::to_string(i) + "].clips[" + std::to_string(c) + "]"));
        track.automation = decodeAutomation(t);
        p.tracks.push_back(std::move(track));
    }

    const auto &busesArr = value["buses"].array();
    p.buses.reserve(busesArr.size());
    for (const auto &b : busesArr)
    {
        Bus bus;
        bus.id = b["id"].str();
        bus.name = b["name"].str();
        bus.mixer = decodeMixer(b["mixer"]);
        bus.effects = decodeEffects(b["effects"]);
        p.buses.push_back(std::move(bus));
    }

    const auto &master = value["master"];
    p.master.volumeDb = master["volumeDb"].number();
    p.master.effects = decodeEffects(master["effects"]);
    p.master.automation = decodeAutomation(master);

    // Optional in the file. A missing list is an empty one.
    if (value.has("transitions"))
        for (const auto &t : value["transitions"].array())
            p.transitions.push_back({t["id"].str(), decodeTransitionType(t["type"]), t["fromClipId"].str(),
                                     t["toClipId"].str(), t["lengthBeats"].number()});
    if (value.has("queueShuffle"))
        p.queueShuffle = value["queueShuffle"].boolean();
    if (value.has("queue"))
        for (const auto &q : value["queue"].array())
            p.queue.push_back({q["id"].str(), q["fileName"].str(), q["fixed"].boolean(), optionalId(q, "mediaId"),
                               optionalId(q, "clipId"), decodeChosenTransition(q), optionalId(q, "replacesEntryId")});

    return p;
}
} // namespace deejai::wire
