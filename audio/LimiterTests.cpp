#include "CommandBus.h"
#include "PlaybackFixture.h"
#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <random>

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

    void startPlayback()
    {
        engine.prepare();
        REQUIRE(waitUntil([&] {
            auto *context = PlaybackTestAccess::get(engine).edit->getCurrentPlaybackContext();
            return context && context->isPlaybackGraphAllocated();
        }));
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
    CHECK(engine.position().sample == start + total);
    // The transport fades in over the first 4 ms.
    CHECK(firstDifference(slice(heard, 192, total - 192), slice(source, start + 192, total - 192), tolerance) == -1);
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
        CHECK(engine.position().sample == start + frames);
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
    constexpr int frames = 20 * period;
    const auto audio = engine.render(rate / 2, frames);
    CHECK(truePeak(audio) < ceiling);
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
    // Ends on a positive crest of the loud tone, where the transport tail is largest.
    const auto playLoud = [&] {
        constexpr int blocks = 8;
        engine.seek(rate + 1 - blocks * block);
        for (int i = 0; i < blocks; ++i)
            listen(heard, block);
        CHECK(heard[0].back() > fromDb(-2));
    };
    engine.play();
    playLoud();

    engine.seek(quiet);
    const int attack = int(heard[0].size());
    for (int i = 0; i < 8; ++i)
        listen(heard, block);
    for (int i = 0; i < 8 * block; ++i)
    {
        CAPTURE(i);
        // 24-bit rounding is absent here. Only float gain remains.
        REQUIRE(std::abs(heard[1][attack + i] - source[1][quiet + i]) < 1e-5f);
    }

    // The old tail meets a new sound: an attack of either sign out of silence, and the middle
    // of a loud tone at several phases.
    for (int target : {kick, counterKick, lead + 4800, lead + 4812, lead + 4824, lead + 4831})
    {
        playLoud();
        const int splice = int(heard[0].size());
        engine.seek(target);
        for (int i = 0; i < 4; ++i)
            listen(heard, block);
        CAPTURE(target);
        CHECK(truePeak(slice(heard, splice - block, 5 * block)) < ceiling);
    }

    playLoud();
    const int paused = int(heard[0].size());
    engine.pause();
    CHECK(engine.position().sample == rate + 1);
    for (int i = 0; i < 2; ++i)
        listen(heard, block);
    CHECK(std::abs(heard[0].back()) < 1e-5f);
    engine.play();
    const int resumed = int(heard[0].size());
    for (int i = 0; i < 8; ++i)
        listen(heard, block);
    CHECK(engine.position().sample == rate + 1 + 8 * block);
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
    check(heard);
}
} // namespace
