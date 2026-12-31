#include "CommandBridge.h"
#include "Json.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstdio>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::wire;

Array &list(Json &object, const std::string &key)
{
    return std::get<Array>(std::get<Object>(object.value).at(key).value);
}

// Step 2 of "Como montar o projeto" in contract/README.md, for one list.
void place(Array &items, const std::set<std::string> &taken, const Array &arrivals, const std::string &ownerKey = {},
           const std::string &owner = {})
{
    std::erase_if(items, [&](const Json &item) { return taken.contains(item["id"].str()); });
    for (const auto &arrival : arrivals)
    {
        if (!ownerKey.empty() && arrival[ownerKey].str() != owner)
            continue;
        const auto index = static_cast<std::ptrdiff_t>(arrival["index"].number());
        REQUIRE(index <= static_cast<std::ptrdiff_t>(items.size()));
        items.insert(items.begin() + index, arrival["item"]);
    }
}

void placeCurves(Json &channel, const Array &changed, const std::string &owner)
{
    auto &fields = std::get<Object>(channel.value);
    std::map<std::string, Json> curves;
    if (channel.has("automation"))
        for (const auto &curve : channel["automation"].array())
            curves[curve["param"].str()] = curve;
    for (const auto &curve : changed)
    {
        if (curve["targetId"].str() != owner)
            continue;
        curves.erase(curve["param"].str());
        if (!curve["points"].array().empty())
            curves[curve["param"].str()] = Object{{"param", curve["param"]}, {"points", curve["points"]}};
    }
    fields.erase("automation");
    Array remaining;
    for (const auto &[param, curve] : curves)
        remaining.push_back(curve);
    if (!remaining.empty())
        fields.emplace("automation", std::move(remaining));
}

// Follows contract/README.md to the letter, so that passing here means the
// event and its description are enough.
void apply(Json &project, const Json &changes)
{
    std::set<std::string> taken, removed;
    for (const auto &id : changes["removed"].array())
        removed.insert(id.str());
    taken = removed;
    for (const auto *key : {"media", "tracks", "buses", "effects", "clips", "transitions", "queue"})
        for (const auto &arrival : changes[key].array())
            taken.insert(arrival["item"]["id"].str());

    auto &root = std::get<Object>(project.value);
    if (changes.has("queueShuffle"))
    {
        if (changes["queueShuffle"].boolean())
            root["queueShuffle"] = true;
        else
            root.erase("queueShuffle");
    }
    if (changes.has("tempo"))
        root["tempo"] = changes["tempo"];
    if (changes.has("masterVolumeDb"))
        std::get<Object>(root["master"].value)["volumeDb"] = changes["masterVolumeDb"];
    place(list(project, "media"), taken, changes["media"].array());
    for (const std::string key : {"tracks", "buses"})
    {
        auto &channels = list(project, key);
        auto arrivals = changes[key].array();
        for (auto &arrival : arrivals)
        {
            Object channel{{"effects", Array{}}};
            if (key == "tracks")
                channel.emplace("clips", Array{});
            for (const auto &known : channels)
                if (known["id"].str() == arrival["item"]["id"].str() && !removed.contains(known["id"].str()))
                    channel = known.object();
            for (const auto &[field, value] : arrival["item"].object())
                channel[field] = value;
            std::get<Object>(arrival.value)["item"] = std::move(channel);
        }
        place(channels, taken, arrivals);
        for (auto &channel : channels)
        {
            const auto id = channel["id"].str();
            place(list(channel, "effects"), taken, changes["effects"].array(), "targetId", id);
            if (key != "tracks")
                continue;
            place(list(channel, "clips"), taken, changes["clips"].array(), "trackId", id);
            placeCurves(channel, changes["curves"].array(), id);
        }
    }
    for (const auto *key : {"transitions", "queue"})
    {
        root.try_emplace(key, Array{});
        place(list(project, key), taken, changes[key].array());
        if (project[key].array().empty())
            root.erase(key);
    }
    place(list(root["master"], "effects"), taken, changes["effects"].array(), "targetId", "master");
    placeCurves(root["master"], changes["curves"].array(), "master");
}

