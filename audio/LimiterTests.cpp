#include "CommandBus.h"
#include "PlaybackFixture.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <limits>
#include <random>
#include <tracktion_graph/tracktion_graph.h>

namespace
{
using namespace deejai;
using namespace deejai::playback_test;
using Stereo = PlaybackEngine::StereoBuffer;

constexpr double tau = juce::MathConstants<double>::twoPi;

double fromDb(double db)
{
    return std::pow(10.0, db / 20.0);
}

const double ceiling = fromDb(-1);

// Reconstructs the wave between samples without sharing any code with the engine:
// 16 points per sample, each from 64 neighbours under a Blackman-windowed sinc.
// It stays flat up to 20 kHz, where 16 points read at most 0.03 dB below the crest.
// Points next to either end lack neighbours, so only their samples count.
double truePeak(const std::vector<float> &wave)
{
    constexpr int points = 16, half = 32;
    static const auto kernel = [] {
        std::array<std::array<float, 2 * half>, points> table{};
        for (int p = 1; p < points; ++p)
        {
            double sum = 0;
            std::array<double, 2 * half> taps{};
            for (int i = 0; i < 2 * half; ++i)
            {
                const double x = i - (half - 1) - double(p) / points;
                const double window =
                    0.42 + 0.5 * std::cos(tau * x / (2 * half)) + 0.08 * std::cos(2 * tau * x / (2 * half));
                taps[i] = std::sin(tau / 2 * x) / (tau / 2 * x) * window;
                sum += taps[i];
            }
            for (int i = 0; i < 2 * half; ++i)
                table[p][i] = float(taps[i] / sum);
        }
        return table;
    }();
    double peak = 0;
    for (float x : wave)
        peak = std::max(peak, double(std::abs(x)));
    for (int n = 0; n + 2 * half <= int(wave.size()); ++n)
        for (int p = 1; p < points; ++p)
        {
            const float *in = wave.data() + n, *taps = kernel[p].data();
            float sum = 0;
            for (int i = 0; i < 2 * half; ++i)
                sum += in[i] * taps[i];
            peak = std::max(peak, double(std::abs(sum)));
        }
    return peak;
}

double truePeak(const Stereo &audio)
{
    return std::max(truePeak(audio[0]), truePeak(audio[1]));
}

float largest(const Stereo &audio)
{
    float peak = 0;
    for (const auto &channel : audio)
        for (float x : channel)
            peak = std::max(peak, std::abs(x));
    return peak;
}

// Kicks, a bass line and bright partials up to 19 kHz. The channels differ, and the
// densest second reaches +8.3 dBFS, above the worst peak measured on stretched music.
Stereo loudMusic(int frames)
{
    std::mt19937 rng(20);
    const auto uniform = [&] { return rng() / 4294967296.0; };
    Stereo audio;
    for (auto &channel : audio)
    {
        std::vector<double> sum(frames);
        for (int voice = 0; voice < 24; ++voice)
        {
            const double step = tau * 80 * std::pow(19000.0 / 80, uniform()) / rate, phase = tau * uniform();
            for (int i = 0; i < frames; ++i)
                sum[i] += 0.12 * std::sin(step * i + phase);
        }
        for (int i = 0; i < frames; ++i)
        {
            const int hit = i % (rate / 4);
            sum[i] += 0.4 * std::sin(tau * 82 * i / rate);
            sum[i] += 1.6 * std::sin(tau * 55 * hit / rate) * std::exp(-hit / 3000.0);
        }
        for (double x : sum)
            channel.push_back(float(x));
    }
    const float scale = 2.6f / largest(audio);
    for (auto &channel : audio)
        for (float &x : channel)
            x *= scale;
    return audio;
}

struct LimiterFixture : Fixture
{
    // The rest of the eight-second file stays silent.
    void write(const juce::File &target, const Stereo &audio)
    {
        juce::AudioBuffer<float> buffer(2, length);
        buffer.clear();
        for (int ch = 0; ch < 2; ++ch)
            buffer.copyFrom(ch, 0, audio[ch].data(), std::min(length, int(audio[ch].size())));
        std::unique_ptr<juce::OutputStream> stream(target.createOutputStream().release());
        // Integer WAV would clip the very peaks these tests need.
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate(rate)
                                 .withNumChannels(2)
                                 .withBitsPerSample(32)
                                 .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
        auto writer = juce::WavAudioFormat{}.createWriterFor(stream, options);
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, length));
    }

    void load(const Stereo &audio)
    {
        write(file.getFile(), audio);
        engine.apply(project);
    }

    void startPlayback(int warmup = rate / 2)
    {
        engine.prepare();
        REQUIRE(waitUntil([&] {
            auto *context = PlaybackTestAccess::get(engine).edit->getCurrentPlaybackContext();
            return context && context->isPlaybackGraphAllocated();
        }));
        // Tracktion maps the file on another thread and plays silence until it is ready.
        engine.seek(warmup);
        engine.play();
        REQUIRE(waitUntil([&] {
            Stereo heard;
            listen(heard, block);
            return largest(heard) > 0.01f;
        }));
        engine.stop();
        Stereo tail;
        listen(tail, block);
    }

    // Appends what the sound card would receive.
    void listen(Stereo &heard, int frames)
    {
        const auto offset = heard[0].size();
        for (auto &channel : heard)
            channel.resize(offset + frames);
        engine.process(heard[0].data() + offset, heard[1].data() + offset, frames, 0);
    }
};

// Float gain, summation and the 32-bit WAV round trip, as in the other render tests.
constexpr float tolerance = 0.000002f;

