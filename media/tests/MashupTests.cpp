// Acceptance tests for #482: the voice of one song over the base of another, in a file ready to be imported.
//
// In every song here the voice is equal on both sides and the base is opposite on each side. So half the sum of the
// sides of the result is only the voice, half the difference is only the base, and each can be measured alone.
#include "FlacWriter.h"
#include "Loudness.h"
#include "Mashup.h"
#include "MediaImporter.h"
#include "PlatformFile.h"
#include "TestFixtures.h"
#include "WavWriter.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
using deejai::SampleRange;
using namespace deejai::media;
using namespace deejai::media::test;
namespace fs = std::filesystem;
constexpr double tau = 2 * std::numbers::pi;
constexpr int rate = 48000;

// The level at each second of a song.
using Sound = std::function<double(double)>;

const Sound silence = [](double) { return 0.0; };

Sound tone(double hz, double level)
{
    return [=](double t) { return level * std::sin(tau * hz * t); };
}

// 12 ms of sound on each beat, the same as in the tests of the stretcher.
double beats(double sinceFirst, double bpm, double hz)
{
    const double period = 60 / bpm;
    const double t = sinceFirst - std::floor(sinceFirst / period) * period;
    if (sinceFirst < 0 || t > 0.012)
        return 0;
    return 0.3 * std::min(1.0, t / 0.0005) * std::exp(-std::max(0.0, t - 0.0005) / 0.0025) * std::sin(tau * hz * t);
}

SampleRange wholeSong(double seconds)
{
    const std::int64_t frames = std::llround(seconds * rate);
    return {0, frames};
}

// Interleaved, with the voice equal on both sides and the base opposite. One second at a time, because the memory test
// cannot hold a whole song.
void render(const Sound &voice, const Sound &base, const SampleRange &part, int channels,
            const std::function<void(const std::vector<float> &)> &write)
{
    std::vector<float> block;
    for (auto first = part.startSample; first < part.endSample; first += rate)
    {
        block.clear();
        for (auto frame = first; frame < std::min(part.endSample, first + rate); ++frame)
        {
            const double t = static_cast<double>(frame) / rate, v = voice(t), b = base(t);
            block.push_back(static_cast<float>(v + b));
            if (channels == 2)
                block.push_back(static_cast<float>(v - b));
        }
        write(block);
    }
}

void render(const Sound &voice, const Sound &base, double seconds, int channels,
            const std::function<void(const std::vector<float> &)> &write)
{
    render(voice, base, wholeSong(seconds), channels, write);
}

void need(bool ok, const std::string &error)
{
    if (!ok)
        throw std::runtime_error("The song could not be written: " + error);
}

void writeWav(const fs::path &path, const Sound &voice, const Sound &base, double seconds, int channels = 2)
{
    detail::WavWriter writer;
    std::string error;
    bool rf64 = false;
    need(writer.open(path, rate, channels, 0xFFFFFFFFULL, {}, error), error);
    render(voice, base, seconds, channels, [&](const std::vector<float> &block) {
        need(writer.writeInterleavedFrames(block.data(), block.size() / static_cast<std::size_t>(channels), error),
             error);
    });
    need(writer.finalize(rf64, error) && writer.publishNoOverwrite(path, error) == detail::PublishStatus::Ok, error);
}

void writeFlac(const fs::path &path, const Sound &voice, const SampleRange &part, int channels, double gainDb)
{
    detail::FlacWriter writer;
    std::string error;
    need(writer.open(path, rate, channels, {}, error), error);
    render(voice, silence, part, channels, [&](const std::vector<float> &block) {
        need(writer.write(block, std::pow(10, gainDb / 20), error), error);
    });
    need(writer.publish(path, error), error);
}

// Stems as the cache keeps them. Only the vocals are true: a loud whistle fills the others, and is heard in the result
// if anyone adds them up instead of taking the vocals from the song.
std::shared_ptr<const CachedStems> writeStems(const fs::path &folder, const Sound &voice, double seconds, int channels,
                                              double gainDb, std::optional<SampleRange> part = {})
{
    const auto song = wholeSong(seconds), kept = part.value_or(song);
    fs::create_directories(folder);
    auto stems = std::make_shared<CachedStems>();
    stems->files = {folder / "vocals.flac", folder / "drums.flac", folder / "bass.flac", folder / "other.flac"};
    writeFlac(stems->files[0], voice, kept, channels, gainDb);
    writeFlac(stems->files[1], tone(3000, 0.5), kept, channels, 0);
    for (const auto i : {2, 3})
        fs::copy_file(stems->files[1], stems->files[static_cast<std::size_t>(i)]);
    stems->sampleRate = rate;
    stems->channels = channels;
    stems->durationSamples = song.endSample;
    stems->gainDb = gainDb;
    stems->part = part;
    return stems;
}

// Two songs on the disk and an empty folder for the result.
struct Songs
{
    struct Setup
    {
        double seconds = 12;
        int voiceChannels = 2;
        double gainDb = 0; // of the cached stems of both songs
        Sound backingVocals = silence;
    };