Json read(CommandBus &bus)
{
    auto reply = parse(handleRequest(bus, R"({"op":"readProject"})"));
    INFO(encode(reply));
    REQUIRE(reply["ok"].boolean());
    return reply["project"];
}

// Reads the project once and from then on only hears the events, checking it
// against a new reading after each one.
struct Listener
{
    CommandBus &bus;
    Json project;
    Json event;
    std::size_t bytes = 0;
    int heard = 0;
    ObserverToken token;

    explicit Listener(CommandBus &source)
        : bus(source), project(read(source)),
          token(source.addObserver([this](const ChangeEvent &change) { hear(change); }))
    {
    }
    Listener(const Listener &) = delete;
    Listener &operator=(const Listener &) = delete;
    ~Listener()
    {
        bus.removeObserver(token);
    }
    void hear(const ChangeEvent &change)
    {
        const auto text = encodeChange(bus, change, project["id"].str());
        INFO(text);
        ++heard;
        bytes = text.size();
        event = parse(text);
        validate(event, definitions()["ChangeEvent"]);
        REQUIRE(event.has("changes"));
        apply(project, event["changes"]);
        // Compared as text: reading the answer back would take most of the time of
        // the test.
        const auto reading = handleRequest(bus, R"({"op":"readProject"})");
        INFO("Read: " << reading);
        const auto assembled = encode(project);
        INFO("Assembled: " << assembled);
        REQUIRE(reading.find("\"project\":" + assembled + ",\"revision\"") != std::string::npos);
    }
    std::string changes() const
    {
        return encode(event["changes"]);
    }
    std::size_t count(const char *key) const
    {
        return event["changes"][key].array().size();
    }
};

Id numbered(int number)
{
    char text[37];
    std::snprintf(text, sizeof(text), "00000000-0000-4000-8000-%012d", number);
    return text;
}

struct Randomizer
{
    std::mt19937_64 rng;
    int ids = 0;