int firstDifference(const Stereo &a, const Stereo &b, float allowed)
{
    REQUIRE(a[0].size() == b[0].size());
    for (int i = 0; i < int(a[0].size()); ++i)
        for (int ch = 0; ch < 2; ++ch)
            if (!(std::abs(a[ch][i] - b[ch][i]) <= allowed))
                return i;
    return -1;
}

Stereo slice(const Stereo &audio, int start, int frames)
{
    Stereo part;
    for (int ch = 0; ch < 2; ++ch)
        part[ch].assign(audio[ch].begin() + start, audio[ch].begin() + start + frames);
    return part;
}

TEST_CASE_METHOD(LimiterFixture, "Rendered true peaks stay below -1 dBTP", "[limiter]")
{
    constexpr int start = rate / 2, frames = rate;
    Stereo source;
    SECTION("two songs at full volume on both faders")
    {
        source = loudMusic(2 * rate);
        for (auto &channel : source)
            for (float &x : channel)
                x /= 2.6f;
        juce::TemporaryFile other(".wav");
        Stereo reversed = source;
        for (auto &channel : reversed)
            std::reverse(channel.begin(), channel.end());
        write(other.getFile(), reversed);
        const auto id = generateId();
        project.media.push_back({id, other.getFile().getFileName().toStdString(), "sha256:b", length});
        project.tracks.push_back({generateId(), "B", {12.0}, {}, {{second, id, 0, length}}});
        project.tracks.front().mixer.volumeDb = 12;
        project.master.volumeDb = 12;
        load(source);
        const auto audio = engine.render(start, frames);
        CHECK(truePeak(audio) < ceiling);
        // Silence would also pass. The loudest crest must use the room up to the ceiling.
        CHECK(truePeak(audio) > fromDb(-2));
    }
    SECTION("stretched music above +8 dBFS keeps its stereo image")
    {
        source = loudMusic(2 * rate);
        REQUIRE(largest(slice(source, start, frames)) > fromDb(8));
        load(source);
        const auto audio = engine.render(start, frames);
        CHECK(truePeak(audio) < ceiling);
        CHECK(truePeak(audio) > fromDb(-2));
        // One gain for both channels keeps left/right equal to the source at every sample.
        // Cross products avoid dividing by a sample near zero.
        double imbalance = 0;
        for (int i = 0; i < frames; ++i)
            imbalance = std::max(imbalance, std::abs(double(audio[0][i]) * source[1][start + i] -
                                                     double(audio[1][i]) * source[0][start + i]));
        CHECK(imbalance < 1e-5);
    }
    SECTION("samples below the ceiling whose wave crosses it")
    {
        // A quarter of the sample rate, sampled 45 degrees away from every crest.
        for (auto &channel : source)
            for (int i = 0; i < 2 * rate; ++i)
                channel.push_back(float(0.85 * std::sqrt(2.0) * std::sin(tau * (i / 4.0 + 0.125))));
        REQUIRE(largest(source) < ceiling);
        // Known crest of a pure tone. This also validates the meter used by every test here.
        REQUIRE(std::abs(truePeak(source) - 0.85 * std::sqrt(2.0)) < 0.001);
        load(source);
        const auto audio = engine.render(start, frames);
        CHECK(truePeak(audio) < ceiling);
        CHECK(truePeak(audio) > fromDb(-2));
    }
}

TEST_CASE("Bright music stays below -1 dBTP at other sample rates", "[limiter]")
{
    // Most songs are stored at 44.1 kHz, where 20 kHz is close to the highest possible tone
    // and the wave between samples is hardest to rebuild.
    for (int hz : {44100, 96000})
    {
        CAPTURE(hz);
        std::mt19937 rng(3);
        const auto uniform = [&] { return rng() / 4294967296.0; };
        Stereo audio;
        audio[0].resize(hz / 2);
        for (int voice = 0; voice < 60; ++voice)
        {
            // A third of the tones sit in the top octave edge, from 18.6 to 20 kHz.
            const double pitch = 20000 * (voice % 3 ? uniform() : 0.93 + 0.07 * uniform());
            const double step = tau * pitch / hz, phase = tau * uniform();
            for (int i = 0; i < int(audio[0].size()); ++i)
                audio[0][i] += float(0.4 * std::sin(step * i + phase));
        }
        audio[1] = audio[0];
        REQUIRE(largest(audio) > fromDb(8));
        MasterLimiter limiter(hz);
        float *channels[]{audio[0].data(), audio[1].data()};
        limiter.process(channels, int(audio[0].size()), channels);
        CHECK(truePeak(audio[0]) < ceiling);
        CHECK(truePeak(audio[0]) > fromDb(-2));
    }
}

TEST_CASE("Noise around the level where limiting starts stays below -1 dBTP", "[limiter]")
{
    // Louder noise gets extra headroom. Here the detector itself has to be right, and samples
    // with random signs are the hardest wave to rebuild.
    constexpr int frames = 4096;
    double worst = 0;
    for (int seed = 0; seed < 24; ++seed)
    {
        std::mt19937 rng(seed);
        Stereo audio;
        for (int i = 0; i < frames; ++i)
        {
            const auto sample = float(rng() / 2147483648.0 - 1);
            audio[0].push_back(seed % 2 ? sample : std::copysign(1.0f, sample));
        }
        const auto scale = float(fromDb(-1.2 + 0.1 * (seed % 6)) / truePeak(audio[0]));
        for (float &x : audio[0])
            x *= scale;
        audio[1] = audio[0];
        MasterLimiter limiter;
        float *channels[]{audio[0].data(), audio[1].data()};
        limiter.process(channels, frames, channels);
        worst = std::max(worst, truePeak(audio[0]));
    }
    // At 44.1 kHz this 19.6 kHz tone repeats every 9 samples, always with its crests halfway
    // between two points of the detector.
    for (double level = -1.16; level < -0.95; level += 0.01)
    {
        Stereo audio;
        for (auto &channel : audio)
            for (int i = 0; i < frames; ++i)
                channel.push_back(
                    float(fromDb(level) * std::min(1.0, i / 512.0) * std::cos(tau * 4 / 9 * (i - 1 / 32.0))));
        MasterLimiter limiter(44100);
        float *channels[]{audio[0].data(), audio[1].data()};
        limiter.process(channels, frames, channels);
        worst = std::max(worst, truePeak(audio[0]));
    }
    CAPTURE(worst);
    CHECK(worst < ceiling);
    CHECK(worst > fromDb(-1.3));
}

