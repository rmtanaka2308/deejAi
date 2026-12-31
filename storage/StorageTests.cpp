#include "AtomicFile.h"
#include "Autosave.h"
#include "CommandBridge.h"
#include "CommandBus.h"
#include "Json.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "ProjectSession.h"
#include "Snapshot.h"
#include "StorageTypes.h"

#include <algorithm>
#include <atomic>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::storage;

struct TempDir
{
    std::filesystem::path path;

    TempDir()
    {
        const auto base = std::filesystem::temp_directory_path();
        path = base / utf8ToPath("deejai-storage-test-" + generateId());
        std::error_code ec;
        createDirectoriesLong(path, ec);
        REQUIRE_FALSE(ec);
    }

    ~TempDir()
    {
        std::error_code ec;
        removeAllLong(path, ec);
    }
};

struct FakeClock
{
    std::atomic<std::int64_t> steadyMs{0};
    std::atomic<std::int64_t> systemMs{1797696000000LL}; // 2026-12-19T16:00:00.000Z

    SessionClock clock()
    {
        return {
            [this] { return SteadyTimePoint(std::chrono::milliseconds(steadyMs.load())); },
            [this] { return SystemTimePoint(std::chrono::milliseconds(systemMs.load())); },
        };
    }

    void advance(std::chrono::milliseconds delta)
    {
        steadyMs.fetch_add(delta.count());
        systemMs.fetch_add(delta.count());
    }
};

void writeRawFile(const std::filesystem::path &path, std::string_view content)
{
    std::error_code ec;
    createDirectoriesLong(path.parent_path(), ec);
    REQUIRE_FALSE(ec);
    std::ofstream out(toNativeLongPath(path), std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    REQUIRE(out.good());
}

std::string readRawFile(const std::filesystem::path &path)
{
    auto res = readFileBounded(path, kMaxProjectFileBytes);
    REQUIRE(res.ok);
    return res.content;
}

void populateRandomProject(CommandBus &bus, std::uint32_t seed, int steps)
{
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> opDist(0, 19);
    std::uniform_real_distribution<double> speedDist(kMinClipSpeed, kMaxClipSpeed);
    std::uniform_real_distribution<double> volDist(kMinVolumeDb, kMaxVolumeDb);
    std::uniform_real_distribution<double> panDist(kMinPan, kMaxPan);
    std::uniform_real_distribution<double> bpmDist(kMinBpm, kMaxBpm);
    std::uniform_real_distribution<double> beatDist(0.0, 256.0);

    const std::vector<std::string> names = {
        "Bateria Principal",
        "Voz \xC3\xA1\xC3\xA9\xC3\xAD\xC3\xB3\xC3\xBA \xC3\xA7\xC3\xA3o",
        "Synth \xF0\x9F\x8E\xB5 \"Lead\" \\1",
        "Baixo\nSub \xF0\x9F\x94\x8A",
        "Percuss\xC3\xA3o \xF0\x9F\xA5\x81",
    };

    const auto &fxSpecs = effectTypes();
    constexpr int kDenoms[] = {1, 2, 4, 8, 16, 32};

    for (int step = 0; step < steps; ++step)
    {
        const auto snap = bus.snapshot();
        const int op = opDist(rng);
        switch (op)
        {
        case 0:
            bus.execute(ImportMediaCommand{generateId(), "media/faixa_" + std::to_string(step) + "_\xC3\xA7.flac",
                                           "sha256:" + std::to_string(seed) + "_" + std::to_string(step),
                                           480000 + (step * 1234)});
            break;
        case 1:
            bus.execute(AddTrackCommand{generateId(), names[static_cast<std::size_t>(rng()) % names.size()]});
            break;
        case 2:
            if (!snap.tracks.empty() && !snap.media.empty())
            {
                const auto &track = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                const auto &media = snap.media[static_cast<std::size_t>(rng()) % snap.media.size()];
                const std::int64_t offset = static_cast<std::int64_t>(rng() % 20000);
                const std::int64_t len = std::min<std::int64_t>(96000, media.durationSamples - offset);
                if (len > 0)
                    bus.execute(CreateClipCommand{generateId(), track.id, media.id, beatDist(rng), offset, len, 0.25,
                                                  0.5, rng() % 2 == 0 ? 1.0 : speedDist(rng)});
            }
            break;
        case 3:
            if (!snap.tracks.empty())
            {
                const auto &track = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                if (!track.clips.empty())
                {
                    const auto &clip = track.clips[static_cast<std::size_t>(rng()) % track.clips.size()];
                    const auto &dst = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                    bus.execute(MoveClipCommand{clip.id, dst.id, beatDist(rng)});
                }
            }
            break;
        case 4:
            if (!snap.tracks.empty())
            {
                const auto &track = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                if (!track.clips.empty())
                {
                    const auto &clip = track.clips[static_cast<std::size_t>(rng()) % track.clips.size()];
                    bus.execute(SplitClipCommand{clip.id, generateId(), clip.startBeat + 0.5});
                }
            }
            break;
        case 5:
            if (!snap.tracks.empty())
            {
                const auto &track = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                if (!track.clips.empty())
                {
                    const auto &clip = track.clips[static_cast<std::size_t>(rng()) % track.clips.size()];
                    const std::int64_t newLen = std::max<std::int64_t>(1000, clip.lengthSamples / 2);
                    bus.execute(TrimClipCommand{clip.id, clip.startBeat, clip.sourceOffsetSamples, newLen});
                }
            }
            break;
        case 6:
            if (!snap.tracks.empty())
            {
                const auto &track = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                if (!track.clips.empty())
                {
                    const auto &clip = track.clips[static_cast<std::size_t>(rng()) % track.clips.size()];
                    bus.execute(DuplicateClipCommand{clip.id, generateId(), clip.startBeat + 4.0, std::nullopt});
                }
            }
            break;
        case 7:
            bus.execute(AddBusCommand{generateId(), "Bus " + names[static_cast<std::size_t>(rng()) % names.size()]});
            break;
        case 8:
            if (!snap.tracks.empty() && !snap.buses.empty())
            {
                const auto &track = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                const auto &b = snap.buses[static_cast<std::size_t>(rng()) % snap.buses.size()];
                bus.execute(RouteTrackCommand{track.id, b.id});
            }
            break;
        case 9:
            if (snap.buses.size() >= 2)
            {
                const auto &b1 = snap.buses[static_cast<std::size_t>(rng()) % snap.buses.size()];
                const auto &b2 = snap.buses[static_cast<std::size_t>(rng()) % snap.buses.size()];
                bus.execute(RouteBusCommand{b1.id, b2.id});
            }
            break;
        case 10: {
            Id target = std::string(kMasterOutputId);
            if (!snap.tracks.empty() && (rng() % 3 == 0))
                target = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()].id;
            else if (!snap.buses.empty() && (rng() % 2 == 0))
                target = snap.buses[static_cast<std::size_t>(rng()) % snap.buses.size()].id;

            const auto &spec = fxSpecs[static_cast<std::size_t>(rng()) % fxSpecs.size()];
            std::map<std::string, double> params;
            for (const auto &p : spec.params)
            {
                std::uniform_real_distribution<double> pDist(p.minValue, p.maxValue);
                params.emplace(std::string(p.name), pDist(rng));
            }
            bus.execute(AddEffectCommand{generateId(), target, std::string(spec.type), std::move(params)});
            break;
        }
        case 11:
            if (!snap.tracks.empty())
            {
                const auto &t = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                bus.execute(SetVolumeCommand{t.id, volDist(rng)});
                bus.execute(SetPanCommand{t.id, panDist(rng)});
                bus.execute(SetMuteCommand{t.id, (rng() % 2) == 0});
                bus.execute(SetSoloCommand{t.id, (rng() % 2) == 0});
            }
            else
            {
                bus.execute(SetVolumeCommand{std::string(kMasterOutputId), volDist(rng)});
            }
            break;
        case 12:
            bus.execute(SetProjectTempoCommand{bpmDist(rng)});
            break;
        case 13:
            bus.execute(SetTimeSignatureCommand{static_cast<int>((rng() % 16) + 1), kDenoms[rng() % 6]});
            break;
        case 14:
            if (bus.canUndo())
                bus.undo();
            break;
        case 15:
            if (bus.canRedo())
                bus.redo();
            break;
        case 16:
            bus.execute(AddAutomationPointsCommand{
                snap.tracks.empty() ? Id{kMasterOutputId}
                                    : snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()].id,
                "volumeDb",
                {{beatDist(rng), volDist(rng)}, {256.0 + beatDist(rng), volDist(rng)}}});
            break;
        case 17:
            if (!snap.tracks.empty())
            {
                const auto &track = snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()];
                if (!track.clips.empty())
                    bus.execute(
                        SetClipSpeedCommand{track.clips[static_cast<std::size_t>(rng()) % track.clips.size()].id,
                                            rng() % 4 == 0 ? 1.0 : speedDist(rng)});
            }
            break;
        case 18: {
            const auto eq = generateId();
            const auto target = snap.tracks.empty() || rng() % 3 == 0
                                    ? Id{kMasterOutputId}
                                    : snap.tracks[static_cast<std::size_t>(rng()) % snap.tracks.size()].id;
            std::uniform_real_distribution<double> gainDist(-24.0, 24.0);
            bus.executeGroup(
                "EQ", {AddEffectCommand{eq, target, "eq3", {}},
                       AddAutomationPointsCommand{target, eq + ".lowGainDb", {{beatDist(rng), gainDist(rng)}}},
                       AddAutomationPointsCommand{target, eq + ".highGainDb", {{beatDist(rng), gainDist(rng)}}}});
            break;
        }
        case 19:
            // Its curves leave with it, or the project would not open again.
            for (const auto &track : snap.tracks)
                if (!track.automation.empty() && !track.effects.empty())
                {
                    bus.execute(RemoveEffectCommand{track.id, track.effects.back().id});
                    break;
                }
            break;
        }
    }
}
} // namespace

TEST_CASE("Round-trip preserves random projects, oversized fades, UTF-8 text, and identical JSON", "[storage]")
{
    TempDir temp;

    for (std::uint32_t seed : {1U, 42U, 1337U, 9999U})
    {
        const auto dir = temp.path / utf8ToPath("random-" + std::to_string(seed));
        std::optional<ProjectSession> owner(std::in_place);
        auto &session = *owner;
        ProjectInit init{
            generateId(), "Projeto \xC3\x81udio \xF0\x9F\x8E\xB5 #" + std::to_string(seed), 48000, 124.5, {4, 4}};
        REQUIRE(session.createProject(dir, init).ok);
        REQUIRE_FALSE(session.hasUnsavedChanges());

        populateRandomProject(session.bus(), seed, 80);

        // Fractional points prove that the text keeps the exact values of the grid.
        REQUIRE(session.bus()
                    .execute(AddAutomationPointsCommand{
                        std::string(kMasterOutputId), "volumeDb", {{1.0 / 3, -2.0 / 3}, {16.1, -120}}})
                    .ok);
        const auto eq = generateId();
        REQUIRE(session.bus()
                    .executeGroup("EQ", {AddEffectCommand{eq, std::string(kMasterOutputId), "eq3", {}},
                                         AddAutomationPointsCommand{std::string(kMasterOutputId),
                                                                    eq + ".lowGainDb",
                                                                    {{16.1, -48}, {1.0 / 3, -2.0 / 3}}}})
                    .ok);

        // Explicitly guarantee at least one clip has fades exceeding its duration
        // via split, trim, and tempo drop (cannot be reconstructed via commands).
        REQUIRE(session.bus().execute(SetProjectTempoCommand{120.0}).ok);
        const auto mId = generateId();
        const auto tId = generateId();
        const auto cId = generateId();
        const auto rightId = generateId();
        REQUIRE(session.bus().execute(ImportMediaCommand{mId, "media/fades_\xC3\xA7.wav", "sha256:fade", 480000}).ok);
        REQUIRE(session.bus().execute(AddTrackCommand{tId, "Fades \xF0\x9F\x8E\xA7"}).ok);
        REQUIRE(session.bus().execute(CreateClipCommand{cId, tId, mId, 0.0, 0, 192000, 3.0, 4.0}).ok);
        REQUIRE(session.bus().execute(SplitClipCommand{cId, rightId, 1.0}).ok);
        REQUIRE(session.bus().execute(TrimClipCommand{cId, 0.0, 0, 12000}).ok);
        REQUIRE(session.bus().execute(SetProjectTempoCommand{60.0}).ok);

        const auto expected = session.bus().snapshot();
        REQUIRE(session.hasUnsavedChanges());
        REQUIRE(session.saveProject().ok);
        REQUIRE_FALSE(session.hasUnsavedChanges());

        const auto jsonPath = dir / utf8ToPath(kProjectFileName);
        const std::string firstJson = readRawFile(jsonPath);
        // Must be indented and end with a newline.
        REQUIRE(firstJson.find("\n  \"") != std::string::npos);
        REQUIRE(firstJson.back() == '\n');

        owner.reset(); // A project opens in one session at a time.
        ProjectSession reopened;
        auto openRes = reopened.openProject(dir);
        REQUIRE(openRes.ok);
        REQUIRE_FALSE(reopened.hasUnsavedChanges());
        REQUIRE_FALSE(reopened.bus().canUndo());
        REQUIRE_FALSE(reopened.bus().canRedo());
        REQUIRE(reopened.bus().snapshot() == expected);

        // Save -> Open -> Save produces byte-for-byte identical JSON text.
        REQUIRE(reopened.saveProject().ok);
        const std::string secondJson = readRawFile(jsonPath);
        REQUIRE(secondJson == firstJson);
    }
}

