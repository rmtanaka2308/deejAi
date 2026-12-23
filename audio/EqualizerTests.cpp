#include "CommandBridge.h"
#include "CommandBus.h"
#include "Json.h"
#include "Observe.h"
#include "PlaybackFixture.h"
#include "PlaybackGain.h"
#include "ProjectCodec.h"
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>

namespace
{
using namespace deejai;
using namespace deejai::playback_test;
namespace te = tracktion;
using Wave = std::function<double(int channel, int sample)>;

constexpr double tau = juce::MathConstants<double>::twoPi;
// At the project's 120 BPM.
constexpr int beat = rate / 2;
// The bass gain that holds a song's bass, and the corner that matches the passage approved by ear.
constexpr double held = -48, corner = 180;
// Float gain, summation and the 32-bit WAV round trip, as in the volume tests.
constexpr float tolerance = 0.000002f;

double fromDb(double db)
{
    return std::pow(10.0, db / 20.0);
}

double tone(double hz, int sample)
{
    return std::sin(tau * hz * sample / rate);
}

void write(const juce::File &target, const Wave &wave)
{
    juce::AudioBuffer<float> buffer(2, length);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < length; ++i)
            buffer.setSample(ch, i, float(wave(ch, i)));
    std::unique_ptr<juce::OutputStream> stream(target.createOutputStream().release());
    const auto options =
        juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(32).withSampleFormat(
            juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    auto writer = juce::WavAudioFormat{}.createWriterFor(stream, options);
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, length));
}

// Level of one tone in dB. `frames` must hold whole cycles of every tone in the sound.
double level(const std::vector<float> &audio, double hz, int start, int frames)
{
    double re = 0, im = 0;
    for (int i = 0; i < frames; ++i)
    {
        re += audio[start + i] * std::cos(tau * hz * i / rate);
        im += audio[start + i] * std::sin(tau * hz * i / rate);
    }
    return 20 * std::log10(2 * std::hypot(re, im) / frames + 1e-12);
}

// Largest bend between three neighbouring samples. Low tones barely bend, so a click stands out.
double sharpest(const std::vector<float> &audio, int start, int end)
{
    double worst = 0;
    for (int i = start + 1; i + 1 < end; ++i)
        worst = std::max(worst, std::abs(double(audio[i - 1]) - 2.0 * audio[i] + audio[i + 1]));
    return worst;
}

double largestStep(const std::vector<float> &audio)
{
    double worst = 0;
    for (std::size_t i = 1; i < audio.size(); ++i)
        worst = std::max(worst, std::abs(double(audio[i]) - audio[i - 1]));
    return worst;
}

// The first sample away from what `expected` draws, or -1. `expected` takes an index of `audio`.
template <class Expected>
int firstDifference(const std::vector<float> &audio, int start, double allowed, Expected expected)
{
    for (int i = start; i < int(audio.size()); ++i)
        if (!(std::abs(audio[i] - expected(i)) <= allowed))
            return i;
    return -1;
}

struct EqFixture : Fixture
{
    juce::TemporaryFile otherFile{".wav"};
    const Id eq = generateId();

    Track &track(std::size_t i = 0)
    {
        return project.tracks[i];
    }
    void load(const Wave &wave)
    {
        write(file.getFile(), wave);
        engine.apply(project);
    }
    // The second song, on its own track with its own EQ.
    void addSong(const Wave &wave, const Id &otherEq)
    {
        write(otherFile.getFile(), wave);
        const auto id = generateId();
        project.media.push_back({id, otherFile.getFile().getFileName().toStdString(), "sha256:b", length});
        project.tracks.push_back({generateId(), "B", {}, {}, {{second, id, 0, length}}});
        track(1).effects = {{otherEq, "eq3", {{"lowFreqHz", corner}}}};
    }
    void setEq(std::map<std::string, double> params)
    {
        track().effects = {{eq, "eq3", std::move(params)}};
    }
    void setCurve(const std::string &param, std::vector<AutomationPoint> points)
    {
        track().automation = {{eq + "." + param, std::move(points)}};
    }