TEST_CASE_METHOD(LimiterFixture, "Sound below the ceiling keeps every sample and its position", "[limiter]")
{
    // The crest sits 0.2 dB under the ceiling: room for the error of any true-peak detector.
    // Both tones cross zero at multiples of 384, so the cut at each end adds no overshoot.
    const double level = fromDb(-1.2);
    Stereo source;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < 3 * rate; ++i)
            source[ch].push_back(
                float(level * (0.7 * std::sin(tau * i / 384) + (ch ? -0.3 : 0.3) * std::sin(tau * i / 16))));
    REQUIRE(truePeak(slice(source, rate, rate)) > fromDb(-1.5));
    load(source);
    constexpr int start = rate, frames = 50 * 384 + 1;
    const auto expected = slice(source, start, frames);
    for (int size : {64, 256, 1024})
    {
        CAPTURE(size);
        PlaybackEngine player(resolve, size);
        player.apply(project);
        CHECK(firstDifference(player.render(start, frames), expected, tolerance) == -1);
    }

    startPlayback();
    engine.seek(start);
    engine.play();
    Stereo heard;
    for (int size : {1, 17, 64, 441, 480, 2048, 256})
        listen(heard, size);
    const int total = int(heard[0].size());
    CHECK(engine.position().sample == start + total - delay);
    // The transport fades in over the first 4 ms.
    const int whole = total - delay - 192;
    CHECK(firstDifference(slice(heard, delay + 192, whole), slice(source, start + 192, whole), tolerance) == -1);
}

TEST_CASE_METHOD(LimiterFixture, "Limiting ignores block sizes and renders made during playback", "[limiter]")
{
    load(loudMusic(3 * rate));
    constexpr int start = rate / 2, frames = 40 * block;
    // Float rounding on peaks of 2.6 after a different split of the same sum.
    constexpr float rounding = 1e-5f;
    const auto reference = engine.render(start, frames);
    CHECK(truePeak(reference) < ceiling);
    for (int size : {64, 1024})
    {
        CAPTURE(size);
        PlaybackEngine player(resolve, size);
        player.apply(project);
        CHECK(firstDifference(player.render(start, frames), reference, rounding) == -1);
    }

    startPlayback();
    const auto play = [&](bool disturbed) {
        engine.stop();
        Stereo tail, heard;
        listen(tail, block);
        engine.seek(start);
        engine.play();
        constexpr int sizes[]{256, 17, 441, 1, 64, 2048, 480};
        for (int i = 0, done = 0; done < frames; ++i)
        {
            const int count = std::min(frames - done, disturbed ? sizes[i % std::size(sizes)] : block);
            listen(heard, count);
            done += count;
            // Between two callbacks, while the live gain is still recovering from a crest.
            if (disturbed && i == 5)
                CHECK(firstDifference(engine.render(start, frames), reference, rounding) == -1);
        }
        CHECK(engine.position().sample == start + frames - delay);
        return heard;
    };
    const auto steady = play(false);
    CHECK(truePeak(steady) < ceiling);
    CHECK(firstDifference(play(true), steady, rounding) == -1);
}

TEST_CASE_METHOD(LimiterFixture, "A sustained bass tone well above the ceiling stays clean", "[limiter]")
{
    // 40 Hz, near the lowest note of dance music: crests are 600 samples apart, so a gain
    // that recovers between them bends every cycle.
    constexpr int period = rate / 40;
    Stereo source;
    for (auto &channel : source)
        for (int i = 0; i < 2 * rate; ++i)
            channel.push_back(float(fromDb(8) * std::sin(tau * i / period)));
    load(source);
    constexpr int frames = 20 * period, settling = 10 * period;
    const auto whole = engine.render(0, settling + frames);
    CHECK(truePeak(whole) < ceiling);
    // A render starts at full gain. Measure the tone after the first crests brought it down.
    const auto audio = slice(whole, settling, frames);
    // Remove the best-fitting tone and offset over whole cycles. The rest is distortion.
    double sine = 0, cosine = 0, offset = 0;
    for (int i = 0; i < frames; ++i)
    {
        sine += audio[0][i] * std::sin(tau * i / period) * 2 / frames;
        cosine += audio[0][i] * std::cos(tau * i / period) * 2 / frames;
        offset += audio[0][i] / double(frames);
    }
    double residual = 0;
    for (int i = 0; i < frames; ++i)
    {
        const double rest =
            audio[0][i] - offset - sine * std::sin(tau * i / period) - cosine * std::cos(tau * i / period);
        residual += rest * rest / frames;
    }
    const double distortion = std::sqrt(residual * 2 / (sine * sine + cosine * cosine));
    CAPTURE(distortion);
    // 0.1% is 60 dB under the tone, inaudible next to it. Clipping this tone gives about 30%,
    // and a gain that recovers in 100 ms without holding gives about 2%.
    CHECK(distortion < 0.001);
}