TEST_CASE("A v1 project without automation opens the same and saves no empty fields", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "old";
    // Frozen text from before automation existed, in the layout the app writes.
    const std::string text = R"({
  "buses": [],
  "formatVersion": 1,
  "id": "00000000-0000-4000-8000-000000000001",
  "master": {
    "effects": [],
    "volumeDb": -3
  },
  "media": [],
  "name": "Mix",
  "sampleRate": 48000,
  "tempo": {
    "bpm": 120,
    "timeSignature": [
      4,
      4
    ]
  },
  "tracks": [
    {
      "clips": [],
      "effects": [],
      "id": "00000000-0000-4000-8000-000000000003",
      "mixer": {
        "mute": false,
        "output": "master",
        "pan": 0,
        "solo": false,
        "volumeDb": -6
      },
      "name": "A"
    }
  ]
}
)";
    writeRawFile(dir / utf8ToPath(kProjectFileName), text);
    ProjectSession session;
    REQUIRE(session.openProject(dir).ok);
    REQUIRE(session.bus().snapshot().tracks.at(0).automation.empty());
    REQUIRE(session.bus().snapshot().master.automation.empty());
    const auto track = session.bus().snapshot().tracks[0].id;
    REQUIRE(session.bus().execute(AddAutomationPointsCommand{track, "volumeDb", {{4, -6}}}).ok);
    REQUIRE(session.saveProject().ok);
    REQUIRE(readRawFile(dir / utf8ToPath(kProjectFileName)).find("\"automation\"") != std::string::npos);
    REQUIRE(session.bus().execute(ClearAutomationCommand{track, "volumeDb"}).ok);
    REQUIRE(session.saveProject().ok);
    REQUIRE(readRawFile(dir / utf8ToPath(kProjectFileName)) == text);
}

void requireAccepted(CommandBus &bus, wire::Object command)
{
    const auto reply = handleRequest(bus, wire::encode(wire::Object{{"op", "execute"}, {"command", command}}));
    INFO(reply);
    REQUIRE(wire::parse(reply)["ok"].boolean());
}

TEST_CASE("Clip speeds survive saving, reopening and recovering a backup", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "speeds";
    FakeClock fakeClock;
    ProjectSession::Options options;
    options.clock = fakeClock.clock();
    std::optional<ProjectSession> owner(std::in_place, std::move(options));
    auto &session = *owner;
    REQUIRE(session.createProject(dir, {generateId(), "Speeds", 48000, 124.0, {4, 4}}).ok);
    const auto track = generateId(), media = generateId();
    REQUIRE(session.bus().execute(AddTrackCommand{track, "A"}).ok);
    REQUIRE(session.bus().execute(ImportMediaCommand{media, "media/a.wav", "sha256:a", 10'000'000}).ok);
    std::vector<Id> ids;
    for (const double speed : {0.963480963, 2.0 / 3, 1.5, 1.0})
    {
        ids.push_back(generateId());
        requireAccepted(session.bus(), {{"kind", "create_clip"},
                                        {"id", ids.back()},
                                        {"trackId", track},
                                        {"mediaId", media},
                                        {"startBeat", 32.1 * static_cast<double>(ids.size())},
                                        {"sourceOffsetSamples", 31200},
                                        {"lengthSamples", 480001},
                                        {"fadeInBeats", 0.25},
                                        {"fadeOutBeats", 1.5},
                                        {"stretch", wire::Object{{"speed", speed}}}});
    }
    REQUIRE(session.bus().execute(SplitClipCommand{ids[0], generateId(), 40.3}).ok);

    const auto check = [](const ProjectSnapshot &actual, const ProjectSnapshot &expected,
                          const std::vector<double> &speeds) {
        const auto &clips = actual.tracks.at(0).clips;
        const auto &wanted = expected.tracks.at(0).clips;
        REQUIRE(clips.size() == speeds.size());
        REQUIRE(wanted.size() == speeds.size());
        for (std::size_t i = 0; i < speeds.size(); ++i)
        {
            CAPTURE(i);
            CHECK(clips[i].id == wanted[i].id);
            CHECK(clips[i].mediaId == wanted[i].mediaId);
            CHECK(clips[i].startBeat == wanted[i].startBeat);
            CHECK(clips[i].sourceOffsetSamples == wanted[i].sourceOffsetSamples);
            CHECK(clips[i].lengthSamples == wanted[i].lengthSamples);
            CHECK(clips[i].fadeInBeats == wanted[i].fadeInBeats);
            CHECK(clips[i].fadeOutBeats == wanted[i].fadeOutBeats);
            CHECK(clips[i].speed == speeds[i]);
        }
        CHECK(actual == expected);
    };
    const auto saved = session.bus().snapshot();
    const std::vector<double> speeds{0.963480963, 0.963480963, 0.666666667, 1.5, 1};
    REQUIRE(session.saveProject().ok);
    const auto text = readRawFile(dir / utf8ToPath(kProjectFileName));

    requireAccepted(session.bus(), {{"kind", "set_clip_speed"}, {"clipId", ids[3]}, {"speed", 1.037903226}});
    const auto edited = session.bus().snapshot();
    fakeClock.advance(kDefaultAutosaveInterval);
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();
    CHECK(readRawFile(dir / utf8ToPath(kProjectFileName)) == text);

    owner.reset(); // A project opens in one session at a time.
    ProjectSession reopened;
    REQUIRE(reopened.openProject(dir).ok);
    check(reopened.bus().snapshot(), saved, speeds);
    REQUIRE(reopened.saveProject().ok);
    CHECK(readRawFile(dir / utf8ToPath(kProjectFileName)) == text);
    REQUIRE(reopened.openBackup(listAutosaveFiles(dir / "backups").at(0).path).ok);
    check(reopened.bus().snapshot(), edited, {0.963480963, 0.963480963, 0.666666667, 1.5, 1.037903226});
}

TEST_CASE("EQ curves survive saving, reopening and recovering a backup", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "eq";
    FakeClock fakeClock;
    ProjectSession::Options options;
    options.clock = fakeClock.clock();
    std::optional<ProjectSession> owner(std::in_place, std::move(options));
    auto &session = *owner;
    REQUIRE(session.createProject(dir, {generateId(), "EQ", 48000, 124.0, {4, 4}}).ok);
    const auto track = generateId(), eq = generateId(), masterEq = generateId();
    REQUIRE(session.bus().execute(AddTrackCommand{track, "A"}).ok);
    for (const auto &[target, id] : {std::pair{track, eq}, std::pair{Id{kMasterOutputId}, masterEq}})
    {
        requireAccepted(session.bus(), {{"kind", "add_effect"},
                                        {"id", id},
                                        {"targetId", target},
                                        {"type", "eq3"},
                                        {"params", wire::Object{{"lowFreqHz", 180}}}});
        requireAccepted(session.bus(), {{"kind", "add_automation_points"},
                                        {"targetId", target},
                                        {"param", id + ".lowGainDb"},
                                        {"points", wire::Array{wire::Array{364.5, -48}, wire::Array{1.0 / 3, 0.1}}}});
    }
    const auto saved = session.bus().snapshot();
    const std::vector<AutomationPoint> points{{0.333333333, 0.1}, {364.5, -48}};
    REQUIRE(session.saveProject().ok);
    const auto text = readRawFile(dir / utf8ToPath(kProjectFileName));

    requireAccepted(session.bus(), {{"kind", "remove_effect"}, {"targetId", track}, {"effectId", eq}});
    const auto edited = session.bus().snapshot();
    fakeClock.advance(kDefaultAutosaveInterval);
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();

    owner.reset(); // A project opens in one session at a time.
    ProjectSession reopened;
    REQUIRE(reopened.openProject(dir).ok);
    CHECK(reopened.bus().snapshot() == saved);
    CHECK(saved.tracks.at(0).automation == std::vector<AutomationCurve>{{eq + ".lowGainDb", points}});
    CHECK(saved.master.automation == std::vector<AutomationCurve>{{masterEq + ".lowGainDb", points}});
    REQUIRE(reopened.saveProject().ok);
    CHECK(readRawFile(dir / utf8ToPath(kProjectFileName)) == text);
    REQUIRE(reopened.openBackup(listAutosaveFiles(dir / "backups").at(0).path).ok);
    CHECK(reopened.bus().snapshot() == edited);
    CHECK(reopened.bus().snapshot().tracks.at(0).automation.empty());
    CHECK(reopened.bus().snapshot().master == saved.master);
}

TEST_CASE("Transitions survive saving, reopening and recovering a backup, and a broken one is refused", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "transitions";
    const auto file = dir / utf8ToPath(kProjectFileName);
    FakeClock fakeClock;
    ProjectSession::Options options;
    options.clock = fakeClock.clock();
    std::optional<ProjectSession> owner(std::in_place, std::move(options));
    auto &session = *owner;
    REQUIRE(session.createProject(dir, {generateId(), "Transitions", 48000, 124.0, {4, 4}}).ok);
    const auto media = generateId(), other = generateId();
    REQUIRE(session.bus().execute(ImportMediaCommand{media, "media/a.wav", "sha256:a", 10'000'000}).ok);
    std::vector<Id> tracks, clips;
    for (int i = 0; i < 3; ++i)
    {
        tracks.push_back(generateId());
        clips.push_back(generateId());
        REQUIRE(session.bus().execute(AddTrackCommand{tracks.back(), "A"}).ok);
        REQUIRE(
            session.bus().execute(CreateClipCommand{clips.back(), tracks.back(), media, 96.5 * i, 0, 2'322'581}).ok);
    }
    REQUIRE(session.saveProject().ok);
    const auto bare = readRawFile(file);
    CHECK_FALSE(wire::parse(bare).has("transitions"));

    const wire::Object fade{
        {"id", generateId()}, {"type", "fade"}, {"fromClipId", clips[0]}, {"toClipId", clips[1]}, {"lengthBeats", 4}};
    // 3 seconds at 124 BPM.
    const wire::Object crossfade{
        {"id", other}, {"type", "crossfade"}, {"fromClipId", clips[1]}, {"toClipId", clips[2]}, {"lengthBeats", 6.2}};
    for (auto command : {fade, crossfade})
    {
        command.emplace("kind", "set_transition_info");
        requireAccepted(session.bus(), command);
    }
    const auto saved = session.bus().snapshot();
    REQUIRE(session.saveProject().ok);
    const auto text = readRawFile(file);
    const auto written = wire::parse(text);
    CHECK(written["formatVersion"].number() == 1);
    CHECK(wire::encode(written["transitions"]) == wire::encode(wire::Array{fade, crossfade}));
    requireAccepted(session.bus(), {{"kind", "remove_transition_info"}, {"transitionId", fade.at("id")}});
    const auto edited = session.bus().snapshot();
    fakeClock.advance(kDefaultAutosaveInterval);
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();
    CHECK(readRawFile(file) == text);

    owner.reset(); // A project opens in one session at a time.
    ProjectSession reopened;
    REQUIRE(reopened.openProject(dir).ok);
    CHECK(reopened.bus().snapshot() == saved);
    REQUIRE(reopened.saveProject().ok);
    CHECK(readRawFile(file) == text);
    REQUIRE(reopened.openBackup(listAutosaveFiles(dir / "backups").at(0).path).ok);
    CHECK(reopened.bus().snapshot() == edited);
    CHECK(edited != saved);

    const auto open = [&](wire::Array transitions) {
        auto project = written.object();
        project["transitions"] = std::move(transitions);
        writeRawFile(file, wire::encodePretty(project));
        const auto result = reopened.openProject(dir);
        INFO(wire::encode(project["transitions"]));
        REQUIRE_FALSE(result.ok);
        CHECK(reopened.bus().snapshot() == edited);
        return *result.error;
    };
    const auto with = [&](const char *field, wire::Json value) {
        auto transition = fade;
        transition[field] = std::move(value);
        return transition;
    };
    auto incomplete = fade;
    incomplete.erase("lengthBeats");
    for (const auto &[transition, code, field] :
         {std::tuple{with("type", "filter"), StorageErrorCode::SchemaViolation, "type"},
          std::tuple{with("lengthBeats", "4"), StorageErrorCode::SchemaViolation, "lengthBeats"},
          std::tuple{incomplete, StorageErrorCode::SchemaViolation, "lengthBeats"},
          std::tuple{with("name", "A"), StorageErrorCode::UnknownField, "name"}})
    {
        const auto error = open({transition});
        CHECK(error.code == code);
        CHECK(error.path == std::string("transitions[0].") + field);
    }
    // Two that leave the same song, two with the same id, and one with the id of another object.
    auto again = crossfade, twin = crossfade;
    again["fromClipId"] = clips[0];
    twin["id"] = fade.at("id");
    for (const auto &transitions :
         {wire::Array{with("lengthBeats", 3)}, wire::Array{with("type", "cut")},
          wire::Array{with("fromClipId", generateId())}, wire::Array{with("toClipId", tracks[1])},
          wire::Array{with("toClipId", clips[0])}, wire::Array{fade, again}, wire::Array{fade, twin},
          wire::Array{with("id", clips[2])}})
    {
        const auto error = open(transitions);
        CHECK(error.code == StorageErrorCode::ModelValidationFailed);
        INFO(error.message);
        CHECK(error.message.find(transitions.back()["id"].str()) != std::string::npos);
    }

    // Without transitions, the file is the one from before they existed.
    writeRawFile(file, text);
    REQUIRE(reopened.openProject(dir).ok);
    for (const auto &transition : {fade, crossfade})
        requireAccepted(reopened.bus(), {{"kind", "remove_transition_info"}, {"transitionId", transition.at("id")}});
    REQUIRE(reopened.saveProject().ok);
    CHECK(readRawFile(file) == bare);
}