    void startPlayback()
    {
        engine.prepare();
        REQUIRE(waitUntil([&] {
            auto *context = PlaybackTestAccess::get(engine).edit->getCurrentPlaybackContext();
            return context && context->isPlaybackGraphAllocated();
        }));
        engine.play();
        // Tracktion maps the file on another thread and plays silence until it is ready.
        REQUIRE(waitUntil([&] { return largestStep(listen(block)) > 0 || std::abs(listen(block).back()) > 0.01f; }));
    }
    // The next sample heard is `start`, with nothing left from what played before.
    void playFrom(std::int64_t start, int size = block)
    {
        engine.stop();
        listen(2 * block);
        engine.seek(start);
        engine.play();
        listen(delay, size);
    }
    std::vector<float> listen(int frames, int size = block)
    {
        std::vector<float> left(frames), right(frames);
        for (int done = 0; done < frames; done += size)
        {
            const int count = std::min(size, frames - done);
            engine.process(left.data() + done, right.data() + done, count, 0);
        }
        return left;
    }
};

TEST_CASE_METHOD(EqFixture, "Each EQ band plays at its own gain and leaves the others alone", "[eq]")
{
    struct Band
    {
        const char *param;
        double hz;
    };
    // One tone well inside each band. The channels differ, so a filter shared by both would show.
    const std::vector<Band> bands{{"lowGainDb", 50}, {"midGainDb", 900}, {"highGainDb", 12000}};
    load([&](int ch, int i) {
        double sum = 0;
        for (const auto &band : bands)
            sum += (ch == 0 ? 0.01 : 0.004) * tone(band.hz, i);
        return sum;
    });
    constexpr int window = rate / 10;
    for (const auto &changed : bands)
        for (double db : {-24.0, -6.0, 6.0, 24.0})
        {
            setEq({{changed.param, db}});
            engine.apply(project);
            const auto audio = engine.render(rate, rate / 4);
            for (int ch = 0; ch < 2; ++ch)
                for (const auto &band : bands)
                {
                    CAPTURE(changed.param, db, band.hz, ch);
                    const double source = 20 * std::log10(ch == 0 ? 0.01 : 0.004);
                    const double expected = band.hz == changed.hz ? db : 0;
                    // A tenth of a dB is far below the 1 dB or so that an ear notices.
                    CHECK(std::abs(level(audio[ch], band.hz, rate / 4 - window, window) - source - expected) < 0.1);
                }
        }
}

TEST_CASE_METHOD(EqFixture, "The lowest bass gain holds the bass and keeps the rest of the song", "[eq]")
{
    // In the passage approved by ear the held song has -72 dB at 60 Hz, -37 dB at 100 Hz, -6 dB at 170 Hz and
    // -0.1 dB at 300 Hz. Below -45 dB nothing is heard under the other song's bass.
    struct Limit
    {
        double hz, lowest, highest;
    };
    const std::vector<Limit> limits{{40, -200, -45}, {60, -200, -45},  {100, -200, -37},
                                    {170, -8, -4},   {300, -0.2, 0.1}, {1000, -0.1, 0.1}};
    load([&](int, int i) {
        double sum = 0;
        for (const auto &limit : limits)
            sum += 0.1 * tone(limit.hz, i);
        return sum;
    });
    setEq({{"lowGainDb", held}, {"lowFreqHz", corner}});
    engine.apply(project);
    const auto audio = engine.render(rate, rate);
    for (const auto &limit : limits)
    {
        const double db = level(audio[0], limit.hz, beat, beat) + 20;
        CAPTURE(limit.hz, db);
        CHECK(db >= limit.lowest);
        CHECK(db <= limit.highest);
    }
}

TEST_CASE_METHOD(EqFixture, "An EQ curve lands on its samples in any block size", "[eqMoves]")
{
    // A constant is all bass, so each output sample shows the bass gain it was given.
    load([](int, int) { return 0.125; });
    // Drops of 48 and 240 samples, none aligned to a block. Like volume, the curve adds to the fixed gain.
    const std::vector<AutomationPoint> points{{2, 0},    {3, 0},      {3.002, -30}, {3.01, -30},
                                              {3.02, 6}, {3.03, -48}, {4, 0}};
    setEq({{"lowGainDb", -3}});
    setCurve("lowGainDb", points);
    engine.apply(project);
    const auto drawn = [&](int sample) {
        const double at = double(sample) / beat;
        const auto after = std::find_if(points.begin(), points.end(), [&](const auto &p) { return p.beat > at; });
        if (after == points.begin() || after == points.end())
            return 0.125 * fromDb(-3);
        const auto &a = *std::prev(after);
        return 0.125 * fromDb(-3 + a.value + (after->value - a.value) * (at - a.beat) / (after->beat - a.beat));
    };
    // The filter needs a moment of sound to know what is bass. A quarter of a second is plenty.
    constexpr int warm = rate / 4, start = 3 * beat - warm, frames = warm + beat / 8;
    const auto rendered = engine.render(start, frames)[0];
    CHECK(firstDifference(rendered, warm, tolerance, [&](int i) { return drawn(start + i); }) == -1);

    startPlayback();
    for (int size : {1, 17, 100, 256, 1000})
    {
        CAPTURE(size);
        playFrom(start, size);
        const auto heard = listen(frames, size);
        CHECK(firstDifference(heard, warm, tolerance, [&](int i) { return rendered[i]; }) == -1);
    }
}