    Songs(const Sound &voice, const Sound &base, const Setup &setup)
    {
        fs::create_directories(temp.path() / "out");
        options.voice.stems =
            writeStems(temp.path() / "voice", voice, setup.seconds, setup.voiceChannels, setup.gainDb);
        options.voice.songTitle = "X";
        options.backing.stems =
            writeStems(temp.path() / "backing", setup.backingVocals, setup.seconds, 2, setup.gainDb);
        options.backing.songTitle = "Y";
        options.backingSongPath = temp.path() / "backing.wav";
        writeWav(options.backingSongPath, setup.backingVocals, base, setup.seconds);
        options.outputPath = temp.path() / "out" / "mashup.wav";
        cut(2, 3, 8);
    }

    // Call it after choosing the speed: the length is the one that is heard.
    void cut(double voiceStart, double backingStart, double seconds)
    {
        options.voice.startSample = std::llround(voiceStart * rate);
        options.voice.endSample = std::llround((voiceStart + seconds * options.voiceSpeed) * rate);
        options.backing.startSample = std::llround(backingStart * rate);
        options.backing.endSample = options.backing.startSample + std::llround(seconds * rate);
    }

    std::ptrdiff_t files() const
    {
        return std::distance(fs::recursive_directory_iterator(temp.path()), fs::recursive_directory_iterator());
    }

    ScopedTempDir temp{"mashup"};
    MashupOptions options;
};

// The voice in the first channel and the base in the second.
std::vector<float> apart(std::vector<float> stereo)
{
    for (std::size_t i = 0; i + 1 < stereo.size(); i += 2)
    {
        const float left = stereo[i], right = stereo[i + 1];
        stereo[i] = (left + right) / 2;
        stereo[i + 1] = (left - right) / 2;
    }
    return stereo;
}

ReadWavResult renderAndRead(const MashupOptions &options)
{
    const auto result = renderMashup(options);
    INFO((result.error ? result.error->message : ""));
    REQUIRE(result.status == MashupStatus::Ok);
    REQUIRE(result.info);
    auto wav = readWavWithJuce(options.outputPath);
    REQUIRE(wav.ok);
    REQUIRE(wav.channels == 2);
    CHECK(wav.isFloat);
    CHECK(wav.sampleRate == rate);
    REQUIRE(wav.numFrames == options.backing.endSample - options.backing.startSample);
    CHECK(result.info->sampleRate == rate);
    CHECK(result.info->channels == 2);
    CHECK(result.info->durationSamples == wav.numFrames);
    return wav;
}

double loudnessOf(const std::vector<float> &stereo, std::size_t channel)
{
    std::vector<float> mono;
    for (auto i = channel; i < stereo.size(); i += 2)
        mono.push_back(stereo[i]);
    LoudnessMeter meter(rate, 1);
    meter.add(mono);
    return meter.result().integratedLufs.value_or(-200);
}

double peakOf(const std::vector<float> &samples)
{
    double peak = 0;
    for (const auto sample : samples)
        peak = std::max(peak, std::abs(static_cast<double>(sample)));
    return peak;
}

// Largest click in a tone, as a part of its level, with the silence before and after the file included. Three
// neighbours of a clean sine cancel out, so what is left is a click.
double clickIn(const std::vector<float> &stereo, int channel, double hz)
{
    const auto frames = static_cast<std::int64_t>(stereo.size() / 2);
    const auto at = [&](std::int64_t frame) {
        return frame < 0 || frame >= frames
                   ? 0.0
                   : static_cast<double>(stereo[static_cast<std::size_t>(frame * 2 + channel)]);
    };
    const double twoCos = 2 * std::cos(tau * hz / rate);
    double click = 0;
    for (std::int64_t frame = -1; frame <= frames; ++frame)
        click = std::max(click, std::abs(at(frame + 1) - twoCos * at(frame) + at(frame - 1)));
    return click / (measureRmsAmplitude(stereo, 2, channel, frames / 4, frames / 2) * std::numbers::sqrt2);
}

struct BeatErrors
{
    double voiceMs = 0, baseMs = 0, apartMs = 0;
    int missed = 0;
};

// How far each beat is from where a perfect mashup, made here without the stretcher, has it.
BeatErrors measureBeats(const std::vector<float> &heard, const std::vector<float> &perfect, double bpm, int step,
                        double voiceHz, const std::function<bool(int)> &skip)
{
    BeatErrors worst;
    const double period = 60 / bpm * rate;
    // The first beat is on the edge of the file, and has a test of its own.
    for (int beat = step; (beat + 1) * period < static_cast<double>(heard.size() / 2); beat += step)
    {
        if (skip(beat))
            continue;
        double error[2]{};
        for (const int channel : {0, 1})
        {
            const double hz = channel == 0 ? voiceHz : 2000;
            const auto found = findOnset(heard, channel, beat * period, hz, rate);
            const auto wanted = findOnset(perfect, channel, beat * period, hz, rate);
            worst.missed += found.peak < 0.25 * wanted.peak;
            error[channel] = (found.frame - wanted.frame) * 1000 / rate;
        }
        worst.voiceMs = std::max(worst.voiceMs, std::abs(error[0]));
        worst.baseMs = std::max(worst.baseMs, std::abs(error[1]));
        worst.apartMs = std::max(worst.apartMs, std::abs(error[0] - error[1]));
    }
    return worst;
}
} // namespace