TEST_CASE_METHOD(LimiterFixture, "Gain returns smoothly after an isolated peak", "[limiter]")
{
    // On a constant bed, the output divided by the bed is the gain at every sample.
    constexpr float bed = 0.25f;
    constexpr int peak = rate, start = rate / 2, at = peak - start;
    Stereo source;
    for (auto &channel : source)
    {
        channel.assign(3 * rate, bed);
        channel[peak] = float(fromDb(8));
    }
    load(source);
    const auto audio = engine.render(start, 2 * rate);
    CHECK(std::abs(audio[0][at]) < ceiling);
    CHECK(std::abs(audio[0][at]) > fromDb(-2));
    const auto gain = [&](int i) { return i == at ? audio[0][i] / source[0][peak] : audio[0][i] / bed; };
    // The dip may begin at most 5 ms early, before it could be heard ahead of the peak.
    for (int i = 0; i < at - rate / 200; ++i)
        REQUIRE(std::abs(gain(i) - 1) < 1e-5f);
    float fall = 0, rise = 0, setback = 0;
    for (int i = 1; i < int(audio[0].size()); ++i)
    {
        const float step = gain(i) - gain(i - 1);
        if (i <= at)
            fall = std::max(fall, -step);
        else
        {
            rise = std::max(rise, step);
            setback = std::max(setback, -step);
        }
    }
    CAPTURE(fall, rise, setback);
    // Same click limits as the volume and transport ramps: full scale in 1 ms going down,
    // masked by the peak itself, and in 4 ms coming back, where nothing masks it.
    CHECK(fall < 1.0f / 48);
    CHECK(rise < 1.0f / 192);
    CHECK(setback < 1e-5f);
    // Within 0.1 dB after half a second, so one click does not leave the music quiet.
    CHECK(gain(at + rate / 2) > fromDb(-0.1));
}

TEST_CASE_METHOD(LimiterFixture, "Jumps and pauses respect the ceiling without ducking a new attack", "[limiter]")
{
    constexpr int bass = 800; // 60 Hz
    constexpr int quiet = 3 * rate, kick = 4 * rate, counterKick = 5 * rate, lead = 6 * rate;
    Stereo source;
    for (auto &channel : source)
        channel.resize(length);
    for (int i = 0; i < 2 * rate; ++i)
        source[0][i] = float(2.5 * std::cos(tau * i / bass));
    // The right channel is silent while the left one drives the gain down.
    for (int i = 0; i < rate / 2; ++i)
    {
        source[1][quiet + i] = float(0.25 * std::sin(tau * i / 384));
        source[0][kick + i] = float(2 * std::cos(tau * i / bass) * std::exp(-i / 3000.0));
        source[0][counterKick + i] = -source[0][kick + i];
    }
    source[1][quiet] = 0.75f;
    for (int i = 0; i < rate; ++i)
        source[0][lead + i] = float(2.5 * std::cos(tau * i / 48));
    load(source);
    startPlayback();

    Stereo heard;
    // The graph stops on a positive crest of the loud tone, where the transport tail is largest.
    // Returns where in the output the next sound starts.
    const auto playLoud = [&] {
        constexpr int blocks = 8;
        engine.seek(rate + 1 - blocks * block);
        for (int i = 0; i < blocks; ++i)
            listen(heard, block);
        return int(heard[0].size()) + delay;
    };
    engine.play();
    const int attack = playLoud();

    engine.seek(quiet);
    for (int i = 0; i < 8; ++i)
        listen(heard, block);
    CHECK(heard[0][attack - 1] > fromDb(-2));
    for (int i = 0; i < 8 * block - delay; ++i)
    {
        CAPTURE(i);
        // 24-bit rounding is absent here. Only float gain remains.
        REQUIRE(std::abs(heard[1][attack + i] - source[1][quiet + i]) < 1e-5f);
    }

    // The old tail meets a new sound: an attack of either sign out of silence, and the middle
    // of a loud tone at several phases.
    for (int target : {kick, counterKick, lead + 4800, lead + 4812, lead + 4824, lead + 4831})
    {
        const int splice = playLoud();
        engine.seek(target);
        for (int i = 0; i < 4; ++i)
            listen(heard, block);
        CAPTURE(target);
        CHECK(truePeak(slice(heard, splice - block, 5 * block - delay)) < ceiling);
    }

    const int paused = playLoud();
    engine.pause();
    CHECK(engine.position().sample == rate + 1);
    for (int i = 0; i < 2; ++i)
        listen(heard, block);
    CHECK(std::abs(heard[0].back()) < 1e-5f);
    engine.play();
    const int resumed = int(heard[0].size()) + delay;
    for (int i = 0; i < 8; ++i)
        listen(heard, block);
    CHECK(engine.position().sample == rate + 1 + 8 * block - delay);
    // Limiting never moves a zero crossing. One sample of drift would read 0.007 here.
    for (int crossing : {rate + 600, rate + 1000, rate + 1400})
        CHECK(std::abs(heard[0][resumed + crossing - (rate + 1)]) < 0.0035);
    float step = 0;
    for (int i = paused; i < int(heard[0].size()); ++i)
        step = std::max(step, std::abs(heard[0][i] - heard[0][i - 1]));
    // Same click limit as the volume ramps: full scale in 1 ms.
    CHECK(step < 1.0f / 48);
    engine.stop();
    listen(heard, block);
    CHECK(engine.position().sample == 0);
    CHECK(truePeak(heard) < ceiling);
}

