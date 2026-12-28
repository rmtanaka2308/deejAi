// What the app made a mashup from goes with its media (RF-40, ADR 0016, #536).
#include "CommandBus.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;

constexpr std::int64_t kSongSamples = 240000;
constexpr double kNotANumber = std::numeric_limits<double>::quiet_NaN();

struct Desk
{
    CommandBus bus;
    const Id voice = generateId(), base = generateId(), mashup = generateId();
    const MashupRecipe recipe{{voice, 48000, 96000}, {base, 0, kSongSamples}, 0.96875, -1, 13.5, -1.25, true};

    CommandResult import(const Id &id, const std::optional<MashupRecipe> &of = {}, std::int64_t samples = kSongSamples)
    {
        return bus.execute(ImportMediaCommand{id, "media/" + id + ".wav", "", samples, "", "", of});
    }
    void importSongs()
    {
        REQUIRE(import(voice).ok);
        REQUIRE(import(base).ok);
    }
};
} // namespace

TEST_CASE("A mashup keeps what it was made from, also after an undo, a redo and opening the project",
          "[command_bus][recipe]")
{
    Desk desk;
    desk.importSongs();
    const auto before = desk.bus.snapshot();
    REQUIRE(desk.import(desk.mashup, desk.recipe).ok);
    const auto after = desk.bus.snapshot();
    CHECK(after.media.back().mashup == desk.recipe);
    CHECK_FALSE(after.media.front().mashup);
    REQUIRE(desk.bus.undo().ok);
    CHECK(desk.bus.snapshot() == before);
    REQUIRE(desk.bus.redo().ok);
    CHECK(desk.bus.snapshot() == after);
    const auto opened = CommandBus::fromSnapshot(after);
    REQUIRE(opened.bus);
    CHECK(opened.bus->snapshot() == after);
}

TEST_CASE("A recipe that makes no sense is refused, by itself and in a project that is opened", "[command_bus][recipe]")
{
    Desk desk;
    desk.importSongs();
    const auto before = desk.bus.snapshot();
    const std::vector<std::pair<std::string, std::function<void(MashupRecipe &)>>> cases{
        {"not an id", [](MashupRecipe &r) { r.voice.mediaId = "song"; }},
        {"before the start of the song", [](MashupRecipe &r) { r.voice.startSample = -1; }},
        {"nothing", [](MashupRecipe &r) { r.voice.startSample = r.voice.endSample; }},
        {"past the end of the song", [](MashupRecipe &r) { ++r.base.endSample; }},
        {"too slow", [](MashupRecipe &r) { r.voiceSpeed = kMinClipSpeed - 0.01; }},
        {"no speed", [](MashupRecipe &r) { r.voiceSpeed = kNotANumber; }},
        {"too low", [](MashupRecipe &r) { r.voiceSemitones = -kMaxVoiceSemitones - 1; }},
        {"too loud", [](MashupRecipe &r) { r.voiceVolumeDb = kMaxMashupVolumeDb + 1; }},
        {"no volume", [](MashupRecipe &r) { r.baseVolumeDb = kNotANumber; }}};
    for (const auto &[what, breakIt] : cases)
    {
        INFO(what);
        auto recipe = desk.recipe;
        breakIt(recipe);
        const auto result = desk.import(desk.mashup, recipe);
        REQUIRE(result.error);
        CHECK(desk.bus.snapshot() == before);
        auto project = before;
        project.media.push_back({desk.mashup, "media/mashup.wav", "", kSongSamples, "", "", recipe});
        const auto error = CommandBus::validateSnapshot(project);
        REQUIRE(error);
        CHECK(error->code == result.error->code);
        CHECK(error->message == "Media " + desk.mashup + ": " + result.error->message);
    }
}

TEST_CASE("A mashup does not need its songs, but one that comes later must have the part it uses",
          "[command_bus][recipe]")
{
    Desk desk;
    REQUIRE(desk.import(desk.mashup, desk.recipe).ok);
    const auto alone = desk.bus.snapshot();
    CHECK_FALSE(CommandBus::validateSnapshot(alone));
    CHECK_FALSE(desk.import(desk.voice, {}, desk.recipe.voice.endSample - 1).ok);
    CHECK(desk.bus.snapshot() == alone);
    REQUIRE(desk.import(desk.voice, {}, desk.recipe.voice.endSample).ok);
    CHECK_FALSE(CommandBus::validateSnapshot(desk.bus.snapshot()));
}