TEST_CASE("The voice follows the speed and the key of the base, beat on beat", "[mashup]")
{
    struct Case
    {
        double voiceBpm;
        int semitones;
        int step = 1; // beats of the base for each beat of the voice
    };
    const auto [voiceBpm, semitones, step] = GENERATE(Case{120, 0}, Case{127.3, 2}, Case{113.3, -2}, Case{63, -1, 2});
    CAPTURE(voiceBpm, semitones, step);
    constexpr double bpm = 120, first = 0.3, seconds = 12;
    const double pitch = std::exp2(semitones / 12.0);
    // From the ninth beat of the voice and the thirteenth of the base. Both hold a note from beat 8 to beat 12 of the
    // base, so that they are about equally loud.
    const double voiceStart = first + 8 * 60 / voiceBpm, backingStart = first + 12 * 60 / bpm;
    const auto song = [](double start, double tempo, int eachBeat, double factor) -> Sound {
        return [=](double t) {
            const double beat = (t - start) * tempo * eachBeat / 60;
            // The start is on a beat, so the beats before it are on the same grid.
            return beat >= 8 && beat < 12 ? 0.15 * std::sin(tau * 440 * factor * t)
                                          : beats(t - start + 8 * 60 / tempo, tempo, 2000 * factor);
        };
    };
    Songs songs(song(voiceStart, voiceBpm, step, 1), song(backingStart, bpm, 1, 1), {.seconds = 20});
    songs.options.voiceSpeed = bpm / (voiceBpm * step);
    songs.options.voiceSemitones = semitones;
    songs.cut(voiceStart, backingStart, seconds);
    std::vector<float> perfect;
    render(song(0, bpm / step, step, pitch), song(0, bpm, 1, 1), seconds, 2,
           [&](const auto &block) { perfect.insert(perfect.end(), block.begin(), block.end()); });
    perfect = apart(std::move(perfect));

    // Near the note, the meter would hear it instead of a beat.
    const auto nearNote = [](int beat) { return beat >= 7 && beat <= 13; };
    const auto measure = [&](const std::vector<float> &heard) {
        return measureBeats(heard, perfect, bpm, step, 2000 * pitch, nearNote);
    };
    // The meter sees nothing wrong in the perfect mashup, and sees it 1.25 ms late.
    CHECK(measure(perfect).apartMs == 0);
    auto late = perfect;
    for (std::size_t i = late.size() - 2; i >= 120; i -= 2)
        late[i] = late[i - 120];
    CHECK(measure(late).apartMs > 1.2);

    const auto heard = apart(renderAndRead(songs.options).interleaved);
    const auto errors = measure(heard);
    CAPTURE(errors.voiceMs, errors.baseMs, errors.apartMs);
    CHECK(errors.missed == 0);
    // What the stretcher promises between 0.94 and 1.06, the only speeds of a mashup. Two hits start to sound like two
    // at several times this. The rounding of the cuts to whole samples adds 0.02 ms at most.
    CHECK(errors.apartMs < 1.0);
    // The base is not stretched, so only the rounding of its cut is left.
    CHECK(errors.baseMs < 0.02);

    const double period = 60 / bpm * rate;
    const double note =
        estimateDominantFrequencyHz(heard, 2, 0, rate, std::llround(8.5 * period), std::llround(3 * period));
    const double cents = 1200 * std::log2(note / (440 * pitch));
    CAPTURE(note, cents);
    // The same limit as for the stretcher alone. Trained ears start to notice about 5.
    CHECK(std::abs(cents) < 2);
}

TEST_CASE("The base is the original without its voice, sample by sample", "[mashup]")
{
    const double gainDb = GENERATE(0.0, -6.0);
    CAPTURE(gainDb);
    const Sound base = [](double t) { return 0.2 * std::sin(tau * 220 * t) + beats(t, 120, 1500); };
    // The new voice is mono and stops at half of the part, so what is left of the old one can be heard after it.
    Songs songs([](double t) { return t < 6 ? 0.2 * std::sin(tau * 440 * t) : 0.0; }, base,
                {.voiceChannels = 1, .gainDb = gainDb, .backingVocals = tone(700, 0.3)});

    const auto heard = apart(renderAndRead(songs.options).interleaved);
    const auto frames = static_cast<std::int64_t>(heard.size() / 2);
    double worstBase = 0, worstVoice = 0;
    // Without the first and the last 10 ms, where the file fades.
    for (std::int64_t frame = rate / 100; frame < frames - rate / 100; ++frame)
    {
        const double wanted = base(static_cast<double>(songs.options.backing.startSample + frame) / rate);
        worstBase = std::max(worstBase, std::abs(heard[static_cast<std::size_t>(frame * 2 + 1)] - wanted));
        if (frame > frames * 5 / 8)
            worstVoice =
                std::max(worstVoice, std::abs(static_cast<double>(heard[static_cast<std::size_t>(frame * 2)])));
    }
    CAPTURE(worstBase, worstVoice);
    // The cache keeps 16 bits, so its vocals are wrong by up to half a step, which giving the volume back makes larger.
    // The margin is for the arithmetic. With the volume forgotten, half of the old voice would stay: 0.15.
    const double tolerance = 0.55 / 32768 * std::pow(10, -gainDb / 20);
    CHECK(worstVoice < tolerance);
    CHECK(worstBase < tolerance);
}