    std::size_t below(std::size_t count)
    {
        return count == 0 ? 0 : static_cast<std::size_t>(rng() % count);
    }
    double beat()
    {
        return static_cast<double>(below(256)) / 4;
    }
    template <class T> Id one(const std::vector<T> &items)
    {
        return items.empty() ? numbered(++ids) : items[below(items.size())].id;
    }
    // Any command, most of the time one that this project accepts.
    Command command(const ProjectSnapshot &project)
    {
        std::vector<Clip> clips;
        std::vector<std::pair<Id, Effect>> effects;
        std::vector<std::pair<Id, std::string>> curves;
        const auto collect = [&](const Id &owner, const auto &channel) {
            for (const auto &effect : channel.effects)
                effects.emplace_back(owner, effect);
            if constexpr (requires { channel.automation; })
                for (const auto &curve : channel.automation)
                    curves.emplace_back(owner, curve.param);
        };
        for (const auto &track : project.tracks)
        {
            clips.insert(clips.end(), track.clips.begin(), track.clips.end());
            collect(track.id, track);
        }
        for (const auto &bus : project.buses)
            collect(bus.id, bus);
        collect("master", project.master);

        const auto id = numbered(++ids), track = one(project.tracks), bus = one(project.buses);
        const auto clip = clips.empty() ? Clip{id} : clips[below(clips.size())];
        const auto [owner, effect] =
            effects.empty() ? std::pair<Id, Effect>{"master", {id, "eq3", {}}} : effects[below(effects.size())];
        const auto channel = below(3) == 0 ? bus : track;
        const auto target = below(4) == 0 ? Id("master") : channel;
        const auto output = below(3) == 0 ? Id("master") : one(project.buses);
        const bool ofEffect = effect.type == "eq3" && below(2) == 0;
        const auto automated = ofEffect ? owner : target;
        const auto param = ofEffect ? effect.id + ".lowGainDb" : std::string("volumeDb");
        const auto db = -static_cast<double>(below(48));
        // The kinds after the last one create, because removals would soon leave
        // little to edit.
        switch (below(std::variant_size_v<Command> + 14))
        {
        case 0:
        case 33:
            return AddTrackCommand{id, "Faixa"};
        case 1:
            return RemoveTrackCommand{track};
        case 2:
            return RenameTrackCommand{track, "Faixa " + std::to_string(below(9))};
        case 3:
            return ReorderTrackCommand{track, below(project.tracks.size())};
        case 4: {
            ImportMediaCommand media{id, "a.wav", "abc", 480000};
            // Without drawing anything else, which would change every edit after this one.
            if (const auto song = project.media.empty() ? id : project.media.front().id; ids % 2 == 0)
                media.mashup = MashupRecipe{
                    {song, 0, 48000 + ids}, {song, 48000, 480000}, 0.97, ids % 5 - 2, db, db / 3, ids % 4 == 0};
            return media;
        }
        case 5:
            return MoveClipCommand{clip.id, track, beat()};
        case 6:
            return SplitClipCommand{clip.id, id, clip.startBeat + 0.25};
        case 7:
            return TrimClipCommand{clip.id, beat(), 0, 48000 + static_cast<std::int64_t>(below(48000))};
        case 8:
            return DuplicateClipCommand{clip.id, id, beat(), track};
        case 9:
            return DeleteClipCommand{clip.id};
        case 10:
            return SetClipFadesCommand{clip.id, 0.01 * static_cast<double>(below(9)), 0};
        case 11:
            return SetClipSpeedCommand{clip.id, below(4) == 0 ? 1 : 1.25};
        case 12:
            return SetVolumeCommand{target, db};
        case 13:
            return SetPanCommand{channel, static_cast<double>(below(9)) / 8};
        case 14:
            return SetMuteCommand{channel, below(2) == 0};
        case 15:
            return SetSoloCommand{channel, below(2) == 0};
        case 16:
            return AddBusCommand{id, "Grupo"};
        case 17:
            return RemoveBusCommand{bus};
        case 18:
            return RouteTrackCommand{track, output};
        case 19:
            return RouteBusCommand{bus, output};
        case 20:
        case 34:
        case 35:
            return AddEffectCommand{id, target, below(2) == 0 ? "eq3" : "delay", {}};
        case 21:
            return RemoveEffectCommand{owner, effect.id};
        case 22:
            return ReorderEffectCommand{owner, effect.id, below(3)};
        case 23:
            return SetEffectParamsCommand{owner, effect.id, {{effect.type == "eq3" ? "lowGainDb" : "timeMs", 1 - db}}};
        case 24:
        case 36:
            return AddAutomationPointsCommand{automated, param, {{beat(), db}}};
        case 25: {
            const auto [channelId, name] = curves.empty() ? std::pair(automated, param) : curves[below(curves.size())];
            return ClearAutomationCommand{channelId, name};
        }
        case 26:
            return SetProjectTempoCommand{60 - db};
        case 27:
            return SetTimeSignatureCommand{1 + static_cast<int>(below(8)), 4};
        case 28:
            return RemoveTransitionInfoCommand{one(project.transitions)};
        case 29:
            return MoveInQueueCommand{one(project.queue), one(project.queue), below(2) == 0};
        case 30:
            return RemoveFromQueueCommand{one(project.queue)};
        case 31:
        case 46:
            return SetQueueFixedCommand{one(project.queue), below(2) == 0};
        case 32:
        case 37:
        case 38:
            return LinkQueueEntryCommand{one(project.queue), clip.mediaId,
                                         below(4) == 0 ? std::nullopt : std::optional(clip.id)};
        case 39:
        case 40:
        case 41:
            return AddToQueueCommand{id, "a.mp3", below(3) == 0 ? std::optional(one(project.queue)) : std::nullopt};
        case 42:
        case 43:
        case 44: {
            const bool changes = !project.transitions.empty() && below(3) == 0;
            const auto type = below(2) == 0 ? TransitionType::Crossfade : TransitionType::BassSwap;
            return SetTransitionInfoCommand{changes ? one(project.transitions) : id, type, clip.id, one(clips), 1 - db};
        }
        case 50:
            return SetMediaMetadataCommand{one(project.media), "Faixa " + std::to_string(ids), "Nina"};
        case 48:
            return SetClipPitchCommand{clip.id, static_cast<int>(below(5)) - 2};
        case 49: {
            StemLevels levels;
            if (below(3) != 0)
            {
                const auto stem = std::string(kStemNames[below(kStemCount)]);
                const auto first = static_cast<std::int64_t>(below(48000));
                levels.emplace(stem, std::vector<StemLevelPoint>{{first, 0.0}, {first + 48000, db}});
            }
            return SetClipStemLevelsCommand{clip.id, std::move(levels)};
        }
        case 47:
            return SetQueueShuffleCommand{!project.queueShuffle};
        case 45: {
            // Mostly a pair that is together, because the project refuses any other.
            if (project.queue.size() < 2 || below(4) == 0)
                return SetChosenTransitionCommand{one(project.queue)};
            const auto place = 1 + below(project.queue.size() - 1);
            return SetChosenTransitionCommand{
                project.queue[place].id,
                ChosenTransition{TransitionType::BassSwap, 1 - db, project.queue[place - 1].id}};
        }
        default:
            return CreateClipCommand{id, track, one(project.media), beat(), 0, 96000, 0, 0};
        }
    }
};

