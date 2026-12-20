#include "ClipFades.h"
#include "CommandBus.h"
#include "Observe.h"
#include "PlaybackImpl.h"
#include <catch2/catch_test_macros.hpp>
#include <random>
#include <set>
#include <thread>

namespace deejai
{
struct PlaybackTestAccess
{
    static auto &get(PlaybackEngine &engine)
    {
        return *engine.impl;
    }
};
} // namespace deejai

namespace
{
using namespace deejai;
namespace te = tracktion;
constexpr int rate = 48000, block = 256;
constexpr int length = rate * 8;

void writeWave(const juce::File &file, float value = 0.125f, int sampleRate = rate, bool ramp = false)
{
    juce::AudioBuffer<float> buf(2, length);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < length; ++i)
            buf.setSample(ch, i, ramp ? float(i % 1024) / 4096 : value);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(sampleRate).withNumChannels(2).withBitsPerSample(24));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(buf, 0, length));
}

struct Fixture
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile file{".wav"};
    PlaybackEngine::ResolvePath resolve = [this](const std::string &path) {
        return std::filesystem::path(file.getFile().getSiblingFile(path).getFullPathName().toWideCharPointer());
    };
    PlaybackEngine engine{resolve};
    ProjectSnapshot project;
    Id media = generateId(), first = generateId(), second = generateId();
    Fixture()
    {
        project.id = generateId();
        project.media.push_back({media, file.getFile().getFileName().toStdString(), "sha256:a", length});
        project.tracks.push_back({generateId(), "A", {}, {}, {{first, media, 0, length}}});
    }
};