// Separating takes minutes, and only what is heard is needed (#537).
TEST_CASE("Stems of only what is heard make the same mashup as those of the whole songs", "[mashup]")
{
    struct Case
    {
        double voiceStart, backingStart;
        int voiceChannels;
    };
    // In the middle, and on the ends of the songs, where there is nothing more to ask for.
    const auto [voiceStart, backingStart, voiceChannels] = GENERATE(Case{3, 2.5, 2}, Case{0, 6, 1}, Case{5.7, 0, 2});
    CAPTURE(voiceStart, backingStart, voiceChannels);
    constexpr double seconds = 12, heard = 6, gainDb = -3;
    // Nowhere the same, so a sample out of place is seen.
    const Sound voice = [](double t) { return 0.02 * (1 + t) * std::sin(tau * 40 * t * (5 + t)); };
    const Sound sung = [](double t) { return 0.01 * (1 + t) * std::sin(tau * 30 * t * (9 + t)); };
    Songs songs(voice, tone(220, 0.2),
                {.seconds = seconds, .voiceChannels = voiceChannels, .gainDb = gainDb, .backingVocals = sung});
    auto &options = songs.options;
    options.voiceSpeed = 1.05;
    options.voiceSemitones = 1;
    songs.cut(voiceStart, backingStart, heard);
    const auto whole = renderAndRead(options).interleaved;

    const auto wholeSongs = options;
    const auto keep = [&](const std::string &name, SampleRange ofVoice, SampleRange ofBacking) {
        options = wholeSongs;
        const auto song = wholeSong(seconds);
        options.voice.stems = writeStems(songs.temp.path() / (name + "-voice"), voice, seconds, voiceChannels, gainDb,
                                         ofVoice.within(song.endSample));
        options.backing.stems = writeStems(songs.temp.path() / (name + "-backing"), sung, seconds, 2, gainDb,
                                           ofBacking.within(song.endSample));
        options.outputPath = songs.temp.path() / "out" / (name + ".wav");
    };
    const auto ofVoice = withVoiceMargin({options.voice.startSample, options.voice.endSample}, rate);
    const SampleRange ofBacking{options.backing.startSample, options.backing.endSample};
    keep("exact", ofVoice, ofBacking);
    CHECK((renderAndRead(options).interleaved == whole));
    keep("more", {ofVoice.startSample - rate, ofVoice.endSample + 7},
         {ofBacking.startSample - 5, ofBacking.endSample + rate});
    CHECK((renderAndRead(options).interleaved == whole));

    // One sample less, on each side that has more of the song.
    const std::vector<std::pair<SampleRange, SampleRange>> tooLittle{
        {{std::max<std::int64_t>(ofVoice.startSample, 0) + 1, ofVoice.endSample}, ofBacking},
        {{ofVoice.startSample, std::min(ofVoice.endSample, wholeSong(seconds).endSample) - 1}, ofBacking},
        {ofVoice, {ofBacking.startSample + 1, ofBacking.endSample}},
        {ofVoice, {ofBacking.startSample, ofBacking.endSample - 1}},
    };
    for (std::size_t i = 0; i < tooLittle.size(); ++i)
    {
        CAPTURE(i);
        keep("less-" + std::to_string(i), tooLittle[i].first, tooLittle[i].second);
        const auto before = songs.files();
        const auto result = renderMashup(options);
        REQUIRE(result.error);
        CHECK(result.error->code == MashupErrorCode::InvalidArgument);
        CHECK(songs.files() == before);
    }
}

// The cache turns the four stems down together, by the loudest sample of all that was separated. That sample may be far
// from what is heard, so a part and its whole song are often kept with different volumes (#537).
TEST_CASE("Nobody hears how much the cache turned the stems down", "[mashup]")
{
    // The first voice reaches the loudness of the base, the second one would need more than the limit of the raise, and
    // the last one is barely louder than what counts as silence.
    const double level = GENERATE(0.1, 0.02, 0.0004);
    constexpr double seconds = 12;
    const auto voice = tone(440, level), sung = tone(700, 0.1);
    Songs songs(voice, tone(220, 0.2), {.seconds = seconds, .backingVocals = sung});
    auto &options = songs.options;
    const auto make = [&] {
        const auto result = renderMashup(options);
        INFO((result.error ? result.error->message : ""));
        REQUIRE(result.info);
        return std::pair{*result.info, apart(readWavWithJuce(options.outputPath).interleaved)};
    };
    const auto [info, wanted] = make();

    // As if the loudest sample were the square root of 2 in the song of the voice, and 2 in that of the base.
    options.voice.stems = writeStems(songs.temp.path() / "voice-down", voice, seconds, 2, -3.01);
    options.backing.stems = writeStems(songs.temp.path() / "backing-down", sung, seconds, 2, -6.02);
    options.outputPath = songs.temp.path() / "out" / "down.wav";
    CAPTURE(level, loudnessOf(wanted, 0));
    const auto [infoDown, heard] = make();
    CAPTURE(loudnessOf(heard, 0));
    double worst = 0;
    REQUIRE(heard.size() == wanted.size());
    for (std::size_t i = 0; i < heard.size(); ++i)
        worst = std::max(worst, std::abs(static_cast<double>(heard[i]) - wanted[i]));
    // Every voice of the cache is wrong by up to half a step of 16 bits, in both mashups. The volume back makes
    // that 1.41 and 2 times larger. The new voice also rises up to 4 times. What is left of the old one is in the
    // middle too.
    constexpr double tolerance = 0.5 * (4 * (1 + 1.42) + 1 + 2.01) / 32768;
    CHECK(worst < tolerance);
    CHECK(std::abs(infoDown.voiceVolumeDb - info.voiceVolumeDb) < 0.01);
    CHECK(std::abs(infoDown.baseVolumeDb - info.baseVolumeDb) < 0.01);
}

