// Acceptance tests of how a transition sounds (F1-18): the songs go through the commands, the stretcher and the engine
// of the app, and only the rendered sound and the true place of each beat are compared.
#include "ClipTime.h"
#include "CommandBus.h"
#include "PlaybackEngine.h"
#include "StretchCache.h"
#include "TestMusic.h"
#include "TransitionBuild.h"
#include "TransitionChoices.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::mix;
using namespace deejai::mix::test;
using Audio = std::vector<float>;

constexpr int rate = 48000;
constexpr double turn = 2 * std::numbers::pi;
constexpr double bedLevel = 0.1;
// The first song starts here in every project, whatever the tempo.
constexpr std::int64_t firstStart = 78000, firstOffset = 6000;

struct TestSong
{
    double bpm;
    Beat beat = Beat::Steady;
    double speed = 1;
    // In the first song, a whole number of blocks of 16, so that it leaves on its last beat.
    int beats = 48;
};

std::filesystem::path pathOf(const juce::File &file)
{
    const auto *utf8 = file.getFullPathName().toRawUTF8();
    return std::filesystem::path(reinterpret_cast<const char8_t *>(utf8));
}

// The sound of the project from one of its samples on.
struct Around
{
    std::int64_t from;
    Audio audio;
};

// Goes after the engine, which holds the files.
struct Folder
{
    juce::File file =
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("deejai-" + juce::Uuid().toString());
    Folder()
    {
        REQUIRE(file.createDirectory());
    }
    ~Folder()
    {
        file.deleteRecursively();
    }
    juce::File get(const std::string &name) const
    {
        return file.getChildFile(name);
    }
};

// Two songs in a project folder. Each is a steady tone, which shows any hole or click, with a soft pulse of another
// pitch on every beat.
struct Mix
{
    juce::ScopedJuceInitialiser_GUI gui;
    Folder folder;
    std::vector<TestSong> songs;
    std::vector<media::AudioAnalysis> analyses;
    std::vector<Id> media{generateId(), generateId()}, clips{generateId(), generateId()},
        tracks{generateId(), generateId()};
    // What each song plays: the file or its stretched copy.
    std::vector<Audio> heard = std::vector<Audio>(2);
    std::shared_ptr<const media::CachedStretch> stretched[2];
    PlaybackEngine engine{[this](const std::string &path) { return pathOf(folder.get(path)); }, 256,
                          [this](const Id &id, double) -> std::optional<StretchedFile> {
                              const auto &file = stretched[id == media[1]];
                              return file ? std::optional(StretchedFile{file->path, file}) : std::nullopt;
                          }};
    ProjectSnapshot project;
    BuiltTransition built;

    static double pitch(int song)
    {
        return song == 0 ? 1000 : 1600;
    }
    static std::string nameOf(int song)
    {
        return song == 0 ? "a.wav" : "b.wav";
    }