TEST_CASE("The events alone rebuild the project after any sequence of edits", "[change_event]")
{
    std::set<std::string_view> covered;
    int undone = 0, redone = 0, automatic = 0, drags = 0, groups = 0;
    std::size_t curves = 0;
    // Several, because in few sequences some of the rare kinds never get their turn.
    for (const std::uint64_t seed : {3ULL, 44ULL, 20261223ULL, 1ULL, 2ULL, 4ULL, 5ULL, 6ULL})
    {
        CAPTURE(seed);
        Randomizer random{std::mt19937_64(seed)};
        CommandBus bus;
        // Enough of each kind to reorder and reroute from the start.
        std::vector<Command> setup;
        for (int i = 0; i < 3; ++i)
        {
            setup.push_back(AddTrackCommand{numbered(++random.ids), "Faixa"});
            setup.push_back(AddBusCommand{numbered(++random.ids), "Grupo"});
            setup.push_back(ImportMediaCommand{numbered(++random.ids), "a.wav", "abc", 480000});
            setup.push_back(AddEffectCommand{numbered(++random.ids), "master", "eq3", {}});
        }
        REQUIRE(bus.executeGroup("Setup", setup).ok);
        Listener listener(bus);
        const auto group = [&] {
            std::vector<Command> commands;
            for (auto left = 1 + random.below(5); left > 0; --left)
                commands.push_back(random.command(bus.snapshot()));
            return commands;
        };
        const auto execute = [&](const Command &command) {
            const auto revision = bus.revision();
            if (bus.execute(command).ok && bus.revision() != revision)
                covered.insert(commandName(command));
        };
        // What the app adds on its own to an undo or a redo reaches the screen in
        // the same event.
        const auto review = [&](const ProjectSnapshot &, const ProjectSnapshot &proposed) {
            HistoryDecision decision;
            if (random.below(4) == 0)
                decision.automaticCommands = {random.command(proposed)};
            else if (random.below(8) == 0)
                decision.refusal = "Não";
            return decision;
        };
        for (int step = 0; step < 200; ++step)
        {
            CAPTURE(step);
            const auto before = bus.revision();
            const auto changed = [&] { return bus.revision() != before ? 1 : 0; };
            switch (random.below(11))
            {
            case 0:
            case 1:
                (void)bus.undo(review);
                undone += changed();
                break;
            case 2:
            case 10:
                (void)bus.redo(review);
                redone += changed();
                break;
            case 3:
                (void)bus.executeGroup("Group", group());
                groups += changed();
                break;
            case 4:
                (void)bus.executeAutomaticGroup("Automatic", group());
                automatic += changed();
                break;
            case 5: {
                ScopedTransaction drag(bus, "Drag");
                for (const auto &command : group())
                    execute(command);
                drags += changed();
                break;
            }
            default:
                // Another try when the project refuses the command, so that the rare kinds also get their turn.
                for (int tries = 0; tries < 4 && changed() == 0; ++tries)
                    execute(random.command(bus.snapshot()));
                break;
            }
            REQUIRE(listener.heard + 1 == static_cast<int>(bus.revision()));
            curves = std::max(curves, bus.snapshot().master.automation.size());
        }
    }
    // A new command only passes here after it joins the sequence.
    CAPTURE(covered);
    CHECK(covered.size() == std::variant_size_v<Command>);
    CHECK(undone > 50);
    CHECK(redone > 10);
    CHECK(automatic > 10);
    CHECK(drags > 10);
    CHECK(groups > 10);
    // Several curves of one channel, whose order the event does not tell.
    CHECK(curves > 1);
}