TEST_CASE_METHOD(LimiterFixture, "Jumps around loud bright sound respect the ceiling", "[limiter]")
{
    constexpr int noiseStart = 3 * rate / 2, kick = 4 * rate, counterKick = 5 * rate;
    Stereo source;
    source[0].resize(length);
    std::mt19937 rng(7);
    const auto uniform = [&] { return rng() / 4294967296.0; };
    for (int i = 0; i < noiseStart; ++i)
        source[0][i] = float(2.5 * std::cos(tau * i / 48));
    // Dense noise up to 20 kHz: many tones at random frequencies and phases.
    for (int voice = 0; voice < 96; ++voice)
    {
        const double step = tau * 20000 * uniform() / rate, phase = tau * uniform();
        for (int i = 0; i < noiseStart; ++i)
            source[0][noiseStart + i] += float(0.3 * std::sin(step * i + phase));
    }
    for (int i = 0; i < rate / 2; ++i)
    {
        source[0][kick + i] = float(2 * std::cos(tau * i / 800) * std::exp(-i / 3000.0));
        source[0][counterKick + i] = -source[0][kick + i];
    }
    source[1] = source[0];
    load(source);
    startPlayback();
    engine.play();
    const auto worstJump = [&](int from, int step, int count, std::initializer_list<int> targets) {
        double worst = 0;
        for (int i = 0; i < count; ++i)
            for (int target : targets)
            {
                Stereo heard;
                engine.seek(from + i * step);
                for (int n = 0; n < 4; ++n)
                    listen(heard, block);
                REQUIRE(largest(slice(heard, 2 * block, 2 * block)) > fromDb(-6));
                engine.seek(target);
                for (int n = 0; n < 2; ++n)
                    listen(heard, block);
                worst = std::max(worst, truePeak(slice(heard, 4 * block + delay - 64, 384)[0]));
            }
        return worst;
    };
    // Every third sample of the 1 kHz cycle, up to its full length.
    CHECK(worstJump(1000, 3, 16, {kick, counterKick}) < ceiling);
    // Cutting into or out of noise raises the wave between two samples, on both sides of the cut.
    CHECK(worstJump(noiseStart + 1000, 977, 48, {kick, counterKick}) < ceiling);
    CHECK(worstJump(1000, 3, 16, {noiseStart + 5003, noiseStart + 9001, noiseStart + 20011}) < ceiling);
}

// Each sample tells its own place in the file, well below the ceiling.
struct RulerFixture : LimiterFixture
{
    float left[2 * block]{}, right[2 * block]{};

    RulerFixture()
    {
        Stereo source;
        for (auto &channel : source)
            for (int i = 0; i < length; ++i)
                channel.push_back(float(0.7 * (i + 1) / length));
        load(source);
        startPlayback();
        engine.play();
    }
    void process(int frames)
    {
        engine.process(left, right, frames, 0);
    }
    std::int64_t place(int frame) const
    {
        return std::llround(left[frame] / 0.7 * length) - 1;
    }
};

TEST_CASE_METHOD(RulerFixture, "Transport changes inside a callback neither lose nor repeat sound", "[limiter]")
{
    using State = PlaybackEngine::State;
    auto &host = PlaybackTestAccess::get(engine);
    constexpr int next = 3 * rate;
    enum class Moment
    {
        beforeGraph,
        beforeFinish
    };
    enum class Change
    {
        none,
        seek,
        seekToGraph,
        seekTwice,
        pause,
        pauseAndPlay,
        stop,
        replaceMedia
    };
    for (int frames : {1, 64, block})
        for (auto moment : {Moment::beforeGraph, Moment::beforeFinish})
            for (auto change : {Change::none, Change::seek, Change::seekToGraph, Change::seekTwice, Change::pause,
                                Change::pauseAndPlay, Change::stop, Change::replaceMedia})
            {
                CAPTURE(frames, int(moment), int(change));
                engine.seek(rate);
                engine.play();
                for (int i = 0; i < 2; ++i)
                    process(block);
                constexpr std::int64_t graph = rate + 2 * block;
                REQUIRE(place(block - 1) == graph - delay - 1);

                const bool early = moment == Moment::beforeGraph;
                // Where the graph must continue after this callback.
                std::int64_t following = graph + frames;
                const auto act = [&] {
                    switch (change)
                    {
                    case Change::none:
                        break;
                    case Change::seek:
                        engine.seek(next);
                        following = next + (early ? frames : 0);
                        break;
                    case Change::seekToGraph:
                        // For Tracktion this is no jump at all.
                        engine.seek(early ? graph : graph + frames);
                        break;
                    case Change::seekTwice:
                        engine.seek(2 * rate);
                        engine.seek(next);
                        following = next + (early ? frames : 0);
                        break;
                    case Change::pause:
                        engine.pause();
                        following = graph;
                        break;
                    case Change::pauseAndPlay:
                        engine.pause();
                        engine.play();
                        following = graph + (early ? frames : 0);
                        break;
                    case Change::stop:
                        engine.stop();
                        following = 0;
                        break;
                    case Change::replaceMedia:
                        engine.apply(project, {media});
                        following = graph + (early ? frames : 0);
                        break;
                    }
                };
                // The steps of PlaybackEngine::process, with the message thread acting in between.
                float *channels[]{left, right};
                juce::AudioBuffer<float> view(channels, 2, frames);
                view.clear();
                host.transport.begin();
                if (early)
                    act();
                host.hosted.processBlock(view, host.midi);
                if (!early)
                    act();
                host.transport.finish(channels, frames, &host.limiter);
                host.limiter.process(channels, frames, channels);

                REQUIRE(engine.position().state == (change == Change::pause  ? State::paused
                                                    : change == Change::stop ? State::stopped
                                                                             : State::playing));
                REQUIRE(engine.position().sample <= following);
                if (change == Change::pause || change == Change::stop)
                {
                    REQUIRE(engine.position().sample == following);
                    process(block);
                    process(block);
                    REQUIRE(std::abs(left[block - 1]) < 1e-5f);
                    REQUIRE(engine.position().sample == following);
                    engine.play();
                }
                for (int i = 1; i <= 3; ++i)
                {
                    process(block);
                    // The 4 ms transition is over and nothing was skipped or repeated.
                    REQUIRE(place(block - 1) == following + i * block - delay - 1);
                    REQUIRE(engine.position().sample == following + i * block - delay);
                }
            }
}