TEST_CASE("Shuffle is one undoable edit even with no songs to move", "[storage][shuffle]")
{
    CommandBus bus;
    const bool oneSong = GENERATE(false, true);
    CAPTURE(oneSong);
    if (oneSong)
        REQUIRE(bus.execute(AddToQueueCommand{generateId(), "one.wav"}).ok);
    const auto before = bus.snapshot();
    REQUIRE_FALSE(before.queueShuffle);
    for (bool enabled : {true, false})
    {
        const auto previous = bus.snapshot();
        auto expected = before;
        expected.queueShuffle = enabled;
        requireAccepted(bus, {{"kind", "set_queue_shuffle"}, {"enabled", enabled}});
        CHECK(bus.snapshot() == expected);
        REQUIRE(bus.undo().ok);
        CHECK(bus.snapshot() == previous);
        REQUIRE(bus.redo().ok);
        CHECK(bus.snapshot() == expected);
    }
}

TEST_CASE("Shuffle is optional in version one and only accepts booleans", "[storage][shuffle]")
{
    TempDir temp;
    const auto dir = temp.path / "shuffle";
    const auto file = dir / utf8ToPath(kProjectFileName);
    ProjectSession session;
    REQUIRE(session.createProject(dir, {generateId(), "Shuffle", 48000, 124.0, {4, 4}}).ok);
    REQUIRE(session.saveProject().ok);
    auto project = wire::parse(readRawFile(file)).object();
    CHECK_FALSE(project.contains("queueShuffle"));
    project.erase("queueShuffle");
    const auto before = session.bus().snapshot();

    SECTION("Save and reopen")
    {
        requireAccepted(session.bus(), {{"kind", "set_queue_shuffle"}, {"enabled", true}});
        REQUIRE(session.saveProject().ok);
        const auto written = wire::parse(readRawFile(file));
        CHECK(written["formatVersion"].number() == 1);
        CHECK(written["queueShuffle"].boolean());
        requireAccepted(session.bus(), {{"kind", "set_queue_shuffle"}, {"enabled", false}});
        REQUIRE(session.openProject(dir).ok);
        CHECK(session.bus().snapshot().queueShuffle);
    }
    SECTION("Opening an old project resets shuffle")
    {
        writeRawFile(file, wire::encodePretty(project));
        REQUIRE(session.openProject(dir).ok);
        CHECK_FALSE(session.bus().snapshot().queueShuffle);
        auto enabled = project;
        enabled["queueShuffle"] = true;
        writeRawFile(file, wire::encodePretty(enabled));
        REQUIRE(session.openProject(dir).ok);
        CHECK(session.bus().snapshot().queueShuffle);
        writeRawFile(file, wire::encodePretty(project));
        REQUIRE(session.openProject(dir).ok);
        CHECK(session.bus().snapshot() == before);
        CHECK_FALSE(session.bus().snapshot().queueShuffle);
    }
    SECTION("A string in a project cannot enable shuffle")
    {
        project["queueShuffle"] = "true";
        writeRawFile(file, wire::encodePretty(project));
        const auto result = session.openProject(dir);
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == StorageErrorCode::SchemaViolation);
        CHECK(result.error->path == "queueShuffle");
        CHECK(session.bus().snapshot() == before);
    }
    SECTION("The command must validate enabled")
    {
        const wire::Object command{{"kind", "set_queue_shuffle"}, {"enabled", 1}};
        const auto reply = wire::parse(
            handleRequest(session.bus(), wire::encode(wire::Object{{"op", "execute"}, {"command", command}})));
        REQUIRE_FALSE(reply["ok"].boolean());
        CHECK(reply["error"]["path"].str() == "command.enabled");
        CHECK(session.bus().snapshot() == before);
    }
}

TEST_CASE("Edited media tags survive saving and reopening a v1 project", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "tags";
    ProjectSession session;
    REQUIRE(session.createProject(dir, {generateId(), "Tags", 48000, 120.0, {4, 4}}).ok);
    const auto media = generateId();
    REQUIRE(session.bus().execute(ImportMediaCommand{media, "media/a.wav", "sha256:a", 480000, "A", "B"}).ok);
    REQUIRE(session.bus().execute(SetMediaMetadataCommand{media, "Maré", "João"}).ok);
    const auto edited = session.bus().snapshot();
    REQUIRE(session.saveProject().ok);
    REQUIRE(session.openProject(dir).ok);
    const auto reopened = session.bus().snapshot();
    CHECK(reopened.formatVersion == 1);
    CHECK(reopened == edited);
    CHECK(reopened.media.front().title == "Maré");
    CHECK(reopened.media.front().artist == "João");
}

TEST_CASE("The queue survives saving and reopening, and a broken one is refused with the entry in the message",
          "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "queue";
    const auto file = dir / utf8ToPath(kProjectFileName);
    ProjectSession session;
    REQUIRE(session.createProject(dir, {generateId(), "Queue", 48000, 124.0, {4, 4}}).ok);
    const auto media = generateId(), track = generateId(), clip = generateId();
    REQUIRE(session.bus().execute(ImportMediaCommand{media, "media/a.wav", "sha256:a", 480000}).ok);
    REQUIRE(session.bus().execute(AddTrackCommand{track, "A"}).ok);
    REQUIRE(session.bus().execute(CreateClipCommand{clip, track, media, 0, 0, 480000}).ok);
    REQUIRE(session.saveProject().ok);
    const auto bare = readRawFile(file);
    CHECK_FALSE(wire::parse(bare).has("queue"));

    // The song that plays, the same one again, still out of the mix, and one whose file was not read yet.
    const wire::Object playing{
        {"id", generateId()}, {"fileName", "Maré.mp3"}, {"fixed", false}, {"mediaId", media}, {"clipId", clip}};
    const wire::Object again{{"id", generateId()}, {"fileName", "Maré.mp3"}, {"fixed", true}, {"mediaId", media}};
    const wire::Object unread{{"id", generateId()}, {"fileName", "Farol.wav"}, {"fixed", false}};
    for (const auto &entry : {unread, playing, again})
        requireAccepted(session.bus(),
                        {{"kind", "add_to_queue"}, {"id", entry.at("id")}, {"fileName", entry.at("fileName")}});
    requireAccepted(
        session.bus(),
        {{"kind", "link_queue_entry"}, {"entryId", playing.at("id")}, {"mediaId", media}, {"clipId", clip}});
    requireAccepted(session.bus(), {{"kind", "link_queue_entry"}, {"entryId", again.at("id")}, {"mediaId", media}});
    requireAccepted(
        session.bus(),
        {{"kind", "move_in_queue"}, {"entryId", unread.at("id")}, {"afterId", again.at("id")}, {"fixed", false}});
    requireAccepted(session.bus(), {{"kind", "set_queue_fixed"}, {"entryId", again.at("id")}, {"fixed", true}});
    const auto saved = session.bus().snapshot();
    REQUIRE(session.saveProject().ok);
    const auto text = readRawFile(file);
    const auto written = wire::parse(text);
    CHECK(written["formatVersion"].number() == 1);
    CHECK(wire::encode(written["queue"]) == wire::encode(wire::Array{playing, again, unread}));

    // Without the queue, the file is the one from before it existed.
    for (const auto &entry : {playing, again, unread})
        requireAccepted(session.bus(), {{"kind", "remove_from_queue"}, {"entryId", entry.at("id")}});
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(file) == bare);

    writeRawFile(file, text);
    REQUIRE(session.openProject(dir).ok);
    CHECK(session.bus().snapshot() == saved);

    const auto open = [&](wire::Array queue) {
        auto project = written.object();
        project["queue"] = std::move(queue);
        writeRawFile(file, wire::encodePretty(project));
        const auto result = session.openProject(dir);
        INFO(wire::encode(project["queue"]));
        REQUIRE_FALSE(result.ok);
        CHECK(session.bus().snapshot() == saved);
        return *result.error;
    };
    const auto with = [&](const char *field, wire::Json value) {
        auto entry = playing;
        entry[field] = std::move(value);
        return entry;
    };
    auto incomplete = playing;
    incomplete.erase("fileName");
    for (const auto &[entry, code, field] :
         {std::tuple{incomplete, StorageErrorCode::SchemaViolation, "fileName"},
          std::tuple{with("fixed", 1), StorageErrorCode::SchemaViolation, "fixed"},
          std::tuple{with("folder", "C:/"), StorageErrorCode::UnknownField, "folder"}})
    {
        const auto error = open({unread, entry});
        CHECK(error.code == code);
        CHECK(error.path == std::string("queue[1].") + field);
    }
    auto without = playing, twin = unread;
    without.erase("mediaId");
    twin["id"] = playing.at("id");
    auto sameClip = playing;
    sameClip["id"] = again.at("id");
    for (const auto &queue :
         {wire::Array{unread, with("id", "song")}, wire::Array{unread, with("id", track)}, wire::Array{playing, twin},
          wire::Array{unread, with("fileName", "Músicas/a.mp3")}, wire::Array{unread, with("mediaId", generateId())},
          wire::Array{unread, with("clipId", generateId())}, wire::Array{unread, without},
          wire::Array{playing, sameClip}})
    {
        const auto error = open(queue);
        CHECK(error.code == StorageErrorCode::ModelValidationFailed);
        INFO(error.message);
        CHECK(error.message.find("Queue entry " + queue.back()["id"].str()) != std::string::npos);
    }
}

TEST_CASE("A queue without chosen transitions opens the same and is saved without the field", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "automatic";
    const auto file = dir / utf8ToPath(kProjectFileName);
    ProjectSession session;
    REQUIRE(session.createProject(dir, {generateId(), "Automatic", 48000, 124.0, {4, 4}}).ok);
    for (const auto *name : {"a.mp3", "b.mp3"})
        REQUIRE(session.bus().execute(AddToQueueCommand{generateId(), name}).ok);
    const auto saved = session.bus().snapshot();
    REQUIRE(session.saveProject().ok);
    const auto text = readRawFile(file);
    CHECK(text.find("chosenTransition") == std::string::npos);
    REQUIRE(session.openProject(dir).ok);
    CHECK(session.bus().snapshot() == saved);
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(file) == text);
}

