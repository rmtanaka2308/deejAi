#include "CommandBridge.h"
#include "Json.h"
#include "Snapshot.h"
#include <algorithm>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <iterator>
#include <memory>
#include <random>
#include <set>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>

namespace
{
using namespace deejai;
using namespace deejai::wire;

Json send(CommandBus &bus, const std::string &text)
{
    auto reply = handleRequest(bus, text);
    INFO(reply);
    auto result = parse(reply);
    validate(result, definitions()["Response"]);
    REQUIRE(result["revision"].number() == bus.revision());
    REQUIRE(result["canUndo"].boolean() == bus.canUndo());
    REQUIRE(result["canRedo"].boolean() == bus.canRedo());
    return result;
}
Json success(CommandBus &bus, const std::string &text)
{
    auto r = send(bus, text);
    INFO(encode(r));
    REQUIRE(r["ok"].boolean());
    return r;
}
void rejected(CommandBus &bus, const std::string &text, const std::string &code, const std::string &path)
{
    auto before = bus.snapshot();
    auto rev = bus.revision();
    auto undo = bus.canUndo(), redo = bus.canRedo();
    auto result = send(bus, text);
    INFO(encode(result));
    REQUIRE_FALSE(result["ok"].boolean());
    REQUIRE(result["error"]["code"].str() == code);
    REQUIRE(result["error"]["path"].str() == path);
    REQUIRE_FALSE(result["error"]["message"].str().empty());
    REQUIRE(bus.snapshot() == before);
    REQUIRE(bus.revision() == rev);
    REQUIRE(bus.canUndo() == undo);
    REQUIRE(bus.canRedo() == redo);
}
std::string execute(Object c)
{
    return encode(Object{{"op", "execute"}, {"command", std::move(c)}});
}

TEST_CASE("Volume automation validates, merges by beat and round-trips through history")
{
    CommandBus bus;
    const auto track = generateId();
    REQUIRE(bus.execute(AddTrackCommand{track, "A"}).ok);
    const Object add{{"kind", "add_automation_points"},
                     {"targetId", track},
                     {"param", "volumeDb"},
                     {"points", Array{Array{1.5, -12}, Array{4, 0}}}};
    const Object clear{{"kind", "clear_automation"}, {"targetId", track}, {"param", "volumeDb"}};
    auto edit = [&](const Object &command) {
        const auto before = bus.snapshot();
        success(bus, execute(command));
        const auto after = bus.snapshot();
        REQUIRE(after != before);
        success(bus, R"({"op":"undo"})");
        REQUIRE(bus.snapshot() == before);
        success(bus, R"({"op":"redo"})");
        REQUIRE(bus.snapshot() == after);
    };
    SECTION("Invalid edits cannot change the project or its history")
    {
        auto reject = [&](const Object &command) {
            const auto before = bus.snapshot();
            const auto rev = bus.revision();
            const auto reply = send(bus, execute(command));
            INFO(encode(reply));
            REQUIRE_FALSE(reply["ok"].boolean());
            CHECK(reply["error"]["code"].str() != "UnknownCommand");
            CHECK(bus.snapshot() == before);
            CHECK(bus.revision() == rev);
        };
        for (auto command : {add, clear})
        {
            command["targetId"] = generateId();
            reject(command);
            command["targetId"] = "master";
            command["param"] = "unknown";
            reject(command);
        }
        for (const auto &points :
             {Array{}, Array{Array{1}}, Array{Array{-1, 0}}, Array{Array{1, -121}}, Array{Array{1, 0}, Array{2, 13}}})
        {
            auto command = add;
            command["points"] = points;
            reject(command);
        }
        REQUIRE(bus.undo().ok);
        CHECK(bus.snapshot().tracks.empty());
    }
    SECTION("Updating an existing beat preserves the other points and the other channel")
    {
        auto master = add;
        master["targetId"] = "master";
        edit(master);
        const auto masterOnly = bus.snapshot();
        edit(add);
        auto change = add;
        change["points"] = Array{Array{2, -6.5}, Array{4, 3}};
        edit(change);
        const auto snapshot = success(bus, R"({"op":"readProject"})")["project"];
        const auto &trackCurves = snapshot["tracks"].array().at(0)["automation"];
        CHECK(encode(trackCurves) == R"([{"param":"volumeDb","points":[[1.5,-12],[2,-6.5],[4,3]]}])");
        CHECK(encode(snapshot["master"]["automation"]) == R"([{"param":"volumeDb","points":[[1.5,-12],[4,0]]}])");
        edit(clear);
        CHECK(bus.snapshot() == masterOnly);
    }
}

TEST_CASE("Automation errors name the field, events name the channel and empty curves stay out of the wire")
{
    CommandBus bus;
    const auto busId = generateId();
    REQUIRE(bus.execute(AddBusCommand{busId, "Bus"}).ok);
    const auto add = [](const Id &target, const char *param, Array points) {
        return execute(
            {{"kind", "add_automation_points"}, {"targetId", target}, {"param", param}, {"points", std::move(points)}});
    };
    // Json{} keeps the outer array: some compilers read Array{Array{...}} as a copy.
    const Array valid{Json{Array{1, -6}}};
    rejected(bus, add(busId, "volumeDb", valid), "InvalidTarget", "command.targetId");
    rejected(bus, add("master", "pan", valid), "InvalidValue", "command.param");
    rejected(bus, add("master", "volumeDb", {Array{1, 0}, Array{1, -6}}), "InvalidValue", "command.points");
    rejected(bus, add("master", "volumeDb", {Json{Array{1, 13}}}), "OutOfRange", "command.points");
    rejected(bus, add("master", "volumeDb", {Json{Array{1, 0, 0}}}), "InvalidValue", "command.points[0]");

    CHECK_FALSE(success(bus, R"({"op":"readProject"})")["project"]["master"].has("automation"));
    std::string change;
    bus.addObserver([&](const ChangeEvent &event) { change = encodeChange(bus, event, bus.snapshot().id); });
    success(bus, add("master", "volumeDb", valid));
    CHECK(encode(parse(change)["affectedIds"]) == R"(["master"])");
    const auto project = success(bus, R"({"op":"readProject"})")["project"];
    CHECK(decodeSnapshot(project) == bus.snapshot());
    success(bus, R"({"op":"execute","command":{"kind":"clear_automation","targetId":"master","param":"volumeDb"}})");
    CHECK_FALSE(success(bus, R"({"op":"readProject"})")["project"]["master"].has("automation"));
}

TEST_CASE("EQ curves cross the contract and leave with their effect")
{
    CommandBus bus;
    const auto track = generateId(), eq = generateId(), other = generateId();
    REQUIRE(bus.execute(AddTrackCommand{track, "A"}).ok);
    REQUIRE(bus.execute(AddEffectCommand{other, track, "eq3", {}}).ok);
    const auto add = [&](const std::string &param, Array points) {
        return Object{
            {"kind", "add_automation_points"}, {"targetId", "master"}, {"param", param}, {"points", std::move(points)}};
    };
    const Array points{Array{1.5, 0}, Array{4, -48}};
    const auto before = bus.snapshot();
    success(bus, encode(Object{{"op", "executeGroup"},
                               {"label", "Bass"},
                               {"commands", Array{Object{{"kind", "add_effect"},
                                                         {"id", eq},
                                                         {"targetId", "master"},
                                                         {"type", "eq3"},
                                                         {"params", Object{}}},
                                                  add(eq + ".lowGainDb", points)}}}));
    const auto project = success(bus, R"({"op":"readProject"})")["project"];
    validate(project, definitions()["ProjectSnapshot"]);
    CHECK(encode(project["master"]["automation"]) ==
          R"([{"param":")" + eq + R"(.lowGainDb","points":[[1.5,0],[4,-48]]}])");
    CHECK(decodeSnapshot(project) == bus.snapshot());

    for (const auto &param : {eq + ".lowFreqHz", other + ".lowGainDb"})
        rejected(bus, execute(add(param, points)), "InvalidValue", "command.param");
    // -48 dB is only for the bass.
    rejected(bus, execute(add(eq + ".midGainDb", points)), "OutOfRange", "command.points");

    const auto full = bus.snapshot();
    success(bus, execute({{"kind", "remove_effect"}, {"targetId", "master"}, {"effectId", eq}}));
    CHECK_FALSE(success(bus, R"({"op":"readProject"})")["project"]["master"].has("automation"));
    success(bus, R"({"op":"undo"})");
    CHECK(bus.snapshot() == full);
    success(bus, R"({"op":"undo"})");
    CHECK(bus.snapshot() == before);
}

// One song on one track, edited and read only through the contract.
struct SongProject
{
    int rate;
    double bpm;
    std::unique_ptr<CommandBus> bus;
    Id track = generateId(), media = generateId(), clip = generateId();