TEST_CASE_METHOD(RulerFixture, "Announcing a jump before the graph receives it does not skip sound", "[limiter]")
{
    engine.seek(rate);
    for (int i = 0; i < 2; ++i)
        process(block);
    std::int64_t heard = rate + 2 * block - delay;
    // The message thread may be suspended between publishing the target and posting it.
    PlaybackTestAccess::get(engine).transport.request(4 * rate, PlaybackEngine::State::playing);
    for (int frames : {1, 1, 17, block, 64, 1, 2 * block})
    {
        process(frames);
        for (int i = 0; i < frames; ++i)
            REQUIRE(place(i) == heard + i);
        heard += frames;
        REQUIRE(engine.position().sample == 4 * rate);
    }
    engine.seek(4 * rate);
    process(block);
    CHECK(place(block - 1) == 4 * rate + block - delay - 1);
    CHECK(engine.position().sample == 4 * rate + block - delay);
}

TEST_CASE_METHOD(LimiterFixture, "Volume curves drive the limiter and return to untouched sound", "[limiter]")
{
    constexpr int beat = rate / 2, frames = 10 * beat;
    Stereo source;
    for (auto &channel : source)
        for (int i = 0; i < frames; ++i)
            channel.push_back(float(0.5 * std::sin(tau * i / 48)));
    // Together the curves reach +12 dB between beats 1.25 and 1.75, and end at -9 dB.
    project.tracks.front().automation = {{"volumeDb", {{1, 0}, {1.25, 6}, {1.75, 6}, {2, -6}}}};
    project.master.automation = {{"volumeDb", {{1, 0}, {1.25, 6}, {1.75, 6}, {2, -3}}}};
    load(source);
    const auto rendered = engine.render(0, frames);
    const auto drawn = [&](int start, int count, double db) {
        auto part = slice(source, start, count);
        for (auto &channel : part)
            for (float &x : channel)
                x = float(x * fromDb(db));
        return part;
    };
    CHECK(firstDifference(slice(rendered, 0, beat), drawn(0, beat, 0), tolerance) == -1);
    const auto loud = slice(rendered, beat, beat + beat / 4)[0];
    CHECK(truePeak(loud) < ceiling);
    CHECK(truePeak(slice(rendered, beat * 5 / 4, beat / 2)[0]) > fromDb(-2));
    CHECK(firstDifference(slice(rendered, 8 * beat, 2 * beat), drawn(8 * beat, 2 * beat, -9), tolerance) == -1);

    startPlayback(beat / 2);
    engine.seek(0);
    engine.play();
    Stereo heard;
    listen(heard, frames);
    listen(heard, delay);
    // Float rounding on a sum split in different blocks.
    CHECK(firstDifference(slice(heard, delay, frames), rendered, 1e-5f) == -1);
}

TEST_CASE_METHOD(LimiterFixture, "Two songs with every fader and EQ band at the maximum stay below -1 dBTP",
                 "[limiter]")
{
    // The quiet version stays 25 dB under the ceiling unless the EQ really raises it.
    const float scale = GENERATE(1.0f, 0.001f);
    CAPTURE(scale);
    auto source = loudMusic(2 * rate);
    for (auto &channel : source)
        for (float &x : channel)
            x *= scale / 2.6f;
    Stereo reversed = source;
    for (auto &channel : reversed)
        std::reverse(channel.begin(), channel.end());
    juce::TemporaryFile other(".wav");
    write(other.getFile(), reversed);
    const auto id = generateId();
    project.media.push_back({id, other.getFile().getFileName().toStdString(), "sha256:b", length});
    project.tracks.push_back({generateId(), "B", {}, {}, {{second, id, 0, length}}});
    project.master.volumeDb = 12;
    for (auto &track : project.tracks)
    {
        const auto eq = generateId();
        track.mixer.volumeDb = 12;
        track.effects = {{eq, "eq3", {{"lowGainDb", 24}, {"midGainDb", 24}, {"highGainDb", 24}}}};
        // The bass drops and comes back while everything is at its loudest.
        track.automation = {{eq + ".lowGainDb", {{1, 24}, {2, -48}, {3, 24}}}};
    }
    load(source);
    const auto audio = engine.render(0, 2 * rate);
    CHECK(truePeak(audio) < ceiling);
    CHECK(truePeak(audio) > fromDb(-2));
}

TEST_CASE_METHOD(LimiterFixture, "Damaged samples never silence the output or reach it", "[limiter]")
{
    constexpr int damage = rate, frames = 2 * rate;
    Stereo source;
    for (auto &channel : source)
        for (int i = 0; i < 3 * rate; ++i)
            channel.push_back(float(0.25 * std::sin(tau * i / 384)));
    source[0][damage] = std::numeric_limits<float>::quiet_NaN();
    source[1][damage + 100] = std::numeric_limits<float>::infinity();
    source[0][damage + 200] = -std::numeric_limits<float>::infinity();
    source[1][damage + 300] = 1e30f;
    load(source);
    const auto check = [&](const Stereo &audio) {
        double loudest = 0;
        bool finite = true;
        for (const auto &channel : audio)
            for (float x : channel)
            {
                finite &= std::isfinite(x);
                loudest = std::max(loudest, double(std::abs(x)));
            }
        CHECK(finite);
        CHECK(loudest < ceiling);
        // One second later, both channels are back within 0.1 dB.
        double error = 0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = damage + 300 + rate; i < damage + 300 + rate + 384; ++i)
                error = std::max(error, double(std::abs(audio[ch][i - damage / 2] - source[ch][i])));
        CHECK(error < 0.25 * (1 - fromDb(-0.1)));
    };
    check(engine.render(damage / 2, frames));

    startPlayback();
    engine.seek(damage / 2);
    engine.play();
    Stereo heard;
    for (int i = 0; i < frames / block; ++i)
        listen(heard, block);
    listen(heard, delay);
    check(slice(heard, delay, frames));
}