TEST_CASE("Chosen transitions survive saving and reopening, and a broken one is refused with the entry in the message",
          "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "choices";
    const auto file = dir / utf8ToPath(kProjectFileName);
    ProjectSession session;
    REQUIRE(session.createProject(dir, {generateId(), "Choices", 48000, 124.0, {4, 4}}).ok);
    const auto a = generateId(), b = generateId(), c = generateId();
    for (const auto &[id, name] : {std::pair{a, "a.mp3"}, std::pair{b, "b.mp3"}, std::pair{c, "c.mp3"}})
        REQUIRE(session.bus().execute(AddToQueueCommand{id, name}).ok);
    REQUIRE(session.saveProject().ok);
    const auto bare = readRawFile(file);

    // 3 seconds at 124 BPM. The other pair is apart when the project is saved, so its choice is waiting.
    const wire::Object together{{"type", "crossfade"}, {"beats", 6.2}, {"previousEntryId", a}},
        apart{{"type", "bassSwap"}, {"beats", 32}, {"previousEntryId", b}};
    requireAccepted(session.bus(), {{"kind", "set_chosen_transition"}, {"entryId", c}, {"chosenTransition", apart}});
    requireAccepted(session.bus(), {{"kind", "move_in_queue"}, {"entryId", c}, {"fixed", false}});
    requireAccepted(session.bus(), {{"kind", "set_chosen_transition"}, {"entryId", b}, {"chosenTransition", together}});
    const auto saved = session.bus().snapshot();
    REQUIRE(session.saveProject().ok);
    const auto text = readRawFile(file);
    const auto written = wire::parse(text);
    CHECK(written["formatVersion"].number() == 1);
    const auto entry = [](const Id &id, const char *name, const wire::Object &choice) {
        return wire::Object{{"id", id}, {"fileName", name}, {"fixed", false}, {"chosenTransition", choice}};
    };
    const wire::Object first{{"id", a}, {"fileName", "a.mp3"}, {"fixed", false}};
    CHECK(wire::encode(written["queue"]) ==
          wire::encode(wire::Array{entry(c, "c.mp3", apart), first, entry(b, "b.mp3", together)}));

    REQUIRE(session.openProject(dir).ok);
    CHECK(session.bus().snapshot() == saved);
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(file) == text);

    const auto open = [&](const wire::Object &choice) {
        auto project = written.object();
        project["queue"] = wire::Array{first, entry(b, "b.mp3", choice)};
        writeRawFile(file, wire::encodePretty(project));
        const auto result = session.openProject(dir);
        INFO(wire::encode(choice));
        REQUIRE_FALSE(result.ok);
        CHECK(session.bus().snapshot() == saved);
        return *result.error;
    };
    const auto with = [&](const char *field, wire::Json value) {
        auto choice = together;
        choice[field] = std::move(value);
        return choice;
    };
    auto incomplete = together;
    incomplete.erase("beats");
    for (const auto &[choice, code, field] :
         {std::tuple{with("type", "filter"), StorageErrorCode::SchemaViolation, "type"},
          std::tuple{with("beats", "4"), StorageErrorCode::SchemaViolation, "beats"},
          std::tuple{incomplete, StorageErrorCode::SchemaViolation, "beats"},
          std::tuple{with("clipId", a), StorageErrorCode::UnknownField, "clipId"}})
    {
        const auto error = open(choice);
        CHECK(error.code == code);
        CHECK(error.path == std::string("queue[1].chosenTransition.") + field);
    }
    for (const auto &choice : {with("type", "cut"), with("beats", 0), with("previousEntryId", "song"),
                               with("previousEntryId", generateId()), with("previousEntryId", b)})
    {
        const auto error = open(choice);
        CHECK(error.code == StorageErrorCode::ModelValidationFailed);
        INFO(error.message);
        CHECK(error.message.find("Queue entry " + b) != std::string::npos);
    }

    // The command bus never lets this one in, so writing the file is the last place to refuse it.
    auto broken = saved;
    REQUIRE(broken.queue.at(2).chosenTransition);
    broken.queue[2].chosenTransition->beats = std::numeric_limits<double>::quiet_NaN();
    const auto unwritten = serializeProject(broken);
    REQUIRE_FALSE(unwritten.ok);
    CHECK(unwritten.error->code == StorageErrorCode::UnrepresentableValue);
    CHECK(unwritten.error->path == "queue[2].chosenTransition.beats");

    // Without the choices, the file is the one from before they existed.
    writeRawFile(file, text);
    REQUIRE(session.openProject(dir).ok);
    for (const auto &id : {b, c})
        requireAccepted(session.bus(), {{"kind", "set_chosen_transition"}, {"entryId", id}});
    requireAccepted(session.bus(), {{"kind", "move_in_queue"}, {"entryId", c}, {"afterId", b}, {"fixed", false}});
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(file) == bare);
}

TEST_CASE("A v1 project without clip speeds opens the same and a broken speed is refused", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "old";
    // Frozen text from before clips had a speed, in the layout the app writes.
    const std::string text = R"({
  "buses": [],
  "formatVersion": 1,
  "id": "00000000-0000-4000-8000-000000000001",
  "master": {
    "effects": [],
    "volumeDb": 0
  },
  "media": [
    {
      "artist": "",
      "durationSamples": 480000,
      "hash": "sha256:a",
      "id": "00000000-0000-4000-8000-000000000002",
      "path": "media/a.wav",
      "title": ""
    }
  ],
  "name": "Mix",
  "sampleRate": 48000,
  "tempo": {
    "bpm": 120,
    "timeSignature": [
      4,
      4
    ]
  },
  "tracks": [
    {
      "clips": [
        {
          "fadeInBeats": 0.5,
          "fadeOutBeats": 1,
          "id": "00000000-0000-4000-8000-000000000004",
          "lengthSamples": 96000,
          "mediaId": "00000000-0000-4000-8000-000000000002",
          "sourceOffsetSamples": 1000,
          "startBeat": 4
        }
      ],
      "effects": [],
      "id": "00000000-0000-4000-8000-000000000003",
      "mixer": {
        "mute": false,
        "output": "master",
        "pan": 0,
        "solo": false,
        "volumeDb": 0
      },
      "name": "A"
    }
  ]
}
)";
    const auto path = dir / utf8ToPath(kProjectFileName);
    writeRawFile(path, text);
    ProjectSession session;
    REQUIRE(session.openProject(dir).ok);
    const auto clip = session.bus().snapshot().tracks.at(0).clips.at(0);
    CHECK(clip.speed == 1);
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(path) == text);

    const std::string lastField = "\"startBeat\": 4";
    const auto withStretch = [&](const std::string &stretch) {
        auto changed = text;
        changed.replace(changed.find(lastField), lastField.size(), lastField + ", \"stretch\": " + stretch);
        return deserializeProject(changed);
    };
    const auto good = withStretch(R"({"speed": 1.25})");
    REQUIRE(good.ok);
    CHECK(good.snapshot.tracks.at(0).clips.at(0).speed == 1.25);
    // The command bus never lets this one in, so writing the file is the last place to refuse it.
    auto broken = good.snapshot;
    broken.tracks.at(0).clips.at(0).speed = std::numeric_limits<double>::quiet_NaN();
    const auto written = serializeProject(broken);
    REQUIRE_FALSE(written.ok);
    CHECK(written.error->code == StorageErrorCode::UnrepresentableValue);
    CHECK(written.error->path == "tracks[0].clips[0].stretch.speed");
    const auto refuse = [&](const std::string &stretch, StorageErrorCode code, const std::string &field) {
        CAPTURE(stretch);
        const auto result = withStretch(stretch);
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == code);
        CHECK(result.error->path == "tracks[0].clips[0].stretch" + field);
    };
    for (const auto *speed : {R"({"speed": 0})", R"({"speed": -1})", R"({"speed": 0.6666})", R"({"speed": 1.5001})",
                              R"({"speed": "1"})", R"({"speed": null})", R"({})"})
        refuse(speed, StorageErrorCode::SchemaViolation, ".speed");
    refuse("1.25", StorageErrorCode::SchemaViolation, "");
    refuse(R"({"speed": 1.25, "originalBpm": 120})", StorageErrorCode::UnknownField, ".originalBpm");

    // Back at the original speed, the file is the old one again.
    requireAccepted(session.bus(), {{"kind", "set_clip_speed"}, {"clipId", clip.id}, {"speed", 1.25}});
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(path) != text);
    requireAccepted(session.bus(), {{"kind", "set_clip_speed"}, {"clipId", clip.id}, {"speed", 1}});
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(path) == text);
}