TEST_CASE("The voice gets the loudness of the base and the sum stays within full scale", "[mashup]")
{
    struct Case
    {
        double voiceLevel, baseLevel;
        bool turnedDown = false;
        bool tooQuiet = false;
    };
    const auto [voiceLevel, baseLevel, turnedDown, tooQuiet] =
        GENERATE(Case{0.08, 0.2}, Case{0.4, 0.2}, Case{0.3, 0.8, true}, Case{0.006, 0.2, false, true});
    const int voiceChannels = GENERATE(1, 2);
    CAPTURE(voiceLevel, baseLevel, voiceChannels);
    // The voice rests every other second. Only what is sung may count, or it would end 3 dB too loud.
    const Sound voice = [level = voiceLevel](double t) {
        return static_cast<int>(t) % 2 == 0 ? level * std::sin(tau * 440 * t) : 0.0;
    };
    const auto base = tone(220, baseLevel);
    Songs songs(voice, base, {.voiceChannels = voiceChannels});
    songs.options.voiceSpeed = 1.02;
    songs.cut(2, 3, 8);
    const auto mix = renderAndRead(songs.options).interleaved;
    const auto heard = apart(mix);

    const double difference = loudnessOf(heard, 0) - loudnessOf(heard, 1);
    CAPTURE(difference);
    if (tooQuiet)
    {
        std::vector<float> source;
        render(voice, base, 8, 2, [&](const auto &block) { source.insert(source.end(), block.begin(), block.end()); });
        source = apart(std::move(source));
        const double wanted = loudnessOf(source, 0) - loudnessOf(source, 1) + kMaxLoudnessGainDb;
        // Wider, because the stretcher itself may change the level of the voice a little.
        CHECK(std::abs(difference - wanted) < 0.5);
    }
    else
        // The tolerance of the EBU for a loudness meter, far below the 1 dB that an ear notices.
        CHECK(std::abs(difference) < 0.1);

    const double peak = peakOf(mix);
    CAPTURE(peak);
    CHECK(peak <= 1);
    // Turned down no more than needed: at most 0.2 dB is left unused.
    if (turnedDown)
        CHECK(peak > 0.977);

    // One fixed gain for the whole base, so nothing was cut or squeezed. It is 1 when the sum fits.
    double product = 0, energy = 0, worst = 0;
    const auto frames = static_cast<std::int64_t>(heard.size() / 2);
    const auto wanted = [&](std::int64_t frame) {
        return base(static_cast<double>(songs.options.backing.startSample + frame) / rate);
    };
    for (std::int64_t frame = rate / 100; frame < frames - rate / 100; ++frame)
    {
        product += heard[static_cast<std::size_t>(frame * 2 + 1)] * wanted(frame);
        energy += wanted(frame) * wanted(frame);
    }
    const double gain = product / energy;
    for (std::int64_t frame = rate / 100; frame < frames - rate / 100; ++frame)
        worst = std::max(worst, std::abs(heard[static_cast<std::size_t>(frame * 2 + 1)] - gain * wanted(frame)));
    CAPTURE(gain, worst);
    if (turnedDown)
        CHECK(gain < 0.9);
    else
        CHECK(std::abs(gain - 1) < 1e-4);
    // Two steps of 16 bits: one from the vocals of the cache and one for the arithmetic. Only with a mono voice,
    // because the stretcher gives back the two sides of a stereo one with a difference that nobody hears, but counts
    // here.
    if (voiceChannels == 1)
        CHECK(worst < 2.0 / 32768);
}

TEST_CASE("Each part gets the volume that was chosen, and the answer says how loud it ended up", "[mashup]")
{
    struct Case
    {
        // Absent, the voice follows the base.
        std::optional<MashupVolumes> volumes;
        double baseLevel;
        bool turnedDown = false;
    };
    // The third one goes to 3.8 times full scale, and nothing of it may be lost: the two songs play like that too.
    const auto [volumes, baseLevel, turnedDown] =
        GENERATE(Case{MashupVolumes{0, 0}, 0.2}, Case{MashupVolumes{6, -9}, 0.2}, Case{MashupVolumes{-3, 12}, 0.9},
                 Case{{}, 0.2}, Case{{}, 0.9, true});
    // The cache turned the voice down only to fit in its file, so nobody may hear it.
    const double gainDb = GENERATE(0.0, -6.0);
    CAPTURE(volumes.has_value(), baseLevel, gainDb);
    // The two waves are at the top together only because one is not a multiple of the other.
    Songs songs(tone(440, 0.1), tone(250, baseLevel), {.gainDb = gainDb});
    songs.options.volumes = volumes;
    const auto result = renderMashup(songs.options);
    REQUIRE(result.info);
    const auto wav = readWavWithJuce(songs.options.outputPath);
    REQUIRE(wav.ok);
    const auto heard = apart(wav.interleaved);
    const auto louderDb = [&](int channel, double level) {
        const double rms = measureRmsAmplitude(heard, 2, channel, wav.numFrames / 4, wav.numFrames / 2);
        return 20 * std::log10(rms * std::numbers::sqrt2 / level);
    };
    const double voice = louderDb(0, 0.1), base = louderDb(1, baseLevel);
    CAPTURE(voice, base);
    // Far below the 1 dB that an ear notices, and above what the 16 bits of the cache get wrong.
    constexpr double tolerance = 0.01;
    CHECK(std::abs(result.info->voiceVolumeDb - voice) < tolerance);
    CHECK(std::abs(result.info->baseVolumeDb - base) < tolerance);
    if (volumes)
    {
        CHECK(std::abs(voice - volumes->voiceDb) < tolerance);
        CHECK(std::abs(base - volumes->baseDb) < tolerance);
    }
    else
        CHECK((base < -0.2) == turnedDown);
}