// `clips` clips spread over 32 tracks.
ProjectSnapshot projectWith(int clips)
{
    ProjectSnapshot project;
    project.id = generateId();
    project.media.push_back({generateId(), "a.wav", "abc", 480000});
    for (int i = 0; i < 32; ++i)
        project.tracks.push_back({generateId(), "Faixa", {}, {}, {}});
    for (int i = 0; i < clips; ++i)
        project.tracks[static_cast<std::size_t>(i % 32)].clips.push_back(
            {generateId(), project.media[0].id, static_cast<double>(i), 96000});
    return project;
}

TEST_CASE("Dragging one of 2,000 clips sends that clip and nothing else", "[change_event]")
{
    const auto project = projectWith(2000);
    const auto created = CommandBus::fromSnapshot(project);
    REQUIRE(created);
    auto &bus = *created.bus;
    Listener listener(bus);
    const auto &clip = project.tracks[7].clips[3];
    ScopedTransaction drag(bus, "Drag");
    for (const std::size_t track : {7, 7, 8})
    {
        REQUIRE(bus.execute(MoveClipCommand{clip.id, project.tracks[track].id, 9000.0 + listener.heard}).ok);
        CHECK(listener.bytes < 1000);
        CHECK(listener.count("clips") == 1);
        for (const auto *key : {"removed", "media", "tracks", "buses", "effects", "curves", "transitions", "queue"})
            CHECK(listener.count(key) == 0);
    }
}

TEST_CASE("Changing one of 100 songs in the queue sends that song and nothing else", "[change_event][queue]")
{
    auto project = projectWith(1);
    for (int i = 0; i < 100; ++i)
        project.queue.push_back({generateId(), "Música " + std::to_string(i) + ".mp3"});
    const auto created = CommandBus::fromSnapshot(project);
    REQUIRE(created);
    auto &bus = *created.bus;
    // It also checks that the event is enough to follow the queue without a new reading.
    Listener listener(bus);
    const auto &song = project.queue[70].id;
    const auto &clip = project.tracks[0].clips[0];
    const auto only = [&](const char *changed, std::size_t count) {
        CHECK(listener.bytes < 1000);
        for (const auto *key :
             {"removed", "media", "tracks", "buses", "effects", "clips", "curves", "transitions", "queue"})
        {
            CAPTURE(key);
            CHECK(listener.count(key) == (std::string_view(key) == changed ? count : 0));
        }
    };
    const std::vector<Command> edits{MoveInQueueCommand{song}, MoveInQueueCommand{song, project.queue[99].id},
                                     SetQueueFixedCommand{song, false},
                                     LinkQueueEntryCommand{song, clip.mediaId, clip.id}};
    for (const auto &command : edits)
    {
        CAPTURE(commandName(command));
        REQUIRE(bus.execute(command).ok);
        only("queue", 1);
        REQUIRE(bus.undo().ok);
        only("queue", 1);
        REQUIRE(bus.redo().ok);
        only("queue", 1);
    }
    // The song leaves with its clip. The ones after it move up, and nobody needs to be told.
    REQUIRE(bus.execute(DeleteClipCommand{clip.id}).ok);
    only("removed", 2);
    REQUIRE(bus.execute(RemoveFromQueueCommand{project.queue[0].id}).ok);
    only("removed", 1);
}