TEST_CASE("The pitch of a clip is saved only when it changes the sound", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "pitch";
    const auto path = dir / utf8ToPath(kProjectFileName);
    const auto track = generateId(), media = generateId(), clip = generateId();
    const auto setPitch = [&](int semitones) {
        return wire::Object{{"kind", "set_clip_pitch"}, {"clipId", clip}, {"pitchSemitones", semitones}};
    };
    std::string original, changed;
    ProjectSnapshot saved;
    {
        ProjectSession session;
        REQUIRE(session.createProject(dir, {generateId(), "Pitch", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(session.bus().execute(AddTrackCommand{track, "A"}).ok);
        REQUIRE(session.bus().execute(ImportMediaCommand{media, "media/a.wav", "sha256:a", 480000}).ok);
        REQUIRE(session.bus().execute(CreateClipCommand{clip, track, media, 4, 1000, 96000, 0, 0}).ok);
        REQUIRE(session.saveProject().ok);
        // This is a project of before the field existed.
        original = readRawFile(path);
        REQUIRE(original.find("pitchSemitones") == std::string::npos);
        requireAccepted(session.bus(), setPitch(-2));
        saved = session.bus().snapshot();
        REQUIRE(session.saveProject().ok);
        changed = readRawFile(path);
        CHECK(changed.find("\"pitchSemitones\": -2") != std::string::npos);
    }
    {
        ProjectSession reopened;
        REQUIRE(reopened.openProject(dir).ok);
        CHECK(reopened.bus().snapshot() == saved);
        REQUIRE(reopened.saveProject().ok);
        CHECK(readRawFile(path) == changed);
        // Back at the original pitch, the file is the old one again.
        requireAccepted(reopened.bus(), setPitch(0));
        REQUIRE(reopened.saveProject().ok);
        CHECK(readRawFile(path) == original);
    }

    // A file changed by hand or by another version never opens with a pitch that the app cannot make.
    const std::string field = "\"pitchSemitones\": ";
    for (const auto *semitones : {"3", "-3", "0.5", "\"1\"", "null"})
    {
        CAPTURE(semitones);
        auto text = changed;
        text.replace(text.find(field), field.size() + 2, field + semitones);
        const auto result = deserializeProject(text);
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == StorageErrorCode::SchemaViolation);
        CHECK(result.error->path == "tracks[0].clips[0].pitchSemitones");
    }
}

TEST_CASE("The stem levels of a clip are saved only when present and invalid ones are refused", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "stem-levels";
    const auto path = dir / utf8ToPath(kProjectFileName);
    const auto track = generateId(), media = generateId(), clip = generateId();
    const auto setLevels = [&](wire::Object levels) {
        return wire::Object{{"kind", "set_clip_stem_levels"}, {"clipId", clip}, {"stemLevels", std::move(levels)}};
    };
    std::string original, changed;
    ProjectSnapshot saved;
    {
        ProjectSession session;
        REQUIRE(session.createProject(dir, {generateId(), "Stems", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(session.bus().execute(AddTrackCommand{track, "A"}).ok);
        REQUIRE(session.bus().execute(ImportMediaCommand{media, "media/a.wav", "sha256:a", 480000}).ok);
        REQUIRE(session.bus().execute(CreateClipCommand{clip, track, media, 4, 1000, 96000, 0, 0}).ok);
        REQUIRE(session.saveProject().ok);
        // A project saved before stemLevels existed.
        original = readRawFile(path);
        REQUIRE(original.find("stemLevels") == std::string::npos);
        CHECK(wire::parse(original)["formatVersion"].number() == 1);

        requireAccepted(session.bus(),
                        setLevels({{"drums", wire::Array{wire::Object{{"sample", 0}, {"db", 0}},
                                                         wire::Object{{"sample", 96000}, {"db", -120}}}},
                                   {"vocals", wire::Array{wire::Object{{"sample", 48000}, {"db", -6.5}}}}}));
        saved = session.bus().snapshot();
        REQUIRE(session.saveProject().ok);
        changed = readRawFile(path);
        CHECK(changed.find("\"stemLevels\"") != std::string::npos);
    }
    {
        ProjectSession reopened;
        REQUIRE(reopened.openProject(dir).ok);
        CHECK(reopened.bus().snapshot() == saved);
        REQUIRE(reopened.saveProject().ok);
        CHECK(readRawFile(path) == changed);
        // Clearing stemLevels writes the exact original project bytes again.
        requireAccepted(reopened.bus(), setLevels({}));
        REQUIRE(reopened.saveProject().ok);
        CHECK(readRawFile(path) == original);
    }

    const auto withStemLevels = [&](wire::Json levels) {
        auto root = wire::parse(changed).object();
        auto tracks = root["tracks"].array();
        auto t = tracks.at(0).object();
        auto clips = t["clips"].array();
        auto c = clips.at(0).object();
        c["stemLevels"] = std::move(levels);
        clips[0] = std::move(c);
        t["clips"] = std::move(clips);
        tracks[0] = std::move(t);
        root["tracks"] = std::move(tracks);
        return wire::encodePretty(root, 2);
    };

    // Schema violations are rejected with the exact field path.
    const auto refuseSchema = [&](wire::Json levels, StorageErrorCode code, const std::string &expectedPath) {
        const auto result = deserializeProject(withStemLevels(std::move(levels)));
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == code);
        CHECK(result.error->path == expectedPath);
    };
    refuseSchema(wire::Object{{"guitar", wire::Array{wire::Object{{"sample", 0}, {"db", -6}}}}},
                 StorageErrorCode::UnknownField, "tracks[0].clips[0].stemLevels.guitar");
    refuseSchema(wire::Object{{"drums", wire::Array{wire::Object{{"sample", -1}, {"db", 0}}}}},
                 StorageErrorCode::SchemaViolation, "tracks[0].clips[0].stemLevels.drums[0].sample");
    refuseSchema(wire::Object{{"drums", wire::Array{wire::Object{{"sample", 1.5}, {"db", 0}}}}},
                 StorageErrorCode::SchemaViolation, "tracks[0].clips[0].stemLevels.drums[0].sample");
    refuseSchema(wire::Object{{"drums", wire::Array{wire::Object{{"sample", 0}, {"db", -121}}}}},
                 StorageErrorCode::SchemaViolation, "tracks[0].clips[0].stemLevels.drums[0].db");
    refuseSchema(wire::Object{{"drums", wire::Array{wire::Object{{"sample", 0}, {"db", 13}}}}},
                 StorageErrorCode::SchemaViolation, "tracks[0].clips[0].stemLevels.drums[0].db");

    // Semantic violations are refused when opening the project, matching mashup ("Clip <id>" and stem in message).
    ProjectSession checker;
    REQUIRE(checker.openProject(dir).ok);
    const auto refuseModel = [&](wire::Json levels) {
        writeRawFile(path, withStemLevels(std::move(levels)));
        const auto result = checker.openProject(dir);
        REQUIRE_FALSE(result.ok);
        const auto said = result.error->path + ": " + result.error->message;
        INFO(said);
        CHECK(result.error->code == StorageErrorCode::ModelValidationFailed);
        CHECK(result.error->path == "$");
        CHECK(said.find("Clip " + clip) != std::string::npos);
        CHECK(said.find("stemLevels.drums") != std::string::npos);
    };
    refuseModel(wire::Object{{"drums", wire::Array{wire::Object{{"sample", 480001}, {"db", 0}}}}});
    refuseModel(wire::Object{
        {"drums", wire::Array{wire::Object{{"sample", 2000}, {"db", -6}}, wire::Object{{"sample", 1000}, {"db", 0}}}}});
    refuseModel(wire::Object{
        {"drums", wire::Array{wire::Object{{"sample", 1000}, {"db", 0}}, wire::Object{{"sample", 1000}, {"db", -6}}}}});

    // Non-finite dB and sample above 2^53 - 1 are refused before writing JSON.
    auto badDb = saved, badSample = saved;
    badDb.tracks[0].clips[0].stemLevels["drums"][0].db = -std::numeric_limits<double>::infinity();
    badSample.tracks[0].clips[0].stemLevels["drums"][0].sample = std::int64_t{1} << 53;
    for (const auto &broken : {badDb, badSample})
    {
        const auto unwritten = serializeProject(broken);
        REQUIRE_FALSE(unwritten.ok);
        CHECK(unwritten.error->code == StorageErrorCode::UnrepresentableValue);
        CHECK(unwritten.error->path == "tracks[0].clips[0].stemLevels.drums");
    }
}

// The test above already opens and saves a media without this field.
TEST_CASE("What a mashup was made from survives saving and reopening, and a broken recipe is refused", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "mashup";
    const auto file = dir / utf8ToPath(kProjectFileName);
    ProjectSession session;
    REQUIRE(session.createProject(dir, {generateId(), "Mashup", 48000, 124.0, {4, 4}}).ok);
    // The project does not have the song of the base.
    const auto voice = generateId(), base = generateId(), mashup = generateId();
    REQUIRE(session.bus().execute(ImportMediaCommand{voice, "media/a.wav", "sha256:a", 480000}).ok);
    REQUIRE(session.bus()
                .execute(ImportMediaCommand{
                    mashup, "media/m.wav", "sha256:m", 96000, "", "",
                    MashupRecipe{{voice, 1000, 480000}, {base, 0, 96000}, 1 / 1.03, 2, 14.1, -0.2, true}})
                .ok);
    const auto saved = session.bus().snapshot();
    REQUIRE(session.saveProject().ok);
    const auto text = readRawFile(file);
    const auto written = wire::parse(text);
    CHECK(written["formatVersion"].number() == 1);
    CHECK_FALSE(written["media"].array().at(0).has("mashup"));
    REQUIRE(session.openProject(dir).ok);
    CHECK(session.bus().snapshot() == saved);
    REQUIRE(session.saveProject().ok);
    CHECK(readRawFile(file) == text);

    const auto song = written["media"].array().at(1).object();
    const auto refuse = [&](const std::string &field, const std::optional<wire::Json> &value, StorageErrorCode code,
                            const std::string &says) {
        INFO(field);
        auto recipe = song.at("mashup").object();
        recipe.erase(field);
        if (value)
            recipe.emplace(field, *value);
        auto broken = song;
        broken["mashup"] = recipe;
        auto project = written.object();
        project["media"] = wire::Array{written["media"].array().at(0), broken};
        writeRawFile(file, wire::encodePretty(project));
        const auto result = session.openProject(dir);
        REQUIRE_FALSE(result.ok);
        const auto said = result.error->path + ": " + result.error->message;
        INFO(said);
        CHECK(result.error->code == code);
        CHECK(said.find(says) != std::string::npos);
        CHECK(session.bus().snapshot() == saved);
    };
    refuse("bridge", {}, StorageErrorCode::SchemaViolation, "media[1].mashup.bridge");
    refuse("voiceSemitones", 3, StorageErrorCode::SchemaViolation, "media[1].mashup.voiceSemitones");
    refuse("drums", 1, StorageErrorCode::UnknownField, "media[1].mashup.drums");
    refuse("voice", wire::Object{{"mediaId", voice}, {"startSample", 1000}, {"endSample", 480001}},
           StorageErrorCode::ModelValidationFailed, "Media " + mashup);

    // The command bus never lets these in, so writing the file is the last place to refuse them.
    auto tooLong = saved, silent = saved;
    tooLong.media.at(1).mashup.value().base.endSample = std::int64_t{1} << 53;
    silent.media.at(1).mashup.value().baseVolumeDb = -std::numeric_limits<double>::infinity();
    for (const auto &broken : {tooLong, silent})
    {
        const auto unwritten = serializeProject(broken);
        REQUIRE_FALSE(unwritten.ok);
        CHECK(unwritten.error->code == StorageErrorCode::UnrepresentableValue);
        CHECK(unwritten.error->path == "media[1].mashup");
    }
}

TEST_CASE("JSON integer precision boundary refuses integers above 2^53-1 without rounding", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "precision";
    std::optional<ProjectSession> owner(std::in_place);
    auto &session = *owner;
    REQUIRE(session.createProject(dir, {generateId(), "Precision", 48000, 120.0, {4, 4}}).ok);

    // Exact 2^53 - 1 succeeds and round-trips bit-exactly.
    const auto okMedia = generateId();
    REQUIRE(session.bus().execute(ImportMediaCommand{okMedia, "media/max.wav", "", kMaxSafeJsonInteger}).ok);
    REQUIRE(session.saveProject().ok);
    const std::string savedBefore = readRawFile(dir / utf8ToPath(kProjectFileName));

    // 2^53 + 1 is accepted by CommandBus (int64) but MUST be refused on save without rounding.
    const auto tooBigMedia = generateId();
    REQUIRE(session.bus().execute(ImportMediaCommand{tooBigMedia, "media/huge.wav", "", kMaxSafeJsonInteger + 2}).ok);
    REQUIRE(session.hasUnsavedChanges());

    auto saveRes = session.saveProject();
    REQUIRE_FALSE(saveRes.ok);
    REQUIRE(saveRes.error.has_value());
    REQUIRE(saveRes.error->code == StorageErrorCode::UnrepresentableValue);
    REQUIRE(session.hasUnsavedChanges());

    // Existing projeto.json on disk must be untouched.
    REQUIRE(readRawFile(dir / utf8ToPath(kProjectFileName)) == savedBefore);

    owner.reset(); // A project opens in one session at a time.
    ProjectSession reopened;
    REQUIRE(reopened.openProject(dir).ok);
    REQUIRE(reopened.bus().snapshot().media.size() == 1);
    REQUIRE(reopened.bus().snapshot().media[0].durationSamples == kMaxSafeJsonInteger);
}

TEST_CASE("Bad and corrupted files fail cleanly without altering the active session", "[storage]")
{
    TempDir temp;
    const auto goodDir = temp.path / "good";
    ProjectSession session;
    REQUIRE(session.createProject(goodDir, {generateId(), "Good Project", 48000, 120.0, {4, 4}}).ok);
    const auto tId = generateId();
    REQUIRE(session.bus().execute(AddTrackCommand{tId, "Original Track"}).ok);
    REQUIRE(session.saveProject().ok);

    const std::string validJson = readRawFile(goodDir / utf8ToPath(kProjectFileName));
    const auto snapshotBefore = session.bus().snapshot();
    const auto revBefore = session.bus().revision();
    const auto idBefore = session.projectId();

    auto assertOpenFailsUnchanged = [&](const std::filesystem::path &badDir, StorageErrorCode expectedCode) {
        auto res = session.openProject(badDir);
        INFO("Expected error for " << pathToUtf8(badDir) << ", got: " << (res.error ? res.error->message : "OK"));
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error.has_value());
        REQUIRE(res.error->code == expectedCode);
        REQUIRE(session.bus().snapshot() == snapshotBefore);
        REQUIRE(session.bus().revision() == revBefore);
        REQUIRE(session.projectId() == idBefore);
        REQUIRE(session.projectDirectory() == goodDir);
        REQUIRE_FALSE(session.hasUnsavedChanges());
    };

    SECTION("Empty file")
    {
        const auto badDir = temp.path / "empty";
        writeRawFile(badDir / utf8ToPath(kProjectFileName), "");
        assertOpenFailsUnchanged(badDir, StorageErrorCode::EmptyFile);
    }

    SECTION("Automation out of order, repeated, off the grid, empty or malformed")
    {
        const auto badDir = temp.path / "automation";
        const auto openWith = [&](const char *curves, StorageErrorCode code) {
            INFO(curves);
            for (const bool onTrack : {true, false})
            {
                auto root = wire::parse(validJson).object();
                auto channel = onTrack ? root.at("tracks").array().at(0).object() : root.at("master").object();
                channel["automation"] = wire::parse(curves);
                if (onTrack)
                    root["tracks"] = wire::Array{channel};
                else
                    root["master"] = channel;
                writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(root, 2));
                assertOpenFailsUnchanged(badDir, code);
            }
        };
        constexpr auto model = StorageErrorCode::ModelValidationFailed;
        openWith(R"([{"param":"volumeDb","points":[[2,0],[1,0]]}])", model);
        openWith(R"([{"param":"volumeDb","points":[[1,0],[1,-6]]}])", model);
        openWith(R"([{"param":"volumeDb","points":[[1.0000000001,0]]}])", model);
        openWith(R"([{"param":"volumeDb","points":[[1,12.5]]}])", model);
        openWith(R"([{"param":"volumeDb","points":[]}])", model);
        openWith(R"([{"param":"unknown","points":[[1,0]]}])", model);
        // An EQ that the project does not have.
        openWith(R"([{"param":"00000000-0000-4000-8000-0000000000ee.lowGainDb","points":[[1,0]]}])", model);
        openWith(R"([{"param":"volumeDb","points":[[1]]}])", StorageErrorCode::SchemaViolation);
        openWith(R"([{"param":"volumeDb","points":[[1,0]],"shape":"line"}])", StorageErrorCode::UnknownField);
    }

    SECTION("Truncated at multiple offsets")
    {
        const auto badDir = temp.path / "truncated";
        for (std::size_t cut : {std::size_t{1}, std::size_t{5}, validJson.size() / 4, validJson.size() / 2,
                                (validJson.size() * 3) / 4, validJson.size() - 3})
        {
            writeRawFile(badDir / utf8ToPath(kProjectFileName), validJson.substr(0, cut));
            auto res = session.openProject(badDir);
            REQUIRE_FALSE(res.ok);
            REQUIRE(res.error.has_value());
            REQUIRE(
                (res.error->code == StorageErrorCode::InvalidJson || res.error->code == StorageErrorCode::InvalidUtf8));
            REQUIRE(session.bus().snapshot() == snapshotBefore);
        }
    }

    SECTION("Invalid JSON, duplicate keys, and invalid UTF-8")
    {
        const auto badDir = temp.path / "badjson";
        writeRawFile(badDir / utf8ToPath(kProjectFileName), "{ not json");
        assertOpenFailsUnchanged(badDir, StorageErrorCode::InvalidJson);

        writeRawFile(badDir / utf8ToPath(kProjectFileName), "{\"formatVersion\":1,\"formatVersion\":1}");
        assertOpenFailsUnchanged(badDir, StorageErrorCode::InvalidJson);

        writeRawFile(badDir / utf8ToPath(kProjectFileName), std::string("{\"a\":\"\xFF\xFE\"}"));
        assertOpenFailsUnchanged(badDir, StorageErrorCode::InvalidUtf8);
    }

    SECTION("Future formatVersion is rejected with dedicated error and file is untouched")
    {
        const auto badDir = temp.path / "future";
        auto parsed = wire::parse(validJson);
        auto obj = parsed.object();
        obj["formatVersion"] = 2;
        obj["futureMarkers"] = wire::Array{};
        const std::string futureJson = wire::encodePretty(std::move(obj), 2) + "\n";
        const auto filePath = badDir / utf8ToPath(kProjectFileName);
        writeRawFile(filePath, futureJson);

        assertOpenFailsUnchanged(badDir, StorageErrorCode::UnsupportedFormatVersion);
        REQUIRE(readRawFile(filePath) == futureJson);
    }

    SECTION("Invalid formatVersion (0 or fractional)")
    {
        const auto badDir = temp.path / "badver";
        auto parsed = wire::parse(validJson);
        auto obj = parsed.object();
        obj["formatVersion"] = 0;
        writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(obj, 2));
        assertOpenFailsUnchanged(badDir, StorageErrorCode::InvalidFormatVersion);

        obj["formatVersion"] = 1.5;
        writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(obj, 2));
        assertOpenFailsUnchanged(badDir, StorageErrorCode::InvalidFormatVersion);
    }

    SECTION("Unknown fields at root and nested levels are rejected")
    {
        const auto badDir = temp.path / "unknown";
        auto parsed = wire::parse(validJson);
        auto obj = parsed.object();
        obj["extraUserField"] = "do not drop";
        writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(obj, 2));
        assertOpenFailsUnchanged(badDir, StorageErrorCode::UnknownField);

        auto nested = wire::parse(validJson);
        auto rootObj = nested.object();
        auto tracks = rootObj["tracks"].array();
        auto trackObj = tracks[0].object();
        trackObj["color"] = "#ff0000";
        tracks[0] = std::move(trackObj);
        rootObj["tracks"] = std::move(tracks);
        writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(rootObj, 2));
        assertOpenFailsUnchanged(badDir, StorageErrorCode::UnknownField);
    }

    SECTION("Duplicate ID, broken references, routing cycle, and out-of-range values")
    {
        const auto badDir = temp.path / "semantic";

        // Duplicate ID (bus shares project ID).
        {
            auto snap = snapshotBefore;
            snap.buses.push_back(Bus{snap.id, "Dup Bus", Mixer{}, {}});
            writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(wire::snapshot(snap), 2));
            assertOpenFailsUnchanged(badDir, StorageErrorCode::ModelValidationFailed);
        }

        // Broken media reference on clip.
        {
            auto snap = snapshotBefore;
            snap.tracks[0].clips.push_back(Clip{generateId(), generateId(), 0.0, 48000, 0, 0.0, 0.0});
            writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(wire::snapshot(snap), 2));
            assertOpenFailsUnchanged(badDir, StorageErrorCode::ModelValidationFailed);
        }

        // Broken bus output reference on track.
        {
            auto snap = snapshotBefore;
            snap.tracks[0].mixer.output = generateId();
            writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(wire::snapshot(snap), 2));
            assertOpenFailsUnchanged(badDir, StorageErrorCode::ModelValidationFailed);
        }

        // Routing cycle between two buses (A -> B -> A).
        {
            auto snap = snapshotBefore;
            const auto busA = generateId();
            const auto busB = generateId();
            snap.buses.push_back(Bus{busA, "Bus A", Mixer{0.0, 0.0, false, false, busB}, {}});
            snap.buses.push_back(Bus{busB, "Bus B", Mixer{0.0, 0.0, false, false, busA}, {}});
            writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(wire::snapshot(snap), 2));
            assertOpenFailsUnchanged(badDir, StorageErrorCode::ModelValidationFailed);
        }

        // Out-of-range volumeDb.
        {
            auto snap = snapshotBefore;
            snap.master.volumeDb = 42.0;
            writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(wire::snapshot(snap), 2));
            assertOpenFailsUnchanged(badDir, StorageErrorCode::SchemaViolation);
        }

        // Clip sample range exceeds media duration.
        {
            auto snap = snapshotBefore;
            const auto mId = generateId();
            snap.media.push_back(MediaItem{mId, "media/short.wav", "", 1000});
            snap.tracks[0].clips.push_back(Clip{generateId(), mId, 0.0, 2000, 0, 0.0, 0.0});
            writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(wire::snapshot(snap), 2));
            assertOpenFailsUnchanged(badDir, StorageErrorCode::ModelValidationFailed);
        }

        // Unknown effect parameter.
        {
            auto snap = snapshotBefore;
            snap.master.effects.push_back(Effect{generateId(), "limiter", {{"bogusParam", 1.0}}});
            writeRawFile(badDir / utf8ToPath(kProjectFileName), wire::encodePretty(wire::snapshot(snap), 2));
            assertOpenFailsUnchanged(badDir, StorageErrorCode::ModelValidationFailed);
        }
    }

    SECTION("Bounded reader enforces file size cap")
    {
        const auto largePath = temp.path / "large.json";
        writeRawFile(largePath, std::string(2048, ' '));
        auto res = readFileBounded(largePath, 1024);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error.has_value());
        REQUIRE(res.error->code == StorageErrorCode::FileTooLarge);
    }
}