    // The last beat of the first song may lose its end.
    Mix(const TestSong &first, const TestSong &second, double cutSeconds = 0) : songs{first, second}
    {
        for (int song = 0; song < 2; ++song)
        {
            const auto &[bpm, beat, speed, count] = songs[song];
            auto analysis = music(nameOf(song), bpm, "8A", beat, count);
            if (song == 0 && cutSeconds > 0)
            {
                analysis.durationSamples -= std::llround(cutSeconds * rate);
                analysis.grid =
                    media::buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, analysis.durationSamples, rate);
            }
            Audio audio(static_cast<std::size_t>(analysis.durationSamples));
            for (std::size_t i = 0; i < audio.size(); ++i)
                audio[i] = static_cast<float>(bedLevel *
                                              std::sin(turn * (song == 0 ? 200 : 310) * static_cast<double>(i) / rate));
            for (int number = 0; number < count; ++number)
                for (int i = -rate / 50; i < rate / 50; ++i)
                {
                    const double center = beatSecond(number, bpm, beat) * rate;
                    const auto sample = std::llround(center) + i;
                    const double seconds = (static_cast<double>(sample) - center) / rate;
                    if (sample >= 0 && sample < std::ssize(audio))
                        audio[static_cast<std::size_t>(sample)] += static_cast<float>(
                            0.3 * std::exp(-seconds * seconds / 1.8e-5) * std::sin(turn * pitch(song) * seconds));
                }
            write(folder.get(nameOf(song)), audio);
            heard[song] = std::move(audio);
            analyses.push_back(std::move(analysis));
        }
    }

    static void write(const juce::File &file, const Audio &audio)
    {
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
        const auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}
                        .withSampleRate(rate)
                        .withNumChannels(1)
                        .withBitsPerSample(32)
                        .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
        REQUIRE(writer);
        const float *channels[]{audio.data()};
        REQUIRE(writer->writeFromFloatArrays(channels, 1, static_cast<int>(audio.size())));
    }

    void stretch(int song, double speed)
    {
        if (speed == 1 || stretched[song])
            return;
        const auto result = media::prepareStretchedWav({.sourcePath = pathOf(folder.get(nameOf(song))),
                                                        .cacheDirectory = pathOf(folder.get("cache")),
                                                        .speedRatio = speed,
                                                        .maxCacheBytes = 1 << 30});
        REQUIRE(result.status == media::StretchStatus::Ok);
        stretched[song] = result.file;
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(
            juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(result.file->path.u8string().c_str())))));
        REQUIRE(reader);
        heard[song].resize(static_cast<std::size_t>(reader->lengthInSamples));
        float *channels[]{heard[song].data()};
        REQUIRE(reader->read(channels, 1, 0, static_cast<int>(heard[song].size())));
    }

    // Everything through the bus, in one group, like the Sala.
    void build(double bpm, const std::optional<TransitionWish> &wish = {})
    {
        const double speed = quantizeDouble(songs[0].speed);
        const auto lengthOf = [&](int song) { return analyses[song].durationSamples; };
        const Clip first{
            clips[0], media[0], firstStart * bpm / (60.0 * rate), lengthOf(0) - firstOffset, firstOffset, 0, 0, speed};
        const Clip second{clips[1], media[1], 0, lengthOf(1)};
        const auto result = buildTransition({analyses[0], {first, {}}}, {analyses[1], {second, {}}}, bpm, wish);
        if (const auto *why = std::get_if<std::string>(&result))
            FAIL("Refused: " << *why);
        built = std::get<BuiltTransition>(result);
        std::vector<Command> commands{SetProjectTempoCommand{bpm}};
        const MixSong *placed[]{&built.outgoing, &built.incoming};
        for (int song = 0; song < 2; ++song)
        {
            const auto &clip = placed[song]->clip;
            commands.push_back(ImportMediaCommand{media[song], nameOf(song), "sha256:" + nameOf(song), lengthOf(song)});
            commands.push_back(AddTrackCommand{tracks[song], nameOf(song)});
            commands.push_back(CreateClipCommand{clip.id, tracks[song], clip.mediaId, clip.startBeat,
                                                 clip.sourceOffsetSamples, clip.lengthSamples, clip.fadeInBeats,
                                                 clip.fadeOutBeats, clip.speed});
            if (!placed[song]->volume.empty())
                commands.push_back(AddAutomationPointsCommand{tracks[song], "volumeDb", placed[song]->volume});
            stretch(song, clip.speed);
        }
        commands.push_back(SetTransitionInfoCommand{generateId(), built.type, clips[0], clips[1], built.lengthBeats});
        CommandBus bus;
        const auto done = bus.executeGroup("Emendar", commands);
        CAPTURE(done.error ? done.error->message : "");
        REQUIRE(done);
        project = bus.snapshot();
        engine.apply(project);
    }

    Audio render(std::int64_t from, std::int64_t to)
    {
        return engine.render(from, static_cast<int>(to - from))[0];
    }

    std::int64_t start(int song) const
    {
        return std::llround(startSample(project.tracks[song].clips.front().startBeat, rate, project.tempo.bpm));
    }
    std::int64_t end(int song) const
    {
        return start(song) + heardRange(project.tracks[song].clips.front()).length();
    }

    // Where a beat of the first song has to sound.
    double firstBeat(double number) const
    {
        return firstStart +
               (beatSecond(0, songs[0].bpm) * rate + number * 60 * rate / songs[0].bpm - firstOffset) / songs[0].speed;
    }

    // From this sample of the project on, the song plays every sample of its file, and nothing else sounds.
    void checkAlone(int song, std::int64_t from, std::span<const float> audio) const
    {
        const auto inFile = from - start(song) + heardRange(project.tracks[song].clips.front()).start;
        double worst = 0;
        for (std::size_t i = 0; i < audio.size(); ++i)
            worst = std::max(worst, std::abs(double(audio[i]) - heard[song].at(inFile + i)));
        CAPTURE(song, from, audio.size());
        CHECK(worst < 0.0001); // -80 dB, for the rounding of floats and of the grid of the project
    }

    // The quietest 50 ms, in dB from the tone of one song alone.
    static double quietest(std::span<const float> audio)
    {
        double least = 1;
        for (std::size_t start = 0; start + rate / 20 <= audio.size(); start += rate / 100)
        {
            double sum = 0;
            for (std::size_t i = start; i < start + rate / 20; ++i)
                sum += audio[i] * audio[i];
            least = std::min(least, sum / (rate / 20));
        }
        return 10 * std::log10(least / (bedLevel * bedLevel / 2));
    }

    // The fourth difference hardly sees these tones, and a jump of any size shows three times as large.
    static double largestJump(std::span<const float> audio)
    {
        double worst = 0;
        for (std::size_t i = 4; i < audio.size(); ++i)
            worst = std::max(
                worst,
                std::abs(double(audio[i]) - 4 * audio[i - 1] + 6 * audio[i - 2] - 4 * audio[i - 3] + audio[i - 4]) / 3);
        return worst;
    }

    // In the passage there is no hole and no click, and outside of it each song plays alone and whole.
    Around checkPassage(double from, double to, double lowestDb)
    {
        constexpr int margin = rate * 3 / 100; // the 20 ms steps of the analysis
        const Around around{std::llround(from) - rate, render(std::llround(from) - rate, std::llround(to) + rate)};
        const std::span<const float> audio(around.audio);
        const auto passage = audio.subspan(rate - margin, audio.size() - 2 * (rate - margin));
        CAPTURE(from / rate, to / rate);
        CHECK(quietest(passage) > lowestDb);
        CHECK(largestJump(audio) < 0.001);
        checkAlone(0, start(0), render(start(0), start(0) + rate / 5));
        checkAlone(0, around.from, audio.first(rate - margin));
        checkAlone(1, std::llround(to) + margin, audio.last(rate - margin));
        const auto last = render(end(1) - rate / 5, end(1) + rate / 10);
        checkAlone(1, end(1) - rate / 5, std::span(last).first(rate / 5));
        CHECK(std::ranges::all_of(std::span(last).last(rate / 10), [](float sample) { return sample == 0; }));
        CHECK(heardRange(project.tracks[1].clips.front()).end == std::ssize(heard[1]));
        return around;
    }
};