    explicit SongProject(int sampleRate = 48000, double tempo = 120)
        : rate(sampleRate), bpm(tempo), bus(CommandBus::create({generateId(), "Mix", sampleRate, tempo}).bus)
    {
        REQUIRE(bus->execute(AddTrackCommand{track, "A"}).ok);
        REQUIRE(bus->execute(ImportMediaCommand{media, "a.wav", "abc", 10'000'000}).ok);
    }
    Object createClip(double startBeat, std::int64_t offset, std::int64_t length) const
    {
        return {{"kind", "create_clip"},  {"id", clip},       {"trackId", track},  {"mediaId", media},
                {"startBeat", startBeat}, {"fadeInBeats", 0}, {"fadeOutBeats", 0}, {"sourceOffsetSamples", offset},
                {"lengthSamples", length}};
    }
    // Every accepted edit must also survive undo and redo.
    void edit(const Object &command)
    {
        const auto before = bus->snapshot();
        success(*bus, execute(command));
        const auto after = bus->snapshot();
        REQUIRE(after != before);
        success(*bus, R"({"op":"undo"})");
        REQUIRE(bus->snapshot() == before);
        success(*bus, R"({"op":"redo"})");
        REQUIRE(bus->snapshot() == after);
    }
    Array clips() const
    {
        return success(*bus, R"({"op":"readProject"})")["project"]["tracks"].array().at(0)["clips"].array();
    }
};

TEST_CASE("A clip keeps its own speed until a command asks for another", "[clip_speed]")
{
    SongProject song;
    auto create = song.createClip(4, 1000, 96000);
    create.emplace("stretch", Object{{"speed", 0.963480963}});
    song.edit(create);
    const auto stretch = [&](std::size_t index) { return encode(song.clips().at(index)["stretch"]); };
    CHECK(stretch(0) == R"({"speed":0.963480963})");

    song.edit({{"kind", "set_project_tempo"}, {"bpm", 90}});
    song.edit({{"kind", "move_clip"}, {"clipId", song.clip}, {"targetTrackId", song.track}, {"startBeat", 8}});
    song.edit({{"kind", "trim_clip"},
               {"clipId", song.clip},
               {"startBeat", 8},
               {"sourceOffsetSamples", 2000},
               {"lengthSamples", 48000}});
    song.edit({{"kind", "duplicate_clip"}, {"clipId", song.clip}, {"newClipId", generateId()}, {"startBeat", 32}});
    CHECK(stretch(0) == R"({"speed":0.963480963})");
    CHECK(stretch(1) == R"({"speed":0.963480963})");

    // Only the speed of that clip changes. Both ends of the range are valid, and 1 is the same as no field.
    auto expected = song.clips();
    const Object setSpeed{{"kind", "set_clip_speed"}, {"clipId", song.clip}};
    for (const double speed : {1.25, 2.0 / 3, 1.5, 1.0})
    {
        CAPTURE(speed);
        auto command = setSpeed;
        command.emplace("speed", speed);
        song.edit(command);
        auto clip = expected[0].object();
        clip.erase("stretch");
        if (speed != 1)
            clip.emplace("stretch", Object{{"speed", quantizeDouble(speed)}});
        expected[0] = clip;
        CHECK(encode(song.clips()) == encode(expected));
        const auto revision = song.bus->revision();
        success(*song.bus, execute(command));
        CHECK(song.bus->revision() == revision);
    }
}

TEST_CASE("An invalid clip speed is refused and changes nothing", "[clip_speed]")
{
    SongProject song;
    song.edit(song.createClip(0, 0, 96000));
    const auto refuse = [&](const std::string &speed, const std::string &code, bool syntax = false) {
        CAPTURE(speed);
        rejected(*song.bus,
                 R"({"op":"execute","command":{"kind":"set_clip_speed","clipId":")" + song.clip + R"(","speed":)" +
                     speed + "}}",
                 code, syntax ? "$" : "command.speed");
        auto create = song.createClip(0, 0, 96000);
        create["id"] = generateId();
        create["stretch"] = Object{{"speed", "?"}};
        auto text = execute(create);
        text.replace(text.find(R"("?")"), 3, speed);
        rejected(*song.bus, text, code, syntax ? "$" : "command.stretch.speed");
    };
    for (const auto *speed : {"0", "-1", "0.6666", "1.5001", "1e300"})
        refuse(speed, "OutOfRange");
    for (const auto *speed : {"null", "\"1\"", "true"})
        refuse(speed, "WrongType");
    for (const auto *speed : {"NaN", "Infinity", "1e999"})
        refuse(speed, "InvalidJson", true);

    auto create = song.createClip(0, 0, 96000);
    create["id"] = generateId();
    create["stretch"] = Object{};
    rejected(*song.bus, execute(create), "MissingField", "command.stretch.speed");
    create["stretch"] = Object{{"speed", 1.25}, {"mode", "syncToProject"}};
    rejected(*song.bus, execute(create), "UnknownField", "command.stretch.mode");
    rejected(*song.bus, execute({{"kind", "set_clip_speed"}, {"clipId", generateId()}, {"speed", 1.25}}), "NotFound",
             "command");
    const auto speed = [&](double value) {
        return Object{{"kind", "set_clip_speed"}, {"clipId", song.clip}, {"speed", value}};
    };
    rejected(*song.bus,
             encode(Object{{"op", "executeGroup"}, {"label", "Speeds"}, {"commands", Array{speed(1.25), speed(0)}}}),
             "OutOfRange", "commands[1].speed");
}

TEST_CASE("A stretched clip ends where it stops being heard", "[clip_speed]")
{
    // At the original speed, 96000 samples are 4 beats. At 0.8 they last 5, and at 1.25 they last 3.2.
    SongProject song;
    auto create = song.createClip(0, 0, 96000);
    create.emplace("stretch", Object{{"speed", 0.8}});
    song.edit(create);
    const auto fades = [&](double in, double out) {
        return Object{{"kind", "set_clip_fades"}, {"clipId", song.clip}, {"fadeInBeats", in}, {"fadeOutBeats", out}};
    };
    song.edit(fades(2, 3));
    rejected(*song.bus, execute(fades(2, 3.01)), "OutOfRange", "command");
    // A shorter clip keeps its stored fades, as it does after a trim or a new tempo.
    song.edit({{"kind", "set_clip_speed"}, {"clipId", song.clip}, {"speed", 1.25}});
    CHECK(song.clips()[0]["fadeOutBeats"].number() == 3);
    rejected(*song.bus, execute(fades(2, 2)), "OutOfRange", "command");
    song.edit(fades(2, 1.2));

    const auto split = [&](double beat) {
        return Object{
            {"kind", "split_clip"}, {"clipId", song.clip}, {"rightClipId", generateId()}, {"splitBeat", beat}};
    };
    rejected(*song.bus, execute(split(3.5)), "OutOfRange", "command.splitBeat");
    song.edit({{"kind", "set_clip_speed"}, {"clipId", song.clip}, {"speed", 0.8}});
    song.edit(split(4.5));
    CHECK(song.clips()[0]["lengthSamples"].number() == 86400);
    CHECK(song.clips()[1]["lengthSamples"].number() == 9600);
}

TEST_CASE("A clip keeps its own pitch until a command asks for another", "[clip_pitch]")
{
    SongProject song;
    song.edit(song.createClip(4, 1000, 96000));
    // Absent at the original pitch, as the speed is.
    CHECK_FALSE(song.clips().at(0).has("pitchSemitones"));
    const auto setPitch = [&](int semitones) {
        return Object{{"kind", "set_clip_pitch"}, {"clipId", song.clip}, {"pitchSemitones", semitones}};
    };
    song.edit(setPitch(1));

    // No other edit changes it, and the copies and the parts of the clip have it too.
    song.edit({{"kind", "set_project_tempo"}, {"bpm", 90}});
    song.edit({{"kind", "move_clip"}, {"clipId", song.clip}, {"targetTrackId", song.track}, {"startBeat", 8}});
    song.edit({{"kind", "trim_clip"},
               {"clipId", song.clip},
               {"startBeat", 8},
               {"sourceOffsetSamples", 2000},
               {"lengthSamples", 64000}});
    song.edit({{"kind", "set_clip_speed"}, {"clipId", song.clip}, {"speed", 1.25}});
    song.edit({{"kind", "duplicate_clip"}, {"clipId", song.clip}, {"newClipId", generateId()}, {"startBeat", 32}});
    song.edit({{"kind", "split_clip"}, {"clipId", song.clip}, {"rightClipId", generateId()}, {"splitBeat", 9}});
    auto expected = song.clips();
    REQUIRE(expected.size() == 3);
    for (const auto &clip : expected)
        CHECK(clip["pitchSemitones"].number() == 1);

    // Only the pitch of that clip changes. Both ends of the range are valid, and 0 is the same as no field.
    const auto changed = std::ranges::find(expected, song.clip, [](const Json &clip) { return clip["id"].str(); });
    REQUIRE(changed != expected.end());
    for (const int semitones : {-2, -1, 2, 0})
    {
        CAPTURE(semitones);
        song.edit(setPitch(semitones));
        auto clip = changed->object();
        clip.erase("pitchSemitones");
        if (semitones != 0)
            clip.emplace("pitchSemitones", semitones);
        *changed = clip;
        CHECK(encode(song.clips()) == encode(expected));
        const auto revision = song.bus->revision();
        success(*song.bus, execute(setPitch(semitones)));
        CHECK(song.bus->revision() == revision);
    }
}

TEST_CASE("An invalid clip pitch is refused and changes nothing", "[clip_pitch]")
{
    SongProject song;
    song.edit(song.createClip(0, 0, 96000));
    const auto setPitch = [&](const Id &clip, Json semitones) {
        return Object{{"kind", "set_clip_pitch"}, {"clipId", clip}, {"pitchSemitones", std::move(semitones)}};
    };
    for (const double semitones : {-3.0, 3.0, 1e9})
        rejected(*song.bus, execute(setPitch(song.clip, semitones)), "OutOfRange", "command.pitchSemitones");
    // Whole semitones only: it is what the preparation of the audio accepts.
    for (const Json &semitones : {Json{0.5}, Json{"1"}, Json{}})
        rejected(*song.bus, execute(setPitch(song.clip, semitones)), "WrongType", "command.pitchSemitones");
    rejected(*song.bus, execute({{"kind", "set_clip_pitch"}, {"clipId", song.clip}}), "MissingField",
             "command.pitchSemitones");
    rejected(*song.bus, execute(setPitch(generateId(), 1)), "NotFound", "command");
    // One wrong command takes back the whole group.
    rejected(*song.bus,
             encode(Object{{"op", "executeGroup"},
                           {"label", "Pitches"},
                           {"commands", Array{setPitch(song.clip, 1), setPitch(song.clip, 3)}}}),
             "OutOfRange", "commands[1].pitchSemitones");
}

TEST_CASE("A clip keeps its own stem levels until a command asks for another", "[clip_stem_levels]")
{
    SongProject song;
    song.edit(song.createClip(4, 1000, 96000));
    CHECK_FALSE(song.clips().at(0).has("stemLevels"));

    const auto setLevels = [&](Object levels) {
        return Object{{"kind", "set_clip_stem_levels"}, {"clipId", song.clip}, {"stemLevels", std::move(levels)}};
    };
    const Object levels{{"drums", Array{Object{{"sample", 0}, {"db", 0}}, Object{{"sample", 96000}, {"db", -120}}}},
                        {"vocals", Array{Object{{"sample", 48000}, {"db", -6.5}}}}};
    song.edit(setLevels(levels));
    CHECK(encode(song.clips().at(0)["stemLevels"]) == encode(levels));

    // Repeating the same value leaves revision unchanged.
    const auto revision = song.bus->revision();
    success(*song.bus, execute(setLevels(levels)));
    CHECK(song.bus->revision() == revision);

    // Other clip edits keep stemLevels on the clip, its copy and both split parts.
    song.edit({{"kind", "set_project_tempo"}, {"bpm", 90}});
    song.edit({{"kind", "move_clip"}, {"clipId", song.clip}, {"targetTrackId", song.track}, {"startBeat", 8}});
    song.edit({{"kind", "trim_clip"},
               {"clipId", song.clip},
               {"startBeat", 8},
               {"sourceOffsetSamples", 2000},
               {"lengthSamples", 64000}});
    song.edit({{"kind", "set_clip_speed"}, {"clipId", song.clip}, {"speed", 1.25}});
    song.edit({{"kind", "set_clip_pitch"}, {"clipId", song.clip}, {"pitchSemitones", -1}});
    song.edit({{"kind", "duplicate_clip"}, {"clipId", song.clip}, {"newClipId", generateId()}, {"startBeat", 32}});
    song.edit({{"kind", "split_clip"}, {"clipId", song.clip}, {"rightClipId", generateId()}, {"splitBeat", 9}});
    auto expected = song.clips();
    REQUIRE(expected.size() == 3);
    for (const auto &clip : expected)
        CHECK(encode(clip["stemLevels"]) == encode(levels));

    // Empty object removes the field from the clip and repeating it creates no undo step.
    song.edit(setLevels({}));
    const auto cleared = std::ranges::find(expected, song.clip, [](const Json &clip) { return clip["id"].str(); });
    REQUIRE(cleared != expected.end());
    auto clip = cleared->object();
    clip.erase("stemLevels");
    *cleared = clip;
    CHECK(encode(song.clips()) == encode(expected));
    const auto clearedRevision = song.bus->revision();
    success(*song.bus, execute(setLevels({})));
    CHECK(song.bus->revision() == clearedRevision);
}

TEST_CASE("Invalid clip stem levels are refused and change nothing", "[clip_stem_levels]")
{
    SongProject song;
    song.edit(song.createClip(0, 0, 96000));
    const auto setLevels = [&](const Id &clip, Object levels) {
        return Object{{"kind", "set_clip_stem_levels"}, {"clipId", clip}, {"stemLevels", std::move(levels)}};
    };
    const auto point = [](Json sample, Json db) {
        return Object{{"sample", std::move(sample)}, {"db", std::move(db)}};
    };

    rejected(*song.bus, execute(setLevels(song.clip, {{"guitar", Array{point(0, -6)}}})), "UnknownField",
             "command.stemLevels.guitar");
    rejected(*song.bus,
             execute(setLevels(song.clip, {{"drums", Array{Object{{"sample", 0}, {"db", -6}, {"beat", 1}}}}})),
             "UnknownField", "command.stemLevels.drums[0].beat");
    rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{point(-1, 0)}}})), "OutOfRange",
             "command.stemLevels.drums[0].sample");
    rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{point(1.5, 0)}}})), "WrongType",
             "command.stemLevels.drums[0].sample");
    for (const double db : {-121.0, 13.0})
        rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{point(0, db)}}})), "OutOfRange",
                 "command.stemLevels.drums[0].db");
    rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{Object{{"sample", 0}}}}})), "MissingField",
             "command.stemLevels.drums[0].db");
    rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{Object{{"db", 0}}}}})), "MissingField",
             "command.stemLevels.drums[0].sample");
    rejected(*song.bus, execute({{"kind", "set_clip_stem_levels"}, {"clipId", song.clip}}), "MissingField",
             "command.stemLevels");

    // Model-level rejections: past media end, out of order, duplicate, unknown clip and too many points.
    rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{point(10'000'001, 0)}}})), "OutOfRange",
             "command");
    rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{point(2000, -6), point(1000, 0)}}})),
             "InvalidValue", "command");
    rejected(*song.bus, execute(setLevels(song.clip, {{"drums", Array{point(1000, 0), point(1000, -6)}}})),
             "InvalidValue", "command");
    Array tooMany;
    for (std::size_t i = 0; i <= kMaxStemLevelPointsPerStem; ++i)
        tooMany.push_back(point(static_cast<double>(i), 0));
    rejected(*song.bus, execute(setLevels(song.clip, {{"bass", std::move(tooMany)}})), "OutOfRange", "command");
    rejected(*song.bus, execute(setLevels(generateId(), {{"drums", Array{point(0, -6)}}})), "NotFound", "command");

    // One wrong command takes back the whole group.
    rejected(*song.bus,
             encode(Object{{"op", "executeGroup"},
                           {"label", "Stems"},
                           {"commands", Array{setLevels(song.clip, {{"drums", Array{point(0, -6)}}}),
                                              setLevels(song.clip, {{"guitar", Array{point(0, -6)}}})}}}),
             "UnknownField", "commands[1].stemLevels.guitar");
}