TEST_CASE("The voice alone is measured in the windows of the analysis, as loud as in its song", "[mashup]")
{
    const int channels = GENERATE(1, 2);
    CAPTURE(channels);
    constexpr double seconds = 9.3;
    // Louder each second, and it starts and stops inside a window.
    const Sound voice = [](double t) { return t < 1.7 || t >= 7.2 ? 0.0 : 0.02 * t * std::sin(tau * 440 * t); };
    const auto song = wholeSong(seconds);
    std::vector<float> mono;
    for (auto i = song.startSample; i < song.endSample; ++i)
        mono.push_back(static_cast<float>(voice(static_cast<double>(i) / rate)));
    const auto ofSong = analyzeKeyEnergy(mono, rate).energy;
    REQUIRE(ofSong.size() == 19);

    struct Case
    {
        std::optional<SampleRange> part;
        // The cache turned the voice down only to fit in its file, and each part by as much as it needed.
        double gainDb;
        // The windows that it has whole, counted from the start of the song.
        std::size_t first, count;
    };
    const auto [part, gainDb, first, count] =
        GENERATE(Case{{}, 0, 0, 19}, Case{{}, -6, 0, 19}, Case{SampleRange{2 * rate + 100, 5 * rate - 1}, 0, 5, 4},
                 Case{SampleRange{2 * rate, 5 * rate}, -2.5, 4, 6},
                 Case{SampleRange{6 * rate + 1, std::llround(seconds * rate)}, -9, 13, 6},
                 Case{SampleRange{100, rate / 2}, 0, 0, 0});
    CAPTURE(gainDb, first);
    const ScopedTempDir temp{"vocals"};
    const auto folder = temp.path() / "cache" / "mashup";
    const auto stems = writeStems(temp.path() / "stems", voice, seconds, channels, gainDb, part);
    const auto levels = measureVocals(*stems, folder, {});
    CHECK(fs::is_empty(folder));
    REQUIRE(levels.size() == count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto &expected = ofSong[first + i];
        CAPTURE(i, expected.rmsDbfs, levels[i].rmsDbfs);
        CHECK(levels[i].startSample == expected.startSample);
        // The 16 bits of the cache change the quietest second by less than this, and have nothing below -90 dB.
        if (expected.rmsDbfs > -90)
            CHECK(std::abs(levels[i].rmsDbfs - expected.rmsDbfs) < 0.05);
        else
            CHECK(levels[i].rmsDbfs < -80);
    }

    CHECK(measureVocals(*stems, folder, [] { return true; }).empty());
    fs::remove(stems->files[0]);
    CHECK(measureVocals(*stems, folder, {}).empty());
    CHECK(fs::is_empty(folder));
}

TEST_CASE("The mashup starts and ends without a click, and the first beat keeps its strength", "[mashup]")
{
    const int semitones = GENERATE(0, 1);
    CAPTURE(semitones);
    // Both parts are cut where their waves are at the top, which is the worst place.
    const auto top = [](double hz, double start) -> Sound {
        return [=](double t) { return 0.25 * std::cos(tau * hz * (t - start)); };
    };
    Songs songs(top(400, 2), top(200, 3), {});
    songs.options.voiceSemitones = semitones;
    songs.cut(2, 3, 8);
    const double voiceHz = 400 * std::exp2(semitones / 12.0);

    // The meter: a cut at the top is a click as large as the wave.
    std::vector<float> bare;
    render(silence, top(200, 0), 8, 2, [&](const auto &block) { bare.insert(bare.end(), block.begin(), block.end()); });
    CHECK(clickIn(apart(std::move(bare)), 1, 200) > 0.9);

    const auto heard = apart(renderAndRead(songs.options).interleaved);
    const double voiceClick = clickIn(heard, 0, voiceHz), baseClick = clickIn(heard, 1, 200);
    CAPTURE(voiceClick, baseClick);
    // The limits of the tests of the stretcher, 0.01 and 0.02 for a wave of 0.5. A straight fade of 1 ms gives 0.02.
    CHECK(baseClick < 0.02);
    CHECK(voiceClick < 0.04);

    // The first beat is right at the cut, so a slow fade would swallow it. After 10 ms everything is at full level.
    const auto frames = static_cast<std::int64_t>(heard.size() / 2);
    const std::int64_t window = rate / 100;
    for (const int channel : {0, 1})
    {
        const double full = measureRmsAmplitude(heard, 2, channel, rate, rate);
        const double start = measureRmsAmplitude(heard, 2, channel, window, window) / full;
        const double end = measureRmsAmplitude(heard, 2, channel, frames - 2 * window, window) / full;
        CAPTURE(channel, start, end);
        // The stretcher itself may lose this much near the edge of what it is given. The base has no reason to.
        CHECK(std::min(start, end) > (channel == 0 ? 0.85 : 0.99));
    }
}