struct Pulse
{
    double place, strength;
};

// The pulse that sounds close to a place. The pitch tells the songs apart.
Pulse pulseNear(const Around &around, int song, double place)
{
    constexpr int reach = rate / 16, half = rate / 100, step = 8;
    Pulse best{};
    for (auto center = std::llround(place) - reach; center < std::llround(place) + reach; center += step)
    {
        std::complex<double> sum;
        for (int i = -half; i < half; ++i)
            sum += static_cast<double>(around.audio.at(center + i - around.from)) *
                   std::polar(std::exp(-i * i / (1.8e-5 * rate * rate)), -turn * Mix::pitch(song) * i / rate);
        if (std::abs(sum) > best.strength)
            best = {static_cast<double>(center), std::abs(sum)};
    }
    return best;
}

// Two straight fades of different tones add up to 3 dB less in the middle. The rest is for the 50 ms windows.
constexpr double crossfadeDb = -3.5;
// By the curves, the approved passage dips up to 7.7 dB (ADR 0009). The rest is for the 0.5 dB of the points and the
// windows.
constexpr double fadeDb = -8.5;

// Both songs keep the beat together, at the speed at which the first one sounds, while one takes the place of the
// other.
void checkTogether(const TestSong &first, const TestSong &second, int beats = 16)
{
    CAPTURE(first.bpm, first.speed, second.bpm);
    Mix mix(first, second);
    // 16 is what the app uses when nobody chooses.
    mix.build(124,
              beats == 16 ? std::nullopt : std::optional(TransitionWish{TransitionType::Crossfade, double(beats)}));
    CHECK(mix.built.type == TransitionType::Crossfade);
    CHECK(mix.built.lengthBeats == beats);
    const int start = first.beats - beats;
    const auto around = mix.checkPassage(mix.firstBeat(start), mix.firstBeat(first.beats), crossfadeDb);

    const auto choices = transitionChoices(mix.analyses[0], mix.analyses[1], quantizeDouble(first.speed));
    const auto &offered = choices.types.at(TransitionType::BassSwap).durations;
    const auto &plan = std::get<AlignedTransition>(std::ranges::find(offered, beats, &Duration::beats)->plan);
    // Beats of the second song for each one of the first.
    const double ratio = std::exp2(std::round(std::log2(second.bpm / first.bpm / first.speed)));
    const auto secondBeat = [&](double beat) {
        const double source = beatSecond(static_cast<int>(beat * ratio), second.bpm) * rate;
        return firstStart + (plan.entrySample - firstOffset) / first.speed +
               (source - static_cast<double>(plan.incomingStart)) / plan.incomingSpeed;
    };
    // Out of the passage each song is at its full level.
    const double wholeA = pulseNear(around, 0, mix.firstBeat(start - 1)).strength;
    const double wholeB = pulseNear(around, 1, secondBeat(beats + std::max(1.0, 1 / ratio))).strength;
    double worst = 0;
    for (const int beat :
         {2, beats / 2, beats - 2}) // Even, because a second song at half the speed has no other beats.
    {
        const auto a = pulseNear(around, 0, mix.firstBeat(start + beat)), b = pulseNear(around, 1, secondBeat(beat));
        CAPTURE(beat, a.strength / wholeA, b.strength / wholeB);
        // The stretcher may be 1 ms off, the limit of #70.
        CHECK(std::abs(a.place - mix.firstBeat(start + beat)) < 0.001 * rate);
        CHECK(std::abs(b.place - secondBeat(beat)) < 0.001 * rate);
        // A place 20 ms off, the step of the marks, changes the volume by up to 0.003, and so does the stretcher.
        CHECK(std::abs(a.strength / wholeA - (1 - double(beat) / beats)) < 0.01);
        CHECK(std::abs(b.strength / wholeB - double(beat) / beats) < 0.01);
        worst = std::max(worst, std::abs(a.place - b.place) * 1000 / rate);
    }
    CAPTURE(worst, plan.worstBeatErrorMs);
    CHECK(worst < plan.worstBeatErrorMs + 1);
}