// What a clip plays: `count` frames of the song at that speed, from frame `from`, starting on output sample `at`.
// stretchWav() puts source frame n on the frame nearest to n / speed, and the engine starts a clip on the nearest
// sample. The parts of a clip sound like the whole when these pieces continue each other.
struct Played
{
    std::int64_t at, from, count;
};
Played played(const Json &clip, int rate, double bpm)
{
    const double speed = clip.has("stretch") ? clip["stretch"]["speed"].number() : 1;
    const double offset = clip["sourceOffsetSamples"].number();
    const auto from = std::llround(offset / speed);
    return {std::llround(clip["startBeat"].number() * (60.0 * rate) / bpm), from,
            std::llround((offset + clip["lengthSamples"].number()) / speed) - from};
}

void checkParts(const Array &parts, const Json &whole, int rate, double bpm)
{
    auto next = played(whole, rate, bpm);
    const auto end = next.at + next.count;
    auto source = whole["sourceOffsetSamples"].number();
    for (std::size_t i = 0; i < parts.size(); ++i)
    {
        CAPTURE(i, encode(parts[i]));
        const auto part = played(parts[i], rate, bpm);
        REQUIRE(parts[i]["sourceOffsetSamples"].number() == source);
        REQUIRE(part.at == next.at);
        REQUIRE(part.from == next.from);
        REQUIRE(part.count > 0);
        REQUIRE(parts[i].has("stretch") == whole.has("stretch"));
        if (whole.has("stretch"))
            REQUIRE(encode(parts[i]["stretch"]) == encode(whole["stretch"]));
        REQUIRE(parts[i]["fadeInBeats"].number() == (i == 0 ? whole["fadeInBeats"].number() : 0));
        REQUIRE(parts[i]["fadeOutBeats"].number() == (i + 1 == parts.size() ? whole["fadeOutBeats"].number() : 0));
        source += parts[i]["lengthSamples"].number();
        next = {part.at + part.count, part.from + part.count, 0};
    }
    REQUIRE(source == whole["sourceOffsetSamples"].number() + whole["lengthSamples"].number());
    REQUIRE(next.at == end);
}