TEST_CASE("A bridge softens sustained changes independently and keeps the shared parts in time", "[mashup]")
{
    const bool hitIn = GENERATE(false, true);
    const bool hitOut = !hitIn;
    CAPTURE(hitIn);
    // One short accent and one sustained note. X continues at the entrance and Y at the exit.
    const Sound voice = [=](double t) { return (hitOut && t > 3.985 ? 0.6 : 0.2) * std::cos(tau * 400 * t); };
    const Sound base = [=](double t) { return (hitIn && t < 2.015 ? 0.6 : 0.2) * std::cos(tau * 200 * t); };
    Songs songs(voice, base, {.seconds = 5});
    songs.cut(1, 2, 3);
    songs.options.volumes = MashupVolumes{};
    songs.options.bridge = true;
    const auto heard = apart(renderAndRead(songs.options).interleaved);
    double error = 0;
    for (int i = 0; i < rate / 10; ++i)
    {
        const auto first = static_cast<std::size_t>(2 * i);
        const auto last = heard.size() - 2 - first;
        const double t = double(i) / rate;
        // The other clip in the room supplies the complement of the 5 ms file fade.
        const double gain = std::min(1.0, t / 0.005);
        error = std::max({error, std::abs(heard[first] - gain * voice(1 + t)),
                          std::abs(heard[last + 1] - gain * base(5 - t - 1.0 / rate))});
    }
    CHECK(error < 0.0001); // Allows for 16-bit stems, but not a single sample of drift.
    const auto relative = [&](int channel, int ms) {
        const int count = rate / 200;
        const int offset = ms * rate / 1000;
        const int start = channel == 1 ? offset : 3 * rate - offset - count;
        return measureRmsAmplitude(heard, 2, channel, start, count) * std::numbers::sqrt2 / 0.2;
    };
    // At 5-10 ms an accent keeps its triple amplitude. A held note is still rising away from the edge.
    CHECK(relative(hitIn ? 1 : 0, 5) > 2.99);
    const int held = hitIn ? 0 : 1;
    CHECK(relative(held, 5) > 0.1);
    CHECK(relative(held, 5) < 0.6);
    CHECK(relative(held, 15) > relative(held, 5));
    CHECK(relative(held, 40) > 0.99);
}

TEST_CASE("The file carries its title, with accents, to whoever imports it", "[mashup]")
{
    struct Case
    {
        std::string voice, backing, title;
    };
    // An even and an odd number of bytes, because a WAV pads what is odd.
    const auto names = GENERATE(Case{"Coração", "Água de Março", "Voz de Coração com a base de Água de Março"},
                                Case{"São João 🎧", "Pão/Mel", "Voz de São João 🎧 com a base de Pão/Mel"});
    Songs songs(tone(440, 0.2), tone(220, 0.2), {});
    songs.options.voice.songTitle = names.voice;
    songs.options.backing.songTitle = names.backing;
    const auto result = renderMashup(songs.options);
    REQUIRE(result.info);
    CHECK(result.info->title == names.title);

    // The way that every song enters the project. The text around the sound must not become sound.
    DecodeOptions decode;
    decode.sourcePath = songs.options.outputPath;
    decode.outputPath = songs.temp.path() / "imported.wav";
    const auto imported = decodeToWav(decode);
    REQUIRE(imported.info);
    CHECK(imported.info->title == names.title);
    CHECK(imported.info->warningCount == 0);
    CHECK(imported.info->durationSamples == result.info->durationSamples);
    CHECK((readWavWithJuce(decode.outputPath).interleaved == readWavWithJuce(songs.options.outputPath).interleaved));
}

TEST_CASE("A mashup only waits for the disk to confirm the file that stays", "[mashup]")
{
    const Songs songs(tone(440, 0.2), tone(220, 0.2), {});
    const DeviceWaits waits;
    REQUIRE(renderMashup(songs.options).status == MashupStatus::Ok);
    CHECK(waits.names() == std::vector<std::string>{"mashup.wav"});
}