TEST_CASE("The documented event is the one the engine sends", "[change_event]")
{
    // The same text is applied by the interface in ui/commands.test.ts and shown in contract/README.md.
    const auto expected =
        R"({"buses":[],"clips":[{"index":0,"item":{"fadeInBeats":0,"fadeOutBeats":0,"id":"00000000-0000-4000-8000-000000000004","lengthSamples":96000,"mediaId":"00000000-0000-4000-8000-000000000001","sourceOffsetSamples":0,"startBeat":8},"trackId":"00000000-0000-4000-8000-000000000003"}],)"
        R"("curves":[{"param":"volumeDb","points":[],"targetId":"00000000-0000-4000-8000-000000000002"}],"effects":[],"masterVolumeDb":-3,"media":[],"queue":[],"removed":["00000000-0000-4000-8000-000000000005"],"tracks":[],"transitions":[]})";
    const auto media = numbered(1), first = numbered(2), second = numbered(3), clip = numbered(4), other = numbered(5);
    CommandBus bus;
    REQUIRE(bus.executeGroup("Setup", {ImportMediaCommand{media, "a.wav", "abc", 480000}, AddTrackCommand{first, "A"},
                                       AddTrackCommand{second, "B"},
                                       CreateClipCommand{clip, first, media, 0, 0, 96000, 0, 0, 1.25},
                                       CreateClipCommand{other, first, media, 4, 0, 96000, 0, 0},
                                       AddAutomationPointsCommand{first, "volumeDb", {{0, 0}, {8, -12}}}})
                .ok);
    Listener listener(bus);
    REQUIRE(bus.executeGroup("Edit",
                             {MoveClipCommand{clip, second, 8}, SetClipSpeedCommand{clip, 1}, DeleteClipCommand{other},
                              ClearAutomationCommand{first, "volumeDb"}, SetVolumeCommand{"master", -3}})
                .ok);
    CHECK(listener.changes() == expected);
}

TEST_CASE("A track made again with the same id does not inherit what the old one had", "[change_event]")
{
    const auto media = generateId(), track = generateId(), clip = generateId();
    CommandBus bus;
    REQUIRE(bus.executeGroup("Setup", {ImportMediaCommand{media, "a.wav", "abc", 480000}, AddTrackCommand{track, "A"},
                                       CreateClipCommand{clip, track, media, 0, 0, 96000, 0, 0},
                                       AddEffectCommand{generateId(), track, "eq3", {}},
                                       AddAutomationPointsCommand{track, "volumeDb", {{0, 0}}}})
                .ok);
    // The listener compares the project with a new reading after each event.
    Listener listener(bus);
    REQUIRE(bus.executeGroup("Replace", {RemoveTrackCommand{track}, AddTrackCommand{track, "A"}}).ok);
    REQUIRE(bus.undo().ok);
    REQUIRE(bus.redo().ok);
    CHECK(listener.heard == 3);
}