TEST_CASE_METHOD(EqFixture, "An EQ at 0 dB keeps every sample in its place", "[eq]")
{
    load([](int ch, int i) { return 0.1 * tone(55, i) + 0.1 * tone(ch == 0 ? 440 : 660, i) + 0.05 * tone(9000, i); });
    constexpr int frames = rate / 2;
    const auto plain = engine.render(rate, frames)[0];
    startPlayback();
    playFrom(rate);
    const auto plainLive = listen(frames);

    setEq({{"lowGainDb", 0}, {"midGainDb", 0}, {"highGainDb", 0}, {"lowFreqHz", 1000}, {"highFreqHz", 1000}});
    SECTION("fixed")
    {
    }
    SECTION("curve")
    {
        setCurve("lowGainDb", {{0, 0}, {8, 0}});
    }
    engine.apply(project);
    CHECK(firstDifference(engine.render(rate, frames)[0], 0, 0, [&](int i) { return plain[i]; }) == -1);
    playFrom(rate);
    CHECK(firstDifference(listen(frames), 0, 0, [&](int i) { return plainLive[i]; }) == -1);
}

TEST_CASE_METHOD(EqFixture, "Swapping basses leaves one at a time and never clicks", "[eqMoves]")
{
    const auto otherEq = generateId();
    constexpr double centre = 5;
    // Each song has its own bass note and its own voice.
    addSong([](int, int i) { return 0.25 * tone(80, i) + 0.05 * tone(400, i); }, otherEq);
    setEq({{"lowFreqHz", corner}});
    std::vector<AutomationPoint> enters{{centre - 0.5, held}};
    SECTION("bass swap: a straight line in dB each way")
    {
        setCurve("lowGainDb", {{centre - 0.5, 0}, {centre + 0.5, held}});
    }
    SECTION("rise: the second bass enters as a sine squared while the first song fades away")
    {
        track().clips.front().lengthSamples = std::int64_t((centre + 0.5) * beat);
        track().clips.front().fadeOutBeats = 5;
        track(1).clips.front().startBeat = centre - 3.5;
        track(1).clips.front().fadeInBeats = 6;
        for (double t : {0.1, 0.2, 0.3, 0.5, 0.75})
            enters.push_back({centre - 0.5 + t, 40 * std::log10(std::sin(t * tau / 4))});
    }
    enters.push_back({centre + 0.5, 0});
    track(1).automation = {{otherEq + ".lowGainDb", enters}};
    load([](int, int i) { return 0.25 * tone(50, i) + 0.05 * tone(300, i); });

    constexpr int frames = 10 * beat, middle = int(centre * beat);
    const auto rendered = engine.render(0, frames)[0];
    // Before the swap only the first bass is there, and after it only the second.
    CHECK(level(rendered, 80, middle - 2 * beat, beat) < 20 * std::log10(0.25) - 40);
    CHECK(level(rendered, 50, middle + beat, beat) < 20 * std::log10(0.25) - 40);
    CHECK(std::abs(level(rendered, 80, middle + 3 * beat, beat) - 20 * std::log10(0.25)) < 0.1);
    // The tones bend at most 0.00025 by themselves. The margin is a step of -72 dBFS.
    const double natural = 0.25 * std::pow(tau * 80 / rate, 2) + 0.25 * std::pow(tau * 50 / rate, 2) +
                           0.05 * std::pow(tau * 400 / rate, 2) + 0.05 * std::pow(tau * 300 / rate, 2);
    CHECK(sharpest(rendered, beat, frames - beat) < natural + 0.00025);

    startPlayback();
    playFrom(0);
    const auto heard = listen(frames);
    // Float rounding on a sum split in different blocks.
    CHECK(firstDifference(heard, 0, 1e-5, [&](int i) { return rendered[i]; }) == -1);
}