TEST_CASE("The parts of a divided clip play every sample of the whole exactly once", "[clip_speed]")
{
    // Beat 0.25 at 120 BPM and 44.1 kHz is sample 5512.5, where rounding the start of a part can go either way.
    const bool stretched = GENERATE(false, true);
    std::mt19937_64 rng(20261223);
    for (int round = 0; round < 150; ++round)
    {
        const bool halfSample = round % 3 == 0;
        SongProject song(halfSample ? 44100 : 48000, halfSample ? 120 : 60 + static_cast<double>(rng() % 14000) / 100);
        const auto start = static_cast<double>(rng() % 200);
        const auto offset = static_cast<std::int64_t>(rng() % 1'000'000);
        const auto length = 96000 + static_cast<std::int64_t>(rng() % 3'000'000);
        auto create = song.createClip(halfSample ? start / 2 + 0.25 : start / 7, offset, length);
        if (stretched)
            create.emplace("stretch", Object{{"speed", 0.666667 + static_cast<double>(rng() % 833'000) / 1e6}});
        if (round % 2 == 0)
        {
            create["fadeInBeats"] = 0.5;
            create["fadeOutBeats"] = 0.25;
        }
        song.edit(create);
        const auto whole = song.clips()[0];
        CAPTURE(round, song.rate, song.bpm, encode(whole));
        const auto beats = [&](double samples) { return samples * song.bpm / (60.0 * song.rate); };
        for (int cut = 0; cut < 5; ++cut)
        {
            const auto parts = song.clips();
            const auto &part = parts[rng() % parts.size()];
            const auto room = played(part, song.rate, song.bpm).count;
            if (room < 8)
                continue;
            const double inside = 2 + static_cast<double>(rng() % (static_cast<std::uint64_t>(room - 4) * 1000)) / 1000;
            CAPTURE(cut, inside);
            const auto right = generateId();
            song.edit({{"kind", "split_clip"},
                       {"clipId", part["id"]},
                       {"rightClipId", right},
                       {"splitBeat", part["startBeat"].number() + beats(inside)}});
            const auto after = song.clips();
            checkParts(after, whole, song.rate, song.bpm);
            // Two samples at most from where it was asked: the start of the clip and the cut are both rounded, and the
            // cut also has to fall between two samples of the original.
            for (const auto &clip : after)
                if (clip["id"].str() == right)
                    REQUIRE(std::abs(clip["startBeat"].number() - part["startBeat"].number() - beats(inside)) <
                            beats(2.1));
        }
    }
}

// Three songs in a row at 120 BPM and 48 kHz, where a beat is 24000 samples. Each one lasts 100 beats on a track of its
// own and sounds together with the next one during its last `shared` beats. Edited and read only through the contract.
struct MixProject
{
    CommandBus bus;
    double shared;
    std::vector<Id> tracks, clips;
    // The transitions into the second and into the third song.
    Id first = generateId(), second = generateId();

    explicit MixProject(double sharedBeats = 16, double fades = 16, double speed = 1) : shared(sharedBeats)
    {
        const auto media = generateId();
        REQUIRE(bus.execute(ImportMediaCommand{media, "a.wav", "abc", 10'000'000}).ok);
        for (int i = 0; i < 3; ++i)
        {
            tracks.push_back(generateId());
            clips.push_back(generateId());
            REQUIRE(bus.execute(AddTrackCommand{tracks.back(), "Song"}).ok);
            // Songs almost never start on a whole sample. The offset makes both ends of a stretched one round.
            REQUIRE(bus.execute(CreateClipCommand{clips.back(), tracks.back(), media, start(i), 1001,
                                                  std::llround(2'400'000 * speed), fades, fades, speed})
                        .ok);
        }
    }
    double start(int song) const
    {
        return 0.1234567 + (100 - shared) * song;
    }
    static Object info(const Id &id, const char *type, const Id &from, const Id &to, double beats)
    {
        return {{"id", id}, {"type", type}, {"fromClipId", from}, {"toClipId", to}, {"lengthBeats", beats}};
    }
    Object into(int song, const char *type) const
    {
        const auto to = static_cast<std::size_t>(song);
        return info(song == 1 ? first : second, type, clips[to - 1], clips[to], shared);
    }
    static Object command(Object fields, const char *kind)
    {
        fields.emplace("kind", kind);
        return fields;
    }
    static std::string set(const Object &transition)
    {
        return execute(command(transition, "set_transition_info"));
    }
    void join(const char *type = "crossfade")
    {
        edit(set(into(1, type)));
        edit(set(into(2, type)));
    }
    Json project()
    {
        auto read = success(bus, R"({"op":"readProject"})")["project"];
        validate(read, definitions()["ProjectSnapshot"]);
        return read;
    }
    Array transitions()
    {
        const auto read = project();
        return read.has("transitions") ? read["transitions"].array() : Array{};
    }
    // What the project says apart from its transitions.
    std::string rest()
    {
        auto read = project().object();
        read.erase("transitions");
        return encode(read);
    }
    // Every accepted edit must also survive undo and redo.
    void edit(const std::string &request)
    {
        const auto before = encode(project());
        success(bus, request);
        const auto after = encode(project());
        REQUIRE(after != before);
        success(bus, R"({"op":"undo"})");
        REQUIRE(encode(project()) == before);
        success(bus, R"({"op":"redo"})");
        REQUIRE(encode(project()) == after);
    }
};

TEST_CASE("A transition says which clips it joins, how and for how long", "[transition_info]")
{
    MixProject mix;
    const auto bare = encode(mix.project());
    CHECK_FALSE(mix.project().has("transitions"));
    const auto last = mix.into(2, "bassSwap");
    mix.edit(MixProject::set(mix.into(1, "crossfade")));
    mix.edit(MixProject::set(last));
    CHECK(encode(mix.transitions()) == encode(Array{mix.into(1, "crossfade"), last}));

    // The same id changes the transition where it is. A short change without a beat to follow takes 3 seconds, which
    // is seldom a whole number of beats.
    using Kind = std::pair<const char *, double>;
    for (const auto &[type, beats] : {Kind{"fade", 2}, Kind{"fade", 4}, Kind{"fade", 8}, Kind{"cut", 0},
                                      Kind{"bassSwap", 32}, Kind{"crossfade", 6.435}})
    {
        CAPTURE(type, beats);
        const auto changed = MixProject::info(mix.first, type, mix.clips[0], mix.clips[1], beats);
        mix.edit(MixProject::set(changed));
        CHECK(encode(mix.transitions()) == encode(Array{changed, last}));
        const auto revision = mix.bus.revision();
        success(mix.bus, MixProject::set(changed));
        CHECK(mix.bus.revision() == revision);
    }
    CHECK(mix.rest() == bare);

    const auto remove = [](const Id &id) {
        return execute({{"kind", "remove_transition_info"}, {"transitionId", id}});
    };
    mix.edit(remove(mix.second));
    const auto skipping = MixProject::info(mix.first, "cut", mix.clips[0], mix.clips[2], 0);
    mix.edit(MixProject::set(skipping));
    CHECK(encode(mix.transitions()) == encode(Array{skipping}));
    mix.edit(remove(mix.first));
    CHECK(encode(mix.project()) == bare);
}

TEST_CASE("An invalid transition is refused and changes nothing", "[transition_info]")
{
    MixProject mix;
    const auto good = mix.into(1, "crossfade");
    mix.edit(MixProject::set(good));
    const auto refuse = [&](Object fields, const char *field, const char *code) {
        // Whether it would change a transition or create one.
        for (const auto &id : {fields["id"].str(), mix.second})
        {
            if (id == mix.second && std::string_view(field) == "id")
                continue;
            // The new one also repeats the songs of the first, which is the last thing to be checked.
            fields["id"] = id;
            CAPTURE(encode(fields), field);
            rejected(mix.bus, MixProject::set(fields), code, std::string("command.") + field);
        }
    };
    const auto with = [&](const char *field, Json value) {
        auto fields = good;
        fields[field] = std::move(value);
        return fields;
    };
    refuse(with("type", "filter"), "type", "InvalidValue");
    using Kind = std::pair<const char *, double>;
    for (const auto &[type, beats] :
         {Kind{"fade", 0}, Kind{"fade", 1}, Kind{"fade", 3}, Kind{"fade", 4.5}, Kind{"fade", 16}, Kind{"cut", 4},
          Kind{"crossfade", 0}, Kind{"crossfade", -8}, Kind{"bassSwap", 0}, Kind{"bassSwap", 1e-10}})
    {
        auto fields = with("type", type);
        fields["lengthBeats"] = beats;
        refuse(fields, "lengthBeats", "InvalidValue");
    }
    for (const auto *field : {"fromClipId", "toClipId"})
    {
        refuse(with(field, "clip"), field, "InvalidId");
        refuse(with(field, generateId()), field, "NotFound");
        // Only clips are joined.
        refuse(with(field, mix.tracks[2]), field, "NotFound");
    }
    refuse(with("toClipId", mix.clips[0]), "toClipId", "InvalidValue");
    refuse(with("id", "transition"), "id", "InvalidId");
    refuse(with("id", mix.clips[2]), "id", "DuplicateId");
    // A new track does not say which field is wrong.
    rejected(mix.bus, execute({{"kind", "add_track"}, {"id", mix.first}, {"name", "Song"}}), "DuplicateId", "command");

    // A song leaves once and enters once.
    rejected(mix.bus, MixProject::set(MixProject::info(mix.second, "cut", mix.clips[0], mix.clips[2], 0)),
             "InvalidValue", "command.fromClipId");
    rejected(mix.bus, MixProject::set(MixProject::info(mix.second, "cut", mix.clips[2], mix.clips[1], 0)),
             "InvalidValue", "command.toClipId");

    for (const auto &id : {mix.second, mix.clips[0]})
        rejected(mix.bus, execute({{"kind", "remove_transition_info"}, {"transitionId", id}}), "NotFound",
                 "command.transitionId");
    rejected(mix.bus,
             encode(Object{{"op", "executeGroup"},
                           {"label", "Change"},
                           {"commands", Array{Object{{"kind", "remove_transition_info"}, {"transitionId", mix.first}},
                                              MixProject::command(with("lengthBeats", 0), "set_transition_info")}}}),
             "InvalidValue", "commands");
}

TEST_CASE("A transition leaves with either of its clips and stays through any other edit", "[transition_info]")
{
    MixProject mix;
    mix.join();
    const auto both = mix.transitions();
    const auto a = mix.clips[0], b = mix.clips[1], c = mix.clips[2];
    std::vector<Id> affected;
    mix.bus.addObserver([&](const ChangeEvent &event) { affected = event.affectedIds; });

    const auto removeTrack = [&](std::size_t song) {
        return Object{{"kind", "remove_track"}, {"trackId", mix.tracks[song]}};
    };
    const auto remove = [](const Id &clip) { return Object{{"kind", "delete_clip"}, {"clipId", clip}}; };
    const auto move = [&](const Id &clip, std::size_t track, double beat) {
        return Object{
            {"kind", "move_clip"}, {"clipId", clip}, {"targetTrackId", mix.tracks[track]}, {"startBeat", beat}};
    };
    for (const auto &[command, left] :
         {std::pair{remove(a), Array{both[1]}}, std::pair{remove(b), Array{}}, std::pair{remove(c), Array{both[0]}},
          std::pair{removeTrack(0), Array{both[1]}}, std::pair{removeTrack(1), Array{}}})
    {
        CAPTURE(encode(command));
        mix.edit(execute(command));
        CHECK(encode(mix.transitions()) == encode(left));
        // Whoever listens hears about the transitions that left, too.
        for (const auto &transition : both)
        {
            const bool stayed = std::ranges::any_of(
                left, [&](const Json &other) { return other["id"].str() == transition["id"].str(); });
            CHECK((std::ranges::count(affected, transition["id"].str()) == 1) != stayed);
        }
        success(mix.bus, R"({"op":"undo"})");
        CHECK(encode(mix.transitions()) == encode(both));
    }

    const auto copy = generateId();
    for (const Object &command :
         {move(b, 1, 500), move(b, 2, 90),
          Object{{"kind", "trim_clip"},
                 {"clipId", b},
                 {"startBeat", 90},
                 {"sourceOffsetSamples", 0},
                 {"lengthSamples", 24000}},
          Object{{"kind", "duplicate_clip"}, {"clipId", b}, {"newClipId", copy}, {"startBeat", 600}},
          Object{{"kind", "delete_clip"}, {"clipId", copy}},
          Object{{"kind", "set_clip_fades"}, {"clipId", b}, {"fadeInBeats", 0}, {"fadeOutBeats", 0}},
          Object{{"kind", "set_clip_speed"}, {"clipId", b}, {"speed", 1.25}},
          Object{{"kind", "set_project_tempo"}, {"bpm", 90}},
          Object{{"kind", "reorder_track"}, {"trackId", mix.tracks[0]}, {"newIndex", 2}},
          // The second song already moved to the third track.
          removeTrack(1)})
    {
        CAPTURE(encode(command));
        mix.edit(execute(command));
        CHECK(encode(mix.transitions()) == encode(both));
    }
    mix.edit(execute(removeTrack(2)));
    CHECK(mix.transitions().empty());
}

TEST_CASE("Dividing a clip leaves its entry on the left and its exit on the right", "[transition_info]")
{
    // How many beats of a song the whole passage takes, at its start and at its end. The rise and the fall of a "fade"
    // go beyond the beats that both songs share: ADR 0009 has the table.
    struct Passage
    {
        const char *type;
        double shared, fades, entry, exit;
    };
    const auto passage =
        GENERATE(Passage{"crossfade", 16, 16, 16, 16}, Passage{"bassSwap", 16, 8, 16, 16}, Passage{"fade", 2, 0, 3, 3},
                 Passage{"fade", 4, 0, 6, 5}, Passage{"fade", 8, 0, 12, 10}, Passage{"cut", 0, 0, 0, 0});
    // Stretched, the cut falls up to 2 samples away from the beat asked. An edge must not depend on that.
    const double speed = GENERATE(1.0, 0.963480963);
    CAPTURE(passage.type, passage.shared, speed);
    MixProject mix(passage.shared, passage.fades, speed);
    mix.join(passage.type);
    const auto entry = mix.into(1, passage.type), exit = mix.into(2, passage.type);

    const auto cut = [&](double beat, bool entryStays, bool exitStays) {
        CAPTURE(beat);
        const auto right = generateId();
        mix.edit(execute({{"kind", "split_clip"},
                          {"clipId", mix.clips[1]},
                          {"rightClipId", right},
                          {"splitBeat", mix.start(1) + beat}}));
        Array expected;
        if (entryStays)
            expected.push_back(entry);
        if (exitStays)
        {
            auto moved = exit;
            moved["fromClipId"] = right;
            expected.push_back(moved);
        }
        CHECK(encode(mix.transitions()) == encode(expected));
        // The sound stays as it was, with or without the transition.
        const auto parts = mix.project()["tracks"].array().at(1)["clips"].array();
        CHECK(parts.at(0)["fadeInBeats"].number() == passage.fades);
        CHECK(parts.at(1)["fadeOutBeats"].number() == passage.fades);
        success(mix.bus, R"({"op":"undo"})");
    };
    cut(50, true, true);
    if (passage.shared == 0)
    {
        cut(0.1, true, true);
        cut(99.9, true, true);
        return;
    }
    cut(passage.entry, true, true);
    cut(100 - passage.exit, true, true);
    for (const double inside : {0.1, passage.entry / 2, passage.entry - 0.1})
        cut(inside, false, true);
    for (const double inside : {passage.exit - 0.1, passage.exit / 2, 0.1})
        cut(100 - inside, true, false);
}

TEST_CASE("The change event carries the transitions that an edit touched", "[transition_info]")
{
    MixProject mix;
    std::string text;
    mix.bus.addObserver([&](const ChangeEvent &change) { text = encodeChange(mix.bus, change); });
    const auto changes = [&] {
        const auto event = parse(text);
        INFO(text);
        validate(event, definitions()["ChangeEvent"]);
        REQUIRE(event.has("changes"));
        return event["changes"];
    };
    const auto removed = [&] {
        const auto event = changes();
        std::set<std::string> ids;
        for (const auto &id : event["removed"].array())
            ids.insert(id.str());
        return ids;
    };
    const auto second = [&](const Id &from) {
        auto item = mix.into(2, "crossfade");
        item["fromClipId"] = from;
        return encode(Array{Object{{"index", 1}, {"item", item}}});
    };
    mix.join();
    CHECK(encode(changes()["transitions"]) == second(mix.clips[1]));

    const auto right = generateId();
    success(mix.bus, execute({{"kind", "split_clip"},
                              {"clipId", mix.clips[1]},
                              {"rightClipId", right},
                              {"splitBeat", mix.start(1) + 50}}));
    CHECK(encode(changes()["transitions"]) == second(right));
    success(mix.bus, execute({{"kind", "delete_clip"}, {"clipId", right}}));
    CHECK(removed() == std::set{right, mix.second});
    success(mix.bus, R"({"op":"undo"})");
    CHECK(encode(changes()["transitions"]) == second(right));
    CHECK(removed().empty());
    // What was inside a track leaves without being listed. A transition is not inside any track.
    success(mix.bus, execute({{"kind", "remove_track"}, {"trackId", mix.tracks[0]}}));
    CHECK(removed() == std::set{mix.tracks[0], mix.first});
}

TEST_CASE("An invalid queue command is refused, says which field is wrong and changes nothing", "[queue]")
{
    CommandBus bus;
    const auto media = generateId(), other = generateId(), track = generateId(), clip = generateId(),
               taken = generateId(), a = generateId(), b = generateId(), unknown = generateId();
    REQUIRE(bus.executeGroup("Setup",
                             {ImportMediaCommand{media, "a.wav", "", 480000}, ImportMediaCommand{other, "b.wav", "", 1},
                              AddTrackCommand{track, "Song"}, CreateClipCommand{clip, track, media, 0, 0, 480000},
                              CreateClipCommand{taken, track, media, 40, 0, 480000}, AddToQueueCommand{a, "a.mp3"},
                              AddToQueueCommand{b, "b.mp3"}, LinkQueueEntryCommand{b, media, taken}})
                .ok);
    const auto refuse = [&](const char *kind, Object fields, const char *code, const std::string &path) {
        fields.emplace("kind", kind);
        CAPTURE(encode(fields));
        rejected(bus, execute(fields), code, path);
    };

    const auto fileName = "a.mp3";
    refuse("add_to_queue", {{"id", "song"}, {"fileName", fileName}}, "InvalidId", "command.id");
    for (const auto &id : {a, clip, media})
        refuse("add_to_queue", {{"id", id}, {"fileName", fileName}}, "DuplicateId", "command.id");
    refuse("add_track", {{"id", a}, {"name", "Song"}}, "DuplicateId", "command");
    // The folder would tell who made the project.
    for (const auto *name : {"", "  ", "C:\\Músicas\\a.mp3", "Músicas/a.mp3"})
        refuse("add_to_queue", {{"id", unknown}, {"fileName", name}}, "InvalidValue", "command.fileName");

    const auto putBack = [&](const Id &replaced) {
        return Object{{"id", unknown}, {"fileName", fileName}, {"replacesEntryId", replaced}};
    };
    refuse("add_to_queue", putBack("song"), "InvalidId", "command.replacesEntryId");
    refuse("add_to_queue", putBack(clip), "NotFound", "command.replacesEntryId");
    refuse("add_to_queue", putBack(unknown), "InvalidValue", "command.replacesEntryId");
    REQUIRE(bus.execute(AddToQueueCommand{generateId(), "b.mp3", b}).ok);
    refuse("add_to_queue", putBack(b), "InvalidValue", "command.replacesEntryId");

    // Only entries have a place in the queue.
    for (const auto &[id, code] :
         {std::pair{Id("song"), "InvalidId"}, std::pair{unknown, "NotFound"}, std::pair{clip, "NotFound"}})
    {
        refuse("move_in_queue", {{"entryId", id}}, code, "command.entryId");
        refuse("move_in_queue", {{"entryId", a}, {"afterId", id}}, code, "command.afterId");
        refuse("remove_from_queue", {{"entryId", id}}, code, "command.entryId");
        refuse("set_queue_fixed", {{"entryId", id}, {"fixed", true}}, code, "command.entryId");
        refuse("link_queue_entry", {{"entryId", id}, {"mediaId", media}}, code, "command.entryId");
        refuse("link_queue_entry", {{"entryId", a}, {"mediaId", id}}, code, "command.mediaId");
    }
    refuse("move_in_queue", {{"entryId", a}, {"afterId", a}}, "InvalidValue", "command.afterId");

    const auto link = [&](const Id &mediaId, const Id &clipId) {
        return Object{{"entryId", a}, {"mediaId", mediaId}, {"clipId", clipId}};
    };
    refuse("link_queue_entry", link(media, "clip"), "InvalidId", "command.clipId");
    refuse("link_queue_entry", link(media, track), "NotFound", "command.clipId");
    refuse("link_queue_entry", link(other, clip), "InvalidValue", "command.clipId");
    // One clip is one place in the queue, even when the song is there twice.
    refuse("link_queue_entry", link(media, taken), "InvalidValue", "command.clipId");
}

TEST_CASE("A chosen transition goes through the contract, and an invalid one says which field is wrong",
          "[queue][choice]")
{
    CommandBus bus;
    const auto a = generateId(), b = generateId(), c = generateId();
    REQUIRE(bus.executeGroup("Setup", {AddToQueueCommand{a, "a.mp3"}, AddToQueueCommand{b, "b.mp3"},
                                       AddToQueueCommand{c, "c.mp3"}})
                .ok);
    std::string text;
    bus.addObserver([&](const ChangeEvent &change) { text = encodeChange(bus, change); });
    // What the last event says about the queue, and the entry in a new reading of the project.
    const auto told = [&] {
        const auto event = parse(text);
        INFO(text);
        validate(event, definitions()["ChangeEvent"]);
        return encode(event["changes"]["queue"]);
    };
    const auto read = [&](std::size_t index) {
        const auto project = success(bus, R"({"op":"readProject"})")["project"];
        validate(project, definitions()["ProjectSnapshot"]);
        return encode(project["queue"].array().at(index));
    };
    const auto choose = [&](const Id &entry, Json type, Json beats, const Id &previous) {
        return Object{{"kind", "set_chosen_transition"},
                      {"entryId", entry},
                      {"chosenTransition",
                       Object{{"type", std::move(type)}, {"beats", std::move(beats)}, {"previousEntryId", previous}}}};
    };
    const Object plain{{"id", b}, {"fileName", "b.mp3"}, {"fixed", false}};
    for (const auto &[type, beats] :
         {std::pair{"bassSwap", 32.0}, std::pair{"crossfade", 6.2}, std::pair{"fade", 8.0}, std::pair{"cut", 0.0}})
    {
        auto entry = plain;
        entry.emplace("chosenTransition", Object{{"type", type}, {"beats", beats}, {"previousEntryId", a}});
        success(bus, execute(choose(b, type, beats, a)));
        CHECK(read(1) == encode(entry));
        CHECK(told() == encode(Array{Object{{"index", 1}, {"item", entry}}}));
    }

    const std::string field = "command.chosenTransition";
    const auto refuse = [&](const Object &command, const char *code, const std::string &path) {
        CAPTURE(encode(command));
        rejected(bus, execute(command), code, path);
    };
    refuse(choose("song", "cut", 0, a), "InvalidId", "command.entryId");
    refuse(choose(generateId(), "cut", 0, a), "NotFound", "command.entryId");
    // The model only says that the choice is wrong. The shape of it is checked field by field.
    refuse(choose(b, "cut", 0, "song"), "InvalidId", field);
    refuse(choose(b, "cut", 0, generateId()), "NotFound", field);
    refuse(choose(b, "cut", 0, b), "InvalidValue", field);
    refuse(choose(c, "cut", 0, a), "InvalidValue", field);
    refuse(choose(b, "cut", 4, a), "InvalidValue", field);
    refuse(choose(b, "fade", 3, a), "InvalidValue", field);
    refuse(choose(b, 1, 0, a), "WrongType", field + ".type");
    refuse(choose(b, "cut", "0", a), "WrongType", field + ".beats");
    for (const auto *key : {"type", "beats", "previousEntryId"})
    {
        auto command = choose(b, "cut", 0, a);
        auto choice = command["chosenTransition"].object();
        choice.erase(key);
        command["chosenTransition"] = choice;
        refuse(command, "MissingField", field + "." + key);
    }

    // The song that leaves is in `removed`, and the one that lost its choice arrives without it.
    success(bus, execute({{"kind", "remove_from_queue"}, {"entryId", a}}));
    CHECK(told() == encode(Array{Object{{"index", 0}, {"item", plain}}}));
    success(bus, R"({"op":"undo"})");
    success(bus, execute({{"kind", "set_chosen_transition"}, {"entryId", b}}));
    CHECK(read(1) == encode(plain));
}

TEST_CASE("Every wire edit matches the typed edit, including undo and redo")
{
    auto a = generateId(), b = generateId(), media = generateId(), clip = generateId(), copy = generateId(),
         right = generateId(), entry = generateId(), exit = generateId(), song = generateId(), other = generateId();
    auto bus1 = generateId(), bus2 = generateId(), fx = generateId(), second = generateId();
    auto sameTrackCopy = generateId(), again = generateId();
    constexpr std::int64_t maxSamples = 9007199254740991LL;
    struct Step
    {
        Command command;
        Object fields;
    };
    const std::vector<Step> steps{
        {AddTrackCommand{a, "A"}, {{"id", a}, {"name", "A"}}},
        {AddTrackCommand{b, "B"}, {{"id", b}, {"name", "B"}}},
        {RenameTrackCommand{a, "São\n\"🎵\""}, {{"trackId", a}, {"name", "São\n\"🎵\""}}},
        {ReorderTrackCommand{a, 1}, {{"trackId", a}, {"newIndex", 1}}},
        {ImportMediaCommand{media, "a.wav", "abc", maxSamples},
         {{"id", media}, {"path", "a.wav"}, {"hash", "abc"}, {"durationSamples", maxSamples}}},
        {SetMediaMetadataCommand{media, "Maré", "João"}, {{"mediaId", media}, {"title", "Maré"}, {"artist", "João"}}},
        {CreateClipCommand{clip, a, media, 1.25, 17, 96000, 0.25, 0.5},
         {{"id", clip},
          {"trackId", a},
          {"mediaId", media},
          {"startBeat", 1.25},
          {"sourceOffsetSamples", 17},
          {"lengthSamples", 96000},
          {"fadeInBeats", 0.25},
          {"fadeOutBeats", 0.5}}},
        {MoveClipCommand{clip, b, 2.5}, {{"clipId", clip}, {"targetTrackId", b}, {"startBeat", 2.5}}},
        {TrimClipCommand{clip, 3, 37, 72000},
         {{"clipId", clip}, {"startBeat", 3}, {"sourceOffsetSamples", 37}, {"lengthSamples", 72000}}},
        {SetClipFadesCommand{clip, 0.1, 0.3}, {{"clipId", clip}, {"fadeInBeats", 0.1}, {"fadeOutBeats", 0.3}}},
        {SetClipSpeedCommand{clip, 1.25}, {{"clipId", clip}, {"speed", 1.25}}},
        {SetClipPitchCommand{clip, -2}, {{"clipId", clip}, {"pitchSemitones", -2}}},
        {SetClipStemLevelsCommand{clip, {{"drums", {{0, 0}, {96000, -120}}}}},
         {{"clipId", clip},
          {"stemLevels",
           Object{{"drums", Array{Object{{"sample", 0}, {"db", 0}}, Object{{"sample", 96000}, {"db", -120}}}}}}}},
        {DuplicateClipCommand{clip, copy, 9, a},
         {{"clipId", clip}, {"newClipId", copy}, {"startBeat", 9}, {"targetTrackId", a}}},
        {DuplicateClipCommand{clip, sameTrackCopy, 12},
         {{"clipId", clip}, {"newClipId", sameTrackCopy}, {"startBeat", 12}}},
        {SetTransitionInfoCommand{entry, TransitionType::BassSwap, copy, clip, 16.5},
         {{"id", entry}, {"type", "bassSwap"}, {"fromClipId", copy}, {"toClipId", clip}, {"lengthBeats", 16.5}}},
        {SetTransitionInfoCommand{entry, TransitionType::Fade, copy, clip, 8},
         {{"id", entry}, {"type", "fade"}, {"fromClipId", copy}, {"toClipId", clip}, {"lengthBeats", 8}}},
        {SetTransitionInfoCommand{exit, TransitionType::Crossfade, clip, sameTrackCopy, 0.75},
         {{"id", exit},
          {"type", "crossfade"},
          {"fromClipId", clip},
          {"toClipId", sameTrackCopy},
          {"lengthBeats", 0.75}}},
        {SetTransitionInfoCommand{exit, TransitionType::Cut, clip, sameTrackCopy, 0},
         {{"id", exit}, {"type", "cut"}, {"fromClipId", clip}, {"toClipId", sameTrackCopy}, {"lengthBeats", 0}}},
        {SplitClipCommand{clip, right, 4.25}, {{"clipId", clip}, {"rightClipId", right}, {"splitBeat", 4.25}}},
        {RemoveTransitionInfoCommand{entry}, {{"transitionId", entry}}},
        {AddToQueueCommand{song, "Música.mp3"}, {{"id", song}, {"fileName", "Música.mp3"}}},
        {AddToQueueCommand{other, "a.wav"}, {{"id", other}, {"fileName", "a.wav"}}},
        {AddToQueueCommand{again, "a.wav", other}, {{"id", again}, {"fileName", "a.wav"}, {"replacesEntryId", other}}},
        {LinkQueueEntryCommand{song, media}, {{"entryId", song}, {"mediaId", media}}},
        {LinkQueueEntryCommand{song, media, copy}, {{"entryId", song}, {"mediaId", media}, {"clipId", copy}}},
        {MoveInQueueCommand{song, other}, {{"entryId", song}, {"afterId", other}}},
        {SetChosenTransitionCommand{song, ChosenTransition{TransitionType::Crossfade, 16.5, other}},
         {{"entryId", song},
          {"chosenTransition", Object{{"type", "crossfade"}, {"beats", 16.5}, {"previousEntryId", other}}}}},
        {SetChosenTransitionCommand{song}, {{"entryId", song}}},
        {MoveInQueueCommand{song, std::nullopt, false}, {{"entryId", song}, {"fixed", false}}},
        {SetQueueShuffleCommand{true}, {{"enabled", true}}},
        {SetQueueFixedCommand{other, true}, {{"entryId", other}, {"fixed", true}}},
        {RemoveFromQueueCommand{other}, {{"entryId", other}}},
        {DeleteClipCommand{right}, {{"clipId", right}}},
        {SetVolumeCommand{a, -4.75}, {{"targetId", a}, {"volumeDb", -4.75}}},
        {SetPanCommand{a, 0.75}, {{"targetId", a}, {"pan", 0.75}}},
        {SetMuteCommand{a, true}, {{"targetId", a}, {"mute", true}}},
        {SetSoloCommand{b, true}, {{"targetId", b}, {"solo", true}}},
        {AddBusCommand{bus1, "Mix"}, {{"id", bus1}, {"name", "Mix"}}},
        {AddBusCommand{bus2, "Saída"}, {{"id", bus2}, {"name", "Saída"}}},
        {RouteTrackCommand{a, bus1}, {{"trackId", a}, {"outputId", bus1}}},
        {RouteBusCommand{bus1, bus2}, {{"busId", bus1}, {"outputId", bus2}}},
        {AddEffectCommand{fx, bus1, "eq3", {{"lowGainDb", -6}, {"midGainDb", 2}}},
         {{"id", fx}, {"targetId", bus1}, {"type", "eq3"}, {"params", Object{{"lowGainDb", -6}, {"midGainDb", 2}}}}},
        {AddEffectCommand{second, bus1, "delay", {}},
         {{"id", second}, {"targetId", bus1}, {"type", "delay"}, {"params", Object{}}}},
        {ReorderEffectCommand{bus1, fx, 1}, {{"targetId", bus1}, {"effectId", fx}, {"newIndex", 1}}},
        {SetEffectParamsCommand{bus1, fx, {{"lowGainDb", 3.5}}},
         {{"targetId", bus1}, {"effectId", fx}, {"params", Object{{"lowGainDb", 3.5}}}}},
        {RemoveEffectCommand{bus1, second}, {{"targetId", bus1}, {"effectId", second}}},
        {AddAutomationPointsCommand{a, "volumeDb", {{8.5, -12.25}, {4, 3}}},
         {{"targetId", a}, {"param", "volumeDb"}, {"points", Array{Array{8.5, -12.25}, Array{4, 3}}}}},
        {AddAutomationPointsCommand{"master", "volumeDb", {{2, -1.5}}},
         {{"targetId", "master"}, {"param", "volumeDb"}, {"points", Array{Json{Array{2, -1.5}}}}}},
        {ClearAutomationCommand{a, "volumeDb"}, {{"targetId", a}, {"param", "volumeDb"}}},
        {SetProjectTempoCommand{129.5}, {{"bpm", 129.5}}},
        {SetTimeSignatureCommand{7, 8}, {{"numerator", 7}, {"denominator", 8}}},
        {RemoveBusCommand{bus2}, {{"busId", bus2}}},
        {RemoveTrackCommand{b}, {{"trackId", b}}},
    };

    CommandBus bus;
    auto direct = CommandBus::create({bus.snapshot().id});
    const std::set<std::pair<std::string, std::string>> optional{
        {"add_to_queue", "replacesEntryId"}, {"duplicate_clip", "targetTrackId"},
        {"link_queue_entry", "clipId"},      {"move_in_queue", "afterId"},
        {"move_in_queue", "fixed"},          {"set_chosen_transition", "chosenTransition"}};
    std::set<std::string> covered;
    for (auto &[typed, fields] : steps)
    {
        std::string name(commandName(typed));
        CAPTURE(name);
        covered.insert(name);
        auto command = fields;
        command.emplace("kind", name);
        auto before = bus.snapshot();
        auto invalid = command;
        invalid.emplace("extra", true);
        rejected(bus, execute(invalid), "UnknownField", "command.extra");
        for (auto &[key, value] : fields)
        {
            invalid = command;
            invalid[key] = Json{};
            rejected(bus, execute(invalid), "WrongType", "command." + key);
            if (optional.contains({name, key}))
                continue;
            invalid.erase(key);
            rejected(bus, execute(invalid), "MissingField", "command." + key);
        }
        REQUIRE(direct.bus->execute(typed).ok);
        success(bus, execute(command));
        auto after = bus.snapshot();
        REQUIRE(after == direct.bus->snapshot());
        REQUIRE(after != before);
        auto result = success(bus, R"({"op":"readProject"})");
        validate(result["project"], definitions()["ProjectSnapshot"]);
        if (!after.media.empty())
            REQUIRE(result["project"]["media"].array()[0]["durationSamples"].number() == maxSamples);
        success(bus, R"({"op":"undo"})");
        REQUIRE(bus.snapshot() == before);
        rejected(bus, R"({"op":"bad"})", "UnknownOperation", "op");
        success(bus, R"({"op":"redo"})");
        REQUIRE(bus.snapshot() == after);
    }
    REQUIRE(covered.size() == std::variant_size_v<Command>);
}

template <std::size_t... I> auto engineNames(std::index_sequence<I...>)
{
    return std::set<std::string_view>{commandName(Command(std::in_place_index<I>))...};
}
TEST_CASE("The schema covers the entire bus and uses its limits")
{
    auto &defs = definitions();
    std::set<std::string_view> names;
    for (auto &branch : defs["Command"]["oneOf"].array())
        names.insert(defs[branch["$ref"].str().substr(8)]["properties"]["kind"]["const"].str());
    REQUIRE(names == engineNames(std::make_index_sequence<std::variant_size_v<Command>>{}));
    auto limits = [&](const char *name, double lo, double hi) {
        REQUIRE(defs[name]["minimum"].number() == lo);
        REQUIRE(defs[name]["maximum"].number() == hi);
    };
    limits("VolumeDb", kMinVolumeDb, kMaxVolumeDb);
    limits("Pan", kMinPan, kMaxPan);
    limits("Bpm", kMinBpm, kMaxBpm);
    limits("ClipSpeed", kMinClipSpeed, kMaxClipSpeed);
    limits("ClipPitch", kMinClipPitchSemitones, kMaxClipPitchSemitones);
    limits("VoiceSemitones", -kMaxVoiceSemitones, kMaxVoiceSemitones);
    limits("MashupVolumeDb", -kMaxMashupVolumeDb, kMaxMashupVolumeDb);
    limits("Numerator", kMinTimeSignatureNumerator, kMaxTimeSignatureNumerator);
    std::set<int> allowed;
    for (auto &n : defs["Denominator"]["enum"].array())
    {
        REQUIRE(isValidTimeSignatureDenominator(static_cast<int>(n.number())));
        allowed.insert(static_cast<int>(n.number()));
    }
    for (int n = 0; n <= 128; ++n)
        REQUIRE(allowed.contains(n) == isValidTimeSignatureDenominator(n));
}

// One entry for each effect and one for each of its parameters, with all that a screen needs to draw the control.
std::set<std::string> engineEffects()
{
    // The engine tells the unit only by the end of the name. Any other parameter has no unit.
    const std::pair<const char *, const char *> units[] = {{"Db", "dB"}, {"Hz", "Hz"}, {"Ms", "ms"}};
    std::set<std::string> entries;
    for (const auto &effect : effectTypes())
    {
        const std::string type(effect.type);
        entries.insert(type);
        for (const auto &param : effect.params)
        {
            Object data{{"type", "number"},
                        {"minimum", param.minValue},
                        {"maximum", param.maxValue},
                        {"default", param.defaultValue},
                        {"acceptsCurve", param.acceptsCurve}};
            for (const auto &[ending, unit] : units)
                if (param.name.ends_with(ending))
                    data.emplace("unit", unit);
            entries.insert(type + "." + std::string(param.name) + " " + encode(data));
        }
    }
    return entries;
}
std::set<std::string> contractEffects()
{
    std::set<std::string> entries;
    if (!definitions().has("EffectTypes"))
        return entries;
    for (const auto &[type, effect] : definitions()["EffectTypes"]["properties"].object())
    {
        entries.insert(type);
        for (const auto &[name, param] : effect["properties"].object())
        {
            // Everything but the text must match, so a misspelled keyword does not go unnoticed.
            auto data = param.object();
            data.erase("description");
            entries.insert(type + "." + name + " " + encode(data));
        }
    }
    return entries;
}
TEST_CASE("The contract lists the effects of the engine, no more and no less", "[effect_types]")
{
    const auto engine = engineEffects(), contract = contractEffects();
    std::vector<std::string> missing, unknown;
    std::set_difference(engine.begin(), engine.end(), contract.begin(), contract.end(), std::back_inserter(missing));
    std::set_difference(contract.begin(), contract.end(), engine.begin(), engine.end(), std::back_inserter(unknown));
    CHECK(missing == std::vector<std::string>{});
    CHECK(unknown == std::vector<std::string>{});
}

TEST_CASE("The engine, and not the schema, still refuses an invalid effect", "[effect_types]")
{
    CommandBus bus;
    const auto eq = generateId();
    REQUIRE(bus.execute(AddEffectCommand{eq, "master", "eq3", {}}).ok);
    const auto add = [](const std::string &id, const char *type, Object params) {
        return execute({{"kind", "add_effect"},
                        {"id", id},
                        {"targetId", "master"},
                        {"type", type},
                        {"params", std::move(params)}});
    };
    const auto set = [&](Object params) {
        return execute(
            {{"kind", "set_effect_params"}, {"targetId", "master"}, {"effectId", eq}, {"params", std::move(params)}});
    };
    rejected(bus, add(generateId(), "chorus", {}), "InvalidValue", "command");
    // With two errors, the id still comes first.
    rejected(bus, add("x", "chorus", {}), "InvalidId", "command");
    rejected(bus, add(eq, "eq3", {{"lowGainDb", 25}}), "DuplicateId", "command");
    rejected(bus, add(generateId(), "eq3", {{"wetMix", 0}}), "InvalidValue", "command");
    rejected(bus, add(generateId(), "eq3", {{"lowGainDb", 25}}), "OutOfRange", "command");
    rejected(bus, set({{"wetMix", 0}}), "InvalidValue", "command");
    rejected(bus, set({{"lowGainDb", 25}}), "OutOfRange", "command");
    rejected(bus, set({}), "InvalidValue", "command.params");
}

TEST_CASE("A project populated outside the bridge cannot silently lose sample precision")
{
    CommandBus bus;
    REQUIRE(bus.execute(ImportMediaCommand{generateId(), "a.wav", "", 9007199254740993LL}).ok);
    rejected(bus, R"({"op":"readProject"})", "OutOfRange", "project.media[0].durationSamples");
}

TEST_CASE("Malformed and imprecise requests never reach the bus")
{
    CommandBus bus;
    for (auto text : {"", "{", R"({"op":"undo"}junk)", R"({"op":"undo","op":"redo"})", R"({"op":"\ud800"})",
                      R"({"op":NaN})", R"({"op":1e999})", R"({"op":01})", R"({"op":true,})"})
        rejected(bus, text, "InvalidJson", "$");
    rejected(bus, std::string(40, '[') + std::string(40, ']'), "TooDeep", "$");
    rejected(bus, std::string(1024 * 1024 + 1, ' '), "TooLarge", "$");
    rejected(bus, "{\"op\":\"\xc0\x80\"}", "InvalidUtf8", "$");
    rejected(bus, R"({"op":"execute","command":{"kind":"missing"}})", "UnknownCommand", "command.kind");
    auto prefix = std::string(R"({"op":"execute","command":{"kind":"import_media","id":")") + generateId() +
                  R"(","path":"a","hash":"","durationSamples":)";
    for (auto number : {"1.25", "9007199254740990.9", "1e-1"})
        rejected(bus, prefix + number + "}}", "WrongType", "command.durationSamples");
    rejected(bus, prefix + "9007199254740992}}", "OutOfRange", "command.durationSamples");
    success(bus, prefix + "9007199254740991}}");
    REQUIRE(bus.snapshot().media.front().durationSamples == 9007199254740991LL);
}

TEST_CASE("Underflow rounds to zero only for floating point fields")
{
    CommandBus bus;
    SECTION("floating point")
    {
        success(bus, R"({"op":"execute","command":{"kind":"set_volume","targetId":"master","volumeDb":-1e-400}})");
        REQUIRE(parse("1e-400").number() == 0);
        REQUIRE(parse("5e-324").number() > 0);
        // A mantissa as long as the request limit allows must not outweigh the exponent.
        const std::string zeros(1'000'000, '0');
        REQUIRE(parse("1" + zeros + "e-10000000").number() == 0);
        REQUIRE_THROWS(parse("0." + zeros + "1e10000000"));
        REQUIRE_THROWS(parse("1e999"));
    }
    SECTION("integer")
    {
        rejected(bus, R"({"op":"execute","command":{"kind":"set_time_signature","numerator":1e-400,"denominator":4}})",
                 "WrongType", "command.numerator");
    }
}

TEST_CASE("Optional media tags survive a project round trip")
{
    CommandBus bus;
    Object command{{"kind", "import_media"},   {"id", generateId()}, {"path", "media/test.wav"}, {"hash", "abc"},
                   {"durationSamples", 48000}, {"artist", "Grupo"},  {"title", "Manhã"}};
    success(bus, execute(command));
    const auto saved = success(bus, R"({"op":"readProject"})");
    const auto reopened = decodeSnapshot(saved["project"]);
    REQUIRE(reopened == bus.snapshot());
    REQUIRE(reopened.media.front().title == "Manhã");
    REQUIRE(reopened.media.front().artist == "Grupo");
}

TEST_CASE("The page reads what a mashup was made from, and only the app writes it")
{
    CommandBus bus;
    const Id id = generateId(), voice = generateId(), base = generateId();
    REQUIRE(bus.execute(ImportMediaCommand{
                            id, "media/m.wav", "", 1152000, "Voz de A com a base de B", "",
                            MashupRecipe{{voice, 480000, 1632000}, {base, 96000, 1248000}, 0.96875, -1, 3.5, -1.25}})
                .ok);
    const auto saved = success(bus, R"({"op":"readProject"})")["project"];
    CHECK(decodeSnapshot(saved) == bus.snapshot());
    const auto &media = saved["media"].array().front();
    const auto excerpt = [](const Id &song, int start, int end) {
        return Json(Object{{"mediaId", song}, {"startSample", start}, {"endSample", end}});
    };
    CHECK(encode(media["mashup"]) == encode(Object{{"voice", excerpt(voice, 480000, 1632000)},
                                                   {"base", excerpt(base, 96000, 1248000)},
                                                   {"voiceSpeed", 0.96875},
                                                   {"voiceSemitones", -1},
                                                   {"voiceVolumeDb", 3.5},
                                                   {"baseVolumeDb", -1.25},
                                                   {"bridge", false}}));

    auto command = media.object();
    command["kind"] = "import_media";
    command["id"] = generateId();
    rejected(bus, execute(command), "UnknownField", "command.mashup");
}

TEST_CASE("Jobs are started, listed and cancelled through the contract")
{
    CommandBus bus;
    std::vector<Json> events;
    JobManager::Options options;
    options.workers = 1;
    options.prepare = [](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
        const auto &selfTest = std::get<SelfTestJob>(request);
        if (selfTest.steps == 999)
            return JobError{ErrorCode::NotFound, "job.steps", "Refused while preparing"};
        return selfTestJob(selfTest);
    };
    options.onChange = [&](const JobStatus &status) {
        events.push_back(parse(encodeJob(status)));
        validate(events.back(), definitions()["Job"]);
    };
    JobManager jobs(bus, options);
    const auto call = [&](const std::string &text) {
        auto reply = parse(handleRequest(bus, text, &jobs));
        INFO(encode(reply));
        validate(reply, definitions()["Response"]);
        REQUIRE(reply["revision"].number() == 0);
        return reply;
    };
    const auto refused = [&](const std::string &text, const std::string &code, const std::string &path) {
        const auto reply = call(text);
        REQUIRE_FALSE(reply["ok"].boolean());
        REQUIRE(reply["error"]["code"].str() == code);
        REQUIRE(reply["error"]["path"].str() == path);
    };
    const auto start = [](int steps, int stepMs, bool fail) {
        return encode(
            Object{{"op", "startJob"},
                   {"job", Object{{"kind", "self_test"}, {"steps", steps}, {"stepMs", stepMs}, {"fail", fail}}}});
    };
    const auto finish = [&](const std::string &id) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;)
        {
            jobs.pump();
            const auto reply = call(R"({"op":"listJobs"})");
            REQUIRE(reply["jobsRevision"].number() == jobs.revision());
            for (auto &job : reply["jobs"].array())
                if (job["id"].str() == id && job["state"].str() != "queued" && job["state"].str() != "running")
                    return job;
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };

    refused(start(0, 0, false), "OutOfRange", "job.steps");
    refused(start(1, 101, false), "OutOfRange", "job.stepMs");
    refused(start(999, 0, false), "NotFound", "job.steps");
    refused(R"({"op":"startJob","job":{"kind":"missing"}})", "UnknownCommand", "job.kind");
    refused(R"({"op":"startJob"})", "MissingField", "job");
    refused(R"({"op":"cancelJob","jobId":"nobody"})", "NotFound", "jobId");
    REQUIRE(call(R"({"op":"listJobs"})")["jobs"].array().empty());
    REQUIRE(events.empty());
    rejected(bus, R"({"op":"listJobs"})", "JobUnavailable", "op");

    const auto done = finish(call(start(3, 0, false))["jobId"].str());
    REQUIRE(done["state"].str() == "done");
    REQUIRE(done["progress"].number() == 1);
    REQUIRE(done["result"]["kind"].str() == "self_test");
    REQUIRE(done["result"]["steps"].number() == 3);
    REQUIRE_FALSE(done.has("error"));

    const auto failed = finish(call(start(1, 0, true))["jobId"].str());
    REQUIRE(failed["state"].str() == "failed");
    REQUIRE(failed["error"]["path"].str() == "job.fail");
    REQUIRE_FALSE(failed.has("result"));

    const auto id = call(start(1000, 10, false))["jobId"].str();
    REQUIRE(call(encode(Object{{"op", "cancelJob"}, {"jobId", id}}))["ok"].boolean());
    REQUIRE(finish(id)["state"].str() == "cancelled");
    REQUIRE(events.back()["id"].str() == id);
    REQUIRE(events.back()["state"].str() == "cancelled");
}

TEST_CASE("Closing a drag through the contract releases the results that waited for it")
{
    CommandBus bus;
    std::atomic<int> wakes = 0;
    JobManager::Options options;
    options.wake = [&] { ++wakes; };
    JobManager jobs(bus, options);
    REQUIRE(parse(handleRequest(bus, R"({"op":"beginTransaction","label":"Drag"})", &jobs))["ok"].boolean());
    JobDefinition definition;
    definition.editsProject = true;
    definition.run = [](JobContext &) -> JobOutcome {
        return JobSuccess{SelfTestResult{1}, "Import", {AddTrackCommand{generateId(), "A"}}};
    };
    REQUIRE(std::holds_alternative<Id>(jobs.start(definition)));
    // The pump clears the pending wake-up, so only the end of the drag can ask for another one.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (jobs.list().front().cancellable || wakes > 0)
    {
        wakes = 0;
        jobs.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        REQUIRE(std::chrono::steady_clock::now() < deadline);
    }
    const auto op = GENERATE(std::string("commitTransaction"), std::string("undo"), std::string("redo"));
    handleRequest(bus, R"({"op":"readProject"})", &jobs);
    REQUIRE(wakes == 0);
    handleRequest(bus, "{\"op\":\"" + op + "\"}", &jobs);
    REQUIRE(wakes == 1);
    REQUIRE(bus.snapshot().tracks.empty());
    jobs.pump();
    REQUIRE(jobs.list().front().state == JobState::Done);
    REQUIRE(bus.snapshot().tracks.size() == 1);
}

TEST_CASE("Every engine error, job state and job kind has a name in the contract")
{
    JobStatus status;
    status.id = generateId();
    for (int code = 0; code <= static_cast<int>(ErrorCode::InternalError); ++code)
        for (int state = 0; state <= static_cast<int>(JobState::Cancelled); ++state)
        {
            status.state = static_cast<JobState>(state);
            status.error = JobError{static_cast<ErrorCode>(code), "", "message"};
            validate(parse(encodeJob(status)), definitions()["Job"]);
        }
    for (int kind = 0; kind <= static_cast<int>(JobKind::DownloadStemModel); ++kind)
    {
        status.kind = static_cast<JobKind>(kind);
        validate(parse(encodeJob(status)), definitions()["Job"]);
    }
}

TEST_CASE("Groups are atomic and a drag creates one undo step")
{
    CommandBus bus;
    auto id = generateId();
    Object track{{"kind", "add_track"}, {"id", id}, {"name", "Voz"}};
    auto group = [&](Object second) {
        return encode(Object{{"op", "executeGroup"}, {"label", "Group"}, {"commands", Array{track, second}}});
    };
    rejected(bus, group(track), "DuplicateId", "commands");
    rejected(bus, group(Object{{"kind", "set_project_tempo"}, {"bpm", false}}), "WrongType", "commands[1].bpm");
    Json event;
    bus.addObserver([&](const ChangeEvent &e) { event = parse(encodeChange(bus, e)); });
    success(bus, group(Object{{"kind", "set_pan"}, {"targetId", id}, {"pan", 0.25}}));
    validate(event, definitions()["ChangeEvent"]);
    REQUIRE(event.has("projectId"));
    REQUIRE(event["projectId"].str() == bus.snapshot().id);
    REQUIRE(event["revision"].number() == 1);
    REQUIRE(event["affectedIds"].array().front().str() == id);
    REQUIRE(event["canUndo"].boolean());
    auto before = bus.snapshot();
    success(bus, R"({"op":"beginTransaction","label":"Drag"})");
    for (double pan : {0.5, 0.75})
        success(bus, execute({{"kind", "set_pan"}, {"targetId", id}, {"pan", pan}}));
    success(bus, R"({"op":"commitTransaction"})");
    success(bus, R"({"op":"undo"})");
    REQUIRE(bus.snapshot() == before);
    success(bus, R"({"op":"undo"})");
    REQUIRE(bus.snapshot().tracks.empty());
    REQUIRE(event["canRedo"].boolean());
}
struct FakeTransport final : Transport
{
    Status current{State::stopped, 0, 48000, true};
    std::vector<std::string> calls;
    std::optional<CommandError> play() override
    {
        calls.push_back("play");
        if (!current.outputReady)
            return CommandError{ErrorCode::AudioUnavailable, "Nenhuma saída de som."};
        current.state = State::playing;
        return std::nullopt;
    }
    std::optional<CommandError> pause() override
    {
        calls.push_back("pause");
        current.state = State::paused;
        return std::nullopt;
    }
    std::optional<CommandError> stop() override
    {
        calls.push_back("stop");
        current = {State::stopped, 0, current.sampleRate, current.outputReady};
        return std::nullopt;
    }
    std::optional<CommandError> seek(std::int64_t sample) override
    {
        calls.push_back("seek " + std::to_string(sample));
        current.sample = sample;
        return std::nullopt;
    }
    Status status() const override
    {
        return current;
    }
};

Json reply(CommandBus &bus, BridgeServices &services, const std::string &text)
{
    std::optional<std::string> answer;
    handleRequest(bus, text, services, [&](std::string value) {
        REQUIRE_FALSE(answer);
        answer = std::move(value);
    });
    REQUIRE(answer);
    INFO(*answer);
    auto result = parse(*answer);
    validate(result, definitions()["Response"]);
    return result;
}

TEST_CASE("A missing playback engine is distinct from a missing output device")
{
    CommandBus bus;
    rejected(bus, R"({"op":"play"})", "AudioEngineUnavailable", "op");
    rejected(bus, R"({"op":"readTransport"})", "AudioEngineUnavailable", "op");
}

TEST_CASE("A session without analyses refuses to read them")
{
    CommandBus bus;
    rejected(bus, R"({"op":"readAnalysis","mediaId":"a"})", "Unavailable", "op");
    rejected(bus, R"({"op":"readAnalysis"})", "MissingField", "mediaId");
    rejected(bus, R"({"op":"readSpectrum","mediaId":"a","range":{"startSample":0,"endSample":1}})", "Unavailable",
             "op");
    rejected(bus, R"({"op":"readSpectrum","mediaId":"a"})", "MissingField", "range");
}

TEST_CASE("A session that cannot separate songs refuses to read the model")
{
    CommandBus bus;
    rejected(bus, R"({"op":"readStemModel"})", "Unavailable", "op");
}

TEST_CASE("Transport requests reach the session without touching the project")
{
    CommandBus bus;
    FakeTransport transport;
    BridgeServices services;
    services.transport = &transport;
    success(bus, execute({{"kind", "add_track"}, {"id", generateId()}, {"name", "A"}}));
    const auto before = bus.snapshot();
    auto status = reply(bus, services, R"({"op":"play"})");
    REQUIRE(status["ok"].boolean());
    REQUIRE(status["transport"]["state"].str() == "playing");
    status = reply(bus, services, R"({"op":"seek","sample":9007199254740991})");
    REQUIRE(status["transport"]["sample"].number() == 9007199254740991.0);
    status = reply(bus, services, R"({"op":"pause"})");
    REQUIRE(status["transport"]["state"].str() == "paused");
    status = reply(bus, services, R"({"op":"stop"})");
    REQUIRE(status["transport"]["state"].str() == "stopped");
    REQUIRE(status["transport"]["sample"].number() == 0);
    REQUIRE(status["transport"]["sampleRate"].number() == 48000);
    REQUIRE(status["transport"]["output"].str() == "ready");
    status = reply(bus, services, R"({"op":"readTransport"})");
    REQUIRE(status["ok"].boolean());
    for (const auto *bad : {R"({"op":"seek","sample":-1})", R"({"op":"seek","sample":1.5})", R"({"op":"seek"})",
                            R"({"op":"play","sample":0})"})
        REQUIRE_FALSE(reply(bus, services, bad)["ok"].boolean());
    REQUIRE(transport.calls == std::vector<std::string>{"play", "seek 9007199254740991", "pause", "stop"});

    transport.current.outputReady = false;
    status = reply(bus, services, R"({"op":"play"})");
    REQUIRE_FALSE(status["ok"].boolean());
    REQUIRE(status["error"]["code"].str() == "AudioUnavailable");
    REQUIRE(status["error"]["path"].str() == "op");
    REQUIRE(reply(bus, services, R"({"op":"readTransport"})")["transport"]["output"].str() == "unavailable");
    REQUIRE(bus.snapshot() == before);
    REQUIRE(bus.revision() == 1);
    REQUIRE(bus.canUndo());
    REQUIRE_FALSE(bus.canRedo());
}

TEST_CASE("Undo and redo from the screen go through the installed review")
{
    CommandBus bus;
    BridgeServices services;
    const auto names = [&] {
        std::vector<std::string> result;
        for (const auto &track : bus.snapshot().tracks)
            result.push_back(track.name);
        return result;
    };
    using Names = std::vector<std::string>;
    REQUIRE(bus.execute(AddTrackCommand{generateId(), "Mine"}).ok);
    const auto op = GENERATE(std::string("undo"), std::string("redo"));
    if (op == "redo")
        REQUIRE(bus.undo().ok);
    const auto before = names();
    const auto after = op == "undo" ? Names{} : Names{"Mine"};
    const auto request = "{\"op\":\"" + op + "\"}";

    services.reviewHistory = [](const ProjectSnapshot &, const ProjectSnapshot &) {
        return HistoryDecision{"Esse trecho já tocou.", {}};
    };
    const auto revision = bus.revision();
    const auto refused = reply(bus, services, request);
    REQUIRE_FALSE(refused["ok"].boolean());
    CHECK(refused["error"]["code"].str() == "HistoryRefused");
    CHECK(refused["error"]["path"].str() == "op");
    CHECK(refused["error"]["message"].str() == "Esse trecho já tocou.");
    CHECK(refused["revision"].number() == revision);
    CHECK(refused["canUndo"].boolean() == (op == "undo"));
    CHECK(refused["canRedo"].boolean() == (op == "redo"));
    CHECK(names() == before);

    services.reviewHistory = [](const ProjectSnapshot &, const ProjectSnapshot &) {
        return HistoryDecision{std::nullopt, {AddTrackCommand{generateId(), "Kept"}}};
    };
    REQUIRE(reply(bus, services, request)["ok"].boolean());
    auto expected = after;
    expected.push_back("Kept");
    CHECK(names() == expected);
    CHECK(bus.revision() == revision + 1);

    // Nothing from outside can pass for an automatic step.
    rejected(bus, R"({"op":"executeGroup","label":"A","commands":[],"automatic":true})", "UnknownField", "automatic");
}

TEST_CASE("A picker throwing after a synchronous answer cannot answer twice")
{
    CommandBus bus;
    BridgeServices services;
    services.chooseMediaFile = [](auto done) {
        done(std::nullopt);
        throw std::runtime_error("Dialog cleanup failed");
    };
    std::vector<std::string> answers;
    handleRequest(bus, R"({"op":"chooseMediaFile"})", services,
                  [&](std::string value) { answers.push_back(std::move(value)); });
    REQUIRE(answers.size() == 1);
    REQUIRE(parse(answers.front())["cancelled"].boolean());
}

TEST_CASE("The file picker answers once, after the person chooses or cancels")
{
    CommandBus bus;
    rejected(bus, R"({"op":"chooseMediaFile"})", "Unavailable", "op");
    BridgeServices services;
    std::function<void(std::optional<std::string>)> pending;
    services.chooseMediaFile = [&](auto done) { pending = std::move(done); };
    const auto before = bus.snapshot();
    for (const std::optional<std::string> &choice :
         {std::optional<std::string>("C:/Músicas/faixa 🎵.mp4"), std::optional<std::string>()})
    {
        std::vector<std::string> answers;
        handleRequest(bus, R"({"op":"chooseMediaFile"})", services,
                      [&](std::string value) { answers.push_back(std::move(value)); });
        REQUIRE(answers.empty());
        REQUIRE(pending);
        // A second picker would race the first one for the window.
        const auto busy = reply(bus, services, R"({"op":"chooseMediaFile"})");
        REQUIRE(busy["error"]["code"].str() == "Unavailable");
        std::exchange(pending, nullptr)(choice);
        REQUIRE(answers.size() == 1);
        const auto result = parse(answers.front());
        validate(result, definitions()["Response"]);
        REQUIRE(result["ok"].boolean());
        if (choice)
        {
            REQUIRE(result["path"].str() == *choice);
            REQUIRE_FALSE(result.has("cancelled"));
        }
        else
        {
            REQUIRE(result["cancelled"].boolean());
            REQUIRE_FALSE(result.has("path"));
        }
    }
    REQUIRE(bus.snapshot() == before);
}
TEST_CASE("A picker answer after the session closed touches neither the bus nor the services")
{
    std::function<void(std::optional<std::string>)> pending;
    int answers = 0;
    auto bus = std::make_unique<CommandBus>();
    auto services = std::make_unique<BridgeServices>();
    FakeTransport transport;
    services->transport = &transport;
    services->chooseMediaFile = [&](auto done) { pending = std::move(done); };
    handleRequest(*bus, R"({"op":"chooseMediaFile"})", *services, [&](std::string) { ++answers; });
    REQUIRE(pending);
    REQUIRE(answers == 0);
    services.reset();
    bus.reset();
    pending(std::string("C:/a.mp3"));
    pending(std::nullopt);
    REQUIRE(answers == 0);
    REQUIRE(transport.calls.empty());
}

TEST_CASE("A picker that fails to open reports it and can be tried again")
{
    CommandBus bus;
    BridgeServices services;
    services.chooseMediaFile = [](auto) { throw std::runtime_error("No dialog"); };
    const auto failed = reply(bus, services, R"({"op":"chooseMediaFile"})");
    REQUIRE_FALSE(failed["ok"].boolean());
    REQUIRE(failed["error"]["code"].str() == "InternalError");
    services.chooseMediaFile = [](auto done) { done(std::nullopt); };
    REQUIRE(reply(bus, services, R"({"op":"chooseMediaFile"})")["cancelled"].boolean());
}

TEST_CASE("Each session has its own picker")
{
    CommandBus bus;
    std::vector<std::function<void(std::optional<std::string>)>> pending;
    BridgeServices first, second;
    for (auto *services : {&first, &second})
        services->chooseMediaFile = [&](auto done) { pending.push_back(std::move(done)); };
    std::vector<std::string> answers;
    for (auto *services : {&first, &second})
        handleRequest(bus, R"({"op":"chooseMediaFile"})", *services,
                      [&](std::string value) { answers.push_back(std::move(value)); });
    REQUIRE(pending.size() == 2);
    REQUIRE(answers.empty());
    // Answering twice, or with a stale callback, has no effect.
    pending[0](std::nullopt);
    pending[0](std::string("C:/late.mp3"));
    REQUIRE(answers.size() == 1);
    REQUIRE(parse(answers[0])["cancelled"].boolean());
    pending[1](std::string("C:/b.mp3"));
    REQUIRE(answers.size() == 2);
    REQUIRE(parse(answers[1])["path"].str() == "C:/b.mp3");
}
} // namespace