TEST_CASE("Issue #22: reopening the same project keeps revision monotonic and updates observers", "[storage]")
{
    TempDir temp;
    const auto dirA = temp.path / "proj-a";
    const auto dirB = temp.path / "proj-b";

    ProjectSession session;
    std::vector<SessionChangeEvent> events;
    const auto token = session.addObserver([&](const SessionChangeEvent &ev) { events.push_back(ev); });

    const auto idA = generateId();
    REQUIRE(session.createProject(dirA, {idA, "Projeto A", 48000, 120.0, {4, 4}}).ok);
    REQUIRE(events.size() == 1);
    REQUIRE(events.back().projectId == idA);
    REQUIRE(events.back().projectReplaced);

    const auto track1 = generateId();
    REQUIRE(session.bus().execute(AddTrackCommand{track1, "Track 1"}).ok);
    REQUIRE(session.saveProject().ok);
    const auto savedTrackCount = session.bus().snapshot().tracks.size();
    REQUIRE(savedTrackCount == 1);

    // Edit without saving so reopening reverts to saved state.
    const auto track2 = generateId();
    REQUIRE(session.bus().execute(AddTrackCommand{track2, "Unsaved Track"}).ok);
    const auto revBeforeReopen = session.bus().revision();
    REQUIRE(events.back().revision == revBeforeReopen);
    REQUIRE_FALSE(events.back().projectReplaced);

    // Reopen the SAME project file (same projectId).
    REQUIRE(session.openProject(dirA).ok);
    REQUIRE(session.projectId() == idA);
    const auto revAfterReopen = session.bus().revision();
    // Revision must never decrease and must jump by at least +2 so the UI client
    // triggers a full snapshot reload even with the same projectId.
    REQUIRE(revAfterReopen >= revBeforeReopen + 2);
    REQUIRE(session.bus().snapshot().tracks.size() == 1);
    REQUIRE(events.back().projectId == idA);
    REQUIRE(events.back().revision == revAfterReopen);
    REQUIRE(events.back().projectReplaced);

    // Subsequent edits after reopen continue monotonically and reach the observer.
    const auto track3 = generateId();
    REQUIRE(session.bus().execute(AddTrackCommand{track3, "After Reopen"}).ok);
    REQUIRE(session.bus().revision() == revAfterReopen + 1);
    REQUIRE(events.back().projectId == idA);
    REQUIRE(events.back().revision == revAfterReopen + 1);
    REQUIRE_FALSE(events.back().projectReplaced);

    // Switching to another project updates the observer's projectId too.
    const auto idB = generateId();
    REQUIRE(session.createProject(dirB, {idB, "Projeto B", 48000, 128.0, {4, 4}}).ok);
    REQUIRE(events.back().projectId == idB);
    REQUIRE(events.back().projectReplaced);
    REQUIRE(events.back().revision > revAfterReopen + 1);

    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Track B"}).ok);
    REQUIRE(events.back().projectId == idB);
    REQUIRE_FALSE(events.back().projectReplaced);

    session.removeObserver(token);
}

TEST_CASE("Save As copies media and stems only, rejects unsafe destinations, and rolls back on failure", "[storage]")
{
    TempDir temp;
    const auto srcDir = temp.path / "source";
    const auto absAudio = temp.path / "external.wav";
    writeRawFile(absAudio, "external-audio");

    std::optional<ProjectSession> owner(std::in_place);
    auto &session = *owner;
    REQUIRE(session.createProject(srcDir, {generateId(), "Source", 48000, 120.0, {4, 4}}).ok);

    writeRawFile(srcDir / "media" / "kick.wav", "kick-data");
    writeRawFile(srcDir / "media" / "sub" / "snare.wav", "snare-data");
    writeRawFile(srcDir / "stems" / "vocals.wav", "vocals-data");
    writeRawFile(srcDir / "backups" / "autosave-20261219-120000-000.json", "{}");
    writeRawFile(srcDir / "cache" / "analise" / "abc.json", "{}");
    writeRawFile(srcDir / "cache" / "velocidade" / "fast.wav", "fast");

    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/kick.wav", "h1", 48000}).ok);
    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "stems/vocals.wav", "h2", 48000}).ok);
    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), pathToUtf8(absAudio), "h3", 48000}).ok);
    REQUIRE(session.saveProject().ok);

    SECTION(
        "Happy path copies media/, stems/ and the analyses, skips backups/ and other caches, preserves absolute paths")
    {
        const auto dstDir = temp.path / "copied";
        REQUIRE(session.saveProjectAs(dstDir).ok);
        REQUIRE(session.projectDirectory() == dstDir);
        REQUIRE_FALSE(session.hasUnsavedChanges());

        std::error_code ec;
        REQUIRE(readRawFile(dstDir / "media" / "kick.wav") == "kick-data");
        REQUIRE(readRawFile(dstDir / "media" / "sub" / "snare.wav") == "snare-data");
        REQUIRE(readRawFile(dstDir / "stems" / "vocals.wav") == "vocals-data");
        REQUIRE_FALSE(pathExistsLong(dstDir / "backups", ec));
        REQUIRE(readRawFile(dstDir / "cache" / "analise" / "abc.json") == "{}");
        REQUIRE_FALSE(pathExistsLong(dstDir / "cache" / "velocidade", ec));

        // Original remains completely intact.
        REQUIRE(readRawFile(srcDir / "media" / "kick.wav") == "kick-data");
        REQUIRE(pathExistsLong(srcDir / "backups" / "autosave-20261219-120000-000.json", ec));

        // Absolute media path kept verbatim.
        owner.reset(); // A project opens in one session at a time.
        ProjectSession reopened;
        REQUIRE(reopened.openProject(dstDir).ok);
        REQUIRE(reopened.bus().snapshot().media[2].path == pathToUtf8(absAudio));
        REQUIRE(reopened.missingMedia().empty());
    }

    SECTION("Rejects non-empty folder and destination inside source")
    {
        const auto nonEmpty = temp.path / "nonempty";
        writeRawFile(nonEmpty / "existing.txt", "do not touch");

        auto r1 = session.saveProjectAs(nonEmpty);
        REQUIRE_FALSE(r1.ok);
        REQUIRE(r1.error->code == StorageErrorCode::TargetNotEmpty);
        REQUIRE(readRawFile(nonEmpty / "existing.txt") == "do not touch");
        REQUIRE(session.projectDirectory() == srcDir);

        auto r2 = session.saveProjectAs(srcDir);
        REQUIRE_FALSE(r2.ok);
        REQUIRE(r2.error->code == StorageErrorCode::DestinationInsideSource);

        auto r3 = session.saveProjectAs(srcDir / "nested" / "copy");
        REQUIRE_FALSE(r3.ok);
        REQUIRE(r3.error->code == StorageErrorCode::DestinationInsideSource);
        REQUIRE(session.projectDirectory() == srcDir);
    }

    SECTION("Rejects relative media path escaping project folder")
    {
        REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "../outside.wav", "h4", 48000}).ok);
        const auto dstDir = temp.path / "escape-dst";
        auto res = session.saveProjectAs(dstDir);
        REQUIRE_FALSE(res.ok);
        REQUIRE(res.error->code == StorageErrorCode::PathEscapesProject);
        std::error_code ec;
        REQUIRE_FALSE(pathExistsLong(dstDir, ec));
        REQUIRE(session.projectDirectory() == srcDir);

        // Nested traversal like media/../../outside.wav must also be rejected.
        REQUIRE(session.bus().undo().ok);
        REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/../../outside.wav", "h5", 48000}).ok);
        auto res2 = session.saveProjectAs(dstDir);
        REQUIRE_FALSE(res2.ok);
        REQUIRE(res2.error->code == StorageErrorCode::PathEscapesProject);
        REQUIRE_FALSE(pathExistsLong(dstDir, ec));
        REQUIRE(session.projectDirectory() == srcDir);
    }

    SECTION("createProject rejects non-empty directory and saveProject rejects unbound session")
    {
        ProjectSession fresh;
        auto noDir = fresh.saveProject();
        REQUIRE_FALSE(noDir.ok);
        REQUIRE(noDir.error->code == StorageErrorCode::NoProjectDirectory);

        const auto nonEmpty = temp.path / "create-nonempty";
        writeRawFile(nonEmpty / "keep.txt", "untouched");
        auto beforeSnap = session.bus().snapshot();
        auto r = session.createProject(nonEmpty, {generateId(), "Should Fail", 48000, 120.0, {4, 4}});
        REQUIRE_FALSE(r.ok);
        REQUIRE(r.error->code == StorageErrorCode::TargetNotEmpty);
        REQUIRE(readRawFile(nonEmpty / "keep.txt") == "untouched");
        REQUIRE(session.projectDirectory() == srcDir);
        REQUIRE(session.bus().snapshot() == beforeSnap);
    }

    SECTION("Mid-copy failure rolls back newly created folder and leaves pre-existing empty folder empty")
    {
        owner.reset(); // A project opens in one session at a time.

        // Case 1: Non-existent target dir -> completely removed on failure.
        {
            std::atomic<int> copied{0};
            ProjectSession::Options opts;
            opts.copyFileHook = [&](const std::filesystem::path &from, const std::filesystem::path &to) {
                if (copied.fetch_add(1) == 1)
                    return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), "Simulated copy fail"});
                std::error_code ec;
                return copyFileLong(from, to, ec)
                           ? OperationResult::success()
                           : OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), ec.message()});
            };
            ProjectSession s(std::move(opts));
            REQUIRE(s.openProject(srcDir).ok);

            const auto dstNew = temp.path / "rollback-new";
            auto res = s.saveProjectAs(dstNew);
            REQUIRE_FALSE(res.ok);
            std::error_code ec;
            REQUIRE_FALSE(pathExistsLong(dstNew, ec));
            REQUIRE(s.projectDirectory() == srcDir);
        }

        // Case 2: Pre-existing empty target dir -> kept empty, no projeto.json left behind.
        {
            std::atomic<int> copied{0};
            ProjectSession::Options opts;
            opts.copyFileHook = [&](const std::filesystem::path &from, const std::filesystem::path &to) {
                if (copied.fetch_add(1) == 1)
                    return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), "Simulated copy fail"});
                std::error_code ec;
                return copyFileLong(from, to, ec)
                           ? OperationResult::success()
                           : OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), ec.message()});
            };
            ProjectSession s(std::move(opts));
            REQUIRE(s.openProject(srcDir).ok);

            const auto dstEmpty = temp.path / "rollback-empty";
            std::error_code ec;
            createDirectoriesLong(dstEmpty, ec);
            REQUIRE_FALSE(ec);

            auto res = s.saveProjectAs(dstEmpty);
            REQUIRE_FALSE(res.ok);
            REQUIRE(isDirectoryLong(dstEmpty, ec));
            REQUIRE(isDirectoryEmptyLong(dstEmpty, ec));
            REQUIRE(s.projectDirectory() == srcDir);
        }
    }
}