TEST_CASE_METHOD(EqFixture, "Edits and jumps around a held bass never click", "[eqMoves]")
{
    constexpr double amplitude = 0.5;
    load([](int, int i) { return amplitude * tone(50, i); });
    startPlayback();
    // Same bound as for volume edits: a full-scale ramp of 1 ms.
    constexpr double limit = amplitude / 48;
    const auto settles = [&](const char *action, double expectedDb) {
        CAPTURE(action);
        auto heard = listen(block / 4);
        const auto rest = listen(rate / 2);
        heard.insert(heard.end(), rest.begin(), rest.end());
        CHECK(largestStep(heard) <= limit);
        CHECK(std::abs(level(heard, 50, int(heard.size()) - rate / 5, rate / 5) - 20 * std::log10(amplitude) -
                       expectedDb) < 0.2);
    };
    const auto edit = [&](const char *action, double expectedDb, std::map<std::string, double> params) {
        setEq(std::move(params));
        engine.apply(project);
        settles(action, expectedDb);
    };
    engine.seek(rate);
    settles("jump without EQ", 0);
    edit("add the EQ", -24, {{"lowGainDb", -24}});
    edit("hold the bass", held, {{"lowGainDb", held}});
    edit("move the corner", held, {{"lowGainDb", held}, {"lowFreqHz", 400}});
    edit("raise the bass", 3, {{"lowGainDb", 3}, {"lowFreqHz", 400}});
    // The farthest a corner can go, from letting the tone through to holding all of it, and back.
    edit("let the bass through", 0, {{"lowGainDb", held}, {"lowFreqHz", 20}});
    edit("close over the bass", held, {{"lowGainDb", held}, {"lowFreqHz", 1000}});
    edit("open again", 0, {{"lowGainDb", held}, {"lowFreqHz", 20}});
    track().effects.clear();
    engine.apply(project);
    settles("remove the EQ", 0);

    // Halfway down a slow curve the bass is at -24 dB. It moves less than 0.1 dB in the time measured.
    setEq({});
    setCurve("lowGainDb", {{0, -23}, {16, -25}});
    engine.apply(project);
    engine.seek(4 * rate);
    settles("jump into a curve", -24.1);
    engine.pause();
    CHECK(largestStep(listen(rate / 10)) <= limit);
    engine.play();
    settles("play in the middle of a curve", -24.2);
    engine.apply(project, {media});
    // On a busy machine the song itself goes silent until Tracktion has read the new file, with or without an EQ.
    // Wait for the file, so that only the EQ is measured.
    auto &tracktionEngine = PlaybackTestAccess::get(engine).engine;
    const te::AudioFile source(tracktionEngine, file.getFile());
    REQUIRE(waitUntil([&] { return tracktionEngine.getAudioFileManager().cache.hasMappedReader(source, 0); }));
    settles("replace the media", -24.3);
}

TEST_CASE_METHOD(EqFixture, "The channel with an EQ never allocates, frees, locks or waits in the callback",
                 "[eqMoves]")
{
    initObserver();
    // The probes must see something, or zero would mean nothing.
    REQUIRE(runControls().allRequiredPassed());
    load([](int, int) { return 0; });
    auto *plugin = te::getAudioTracks(*PlaybackTestAccess::get(engine).edit)
                       .getFirst()
                       ->pluginList.findFirstPluginOfType<PlaybackGain>();
    REQUIRE(plugin);
    plugin->initialise({te::TimePosition(), double(rate), block});

    juce::AudioBuffer<float> buffer(2, block);
    Counts counts;
    std::int64_t position = 0;
    const auto play = [&](int blocks) {
        for (int n = 0; n < blocks; ++n, position += block)
        {
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < block; ++i)
                    buffer.setSample(ch, i, float(0.5 * tone(50 * (ch + 1), int(position) + i)));
            const te::PluginRenderContext context(
                &buffer, juce::AudioChannelSet::stereo(), 0, block, nullptr, 0,
                {te::TimePosition::fromSamples(position, rate), te::TimePosition::fromSamples(position + block, rate)},
                true, false, false, false);
            activeCounts = &counts;
            plugin->applyToBuffer(context);
            activeCounts = nullptr;
        }
        return buffer.getMagnitude(0, block);
    };
    CHECK(play(4) > 0.4f);
    // Each edit is published while the last one is still coming in, and the memory it replaces is freed out here.
    for (int round = 0; round < 3; ++round)
    {
        setEq({{"lowGainDb", held}});
        engine.apply(project);
        play(2);
        setEq({{"lowGainDb", 6}, {"midGainDb", -3}, {"highGainDb", 3}, {"lowFreqHz", 400}, {"highFreqHz", 8000}});
        engine.apply(project);
        play(2);
        setCurve("lowGainDb", {{0, 0}, {1, held}, {2, held}});
        engine.apply(project);
        play(2);
        track().effects.push_back({generateId(), "eq3", {{"midGainDb", 2}}});
        engine.apply(project);
        play(2);
        track().effects.clear();
        track().automation.clear();
        engine.apply(project);
        play(8);
    }
    setEq({{"lowGainDb", held}});
    engine.apply(project);
    CHECK(play(rate / 2 / block) < 0.01f);
    CHECK(counts.totalAllocations() == 0);
    CHECK(counts.alignedAllocations == 0);
    CHECK(counts.frees == 0);
    CHECK(counts.totalLocks() == 0);
    CHECK(counts.waits == 0);
}

