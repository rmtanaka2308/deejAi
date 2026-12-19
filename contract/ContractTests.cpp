#include "CommandBridge.h"
#include "Json.h"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <set>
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

TEST_CASE("Every wire edit matches the typed edit, including undo and redo")
{
    auto a = generateId(), b = generateId(), media = generateId(), clip = generateId(), copy = generateId(),
         right = generateId();
    auto bus1 = generateId(), bus2 = generateId(), fx = generateId(), second = generateId();
    auto sameTrackCopy = generateId();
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
        {DuplicateClipCommand{clip, copy, 9, a},
         {{"clipId", clip}, {"newClipId", copy}, {"startBeat", 9}, {"targetTrackId", a}}},
        {DuplicateClipCommand{clip, sameTrackCopy, 12},
         {{"clipId", clip}, {"newClipId", sameTrackCopy}, {"startBeat", 12}}},
        {SplitClipCommand{clip, right, 4.25}, {{"clipId", clip}, {"rightClipId", right}, {"splitBeat", 4.25}}},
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
        {SetProjectTempoCommand{129.5}, {{"bpm", 129.5}}},
        {SetTimeSignatureCommand{7, 8}, {{"numerator", 7}, {"denominator", 8}}},
        {RemoveBusCommand{bus2}, {{"busId", bus2}}},
        {RemoveTrackCommand{b}, {{"trackId", b}}},
    };

    CommandBus bus;
    auto direct = CommandBus::create({bus.snapshot().id});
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
            if (name == "duplicate_clip" && key == "targetTrackId")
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
} // namespace