TEST_CASE("The first save brings the songs of the unsaved project, and the next ones bring what came late", "[storage]")
{
    TempDir temp;
    const auto unsaved = temp.path / "unsaved", saved = temp.path / "saved", copy = temp.path / "copy";
    const auto song = [](const std::filesystem::path &folder, const std::string &name) {
        return folder / "media" / utf8ToPath(name);
    };
    const auto songs = [](const std::filesystem::path &folder) {
        std::vector<std::string> names;
        for (const auto &entry : std::filesystem::directory_iterator(folder / "media"))
            names.push_back(pathToUtf8(entry.path().filename()));
        std::ranges::sort(names);
        return names;
    };
    FakeClock clock;
    bool diskFull = false;
    ProjectSession::Options options;
    options.clock = clock.clock();
    options.copyFileHook = [&](const std::filesystem::path &from, const std::filesystem::path &to) {
        std::error_code ec;
        // Like a full disk, it leaves a piece of the file behind.
        if (diskFull)
            writeRawFile(to, "so");
        if (!diskFull && copyFileLong(from, to, ec))
            return OperationResult::success();
        return OperationResult::failure({StorageErrorCode::IoError, pathToUtf8(to), "No space"});
    };
    ProjectSession session(std::move(options));
    session.setUnsavedFolder(unsaved);
    const auto files = session.files();
    const auto add = [&](const std::string &name) {
        writeRawFile(song(unsaved, name), "sound of " + name);
        REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/" + name, "hash", 48000}).ok);
    };
    add("a.wav");
    // One that left the project, and one that is still being written.
    const std::string unfinished = ".deejai-media-0123456789abcdef0123456789abcdef.tmp";
    writeRawFile(song(unsaved, "removed.wav"), "sound");
    // Two analyses, and something that cannot be copied as one. The songs matter more.
    const auto analysis = [](const std::filesystem::path &folder, const std::string &name) {
        return folder / "cache" / "analise" / name;
    };
    writeRawFile(analysis(unsaved, "a.json"), "beats of a");
    writeRawFile(analysis(unsaved, "b.json") / "x", "?");
    writeRawFile(analysis(unsaved, "c.json"), "beats of c");
    writeRawFile(analysis(unsaved, unfinished), "be");
    writeRawFile(unsaved / "cache" / "espectro" / "a.bin", "bars of a");
    writeRawFile(song(unsaved, unfinished), "so");

    CHECK(files.directory() == unsaved);
    const auto first = session.saveProjectAs(saved);
    INFO((first.error ? first.error->message : ""));
    REQUIRE(first.ok);
    CHECK(songs(saved) == std::vector<std::string>{"a.wav"});
    CHECK(readRawFile(song(saved, "a.wav")) == "sound of a.wav");
    CHECK(readRawFile(analysis(saved, "a.json")) == "beats of a");
    CHECK(readRawFile(analysis(saved, "c.json")) == "beats of c");
    std::error_code ec;
    CHECK_FALSE(pathExistsLong(analysis(saved, unfinished), ec));
    CHECK(readRawFile(saved / "cache" / "espectro" / "a.bin") == "bars of a");
    CHECK(session.missingMedia().empty());
    // It would go away with the folder of before.
    const auto inside = session.saveProjectAs(unsaved / "media" / "copy");
    REQUIRE_FALSE(inside.ok);
    CHECK(inside.error->code == StorageErrorCode::DestinationInsideSource);
    // New files go to the new folder. What may be playing stays where it is.
    CHECK(files.directory() == saved);
    CHECK(files.find("media/a.wav") == song(unsaved, "a.wav"));

    // This one was being read during the save, so its file went to the folder of before.
    add("late.wav");
    CHECK(files.find("media/late.wav") == song(unsaved, "late.wav"));
    const auto before = readRawFile(saved / "projeto.json");
    diskFull = true;
    const auto refused = session.saveProject();
    REQUIRE_FALSE(refused.ok);
    CHECK(refused.error->code == StorageErrorCode::IoError);
    CHECK(readRawFile(saved / "projeto.json") == before);
    CHECK(songs(saved) == std::vector<std::string>{"a.wav"});
    CHECK(session.hasUnsavedChanges());
    const auto autosave = [&] {
        REQUIRE_FALSE(session.pollAutosave());
        clock.advance(std::chrono::minutes(2));
        REQUIRE(session.pollAutosave());
        session.waitForPendingOperations();
        CHECK_FALSE(session.lastAutosaveError());
    };
    SECTION("when the person saves")
    {
        diskFull = false;
        REQUIRE(session.saveProject().ok);
    }
    SECTION("and the automatic copy too, or it would not open whole")
    {
        // Without the song it still protects the rest, and leaves no piece of the song behind.
        autosave();
        CHECK(songs(saved) == std::vector<std::string>{"a.wav"});
        CHECK(listAutosaveFiles(saved / "backups").size() == 1);
        diskFull = false;
        REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Next"}).ok);
        autosave();
        CHECK(listAutosaveFiles(saved / "backups").size() == 2);
    }
    CHECK(songs(saved) == std::vector<std::string>{"a.wav", "late.wav"});
    CHECK(readRawFile(song(saved, "late.wav")) == "sound of late.wav");

    // From a folder of the person, everything goes along, except what the app itself is still writing.
    writeRawFile(song(saved, "notes.txt"), "mine");
    writeRawFile(song(saved, unfinished), "so");
    REQUIRE(session.saveProjectAs(copy).ok);
    CHECK(songs(copy) == std::vector<std::string>{"a.wav", "late.wav", "notes.txt"});
    CHECK(files.directory() == copy);
    CHECK(files.find("media/a.wav") == song(unsaved, "a.wav"));
    CHECK(files.find("media/new.wav") == song(copy, "new.wav"));
    removeAllLong(unsaved, ec);
    CHECK(readRawFile(files.find("media/a.wav")) == "sound of a.wav");
}

TEST_CASE("A project folder that disappeared is not made again with only a part of the songs", "[storage]")
{
    TempDir temp;
    const auto unsaved = temp.path / "unsaved", saved = temp.path / "saved";
    ProjectSession::Options options;
    options.simulateNoFolderLock = true;
    ProjectSession session(std::move(options));
    session.setUnsavedFolder(unsaved);
    writeRawFile(unsaved / "media" / "a.wav", "sound");
    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/a.wav", "hash", 48000}).ok);
    REQUIRE(session.saveProjectAs(saved).ok);
    std::error_code ec;
    removeAllLong(saved, ec);
    REQUIRE_FALSE(ec);
    const auto refused = session.saveProject();
    REQUIRE_FALSE(refused.ok);
    CHECK(refused.error->code == StorageErrorCode::IoError);
    CHECK_FALSE(pathExistsLong(saved, ec));
    // The songs are still in the folder of before, so the person can save it somewhere else.
    REQUIRE(session.saveProjectAs(temp.path / "again").ok);
    CHECK(session.missingMedia().empty());
    CHECK(readRawFile(temp.path / "again" / "media" / "a.wav") == "sound");

    // Not when one of them was only in the folder that disappeared.
    writeRawFile(temp.path / "again" / "media" / "b.wav", "sound");
    REQUIRE(session.bus().execute(ImportMediaCommand{generateId(), "media/b.wav", "hash", 48000}).ok);
    removeAllLong(temp.path / "again", ec);
    REQUIRE_FALSE(ec);
    REQUIRE_FALSE(session.saveProjectAs(temp.path / "last").ok);
    CHECK_FALSE(pathExistsLong(temp.path / "last", ec));
}

TEST_CASE("Opening a project with missing media succeeds and reports missing items", "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "missing-media";
    const auto existingAbs = temp.path / "present-abs.wav";
    const auto missingAbs = temp.path / "missing-abs.wav";
    writeRawFile(existingAbs, "ok");

    std::optional<ProjectSession> owner(std::in_place);
    auto &creator = *owner;
    REQUIRE(creator.createProject(dir, {generateId(), "Missing Media", 48000, 120.0, {4, 4}}).ok);
    writeRawFile(dir / "media" / "ok.wav", "ok");

    const auto mOkRel = generateId();
    const auto mMissingRel = generateId();
    const auto mOkAbs = generateId();
    const auto mMissingAbs = generateId();

    REQUIRE(creator.bus().execute(ImportMediaCommand{mOkRel, "media/ok.wav", "", 48000}).ok);
    REQUIRE(creator.bus().execute(ImportMediaCommand{mMissingRel, "media/gone.wav", "", 48000}).ok);
    REQUIRE(creator.bus().execute(ImportMediaCommand{mOkAbs, pathToUtf8(existingAbs), "", 48000}).ok);
    REQUIRE(creator.bus().execute(ImportMediaCommand{mMissingAbs, pathToUtf8(missingAbs), "", 48000}).ok);
    REQUIRE(creator.saveProject().ok);

    owner.reset(); // A project opens in one session at a time.
    ProjectSession opener;
    auto res = opener.openProject(dir);
    REQUIRE(res.ok);
    REQUIRE(res.missingMedia.size() == 2);
    REQUIRE(opener.missingMedia() == res.missingMedia);
    REQUIRE(res.missingMedia[0].mediaId == mMissingRel);
    REQUIRE(res.missingMedia[0].storedPath == "media/gone.wav");
    REQUIRE(res.missingMedia[1].mediaId == mMissingAbs);
    REQUIRE(res.missingMedia[1].storedPath == pathToUtf8(missingAbs));
}