void pump(int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

TEST_CASE_METHOD(Fixture, "Hosted playback retains the active voice through edits", "[hosted]")
{
    initObserver();
    Counts control;
    activeCounts = &control;
    auto *ptr = ::operator new(32);
    ::operator delete(ptr);
    activeCounts = nullptr;
    REQUIRE(control.allocations == 1);
    REQUIRE(control.frees == 1);
    control.reset();
    activeCounts = &control;
    void *volatile direct = std::malloc(32);
    std::free(direct);
    activeCounts = nullptr;
    REQUIRE(control.mallocCalls == 1);
    REQUIRE(control.frees == 1);

    writeWave(file.getFile());
    // One file per track (#40). A second clip shares the playing voice's source.
    juce::TemporaryFile other(".wav");
    writeWave(other.getFile(), 0.0625f);
    const auto otherId = generateId();
    project.media.push_back({otherId, other.getFile().getFileName().toStdString(), "sha256:b", length});
    project.tracks.push_back({generateId(), "B", {}, {}, {{generateId(), otherId, 0, length}}});
    auto &clips = project.tracks.front().clips;
    clips.push_back({second, media, 20, rate});
    engine.apply(project);
    auto *original = PlaybackTestAccess::get(engine).clips.at(first).wave.get();
    engine.prepare();
    pump(300);
    engine.seek(rate);
    engine.play();
    Counts steady, editing;
    std::atomic<int> phase{0};
    int blocks[3]{};
    float minimum = 1, maximum = 0;
    std::jthread device([&](std::stop_token token) {
        float left[block], right[block];
        while (!token.stop_requested())
        {
            const auto current = phase.load();
            activeCounts = current == 0 ? nullptr : current == 1 ? &steady : &editing;
            engine.process(left, right);
            activeCounts = nullptr;
            ++blocks[current];
            if (current)
                for (int i = 0; i < block; ++i)
                {
                    minimum = std::min({minimum, left[i], right[i]});
                    maximum = std::max({maximum, left[i], right[i]});
                }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });
    pump(450);
    phase = 1;
    pump(250);
    phase = 2;
    const auto tail = generateId();
    for (int i = 0; i < 12; ++i)
    {
        clips[1].startBeat += 0.25;
        clips[1].lengthSamples -= 100;
        clips[1].fadeInBeats += 0.01;
        if (i % 2 == 0)
            clips.push_back({tail, media, 26, rate});
        else
            clips.pop_back();
        engine.apply(project);
        pump(65);
    }
    pump(700);
    device.request_stop();
    device.join();
    auto &host = PlaybackTestAccess::get(engine);
    auto &transport = host.edit->getTransport();
    auto *deviceOut = host.engine.getDeviceManager().getDefaultWaveOutDevice();
    REQUIRE(deviceOut);
    CHECK(deviceOut->isEnabled());
    CHECK(transport.isPlaying());
    CHECK(transport.getPosition().inSeconds() > 1.0);
    engine.stop();
    CHECK(PlaybackTestAccess::get(engine).clips.at(first).wave.get() == original);
    CHECK(blocks[1] > 5);
    CHECK(blocks[2] > 20);
    CHECK(steady.totalAllocations() == 0);
    CHECK(steady.frees == 0);
    CHECK(editing.totalAllocations() == 0);
    CHECK(editing.frees == 0);
    // Unity gain on an exactly representable constant, allowing float gain rounding.
    CHECK(minimum > 0.18749f);
    CHECK(maximum < 0.18751f);
}

// Inputs use binary fractions exactly representable in 24-bit PCM. The margin
// covers float gain ramps, summation and the 32-bit WAV render round trip.
constexpr float tolerance = 0.000002f;

template <class Expected> void checkSamples(PlaybackEngine &engine, int start, int frames, Expected expected)
{
    const auto rendered = engine.render(start, frames);
    for (const auto &channel : rendered)
        for (int i = 0; i < frames; ++i)
        {
            const auto target = expected(i + start);
            if (!(std::abs(channel[i] - target) <= tolerance))
            {
                CAPTURE(i, start, target, channel[i]);
                FAIL("Unexpected output sample");
            }
        }
}

TEST_CASE_METHOD(Fixture, "Replacement invalidates a mapped reader despite identical timestamps", "[media]")
{
    writeWave(file.getFile());
    engine.apply(project);
    auto &impl = PlaybackTestAccess::get(engine);
    const te::AudioFile source(impl.engine, file.getFile());
    auto &cache = impl.engine.getAudioFileManager().cache;
    auto reader = cache.createReader(source);
    REQUIRE(reader);
    juce::AudioBuffer<float> buffer(2, 64);
    const auto stereo = te::ChannelConfiguration::stereo();
    auto read = [&] {
        reader->setReadPosition(0);
        REQUIRE(reader->readSamples(64, buffer, stereo, 0, stereo, 5000));
        return buffer.getSample(0, 0);
    };
    REQUIRE(read() == 0.125f);
    REQUIRE(cache.hasMappedReader(source, 0));
    const auto time = file.getFile().getLastModificationTime();
    juce::TemporaryFile old(".wav"), replacement(".wav");
    writeWave(replacement.getFile(), 0.25f);
    REQUIRE(replacement.getFile().setLastModificationTime(time));
    REQUIRE(file.getFile().moveFileTo(old.getFile()));
    REQUIRE(replacement.getFile().moveFileTo(file.getFile()));
    REQUIRE(file.getFile().getLastModificationTime() == time);
    REQUIRE(read() == 0.125f);
    SECTION("hash changed")
    {
        project.media.front().hash = "sha256:b";
        engine.apply(project);
    }
    SECTION("explicit notification")
    {
        engine.apply(project, {media});
    }
    CHECK(read() == 0.25f);
    checkSamples(engine, 1024, 2048, [](int) { return 0.25f; });
}

TEST_CASE_METHOD(Fixture, "Bad sources leave the rest of the mix audible", "[media]")
{
    writeWave(file.getFile());
    juce::TemporaryFile missing(".wav"), bad(".wav"), wrong(".wav");
    REQUIRE(bad.getFile().replaceWithText("invalid"));
    writeWave(wrong.getFile(), 0.5f, 44100);
    for (auto *item : {&missing, &bad, &wrong})
    {
        auto id = generateId();
        project.media.push_back({id, item->getFile().getFileName().toStdString(), "sha256:test", length});
        project.tracks.front().clips.push_back({generateId(), id, 0, length});
    }
    engine.apply(project);
    CHECK(engine.mediaStatus(media) == MediaStatus::ready);
    CHECK(engine.mediaStatus(project.media[1].id) == MediaStatus::missing);
    CHECK(engine.mediaStatus(project.media[2].id) == MediaStatus::unreadable);
    CHECK(engine.mediaStatus(project.media[3].id) == MediaStatus::wrongRate);
    checkSamples(engine, 512, 4096, [](int) { return 0.125f; });
}

TEST_CASE_METHOD(Fixture, "Sample offsets, overlaps, trims, tempo and splits survive rendering", "[render]")
{
    writeWave(file.getFile(), 0, rate, true);
    const auto track = project.tracks.front().id;
    auto result = CommandBus::fromSnapshot(project);
    REQUIRE(result.bus);
    auto &bus = *result.bus;
    auto run = [&](Command cmd) {
        REQUIRE(bus.execute(cmd).ok);
        engine.apply(bus.snapshot());
    };
    auto ramp = [](int i) { return float(i % 1024) / 4096; };
    run(TrimClipCommand{first, 0.125, 123, 6000});
    checkSamples(engine, 0, 10000, [&](int i) { return i >= 3000 && i < 9000 ? ramp(i - 3000 + 123) : 0; });
    run(MoveClipCommand{first, track, 0.25});
    run(DuplicateClipCommand{first, second, 0.375});
    checkSamples(engine, 5000, 11000, [&](int i) {
        return (i >= 6000 && i < 12000 ? ramp(i - 6000 + 123) : 0) +
               (i >= 9000 && i < 15000 ? ramp(i - 9000 + 123) : 0);
    });
    run(DeleteClipCommand{second});
    run(SetProjectTempoCommand{127.3});
    const int start = int(std::round(0.25 * 60 * rate / 127.3));
    auto expected = [&](int i) { return i >= start && i < start + 6000 ? ramp(i - start + 123) : 0; };
    checkSamples(engine, start - 100, 6200, expected);
    auto tail = first;
    for (int i = 1; i <= 12; ++i)
    {
        auto next = generateId();
        run(SplitClipCommand{tail, next, 0.25 + (i * 401 + 0.4) * 127.3 / (60 * rate)});
        tail = next;
    }
    checkSamples(engine, start - 100, 6200, expected);
}

TEST_CASE_METHOD(Fixture, "A half sample rounds forward even for a one-sample clip", "[render]")
{
    writeWave(file.getFile());
    auto &clip = project.tracks.front().clips.front();
    clip.startBeat = 1.0 / 256;
    project.tempo.bpm = 100;
    // 1/256 beat at 100 BPM and 48 kHz is exactly 112.5 samples.
    clip.lengthSamples = 1;
    engine.apply(project);
    checkSamples(engine, 0, 256, [](int i) { return i == 113 ? 0.125f : 0.f; });
}

TEST_CASE_METHOD(Fixture, "Linear fades are independent of previous edges", "[render]")
{
    writeWave(file.getFile());
    auto &clip = project.tracks.front().clips.front();
    clip.startBeat = 0.125;
    clip.lengthSamples = 6000;
    clip.fadeOutBeats = 1;
    engine.apply(project);
    clip.fadeInBeats = 0.125;
    clip.fadeOutBeats = 0.0625;
    engine.apply(project);
    checkSamples(engine, 0, 10000, [](int i) {
        return 0.125f * std::clamp(std::min((i - 3000) / 3000.f, (9000 - i) / 1500.f), 0.f, 1.f);
    });
    clip.fadeInBeats = 1;
    clip.fadeOutBeats = 2;
    engine.apply(project);
    checkSamples(engine, 0, 10000, [](int i) {
        return 0.125f * std::clamp(std::min((i - 3000) / 2000.f, (9000 - i) / 4000.f), 0.f, 1.f);
    });
}

void verifyStructure(PlaybackEngine &engine, const ProjectSnapshot &snapshot)
{
    auto &impl = PlaybackTestAccess::get(engine);
    auto &sequence = impl.edit->tempoSequence;
    REQUIRE(sequence.getTempos()[0]->getBpm() == snapshot.tempo.bpm);
    REQUIRE(sequence.getTimeSig(0)->numerator.get() == snapshot.tempo.timeSignature.numerator);
    REQUIRE(sequence.getTimeSig(0)->denominator.get() == snapshot.tempo.timeSignature.denominator);
    const auto tracks = te::getAudioTracks(*impl.edit);
    REQUIRE(tracks.size() == snapshot.tracks.size());
    int index = 0;
    for (const auto &track : snapshot.tracks)
    {
        auto *actual = tracks[index++];
        REQUIRE(impl.tracks.at(track.id).get() == actual);
        REQUIRE(actual->getName().toStdString() == track.name);
        REQUIRE(actual->getClips().size() == track.clips.size());
        for (const auto &clip : track.clips)
        {
            auto &wave = *impl.clips.at(clip.id).wave;
            REQUIRE(wave.getTrack() == actual);
            REQUIRE(wave.getName().toStdString() == clip.id);
            REQUIRE(wave.getTimeStretchMode() == te::TimeStretcher::disabled);
            REQUIRE_FALSE(wave.isLooping());
            REQUIRE_FALSE(wave.getAutoTempo());
            REQUIRE_FALSE(wave.getAutoPitch());
            REQUIRE_FALSE(wave.canUseProxy());
            REQUIRE(wave.getSpeedRatio() == 1.0);
            REQUIRE(wave.getFadeInType() == te::AudioFadeCurve::linear);
            REQUIRE(wave.getFadeOutType() == te::AudioFadeCurve::linear);
            REQUIRE(wave.getPlaybackFile().getFile() == impl.sources.at(clip.mediaId).file);
            REQUIRE_FALSE(
                impl.engine.getAudioFileManager().proxyGenerator.isProxyBeingGenerated(wave.getPlaybackFile()));
            const auto samples = [](auto time) { return std::llround(time.inSeconds() * rate); };
            const auto pos = wave.getPosition();
            REQUIRE(samples(pos.getStart()) == std::llround(clip.startBeat * rate * 60 / snapshot.tempo.bpm));
            REQUIRE(samples(pos.getLength()) == clip.lengthSamples);
            REQUIRE(samples(pos.getOffset()) == clip.sourceOffsetSamples);
            const auto fade = effectiveFades(clip, rate, snapshot.tempo.bpm);
            REQUIRE(samples(wave.getFadeIn()) == fade.inSamples);
            REQUIRE(samples(wave.getFadeOut()) == fade.outSamples);
        }
    }
}

TEST_CASE_METHOD(Fixture, "Incremental edits and rebuilds agree after command sequences", "[sync]")
{
    constexpr unsigned seed = 240519;
    CAPTURE(seed);
    std::mt19937 rng(seed);
    writeWave(file.getFile(), 0, rate, true);
    CommandBus bus;
    const auto a = generateId(), b = generateId(), x = generateId(), y = generateId();
    const auto fx = generateId(), fx2 = generateId(), tail = generateId();
    std::set<std::size_t> covered;
    auto apply = [&] {
        const auto snapshot = bus.snapshot();
        engine.apply(snapshot);
        verifyStructure(engine, snapshot);
    };
    auto run = [&](Command cmd) {
        INFO(commandName(cmd));
        covered.insert(cmd.index());
        REQUIRE(bus.execute(cmd).ok);
        apply();
    };
    PlaybackEngine rebuilt(resolve);
    auto compare = [&] {
        auto snapshot = bus.snapshot();
        // Force a new Edit while reusing the hosted device.
        snapshot.id = generateId();
        rebuilt.apply(snapshot);
        verifyStructure(rebuilt, snapshot);
        const auto expected = rebuilt.render(0, 24000);
        const auto actual = engine.render(0, 24000);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 24000; ++i)
                if (!(std::abs(expected[ch][i] - actual[ch][i]) <= tolerance))
                {
                    CAPTURE(ch, i, expected[ch][i], actual[ch][i]);
                    FAIL("Incremental audio differs");
                }
    };
    run(AddTrackCommand{a, "One"});
    run(AddTrackCommand{b, "Two"});
    run(ImportMediaCommand{media, project.media.front().path, "sha256:a", length});
    run(CreateClipCommand{first, a, media, 0, 111, 12000});
    run(DuplicateClipCommand{first, second, 0.2, b});
    run(SplitClipCommand{second, tail, 0.4});
    run(TrimClipCommand{first, 0.1, 234, 10000});
    const auto dry = engine.render(0, 24000);
    run(AddBusCommand{x, "X"});
    run(AddBusCommand{y, "Y"});
    run(RouteBusCommand{x, y});
    run(RouteTrackCommand{a, x});
    run(SetVolumeCommand{a, -18});
    run(SetPanCommand{a, 0.3});
    run(SetMuteCommand{a, true});
    run(SetSoloCommand{b, true});
    run(AddEffectCommand{fx, a, "eq3", {}});
    run(AddEffectCommand{fx2, a, "eq3", {}});
    run(SetEffectParamsCommand{a, fx, {{"lowGainDb", 4}}});
    run(ReorderEffectCommand{a, fx, 1});
    run(RemoveEffectCommand{a, fx});
    const auto mixed = engine.render(0, 24000);
    for (int channel = 0; channel < 2; ++channel)
        for (int i = 0; i < 24000; ++i)
            if (!(std::abs(dry[channel][i] - mixed[channel][i]) <= tolerance))
            {
                CAPTURE(channel, i);
                FAIL("Mixer or effect changed playback");
            }
    run(RenameTrackCommand{a, "Renamed"});
    run(SetTimeSignatureCommand{7, 8});
    compare();
    for (int round = 0; round < 5; ++round)
    {
        CAPTURE(round);
        for (int step = 0; step < 12; ++step)
        {
            CAPTURE(step);
            const auto id = rng() % 2 ? first : second;
            switch (rng() % 5)
            {
            case 0:
                run(MoveClipCommand{id, rng() % 2 ? a : b, (rng() % 500) / 1000.0});
                break;
            case 1:
                run(SetClipFadesCommand{id, (rng() % 40) / 1000.0, (rng() % 40) / 1000.0});
                break;
            case 2:
                run(SetProjectTempoCommand{90 + (rng() % 800) / 10.0});
                break;
            case 3:
                run(ReorderTrackCommand{a, rng() % 2});
                break;
            default:
                run(TrimClipCommand{id, (rng() % 300) / 1000.0, 1000, 3000 + int(rng() % 5000)});
                break;
            }
        }
        REQUIRE(bus.executeGroup("drag", {MoveClipCommand{first, a, 0.05}, MoveClipCommand{second, b, 0.15}}).ok);
        apply();
        compare();
        REQUIRE(bus.undo().ok);
        apply();
        compare();
        REQUIRE(bus.redo().ok);
        apply();
        compare();
    }
    run(DeleteClipCommand{tail});
    run(RemoveTrackCommand{a});
    run(RemoveBusCommand{x});
    compare();
    CHECK(covered.size() == std::variant_size_v<Command>);
}

TEST_CASE("Switching and closing projects releases edits, engines and workspaces", "[lifetime]")
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile file(".wav");
    writeWave(file.getFile());
    const auto baseline = te::Engine::getEngines().size();
    for (int cycle = 0; cycle < 3; ++cycle)
    {
        juce::File folder;
        {
            PlaybackEngine engine([&](const std::string &) {
                return std::filesystem::path(file.getFile().getFullPathName().toWideCharPointer());
            });
            auto &impl = PlaybackTestAccess::get(engine);
            folder = impl.workspace.folder;
            REQUIRE(folder.isDirectory());
            for (int i = 0; i < 6; ++i)
            {
                ProjectSnapshot snapshot;
                snapshot.id = generateId();
                snapshot.sampleRate = i % 2 ? rate : 44100;
                const auto media = generateId();
                snapshot.media.push_back({media, "audio.wav", "sha256:a", length});
                snapshot.tracks.push_back({generateId(), "Voice", {}, {}, {{generateId(), media, 0, length}}});
                engine.apply(snapshot);
                REQUIRE(impl.engine.getActiveEdits().getEdits().size() == 1);
                const auto expected = snapshot.sampleRate == rate ? 0.125f : 0.0f;
                checkSamples(engine, 512, 1024, [&](int) { return expected; });
            }
            engine.prepare();
            pump(100);
            engine.play();
        }
        REQUIRE(te::Engine::getEngines().size() == baseline);
        REQUIRE_FALSE(folder.exists());
    }
}
} // namespace