TEST_CASE("What an edit that was given up touched stays out of the next event", "[change_event]")
{
    const auto track = generateId();
    CommandBus bus;
    REQUIRE(bus.execute(AddTrackCommand{track, "A"}).ok);
    REQUIRE(bus.execute(SetVolumeCommand{track, -6}).ok);
    REQUIRE(bus.execute(SetProjectTempoCommand{90}).ok);
    REQUIRE(bus.undo().ok);
    Listener listener(bus);
    const auto next = GENERATE(0, 1, 2);
    CAPTURE(next);
    const std::vector<Command> failing{RenameTrackCommand{track, "B"}, RemoveTrackCommand{generateId()}};
    SECTION("A group whose second command fails")
    {
        REQUIRE_FALSE(bus.executeGroup("Group", failing).ok);
    }
    SECTION("An undo that the app refuses")
    {
        REQUIRE_FALSE(bus.undo([&](const auto &, const auto &) {
                             // The undo was only tried, so there is nothing to tell yet.
                             CHECK_FALSE(bus.changes(500));
                             return HistoryDecision{"Não", {}};
                         })
                          .ok);
    }
    SECTION("An undo whose review throws")
    {
        REQUIRE_THROWS_AS(
            bus.undo([](const auto &, const auto &) -> HistoryDecision { throw std::runtime_error("Review"); }),
            std::runtime_error);
    }
    SECTION("An undo whose automatic commands fail")
    {
        REQUIRE_FALSE(bus.undo([&](const auto &, const auto &) { return HistoryDecision{std::nullopt, failing}; }).ok);
    }
    REQUIRE(listener.heard == 0);
    // Each way of editing has to forget the attempt.
    if (next == 0)
        REQUIRE(bus.execute(SetProjectTempoCommand{90}).ok);
    else if (next == 1)
        REQUIRE(bus.executeGroup("Tempo", {SetProjectTempoCommand{90}}).ok);
    else
        REQUIRE(bus.redo().ok);
    CHECK(
        listener.changes() ==
        R"({"buses":[],"clips":[],"curves":[],"effects":[],"media":[],"queue":[],"removed":[],"tempo":{"bpm":90,"timeSignature":[4,4]},"tracks":[],"transitions":[]})");
}

TEST_CASE("An edit too big or that JSON cannot carry asks for a new reading", "[change_event]")
{
    std::string text;
    const auto hear = [&](CommandBus &bus) {
        bus.addObserver([&](const ChangeEvent &change) { text = encodeChange(bus, change); });
    };
    const auto last = [&] {
        auto event = parse(text);
        validate(event, definitions()["ChangeEvent"]);
        return event;
    };
    SECTION("Up to 500 objects")
    {
        for (const int clips : {499, 500})
        {
            CAPTURE(clips);
            auto project = projectWith(0);
            for (int i = 0; i < clips; ++i)
                project.tracks[0].clips.push_back({generateId(), project.media[0].id, 0, 96000});
            const auto created = CommandBus::fromSnapshot(project);
            REQUIRE(created);
            hear(*created.bus);
            // The clips leave with their track, so only one object is removed.
            REQUIRE(created.bus->execute(RemoveTrackCommand{project.tracks[0].id}).ok);
            REQUIRE(last().has("changes"));
            CHECK(encode(last()["changes"]["removed"]) == encode(Array{project.tracks[0].id}));
            REQUIRE(created.bus->undo().ok);
            CHECK(last().has("changes") == (clips == 499));
            CHECK(last()["revision"].number() == 2);
        }
    }
    SECTION("Samples beyond the integers of JavaScript")
    {
        CommandBus bus;
        hear(bus);
        REQUIRE(bus.execute(ImportMediaCommand{generateId(), "a.wav", "", 9007199254740993LL}).ok);
        CHECK_FALSE(last().has("changes"));
        // Only what this edit touched matters.
        REQUIRE(bus.execute(SetProjectTempoCommand{90}).ok);
        CHECK(last().has("changes"));
    }
}
} // namespace