// The second song rises at its own speed while the first one falls, and enters on one of its beats.
void checkFade(const TestSong &first, const TestSong &second, double cutSeconds = 0)
{
    CAPTURE(first.bpm, first.speed, second.bpm, cutSeconds);
    Mix mix(first, second, cutSeconds);
    mix.build(124);
    CHECK(mix.built.type == TransitionType::Fade);
    CHECK(mix.built.lengthBeats == 4);
    CHECK(mix.built.incoming.clip.speed == 1);
    const double beatA = 60 * rate / first.bpm / first.speed, beatB = 60 * rate / second.bpm;
    const double entry = mix.firstBeat(first.beats - 4), rise = 6 * std::min(beatA, beatB);
    // The fall ends in silence even when the audio ends first.
    const double fall = 5 * beatA - cutSeconds * rate;
    const auto around = mix.checkPassage(entry - beatA, entry + rise, fadeDb);

    // The recipe that the project owner approved, sine squared. The curve may be 0.5 dB away from it, which is a
    // factor of 0.06.
    const auto recipe = [](double progress) { return std::pow(std::sin(progress * std::numbers::pi / 2), 2); };
    const auto after = std::ceil(rise / beatB);
    const double wholeA = pulseNear(around, 0, entry - 2 * beatA).strength;
    const double wholeB = pulseNear(around, 1, entry + after * beatB).strength;
    for (int beat = 1; beat < 5; ++beat)
    {
        const auto a = pulseNear(around, 0, entry + (beat - 1) * beatA), b = pulseNear(around, 1, entry + beat * beatB);
        CAPTURE(beat, a.strength / wholeA, b.strength / wholeB);
        CHECK(std::abs(a.strength / wholeA - recipe(1 - beat * beatA / fall)) < 0.06);
        CHECK(std::abs(b.strength / wholeB - recipe(std::min(1.0, beat * beatB / rise))) < 0.06);
        // The song enters on the mark of a beat, which may be 10 ms from the beat itself.
        CHECK(std::abs(b.place - entry - beat * beatB) < 0.015 * rate);
    }
}
} // namespace