TEST_CASE_METHOD(LimiterFixture, "A bright crest can end in silence without clipping", "[limiter_edges]")
{
    Stereo source;
    for (auto &channel : source)
        for (int i = 0; i < rate; ++i)
            channel.push_back(float(std::min(1., i / 512.) * 2.5 * std::cos(tau * 18000 * (i + 1) / rate)));
    load(source);
    startPlayback();
    for (auto action : {"pause", "seek", "stop", "media"})
    {
        CAPTURE(action);
        engine.stop();
        Stereo tail, heard;
        listen(tail, block);
        engine.play();
        constexpr int cut = 8192;
        listen(heard, cut);
        if (std::string_view(action) == "pause")
            engine.pause();
        else if (std::string_view(action) == "seek")
            engine.seek(4 * rate);
        else if (std::string_view(action) == "stop")
            engine.stop();
        else
        {
            project.tracks.front().clips.clear();
            engine.apply(project, {media});
        }
        listen(heard, block);
        // The tone is loud until just before the cut, which falls on a crest.
        REQUIRE(largest(slice(heard, cut - block, block)) > fromDb(-2));
        CHECK(truePeak(slice(heard, cut - block, 2 * block)) < ceiling);
        CHECK(std::abs(heard[0].back()) < tolerance);
    }
}

TEST_CASE_METHOD(LimiterFixture, "Bright mixes at maximum gain respect the true peak ceiling", "[limiter_edges]")
{
    Stereo a, b;
    SECTION("white noise")
    {
        std::mt19937 rng(7);
        for (int i = 0; i < 2 * rate; ++i)
            a[0].push_back(float(rng() / 2147483648.0 - 1));
        b[0] = a[0];
    }
    SECTION("two bright tones that crest between samples")
    {
        for (int i = 0; i < rate; ++i)
        {
            const double phase = tau * (i - 0.0625) / rate, fade = std::min(1., i / 512.);
            a[0].push_back(float(fade * std::cos(18000 * phase)));
            b[0].push_back(float(fade * std::cos(20000 * phase)));
        }
    }
    a[1] = a[0];
    b[1] = b[0];
    juce::TemporaryFile other(".wav");
    write(other.getFile(), b);
    const auto id = generateId();
    project.media.push_back({id, other.getFile().getFileName().toStdString(), "sha256:b", length});
    project.tracks.push_back({generateId(), "B", {12.0}, {}, {{second, id, 0, length}}});
    project.tracks.front().mixer.volumeDb = project.master.volumeDb = 12;
    load(a);
    const int frames = int(a[0].size());
    const auto mix = engine.render(0, frames);
    REQUIRE(mix[0].size() == frames);
    const double peak = truePeak(slice(mix, 1024, frames - 2048)[0]);
    CHECK(peak > fromDb(-2));
    CHECK(peak < ceiling);
}

TEST_CASE_METHOD(LimiterFixture, "A tempo change next to an attack plays it exactly once", "[limiter_edges]")
{
    Stereo source;
    for (auto &channel : source)
    {
        channel.resize(length);
        std::fill(channel.begin() + rate / 3, channel.begin() + 2 * rate / 3, 0.2f);
        channel[0] = 0.75f;
    }
    // The attack is on beat 2: sample 48000 at 120 BPM and 96000 at 60 BPM.
    project.tracks.front().clips.front().startBeat = 2;
    load(source);
    startPlayback(3 * rate / 2);
    // How far past the attack the graph is when the tempo changes. Up to delay, the attack is
    // still inside the limiter. Stopping right on it would make it the tail that fades.
    for (int past : {-block, -delay, -1, 0, 2, delay, block})
    {
        CAPTURE(past);
        project.tempo.bpm = 120;
        engine.apply(project);
        pump(120);
        engine.seek(rate - 2 * block + past);
        engine.play();
        Stereo heard;
        listen(heard, 2 * block);
        REQUIRE(engine.position().sample == rate + past - delay);
        project.tempo.bpm = 60;
        engine.apply(project);
        pump(120);
        listen(heard, 3 * block);
        CHECK(engine.position().sample == 2 * (rate + past) + 3 * block - delay);
        int attacks = 0;
        for (float x : heard[0])
            attacks += std::abs(x) > 0.1f;
        CHECK(attacks == 1);
        CHECK(std::abs(truePeak(heard) - 0.75) < tolerance);
        engine.stop();
        Stereo tail;
        listen(tail, 2 * block);
    }
}

TEST_CASE_METHOD(RulerFixture, "Pausing after a tempo change stays at the sound that was playing", "[limiter_edges]")
{
    engine.seek(4 * rate);
    process(2 * block);
    // At twice the tempo, the same beat comes at half the time.
    project.tempo.bpm = 240;
    engine.apply(project);
    pump(120);
    process(block);
    const std::int64_t graph = 2 * rate + 2 * block;
    CHECK(engine.position().sample == graph - delay);
    engine.pause();
    CHECK(engine.position().sample == graph);
    process(2 * block);
    engine.play();
    process(block);
    CHECK(place(block - 1) == graph + block - delay - 1);
    CHECK(engine.position().sample == graph + block - delay);
}