TEST_CASE("Autosave obeys 2-minute interval, 20-file retention, newer backup recovery, and retry on failure",
          "[storage]")
{
    TempDir temp;
    const auto dir = temp.path / "autosave-proj";
    FakeClock fakeClock;

    std::atomic<bool> failNextAutosave{false};
    std::vector<AutosaveEvent> autosaveEvents;

    ProjectSession::Options opts;
    opts.clock = fakeClock.clock();
    opts.autosaveInterval = kDefaultAutosaveInterval;
    opts.maxAutosaveFiles = kMaxAutosaveFiles;
    opts.atomicWriteOptions.faultHook = [&](AtomicWriteStage stage,
                                            const std::filesystem::path &tempPath) -> std::optional<StorageError> {
        if (stage == AtomicWriteStage::Swap && failNextAutosave.load() &&
            pathToUtf8(tempPath.filename()).find("autosave-") != std::string::npos)
        {
            return StorageError{StorageErrorCode::IoError, pathToUtf8(tempPath), "Simulated autosave failure"};
        }
        return std::nullopt;
    };

    std::optional<ProjectSession> owner(std::in_place, std::move(opts));
    auto &session = *owner;
    session.setAutosaveCallback([&](const AutosaveEvent &ev) { autosaveEvents.push_back(ev); });

    REQUIRE(session.createProject(dir, {generateId(), "Autosave Project", 48000, 120.0, {4, 4}}).ok);
    const std::string savedProjectJson = readRawFile(dir / utf8ToPath(kProjectFileName));

    // Clean project: advancing 10 minutes triggers no autosave.
    fakeClock.advance(std::chrono::minutes(10));
    REQUIRE_FALSE(session.pollAutosave());
    REQUIRE(listAutosaveFiles(dir / "backups").empty());

    // Make an edit -> dirty. Before 2 minutes, no autosave.
    const auto t1 = generateId();
    REQUIRE(session.bus().execute(AddTrackCommand{t1, "Edit 1"}).ok);
    REQUIRE(session.hasUnsavedChanges());
    fakeClock.advance(std::chrono::seconds(119));
    REQUIRE_FALSE(session.pollAutosave());

    // At 2 minutes -> autosave fires, leaves projeto.json and dirty flag untouched.
    fakeClock.advance(std::chrono::seconds(1));
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();

    REQUIRE(autosaveEvents.size() == 1);
    REQUIRE(autosaveEvents.back().ok);
    REQUIRE(session.hasUnsavedChanges());
    REQUIRE(readRawFile(dir / utf8ToPath(kProjectFileName)) == savedProjectJson);
    REQUIRE(listAutosaveFiles(dir / "backups").size() == 1);

    // No new edits -> next 2 minutes triggers nothing.
    fakeClock.advance(std::chrono::minutes(4));
    REQUIRE_FALSE(session.pollAutosave());
    REQUIRE(listAutosaveFiles(dir / "backups").size() == 1);

    // Failure is reported and retried on the next 2-minute interval.
    REQUIRE(session.bus().execute(RenameTrackCommand{t1, "Edit 2"}).ok);
    failNextAutosave.store(true);
    fakeClock.advance(std::chrono::minutes(2));
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();
    REQUIRE(autosaveEvents.size() == 2);
    REQUIRE_FALSE(autosaveEvents.back().ok);
    REQUIRE(session.lastAutosaveError().has_value());

    failNextAutosave.store(false);
    fakeClock.advance(std::chrono::minutes(2));
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();
    REQUIRE(autosaveEvents.size() == 3);
    REQUIRE(autosaveEvents.back().ok);
    REQUIRE_FALSE(session.lastAutosaveError().has_value());

    // Retention limit: keep 20 newest autosaves, never delete non-matching user files.
    writeRawFile(dir / "backups" / "manual-notes.txt", "keep");
    writeRawFile(dir / "backups" / "autosave-custom.json", "{}");
    for (int i = 0; i < 23; ++i)
    {
        REQUIRE(session.bus().execute(RenameTrackCommand{t1, "Rev " + std::to_string(i)}).ok);
        fakeClock.advance(std::chrono::minutes(2));
        REQUIRE(session.pollAutosave());
        session.waitForPendingOperations();
    }

    const auto backups = listAutosaveFiles(dir / "backups");
    REQUIRE(backups.size() == kMaxAutosaveFiles);
    std::error_code ec;
    REQUIRE(isRegularFileLong(dir / "backups" / "manual-notes.txt", ec));
    REQUIRE(isRegularFileLong(dir / "backups" / "autosave-custom.json", ec));

    // Ensure the newest backup has a strictly newer filesystem timestamp than projeto.json and every other backup. On a
    // busy machine the writes above take long enough for the others to be well ahead of projeto.json.
    const auto newestBackupPath = backups.back().path;
    const auto projTime = lastWriteTimeLong(dir / utf8ToPath(kProjectFileName), ec);
    REQUIRE(projTime.has_value());
    auto latestTime = *projTime;
    for (const auto &backup : backups)
        latestTime = std::max(latestTime, backup.lastWriteTime);
    std::filesystem::last_write_time(toNativeLongPath(newestBackupPath), latestTime + std::chrono::seconds(5), ec);
    REQUIRE_FALSE(ec);

    // Reopening reports the newer backup without auto-recovering it.
    owner.reset(); // A project opens in one session at a time.
    ProjectSession reopened;
    auto openRes = reopened.openProject(dir);
    REQUIRE(openRes.ok);
    REQUIRE(openRes.newerBackup.has_value());
    REQUIRE(openRes.newerBackup->fileName == backups.back().fileName);
    REQUIRE(reopened.bus().snapshot().tracks.empty()); // projeto.json still has 0 tracks.
    REQUIRE_FALSE(reopened.hasUnsavedChanges());

    // Explicitly recovering the backup loads its edits as unsaved changes without touching projeto.json.
    auto recRes = reopened.openBackup(openRes.newerBackup->path);
    REQUIRE(recRes.ok);
    REQUIRE(reopened.hasUnsavedChanges());
    REQUIRE(reopened.projectDirectory() == dir);
    REQUIRE(reopened.bus().snapshot().tracks.size() == 1);
    REQUIRE(reopened.bus().snapshot().tracks[0].name == "Rev 22");
    REQUIRE(readRawFile(dir / utf8ToPath(kProjectFileName)) == savedProjectJson);
}

TEST_CASE("Editing during async save keeps unsaved flag and shutdown waits cleanly", "[storage][threading]")
{
    TempDir temp;
    const auto dir = temp.path / "async-proj";

    SECTION("Editing during an in-flight save preserves unsaved state and runs I/O off caller thread")
    {
        const auto mainThreadId = std::this_thread::get_id();
        std::atomic<bool> sawWorkerThread{false};
        std::promise<void> enteredWrite;
        std::promise<void> releaseWrite;
        auto releaseFuture = releaseWrite.get_future().share();
        std::atomic<bool> gateActive{false};

        ProjectSession::Options opts;
        opts.beforeWriteHook = [&](const std::filesystem::path &) {
            sawWorkerThread.store(std::this_thread::get_id() != mainThreadId);
            if (gateActive.exchange(false))
            {
                enteredWrite.set_value();
                releaseFuture.wait();
            }
        };

        std::optional<ProjectSession> owner(std::in_place, std::move(opts));
        auto &session = *owner;
        REQUIRE(session.createProject(dir, {generateId(), "Async Save", 48000, 120.0, {4, 4}}).ok);
        REQUIRE(sawWorkerThread.load());

        const auto t1 = generateId();
        REQUIRE(session.bus().execute(AddTrackCommand{t1, "Before Save"}).ok);

        gateActive.store(true);
        OperationResult asyncResult;
        bool callbackCalled = false;
        session.saveProjectAsync([&](OperationResult r) {
            asyncResult = std::move(r);
            callbackCalled = true;
        });

        // Wait until background worker is paused mid-save, then edit on message thread.
        enteredWrite.get_future().wait();
        const auto t2 = generateId();
        REQUIRE(session.bus().execute(AddTrackCommand{t2, "During Save"}).ok);

        // Let the save finish.
        releaseWrite.set_value();
        session.waitForPendingOperations();

        REQUIRE(callbackCalled);
        REQUIRE(asyncResult.ok);
        // Because an edit occurred during the save, project MUST remain unsaved.
        REQUIRE(session.hasUnsavedChanges());

        // Disk contains the snapshot captured before the edit (1 track).
        owner.reset(); // A project opens in one session at a time.
        ProjectSession verifier;
        REQUIRE(verifier.openProject(dir).ok);
        REQUIRE(verifier.bus().snapshot().tracks.size() == 1);
        REQUIRE(verifier.bus().snapshot().tracks[0].name == "Before Save");
    }

    SECTION("Destroying ProjectSession mid-save waits for write to finish and ignores stale callbacks")
    {
        const auto shutdownDir = temp.path / "shutdown-proj";
        std::promise<void> enteredWrite;
        std::atomic<bool> gateActive{false};
        std::atomic<bool> writeFinished{false};
        std::atomic<bool> userCallbackInvoked{false};

        std::mutex dispatchMutex;
        std::vector<std::function<void()>> deferredDispatches;

        {
            ProjectSession::Options opts;
            opts.dispatcher = [&](std::function<void()> fn) {
                std::lock_guard<std::mutex> lock(dispatchMutex);
                deferredDispatches.push_back(std::move(fn));
            };
            opts.beforeWriteHook = [&](const std::filesystem::path &) {
                if (gateActive.exchange(false))
                {
                    enteredWrite.set_value();
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                    writeFinished.store(true);
                }
            };

            ProjectSession session(std::move(opts));
            REQUIRE(session.createProject(shutdownDir, {generateId(), "Shutdown", 48000, 120.0, {4, 4}}).ok);
            REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Persisted On Shutdown"}).ok);

            gateActive.store(true);
            session.saveProjectAsync([&](OperationResult) { userCallbackInvoked.store(true); });
            enteredWrite.get_future().wait();
            // session destructor runs here while save is actively in flight!
        }

        // Destructor must have waited until the save completely finished.
        REQUIRE(writeFinished.load());

        // Running stale dispatched callbacks after destruction must be a safe no-op.
        std::vector<std::function<void()>> toRun;
        {
            std::lock_guard<std::mutex> lock(dispatchMutex);
            toRun.swap(deferredDispatches);
        }
        for (auto &fn : toRun)
            fn();
        REQUIRE_FALSE(userCallbackInvoked.load());

        // The saved file on disk must be complete and valid.
        ProjectSession verifier;
        REQUIRE(verifier.openProject(shutdownDir).ok);
        REQUIRE(verifier.bus().snapshot().tracks.size() == 1);
        REQUIRE(verifier.bus().snapshot().tracks[0].name == "Persisted On Shutdown");
    }

    SECTION("Queued async saves execute strictly one at a time in FIFO order")
    {
        const auto fifoDir = temp.path / "fifo-proj";
        std::atomic<int> activeWriters{0};
        std::atomic<int> maxConcurrentWriters{0};
        std::vector<int> completionOrder;

        ProjectSession::Options opts;
        opts.beforeWriteHook = [&](const std::filesystem::path &) {
            const int now = activeWriters.fetch_add(1) + 1;
            int prev = maxConcurrentWriters.load();
            while (now > prev && !maxConcurrentWriters.compare_exchange_weak(prev, now))
            {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            activeWriters.fetch_sub(1);
        };

        std::optional<ProjectSession> owner(std::in_place, std::move(opts));
        auto &session = *owner;
        REQUIRE(session.createProject(fifoDir, {generateId(), "FIFO", 48000, 120.0, {4, 4}}).ok);
        const auto tId = generateId();
        REQUIRE(session.bus().execute(AddTrackCommand{tId, "v0"}).ok);

        for (int i = 1; i <= 5; ++i)
        {
            REQUIRE(session.bus().execute(RenameTrackCommand{tId, "v" + std::to_string(i)}).ok);
            session.saveProjectAsync([&completionOrder, i](OperationResult r) {
                REQUIRE(r.ok);
                completionOrder.push_back(i);
            });
        }

        session.waitForPendingOperations();
        REQUIRE(maxConcurrentWriters.load() == 1);
        REQUIRE(completionOrder == std::vector<int>{1, 2, 3, 4, 5});
        REQUIRE_FALSE(session.hasUnsavedChanges());

        owner.reset(); // A project opens in one session at a time.
        ProjectSession verifier;
        REQUIRE(verifier.openProject(fifoDir).ok);
        REQUIRE(verifier.bus().snapshot().tracks[0].name == "v5");
    }
}

TEST_CASE("Paths with accents, spaces, emojis, and length beyond 260 characters work end-to-end", "[storage]")
{
    TempDir temp;
    // Build a deeply nested path > 280 chars with accents, spaces, and emojis.
    auto deepDir = temp.path / utf8ToPath("Est\xC3\xBA"
                                          "dio Produ\xC3\xA7\xC3\xA3o \xF0\x9F\x8E\xB5");
    for (int i = 0; i < 6; ++i)
        deepDir /= utf8ToPath("Pasta Longa Com Acentos \xC3\xA1\xC3\xA9\xC3\xAD\xC3\xB3\xC3\xBA " + std::to_string(i) +
                              " \xF0\x9F\x8E\xA7 0123456789abcdef");

    const auto deepUtf8 = pathToUtf8(deepDir);
    REQUIRE(deepUtf8.size() > 280);

    FakeClock fakeClock;
    ProjectSession::Options opts;
    opts.clock = fakeClock.clock();
    std::optional<ProjectSession> owner(std::in_place, std::move(opts));
    auto &session = *owner;

    REQUIRE(session.createProject(deepDir, {generateId(), "Projeto Longo \xF0\x9F\x94\xA5", 48000, 128.0, {4, 4}}).ok);
    writeRawFile(deepDir / "media" / utf8ToPath("batida \xC3\xA7\xC3\xA3o \xF0\x9F\xA5\x81.wav"), "pcm");
    REQUIRE(
        session.bus()
            .execute(ImportMediaCommand{generateId(), "media/batida \xC3\xA7\xC3\xA3o \xF0\x9F\xA5\x81.wav", "", 48000})
            .ok);
    REQUIRE(session.saveProject().ok);

    // Trigger autosave in the long path too.
    REQUIRE(session.bus().execute(AddTrackCommand{generateId(), "Faixa \xC3\x9Anica"}).ok);
    fakeClock.advance(std::chrono::minutes(2));
    REQUIRE(session.pollAutosave());
    session.waitForPendingOperations();
    REQUIRE(listAutosaveFiles(deepDir / "backups").size() == 1);

    // Save As to another long accented/emoji path.
    const auto secondLongDir = deepDir.parent_path() / utf8ToPath("C\xC3\xB3pia Final \xF0\x9F\x8E\xA7 9876543210");
    REQUIRE(session.saveProjectAs(secondLongDir).ok);
    const auto saved = session.bus().snapshot();

    owner.reset(); // A project opens in one session at a time.
    ProjectSession reopened;
    auto openRes = reopened.openProject(secondLongDir);
    REQUIRE(openRes.ok);
    REQUIRE(openRes.missingMedia.empty());
    REQUIRE(reopened.bus().snapshot() == saved);
}