TEST_CASE("The progress only moves forward, and cancelling at any point leaves no file", "[mashup]")
{
    // Above 1, nobody cancels.
    const double cancelAt = GENERATE(-1.0, 0.01, 0.3, 0.6, 0.9, 0.99, 2.0);
    CAPTURE(cancelAt);
    Songs songs(tone(440, 0.2), tone(220, 0.2), {});
    songs.options.voiceSpeed = 1.05;
    songs.options.voiceSemitones = 1;
    songs.cut(2, 3, 8);
    const auto before = songs.files();
    std::vector<double> progress{0};
    bool asked = false, late = false;
    songs.options.onProgress = [&](double done) {
        late = late || asked;
        progress.push_back(done);
    };
    songs.options.isCancelled = [&] {
        asked = asked || cancelAt < 0 || progress.back() >= cancelAt;
        return asked;
    };
    const auto result = renderMashup(songs.options);
    CHECK(std::ranges::is_sorted(progress));
    CHECK(progress.front() >= 0);
    CHECK(progress.back() <= 1);
    // It stops at the first yes, instead of going on with the next step.
    CHECK_FALSE(late);
    if (cancelAt > 1)
    {
        REQUIRE(result.status == MashupStatus::Ok);
        CHECK(progress.back() == 1);
        // No step is so long that the bar seems stuck.
        for (std::size_t i = 1; i < progress.size(); ++i)
            CHECK(progress[i] - progress[i - 1] < 0.1);
        CHECK(songs.files() == before + 1);
        return;
    }
    CHECK(result.status == MashupStatus::Cancelled);
    CHECK_FALSE(result.info);
    CHECK(songs.files() == before);
}

TEST_CASE("What cannot become a mashup says why and leaves nothing behind", "[mashup]")
{
    using Code = MashupErrorCode;
    // The voice only sings until second 11, and the base stops there too.
    const auto until11 = [](const Sound &sound) -> Sound { return [=](double t) { return t < 11 ? sound(t) : 0.0; }; };
    Songs songs(until11(tone(440, 0.2)), until11(tone(220, 0.2)), {.seconds = 20});
    auto &options = songs.options;
    const auto otherStems = [&](auto change) {
        auto stems = *options.backing.stems;
        change(stems);
        options.backing.stems = std::make_shared<const CachedStems>(stems);
    };
    const std::vector<std::pair<Code, std::function<void()>>> cases{
        {Code::InvalidArgument, [&] { options.voice.stems.reset(); }},
        {Code::InvalidArgument, [&] { options.voice.songTitle.clear(); }},
        {Code::InvalidArgument, [&] { options.backing.startSample = -1; }},
        {Code::InvalidArgument, [&] { songs.cut(2, 13, 8); }}, // one second past the end
        {Code::InvalidArgument, [&] { options.voiceSemitones = 3; }},
        {Code::InvalidArgument, [&] { options.voiceSpeed = std::nan(""); }},
        {Code::InvalidArgument, [&] { options.volumes = {.voiceDb = std::nan("")}; }},
        {Code::InvalidArgument, [&] { options.volumes = {.baseDb = 121}; }},
        {Code::InvalidArgument, [&] { options.voiceSpeed = 1.05; }}, // the voice would end early
        {Code::SourceUnreadable, [&] { options.backingSongPath = songs.temp.path() / "missing.wav"; }},
        {Code::SourceUnreadable, [&] { otherStems([&](auto &stems) { stems.files[0] = "missing.flac"; }); }},
        {Code::SourceMismatch, [&] { otherStems([](auto &stems) { ++stems.durationSamples; }); }},
        {Code::SourceMismatch, [&] { otherStems([](auto &stems) { stems.sampleRate = 44100; }); }},
        {Code::SilentVoice, [&] { songs.cut(11.5, 2, 8); }},
        {Code::SilentBacking, [&] { songs.cut(2, 11.5, 8); }},
        {Code::OutputAlreadyExists, [&] { std::ofstream(options.outputPath) << "mine"; }},
        {Code::WriteFailed, [&] { options.outputPath = songs.temp.path() / "nowhere" / "mashup.wav"; }},
    };
    const auto original = options;
    for (std::size_t i = 0; i < cases.size(); ++i)
    {
        CAPTURE(i);
        options = original;
        cases[i].second();
        const auto before = songs.files();
        const auto result = renderMashup(options);
        CHECK(result.status == MashupStatus::Error);
        REQUIRE(result.error);
        CHECK(result.error->code == cases[i].first);
        CHECK_FALSE(result.error->message.empty());
        CHECK(songs.files() == before);
        if (cases[i].first == Code::OutputAlreadyExists)
        {
            CHECK(fs::file_size(options.outputPath) == 4);
            fs::remove(options.outputPath);
        }
    }
}

TEST_CASE("The memory of a mashup does not grow with the songs", "[mashupMemory]")
{
    constexpr std::int64_t megabyte = 1024 * 1024;
#if defined(NDEBUG)
    constexpr int minutes = 4;
#else
    constexpr int minutes = 1;
#endif
    const auto growth = [&](int length) {
        Songs songs(tone(440, 0.2), tone(220, 0.2), {.seconds = length * 60.0});
        songs.options.voiceSpeed = 1.05;
        songs.options.voiceSemitones = 1;
        // At the end of the songs, so that everything before it has to be passed over.
        songs.cut(length * 60 - 26, length * 60 - 25, 24);
        const auto before = residentBytes();
        auto peak = before;
        songs.options.isCancelled = [&] {
            peak = std::max(peak, residentBytes());
            return false;
        };
        const auto result = renderMashup(songs.options);
        REQUIRE(result.status == MashupStatus::Ok);
        return peak - before;
    };
    const auto song = growth(minutes), twiceAsLong = growth(2 * minutes);
    CAPTURE(song / 1024, twiceAsLong / 1024);
    // The same limits as for the stretcher. The 24 s that are heard take 9 MB, and a song of 4 minutes takes 88.
    CHECK(song < 8 * megabyte);
    CHECK(twiceAsLong < song + 2 * megabyte);
}