TEST_CASE_METHOD(LimiterFixture, "A jump forgets how loud the old sound was", "[limiter_edges]")
{
    constexpr int bright = rate, kick = 2 * rate, silence = 4 * rate;
    Stereo source;
    source[0].resize(length);
    for (int i = 0; i < rate / 2; ++i)
    {
        source[0][i] = float(4 * std::cos(tau * i / 800));
        source[0][bright + i] = float(4 * std::cos(tau * i / 3));
        source[0][kick + i] = float(1.2 * std::cos(tau * i / 800) * std::exp(-i / 6000.0));
    }
    source[1] = source[0];
    load(source);
    startPlayback(rate / 4);
    engine.play();
    const auto jumpFrom = [&](int from) {
        Stereo heard;
        engine.seek(from);
        for (int i = 0; i < 8; ++i)
            listen(heard, block);
        engine.seek(kick);
        for (int i = 0; i < 8; ++i)
            listen(heard, block);
        CHECK(truePeak(heard[0]) < ceiling);
        // Once the 4 ms transition and one ramp of the gain are over.
        constexpr int start = 8 * block + delay + 192 + MasterLimiter::attack;
        return slice(heard, start, int(heard[0].size()) - start);
    };
    const auto alone = jumpFrom(silence);
    REQUIRE(largest(alone) > fromDb(-3));
    CHECK(firstDifference(jumpFrom(4801), alone, 1e-5f) == -1);
    CHECK(firstDifference(jumpFrom(bright), alone, 1e-5f) == -1);
}

TEST_CASE_METHOD(RulerFixture, "A seek announced at the graph cursor plays only once", "[limiter_edges]")
{
    engine.seek(rate);
    process(2 * block);
    const auto heard = engine.position().sample, target = heard + delay;
    auto &host = PlaybackTestAccess::get(engine);
    // Split seek() at the exact point where the message thread can be preempted.
    host.transport.request(target, PlaybackEngine::State::playing);
    process(block);
    // This is still the old sound, so the position waits at the target.
    CHECK(place(block - 1) == heard + block - 1);
    CHECK(engine.position().sample == target);
    host.edit->getTransport().setPosition(tracktion::TimePosition::fromSamples(target, rate));
    for (int i = 1; i <= 2; ++i)
    {
        process(block);
        CHECK(place(block - 1) == target + i * block - delay - 1);
        CHECK(engine.position().sample == target + i * block - delay);
    }
}

TEST_CASE("A seek confirmed while its first block plays still counts that block", "[limiter_edges]")
{
    PlaybackTransport clock;
    clock.prepare(rate);
    float left[block]{}, right[block]{};
    float *data[]{left, right};
    clock.request(rate, PlaybackEngine::State::playing);
    clock.begin();
    // Tracktion jumped, and the message thread returns from posting the seek only now.
    clock.started(rate);
    clock.confirmPosted();
    clock.finish(data, block);
    CHECK(clock.position().sample == rate + block - delay);
    clock.pause();
    CHECK(clock.position().sample == rate + block);
}

// Runs a function in the middle of every pass of the graph.
struct HookNode final : tracktion::graph::Node
{
    explicit HookNode(std::function<void()> fn) : hook(std::move(fn))
    {
    }
    tracktion::graph::NodeProperties getNodeProperties() override
    {
        return {true, false, 2, 0, 0};
    }
    bool isReadyToProcess() override
    {
        return true;
    }
    void process(ProcessContext &) override
    {
        hook();
    }
    std::function<void()> hook;
};

TEST_CASE_METHOD(RulerFixture, "Seeks that never stop cost one graph pass per block", "[limiter_edges]")
{
    auto &host = PlaybackTestAccess::get(engine);
    int passes = 0;
    auto *context = host.edit->getCurrentPlaybackContext();
    // What seek() does, as if the message thread always acted during the callback.
    const auto seekAgain = [&] {
        const auto target = rate * (2 + ++passes % 2);
        host.transport.request(target, PlaybackEngine::State::playing);
        context->postPosition(tracktion::TimePosition::fromSamples(target, rate));
        host.transport.confirmPosted();
    };
    context->setInsertOptionalLastStageNodeForDeviceCallback([&](tracktion::OutputDevice &,
                                                                 const tracktion::CreateNodeParams &,
                                                                 std::unique_ptr<tracktion::graph::Node> input) {
        std::vector<std::unique_ptr<tracktion::graph::Node>> nodes;
        nodes.push_back(std::move(input));
        nodes.push_back(std::make_unique<HookNode>(seekAgain));
        return tracktion::graph::makeNode<tracktion::graph::SummingNode>(std::move(nodes));
    });
    host.edit->restartPlayback();
    REQUIRE(waitUntil([&] {
        process(block);
        return passes > 0;
    }));
    for (int frames : {block, 1, 64, block})
    {
        const int before = passes;
        process(frames);
        CHECK(passes == before + 1);
    }
    context->setInsertOptionalLastStageNodeForDeviceCallback({});
    host.edit->restartPlayback();
    pump(120);
    engine.stop();
}

TEST_CASE("A full limiter queue holds the same peaks as an extra slot", "[limiter_edges]")
{
    // The window lasts one cycle of 40 Hz plus the ramp. Where it has exactly 1024 frames, the
    // queue once overwrote its lowest gain. With the first ramp that was 39160 Hz.
    constexpr int full = 40 * (1024 - MasterLimiter::attack - 1);
    const auto render = [](int hz) {
        MasterLimiter limiter(hz);
        Stereo audio;
        for (auto &ch : audio)
            for (int i = 0; i < 2148; ++i)
                ch.push_back(4.0f - 2.6f * i / 2148);
        float *channels[]{audio[0].data(), audio[1].data()};
        limiter.process(channels, 2148, channels);
        return audio;
    };
    // A one-frame change to a 25 ms hold shifts the level by less than 0.01 dB.
    for (int hz : {39160, full})
        CHECK(firstDifference(render(hz), render(hz + 40), 0.001f) == -1);
}
} // namespace