TEST_CASE("Songs of close speeds keep their beats together through the passage", "[close]")
{
    SECTION("Close speeds")
    {
        checkTogether({124}, {128.7, Beat::Steady, 1, 36});
    }
    SECTION("Twice the speed")
    {
        checkTogether({70, Beat::Steady, 1, 32}, {140, Beat::Steady, 1, 36}, 8);
    }
    SECTION("Half the speed")
    {
        checkTogether({140}, {70, Beat::Steady, 1, 24});
    }
    SECTION("A first song that already plays slower: at their own speeds these two would not fit")
    {
        checkTogether({126, Beat::Steady, 120.0 / 126}, {114, Beat::Steady, 1, 36});
    }
}

TEST_CASE("A song of a distant speed rises on a beat while the first one falls", "[distant]")
{
    SECTION("To a faster one")
    {
        checkFade({101}, {130});
    }
    SECTION("To a slower one")
    {
        checkFade({130}, {101});
    }
    SECTION("From one that already plays slower")
    {
        checkFade({126, Beat::Steady, 120.0 / 126}, {95});
    }
    SECTION("From one whose audio stops before its last beat is over")
    {
        checkFade({101}, {130}, 0.3);
    }
}

TEST_CASE("A song without a reliable beat crosses with the other for 3 seconds", "[unsteady]")
{
    // The seconds are the ones that are heard, and the first song already plays slower.
    const TestSong first{126, Beat::Steady, 120.0 / 126};
    Mix mix(first, {120, Beat::None});
    mix.build(124);
    CHECK(mix.built.type == TransitionType::Crossfade);
    CHECK(std::abs(mix.built.lengthBeats - 6) < 0.001);
    CHECK(mix.built.incoming.clip.speed == 1);
    const double end = mix.firstBeat(first.beats);
    mix.checkPassage(end - 3 * rate, end, crossfadeDb);
}

TEST_CASE("The tempo of the project does not change the sound", "[tempo]")
{
    const TestSong first{124};
    for (const auto &second : {TestSong{128.7}, TestSong{90}})
    {
        Mix mix(first, second);
        Audio usual;
        for (const double bpm : {124.0, kMinBpm, kMaxBpm})
        {
            mix.build(bpm);
            const auto audio =
                mix.render(std::llround(mix.firstBeat(first.beats - 9)), std::llround(mix.firstBeat(first.beats + 2)));
            if (usual.empty())
                usual = audio;
            double worst = 0;
            for (std::size_t i = 0; i < usual.size(); ++i)
                worst = std::max(worst, std::abs(double(audio[i]) - usual[i]));
            CAPTURE(second.bpm, bpm);
            CHECK(worst < 0.0001);
        }
    }
}