TEST_CASE_METHOD(EqFixture, "The end of a song rings out through an EQ", "[eq]")
{
    load([](int, int) { return 0.125; });
    setEq({{"lowGainDb", -12}, {"highGainDb", 6}});
    // Not on a block boundary, so whole blocks of silence reach the filters while they still ring.
    constexpr int end = 2 * rate + 100, frames = rate / 4;
    track().clips = {{first, media, 0, end}};
    engine.apply(project);
    const auto audio = engine.render(0, end + frames);
    // The filters are linear: the end is the start turned upside down, seen from the level it had settled at.
    const float settled = audio[0][end - 1];
    CHECK(std::abs(settled - 0.125 * fromDb(-12)) < tolerance);
    CHECK(firstDifference({audio[0].begin() + end, audio[0].end()}, 0, tolerance,
                          [&](int i) { return settled - audio[0][i]; }) == -1);
}

TEST_CASE_METHOD(EqFixture, "Damaged samples pass through an EQ without silencing the song", "[eq]")
{
    // A filter remembers what it heard, so one bad sample could stay in it for ever.
    load([](int, int i) {
        const float damage[]{std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30f};
        return i >= rate && i < rate + 3 ? damage[i - rate] : 0.25 * tone(50, i);
    });
    setEq({{"lowGainDb", -6}});
    engine.apply(project);
    const auto audio = engine.render(0, 2 * rate)[0];
    CHECK(std::all_of(audio.begin(), audio.end(), [](float x) { return std::isfinite(x); }));
    CHECK(std::abs(level(audio, 50, rate + beat, beat) - 20 * std::log10(0.25) + 6) < 0.1);
}

TEST_CASE_METHOD(EqFixture, "An EQ curve sent by command is saved, reopened and heard", "[eq]")
{
    load([](int, int) { return 0.125; });
    auto created = CommandBus::fromSnapshot(project);
    REQUIRE(created.bus);
    auto &bus = *created.bus;
    const auto send = [&](wire::Object command) {
        const auto reply =
            handleRequest(bus, wire::encode(wire::Object{{"op", "execute"}, {"command", std::move(command)}}));
        INFO(reply);
        REQUIRE(wire::parse(reply)["ok"].boolean());
    };
    const auto id = track().id;
    send({{"kind", "add_effect"}, {"id", eq}, {"targetId", id}, {"type", "eq3"}, {"params", wire::Object{}}});
    send({{"kind", "add_automation_points"},
          {"targetId", id},
          {"param", eq + ".lowGainDb"},
          {"points", wire::Array{wire::Array{3, 0}, wire::Array{4, held}}}});

    const auto saved = storage::serializeProject(bus.snapshot());
    REQUIRE(saved.ok);
    const auto loaded = storage::deserializeProject(saved.jsonText);
    REQUIRE(loaded.ok);
    auto reopened = CommandBus::fromSnapshot(loaded.snapshot);
    REQUIRE(reopened.bus);
    REQUIRE(reopened.bus->snapshot() == bus.snapshot());
    engine.apply(reopened.bus->snapshot());
    const auto audio = engine.render(2 * beat, 3 * beat)[0];
    CHECK(firstDifference(audio, beat, tolerance,
                          [](int i) { return 0.125 * fromDb(std::max(held, held * (double(i) / beat - 1))); }) == -1);
}
} // namespace
