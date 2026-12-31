#include "AudioOutput.h"
#include "ClipFades.h"
#include "CommandBridge.h"
#include "CommandBus.h"
#include "Json.h"
#include "Observe.h"
#include "PlaybackFixture.h"
#include "ProjectCodec.h"
#include "TestDevice.h"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <limits>
#include <random>
#include <set>
#include <thread>
#include <tracktion_graph/tracktion_graph.h>

namespace
{
using namespace deejai;
using namespace deejai::playback_test;
namespace te = tracktion;

void writeWave(const juce::File &file, float value = 0.125f, int sampleRate = rate, bool ramp = false,
               int numSamples = length, int numChannels = 2, float rightValue = std::numeric_limits<float>::quiet_NaN(),
               bool floatingPoint = false, bool transportSignal = false)
{
    juce::AudioBuffer<float> buf(numChannels, numSamples);
    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float level = (ch == 1 && !std::isnan(rightValue)) ? rightValue : value;
        for (int i = 0; i < numSamples; ++i)
            buf.setSample(ch, i, ramp ? float(i % 1024) / 4096 : level);
    }
    if (transportSignal)
    {
        buf.clear();
        for (int i = 0; i < numSamples; ++i)
            buf.setSample(0, i, float(0.5 * std::cos(juce::MathConstants<double>::twoPi * i / 384)));
        // An impulse over a sustained signal must also survive a seek.
        for (int i = rate * 5; i < rate * 7; ++i)
            buf.setSample(1, i, 0.125f);
        buf.setSample(1, rate * 6, 0.875f);
        for (int i : {0, rate * 4 + 192})
            buf.setSample(1, i, 0.75f);
    }
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto options = juce::AudioFormatWriterOptions{}
                       .withSampleRate(sampleRate)
                       .withNumChannels(numChannels)
                       .withBitsPerSample(floatingPoint ? 32 : 24)
                       .withSampleFormat(floatingPoint ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint
                                                       : juce::AudioFormatWriterOptions::SampleFormat::integral);
    auto writer = format.createWriterFor(stream, options);
    REQUIRE(writer);
    REQUIRE(writer->isFloatingPoint() == floatingPoint);
    REQUIRE(writer->writeFromAudioSampleBuffer(buf, 0, numSamples));
}

struct TransportFixture : Fixture
{
    float left[block]{}, right[block]{};
    TransportFixture()
    {
        writeWave(file.getFile(), 0, rate, false, length, 2, 0, false, true);
        engine.apply(project);
        engine.prepare();
        auto &host = PlaybackTestAccess::get(engine);
        REQUIRE(waitUntil([&] {
            auto *ctx = host.edit->getCurrentPlaybackContext();
            return ctx && ctx->isPlaybackGraphAllocated();
        }));
        engine.seek(rate);
        engine.play();
        REQUIRE(waitUntil([&] {
            process();
            return std::abs(left[block - 1]) > 0.01f;
        }));
    }
    void process()
    {
        engine.process(left, right);
    }
};

struct FakeOutput
{
    int latency = 0;
    // Leave a guard sample even after the largest callback.
    std::array<float, 2049> left{}, right{};

    void deliver(PlaybackEngine &player, int frames)
    {
        left.fill(2);
        right.fill(2);
        player.process(left.data(), right.data(), frames, latency);
    }
};

TEST_CASE_METHOD(TransportFixture, "Irregular device callbacks preserve the fixed-block stream", "[hosted][blocks]")
{
    constexpr int frames = 32 * block;
    constexpr int sizes[]{256, 64, 128, 441, 480, 512, 1024, 2048, 17};
    constexpr int start = 4 * rate;
    FakeOutput device;
    auto capture = [&](bool irregular) {
        engine.stop();
        process();
        engine.seek(start);
        engine.play();
        PlaybackEngine::StereoBuffer result;
        bool guardsIntact = true;
        int offset = 0;
        for (int i = 0; offset < frames; ++i)
        {
            const int count = std::min(frames - offset, irregular ? sizes[i % std::size(sizes)] : block);
            device.deliver(engine, count);
            guardsIntact &= device.left[count] == 2 && device.right[count] == 2;
            result[0].insert(result[0].end(), device.left.begin(), device.left.begin() + count);
            result[1].insert(result[1].end(), device.right.begin(), device.right.begin() + count);
            offset += count;
        }
        CHECK(guardsIntact);
        CHECK(engine.position().sample == start + frames - delay);
        return result;
    };
    const auto fixed = capture(false);
    REQUIRE(std::abs(fixed[1][delay + 192] - 0.75f) < 1e-5f);
    const auto irregular = capture(true);
    // Float gain and 24-bit WAV rounding are below 1e-5, well below
    // the peak one-sample slope of the 125 Hz tone (about 0.008).
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < frames; ++i)
        {
            CAPTURE(ch, i);
            REQUIRE(std::abs(fixed[ch][i] - irregular[ch][i]) < 1e-5f);
        }
}

TEST_CASE_METHOD(TransportFixture, "Pause and resume follow the sample heard at the output", "[hosted][blocks]")
{
    FakeOutput device{317}; // More than a block, with a partial block still queued.
    engine.seek(rate);
    for (int i = 0; i < 5; ++i)
        device.deliver(engine, block);
    const int heard = rate + 5 * block - device.latency;
    engine.pause();
    device.deliver(engine, block);
    CHECK(engine.position().state == PlaybackEngine::State::paused);
    CHECK(engine.position().sample == heard);
    // What was already inside the limiter still goes out, then its last sample fades.
    const double last = 0.5 * std::cos(juce::MathConstants<double>::twoPi * (5 * block - 1) / 384);
    CHECK(std::abs(device.left[delay - 1] - last) < 1e-5);
    CHECK(std::abs(device.left[delay] - last) < 1e-5);
    CHECK(std::abs(device.left[block - 1]) < 1e-5f);
    engine.play();
    device.deliver(engine, block);
    CHECK(std::abs(device.left.front()) < 1e-5f);
    // Allow 50% above the natural maximum slope for the resume envelope.
    for (int i = 1; i < block; ++i)
        REQUIRE(std::abs(device.left[i] - device.left[i - 1]) < 1.5 * std::sin(juce::MathConstants<double>::pi / 384));
    // After the fade, allow only float gain and WAV quantisation error.
    for (int i = 192; i < block - delay; ++i)
        REQUIRE(std::abs(device.left[delay + i] -
                         0.5 * std::cos(juce::MathConstants<double>::twoPi * (heard + i) / 384)) < 1e-5);
}

TEST_CASE_METHOD(TransportFixture, "Pause cannot rewind past the most recent seek", "[hosted][blocks]")
{
    FakeOutput device{317};
    device.deliver(engine, block);
    engine.seek(2 * rate);
    SECTION("seek pending")
    {
        REQUIRE(engine.position().sample == 2 * rate);
    }
    SECTION("first callback still queued")
    {
        device.deliver(engine, 64);
        REQUIRE(engine.position().sample == 2 * rate + 64 - delay);
    }
    engine.pause();
    CHECK(engine.position().sample == 2 * rate);
}

TEST_CASE_METHOD(TransportFixture, "A time signature change does not let pause rewind past the most recent seek",
                 "[sync]")
{
    // 3/4 keeps the denominator, so only the forgotten seek can move the pause. 6/8 changes the denominator too.
    const auto signature = GENERATE(TimeSignature{3, 4}, TimeSignature{6, 8});
    const int framesAfter = GENERATE(0, 64);
    CAPTURE(signature.numerator, signature.denominator, framesAfter);
    FakeOutput device{317};
    device.deliver(engine, block);
    engine.seek(2 * rate);
    device.deliver(engine, 64);
    project.tempo.timeSignature = signature;
    engine.apply(project);
    // Together the callbacks are still shorter than the latency: nothing after the seek was heard yet.
    if (framesAfter > 0)
        device.deliver(engine, framesAfter);
    engine.pause();
    CHECK(engine.position().sample == 2 * rate);
    device.deliver(engine, block);
    CHECK(engine.position().state == PlaybackEngine::State::paused);
    CHECK(engine.position().sample == 2 * rate);
}

TEST_CASE_METHOD(TransportFixture, "A one-sample callback preserves an attack at a seek", "[hosted][blocks]")
{
    FakeOutput device;
    engine.seek(6 * rate);
    device.deliver(engine, 1);
    CHECK(device.right[1] == 2);
    // The old sound is still coming out, but the position never falls behind the target.
    CHECK(engine.position().sample == 6 * rate);
    device.deliver(engine, block);
    // Same impulse over a sustained note and WAV tolerance as the full-block case.
    CHECK(std::abs(device.right[delay - 1] - 0.75f) < 1e-5f);
    CHECK(std::abs(device.right[delay]) < 0.001f);
    CHECK(std::abs(device.right[block - 1] - 0.125f) < 1e-5f);
    // The neighbour read for attack detection must not shift the next callback.
    CHECK(std::abs(device.left[block - 1] -
                   0.5 * std::cos(juce::MathConstants<double>::twoPi * (block - delay) / 384)) < 1e-5);
    CHECK(engine.position().sample == 6 * rate + 1 + block - delay);
}

TEST_CASE_METHOD(TransportFixture, "A one-frame seek keeps the next four samples aligned", "[hosted][blocks]")
{
    int start = 4 * rate + 96;
    SECTION("steepest part of the sine")
    {
        const auto &host = PlaybackTestAccess::get(engine);
        REQUIRE(host.clips.at(first).wave->getResamplingQuality() == te::ResamplingQuality::lagrange);
    }
    SECTION("impulse over a sustained note")
    {
        start = 6 * rate;
    }
    auto restart = [&] {
        engine.stop();
        process();
        engine.seek(start);
        engine.play();
    };
    FakeOutput fixed, split;
    restart();
    fixed.deliver(engine, block);
    restart();
    split.deliver(engine, 1);
    split.deliver(engine, block);
    // The attack itself and the four samples after it.
    for (int i = delay - 1; i < delay + 4; ++i)
    {
        CAPTURE(i);
        // Same float gain and WAV tolerance as the irregular stream comparison.
        CHECK(std::abs(split.left[i] - fixed.left[i + 1]) < 1e-5f);
        CHECK(std::abs(split.right[i] - fixed.right[i + 1]) < 1e-5f);
    }
}

// Add work inside JUCE's load measurement without changing the signal or reading a clock on the callback.
struct CpuLoad final : juce::AudioIODeviceCallback
{
    int iterations = 0;
    double value = 0.25;
    void audioDeviceAboutToStart(juce::AudioIODevice *) override
    {
    }
    void audioDeviceStopped() override
    {
    }
    void audioDeviceIOCallbackWithContext(const float *const *, int, float *const *outputs, int channels, int frames,
                                          const juce::AudioIODeviceCallbackContext &) override
    {
        for (int ch = 0; ch < channels; ++ch)
            if (outputs[ch])
                std::fill_n(outputs[ch], frames, 0.0f);
        for (int i = 0; i < iterations; ++i)
            value = 3.9 * value * (1.0 - value);
    }
};

TEST_CASE_METHOD(TransportFixture, "A CPU spike does not discard the next hosted block", "[hosted][cpu]")
{
    auto &manager = PlaybackTestAccess::get(engine).engine.getDeviceManager();
    CpuLoad load;
    manager.deviceManager.addAudioCallback(&load);
    // Grow the work until JUCE's smoothed load saturates, independent of processor speed.
    for (load.iterations = 1024; load.iterations <= (1 << 26) && manager.deviceManager.getCpuUsage() < 1.0;
         load.iterations *= 2)
        process();
    manager.deviceManager.removeAudioCallback(&load);
    REQUIRE(std::isfinite(load.value));
    REQUIRE(manager.deviceManager.getCpuUsage() == 1.0);
    // Tracktion samples JUCE's previous measurement at the end of a processed block.
    process();
    REQUIRE(manager.getCpuUsage() == 1.0f);
    const auto before = engine.position().sample;
    const auto stream = manager.getCurrentStreamTime();
    process();
    CHECK(manager.getCurrentStreamTime() > stream);
    CHECK(engine.position().sample == before + block);
    // The generated 125 Hz tone is stored as 24-bit PCM. Allow float gain rounding too.
    for (int i = 0; i < block; ++i)
    {
        const double expected = 0.5 * std::cos(juce::MathConstants<double>::twoPi * (before + i) / 384);
        REQUIRE(std::abs(left[i] - expected) < 1e-5);
    }
}

TEST_CASE_METHOD(TransportFixture, "Transport preserves attacks and smooths opposite phases", "[hosted][transport]")
{
    engine.seek(2 * rate);
    for (int i = 0; i < 3; ++i)
        process();
    float previous = left[block - 1];
    engine.seek(rate * 4 + 192);
    process();
    // 125 Hz, 0.5 peak. Three blocks span exactly two cycles.
    REQUIRE(std::abs(left[delay - 1] - 0.5f) < 0.001f);
    CHECK(std::abs(right[delay] - 0.75f) < 1e-5f);
    CHECK(std::abs(right[delay + 1]) < 1e-5f);
    const auto natural = std::sin(juce::MathConstants<double>::pi / 384);
    float peak = 0;
    for (float x : left)
    {
        peak = std::max(peak, std::abs(x - previous));
        previous = x;
    }
    CAPTURE(peak, natural);
    // Allow 50% above the maximum slope of the unmodified sine for the envelope.
    CHECK(peak < 1.5 * natural);
    CHECK(std::abs(left[255] + 0.5 * std::cos(juce::MathConstants<double>::twoPi * (255 - delay) / 384)) < 1e-5);
    engine.stop();
    process();
    CHECK(std::abs(left[0] - previous) < 1.5 * natural);
    CHECK(std::abs(left[255]) < 1e-5f);
    engine.seek(0);
    engine.play();
    process();
    CHECK(std::abs(right[delay] - 0.75f) < 1e-5f);
}

TEST_CASE_METHOD(TransportFixture, "Transport preserves a click over a sustained note", "[hosted][transport]")
{
    engine.seek(rate * 6);
    process();
    // The DC component fades from zero, the added 0.75 impulse stays at sample zero.
    CHECK(std::abs(right[delay] - 0.75f) < 1e-5f);
    CHECK(std::abs(right[delay + 1]) < 0.001f);
    CHECK(std::abs(right[block - 1] - 0.125f) < 1e-5f);
}

TEST_CASE_METHOD(TransportFixture, "Media replacement between consuming a seek and updating the playhead",
                 "[hosted][transport]")
{
    auto &host = PlaybackTestAccess::get(engine);
    auto *ctx = host.edit->getCurrentPlaybackContext();
    auto *head = ctx->getNodePlayHead();
    const auto old = head->getPosition();
    engine.seek(rate * 4 + 192);
    REQUIRE(ctx->getPendingPositionChange());
    // Drive only Tracktion to consume the request, withholding completion from PlaybackEngine.
    // Restore the old cursor to reproduce exactly the two observable values between
    // positionUpdatePending.exchange(false) and playHead.setPosition (#84).
    float *channels[]{left, right};
    juce::AudioBuffer<float> view(channels, 2, block);
    host.hosted.processBlock(view, host.midi);
    REQUIRE_FALSE(ctx->getPendingPositionChange());
    REQUIRE(head->getPosition() == rate * 4 + 192);
    head->overridePosition(old);
    REQUIRE(head->getPosition() == old);
    engine.apply(project, {media});
    REQUIRE(host.edit->getTransport().isPlaying());
    process();
    CHECK(host.edit->getCurrentPlaybackContext()->getNodePlayHead()->getPosition() == rate * 4 + 192);
    CHECK(std::abs(right[delay] - 0.75f) < 1e-5f);
}

TEST_CASE_METHOD(TransportFixture, "A seek right after an edit is heard where the edit put a new song",
                 "[hosted][transport]")
{
    const bool paused = GENERATE(false, true);
    juce::TemporaryFile other(".wav");
    writeWave(other.getFile(), 0.25f);
    const auto otherId = generateId();
    project.media.push_back({otherId, other.getFile().getFileName().toStdString(), "sha256:b", length});
    engine.apply(project);
    // Nobody plays it yet, so Tracktion closes it after a while.
    auto &host = PlaybackTestAccess::get(engine);
    const te::AudioFile opened(host.engine, other.getFile());
    REQUIRE(waitUntil([&] { return !host.engine.getAudioFileManager().cache.hasMappedReader(opened, 0); }, 20000));
    if (paused)
        engine.pause();

    project.tracks.push_back({generateId(), "B", {}, {}, {{generateId(), otherId, 40, length}}});
    engine.apply(project);
    engine.seek(20 * rate);
    engine.play();
    // The sound card asks for more before the message thread has another turn.
    for (int i = 0; i < 8; ++i)
    {
        process();
        // The sound enters in 4 ms.
        for (int n = i == 0 ? delay + rate / 250 : 0; n < block; ++n)
            REQUIRE(std::abs(left[n] - 0.25f) < 1e-5f);
    }
    REQUIRE(engine.position().sample == 20 * rate + 8 * block - delay);
    // And Tracktion building the same graph again is not heard.
    for (int i = 0; i < 20; ++i)
    {
        pump(5);
        process();
        REQUIRE(std::ranges::all_of(left, [](float sample) { return std::abs(sample - 0.25f) < 1e-5f; }));
    }
}

// The message thread has no turn between the edit and the play, so Tracktion alone would still have the old graph
// (#384).
TEST_CASE_METHOD(TransportFixture, "Playing right after an edit starts with the sound of the project of now",
                 "[hosted][transport]")
{
    const bool paused = GENERATE(false, true);
    CAPTURE(paused);
    juce::TemporaryFile other(".wav");
    writeWave(other.getFile(), 0.25f);
    const auto otherId = generateId();
    project.media.push_back({otherId, other.getFile().getFileName().toStdString(), "sha256:b", length});
    engine.apply(project);
    if (paused)
        engine.pause();
    else
        engine.stop();
    for (int i = 0; i < 20; ++i)
    {
        pump(5);
        process();
    }

    project.tracks[0].clips = {{generateId(), otherId, 0, length}};
    engine.apply(project);
    engine.play();
    for (int i = 0; i < 8; ++i)
    {
        process();
        // The sound enters in 4 ms.
        for (int n = i == 0 ? delay + rate / 250 : 0; n < block; ++n)
        {
            INFO("block " << i << ", sample " << n);
            REQUIRE(std::abs(left[n] - 0.25f) < 1e-5f);
        }
    }
}

// With many tracks, a graph takes long enough for the person to notice (ADR 0009).
TEST_CASE_METHOD(TransportFixture, "Playing only builds a graph when an edit still waits for one",
                 "[hosted][transport]")
{
    auto &host = PlaybackTestAccess::get(engine);
    int built = 0;
    auto *context = host.edit->getCurrentPlaybackContext();
    REQUIRE(context);
    context->setInsertOptionalLastStageNodeForDeviceCallback(
        [&](te::OutputDevice &, const te::CreateNodeParams &, std::unique_ptr<tracktion::graph::Node> input) {
            ++built;
            return input;
        });
    const auto edit = [&] {
        engine.pause();
        process();
        project.tracks[0].clips.front().startBeat += 1;
        engine.apply(project);
        // It builds the graph once more, 500 ms after an edit, which could fall in the middle of this on a slow
        // machine.
        host.closer.stopTimer();
        built = 0;
    };

    edit();
    REQUIRE(waitUntil([&] { return built > 0; }));
    REQUIRE(built == 1);
    engine.play();
    CHECK(built == 1);

    edit();
    REQUIRE(built == 0);
    engine.play();
    CHECK(built == 1);
    // Tracktion does not build it again when its turn comes.
    pump(50);
    CHECK(built == 1);

    engine.pause();
    process();
    engine.play();
    CHECK(built == 1);
    context->setInsertOptionalLastStageNodeForDeviceCallback({});
}

TEST_CASE_METHOD(TransportFixture, "Pause resumes on the next sample and stop rewinds", "[hosted][transport]")
{
    using State = PlaybackEngine::State;
    for (int i = 0; i < 4; ++i)
    {
        engine.seek(rate);
        process();
        CHECK(engine.position().sample == rate + block - delay);
        engine.pause();
        process();
        // The samples still inside the limiter are heard before the fade, so they do not come back.
        for (int j = 0; j <= delay; ++j)
            REQUIRE(std::abs(left[j] - 0.5 * std::cos(juce::MathConstants<double>::twoPi *
                                                      (block - delay + std::min(j, delay - 1)) / 384)) < 1e-5);
        CHECK(std::abs(left[block - 1]) < 1e-5f);
        CHECK(engine.position().state == State::paused);
        CHECK(engine.position().sample == rate + block);
        engine.play();
        process();
        CHECK(engine.position().state == State::playing);
        CHECK(engine.position().sample == rate + 2 * block - delay);
        CHECK(std::abs(left[0]) < 1e-5f);
        for (int j = delay + 192; j < block; ++j)
            REQUIRE(std::abs(left[j] - 0.5 * std::cos(juce::MathConstants<double>::twoPi * (block - delay + j) / 384)) <
                    1e-5);
    }
    engine.stop();
    process();
    CHECK(engine.position().state == State::stopped);
    CHECK(engine.position().sample == 0);
    engine.play();
    process();
    CHECK(std::abs(right[delay] - 0.75f) < 1e-5f);
}

TEST_CASE_METHOD(Fixture, "Transport transitions span small blocks and follow the last request", "[hosted][transport]")
{
    constexpr int small = 64;
    PlaybackEngine player(resolve, small);
    writeWave(file.getFile(), 0.5f);
    player.apply(project);
    player.prepare();
    auto &host = PlaybackTestAccess::get(player);
    REQUIRE(waitUntil([&] {
        auto *ctx = host.edit->getCurrentPlaybackContext();
        return ctx && ctx->isPlaybackGraphAllocated();
    }));
    float l[small]{}, r[small]{};
    player.play();
    REQUIRE(waitUntil([&] {
        player.process(l, r);
        return std::abs(l[0] - 0.5f) < 1e-5f;
    }));
    float previous = l[small - 1];
    auto next = [&] {
        player.process(l, r);
        for (float x : l)
        {
            // A full-scale ramp over 4 ms changes by 1/192 per sample.
            REQUIRE(std::abs(x - previous) <= 1.0f / 192 + 1e-5f);
            previous = x;
        }
    };
    next();
    player.stop();
    next();
    player.seek(rate);
    next();
    CHECK(player.position().sample == rate);
    player.play();
    next();
    for (int i = 0; i < 6; ++i)
    {
        player.seek(length + rate);
        player.seek(i % 2 ? rate : length + 1);
        next();
    }
    player.seek(length + rate);
    for (int i = 0; i < 4; ++i)
        next();
    CHECK(std::abs(previous) < 1e-5f);
    CHECK(player.position().sample == length + rate + 4 * small - delay);
    player.seek(rate);
    player.pause();
    player.play();
    for (int i = 0; i < 4; ++i)
        next();
    CHECK(player.position().sample == rate + 4 * small - delay);
    CHECK(std::abs(previous - 0.5f) < 1e-5f);
}

TEST_CASE_METHOD(TransportFixture, "Transport fades a block silenced by the playhead", "[hosted][transport]")
{
    auto &host = PlaybackTestAccess::get(engine);
    auto &transport = host.edit->getTransport();
    // This test reads the transport before the limiter, so it works with the graph's own position.
    const auto sample = engine.position().sample + delay;
    const auto previous = float(0.5 * std::cos(juce::MathConstants<double>::twoPi * (sample - 1) / 384));
    REQUIRE(std::abs(previous) > 0.01f);
    host.transport.begin();
    host.transport.started(sample);

    // These notifications run synchronously after stopping the playhead, before stop or
    // freePlaybackContext returns. Model the silence from nodes seeing a stopped head.
    struct FinishOnStop : te::TransportControl::Listener
    {
        std::function<void()> finish;
        void stopVideo() override
        {
            finish();
        }
        void playbackContextChanged() override
        {
            finish();
        }
    } listener;
    bool stopped = false;
    listener.finish = [&] {
        if (stopped)
            return;
        auto *ctx = host.edit->getCurrentPlaybackContext();
        stopped = !ctx || !ctx->isPlaying();
        std::fill_n(left, block, 0.0f);
        std::fill_n(right, block, 0.0f);
        float *channels[]{left, right};
        host.transport.finish(channels, block);
    };
    transport.addListener(&listener);
    SECTION("pause")
    {
        engine.pause();
        CHECK(engine.position().sample == sample);
    }
    SECTION("stop")
    {
        engine.stop();
        CHECK(engine.position().sample == 0);
    }
    SECTION("replace active media")
    {
        engine.apply(project, {media});
        CHECK(engine.position().state == PlaybackEngine::State::playing);
        CHECK(engine.position().sample == sample);
    }
    transport.removeListener(&listener);
    REQUIRE(stopped);
    // Linear 4 ms decay from the last audible sample, allowing float rounding.
    for (int i = 0; i < block; ++i)
        REQUIRE(std::abs(left[i] - previous * std::max(0.0f, 1.0f - float(i) / 192)) < 1e-5f);
}

TEST_CASE_METHOD(TransportFixture, "Resuming before the silenced block finishes preserves the tail",
                 "[hosted][transport]")
{
    auto &clock = PlaybackTestAccess::get(engine).transport;
    const auto sample = engine.position().sample + delay;
    const auto previous = float(0.5 * std::cos(juce::MathConstants<double>::twoPi * (sample - 1) / 384));
    clock.begin();
    clock.started(sample);
    engine.pause();
    engine.play();
    std::fill_n(left, block, 0.0f);
    std::fill_n(right, block, 0.0f);
    float *channels[]{left, right};
    clock.finish(channels, block);
    CHECK(std::abs(left[0] - previous) < 1e-5f);
    CHECK(engine.position().sample == sample);
    process();
    CHECK(engine.position().sample == sample + block - delay);
}

TEST_CASE_METHOD(TransportFixture,
                 "Writing or removing a transition or the queue changes no sample and builds no graph", "[hosted]")
{
    const auto builds = std::make_shared<int>(0);
    auto *context = PlaybackTestAccess::get(engine).edit->getCurrentPlaybackContext();
    context->setInsertOptionalLastStageNodeForDeviceCallback(
        [builds](te::OutputDevice &, const te::CreateNodeParams &, std::unique_ptr<tracktion::graph::Node> input) {
            ++*builds;
            return input;
        });
    // The second song starts 2 seconds in. It also proves that an edit that does change the sound is counted.
    project.tracks.push_back({generateId(), "B", {}, {}, {{second, media, 4, length}}});
    engine.apply(project);
    REQUIRE(waitUntil([&] { return *builds > 0; }));
    const auto before = engine.render(2 * rate - 4000, 8000);
    const auto bare = project;
    project.transitions.push_back({generateId(), TransitionType::Crossfade, first, second, 12});
    project.queue.push_back({generateId(), "b.wav", false, media, second});
    auto changed = project;
    changed.transitions.front().type = TransitionType::BassSwap;
    changed.queue.insert(changed.queue.begin(), {generateId(), "a.wav", true, media, first});
    for (const auto &next : {project, changed, bare})
    {
        // Whatever the edit before asked for has already been built.
        pump(100);
        *builds = 0;
        engine.apply(next);
        pump(100);
        CHECK(*builds == 0);
        const bool same = engine.render(2 * rate - 4000, 8000) == before;
        CHECK(same);
    }
}

TEST_CASE("Transport publishes only blocks heard before pause", "[hosted][transport]")
{
    using State = PlaybackEngine::State;
    PlaybackTransport clock;
    clock.prepare(rate);
    float left[block]{}, right[block]{};
    float *data[]{left, right};
    clock.request(0, State::playing);
    clock.begin();
    // Tracktion consumes a seek posted after entering the hosted callback.
    clock.request(rate, State::playing);
    clock.started(rate);
    clock.finish(data, block);
    CHECK(clock.position().sample == rate + block - delay);
    clock.begin();
    clock.started(rate + block);
    std::fill_n(left, block, 0.5f);
    clock.pause();
    clock.finish(data, block);
    CHECK(clock.position().sample == rate + block);
    CHECK(std::abs(left[block - 1]) < 1e-5f);

    clock.resume(rate);
    clock.setOutputLatency(64);
    clock.begin();
    clock.started(rate);
    clock.finish(data, block);
    clock.pause();
    clock.pause();
    CHECK(clock.position().sample == rate + block - 64);
}

std::string editCurve(CommandBus &bus, const Id &target, wire::Array points)
{
    const bool clear = points.empty();
    wire::Object command{
        {"kind", clear ? "clear_automation" : "add_automation_points"}, {"targetId", target}, {"param", "volumeDb"}};
    if (!clear)
        command.emplace("points", std::move(points));
    const auto reply = handleRequest(bus, wire::encode(wire::Object{{"op", "execute"}, {"command", command}}));
    INFO(reply);
    REQUIRE(wire::parse(reply)["ok"].boolean());
    return command.at("kind").str();
}

struct WorkerObserver
{
    static constexpr int maxWorkers = 128;
    // Phase: 0 = warmup, 1 = control, 2 = steady, 3 = off-cursor edits, 4 = live/BPM edits.
    std::atomic<int> phase{0};
    std::atomic<int> completedPhase{0};
    std::atomic<bool> blockActive{false};
    std::atomic<int> expectedWorkers{0};
    std::atomic<int> registeredWorkers{0};
    std::atomic<bool> overflow{false};
    std::atomic<bool> controlArmed{false};
    std::atomic<bool> controlTriggered{false};
    std::atomic<bool> controlDone{false};
    std::atomic<std::uint64_t> workerNodes[5]{};
    std::thread::id deviceThread{};
    Counts counts[5][maxWorkers]{};

    static std::atomic<WorkerObserver *> active;

    static int &workerSlot() noexcept
    {
        thread_local int slot = -1;
        return slot;
    }

    static Counts *resolve() noexcept
    {
        auto *self = active.load(std::memory_order_acquire);
        if (!self || !self->blockActive.load(std::memory_order_acquire))
            return nullptr;
        const int p = self->phase.load(std::memory_order_acquire);
        if (p < 1 || p > 4)
            return nullptr;
        const int slot = workerSlot();
        if (slot < 0 || slot >= maxWorkers)
            return nullptr;
        return &self->counts[p][slot];
    }

    void onNodeProcess()
    {
        const int p = phase.load(std::memory_order_acquire);
        if (std::this_thread::get_id() == deviceThread)
        {
            if (p == 0 &&
                registeredWorkers.load(std::memory_order_acquire) < expectedWorkers.load(std::memory_order_acquire))
                std::this_thread::yield();
            return;
        }
        auto &slot = workerSlot();
        if (slot < 0)
        {
            slot = registeredWorkers.fetch_add(1, std::memory_order_acq_rel);
            if (slot >= maxWorkers)
                overflow.store(true, std::memory_order_release);
            else
                activeCountsResolver = &WorkerObserver::resolve;
        }
        if (p >= 0 && p <= 4)
            workerNodes[p].fetch_add(1, std::memory_order_relaxed);
        if (p == 0 &&
            registeredWorkers.load(std::memory_order_acquire) < expectedWorkers.load(std::memory_order_acquire))
        {
            // Keep registered workers occupied briefly during warmup so remaining pool threads grab nodes.
            std::this_thread::sleep_for(std::chrono::microseconds(250));
            return;
        }
        if (p == 1 && controlArmed.load(std::memory_order_acquire) &&
            !controlTriggered.exchange(true, std::memory_order_acq_rel))
        {
            auto *ptr = ::operator new(32);
            ::operator delete(ptr);
            void *volatile direct = std::malloc(32);
            std::free(direct);
            controlDone.store(true, std::memory_order_release);
        }
    }

    Counts sum(int p) const noexcept
    {
        Counts total;
        const int n = std::min(registeredWorkers.load(std::memory_order_acquire), maxWorkers);
        for (int i = 0; i < n; ++i)
        {
            total.allocations += counts[p][i].allocations;
            total.alignedAllocations += counts[p][i].alignedAllocations;
            total.mallocCalls += counts[p][i].mallocCalls;
            total.frees += counts[p][i].frees;
            total.criticalSections += counts[p][i].criticalSections;
            total.srwLocks += counts[p][i].srwLocks;
            total.stdMutexes += counts[p][i].stdMutexes;
            total.waits += counts[p][i].waits;
        }
        return total;
    }
};

std::atomic<WorkerObserver *> WorkerObserver::active{nullptr};

struct WorkerProbeNode final : tracktion::graph::Node
{
    explicit WorkerProbeNode(WorkerObserver &obs) : observer(obs)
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
        observer.onNodeProcess();
    }
    WorkerObserver &observer;
};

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
    // B plays at another speed, from its stretched file. So does the song that comes next, which changes all the time.
    project.tracks.push_back({generateId(), "B", {}, {}, {{generateId(), otherId, 0, length, 0, 0, 0, 0.8}}});
    juce::TemporaryFile third(".wav");
    writeWave(third.getFile(), 0.0625f);
    const auto nextId = generateId();
    const MediaItem nextMedia{nextId, third.getFile().getFileName().toStdString(), "sha256:c", length};
    project.media.push_back(nextMedia);
    project.tracks.push_back({generateId(), "Next", {}, {}, {{generateId(), nextId, 40, length, 0, 1, 1, 0.9}}});
    std::map<std::pair<Id, double>, juce::TemporaryFile> stretched;
    for (const auto &[id, speed] : {std::pair{otherId, 0.8}, std::pair{nextId, 0.9}, std::pair{nextId, 1.1}})
        writeWave(stretched.try_emplace({id, speed}, ".wav").first->second.getFile(), 0.0625f, rate, false,
                  int(std::lround(length / speed)));
    // In place of the one in the fixture, which has no stretched files.
    PlaybackEngine engine(resolve, block, [&](const Id &id, double speed) {
        return std::optional(StretchedFile{toPath(stretched.at({id, speed}).getFile()), nullptr});
    });
    auto &clips = project.tracks.front().clips;
    clips.push_back({second, media, 20, rate});
    engine.apply(project);
    auto &host = PlaybackTestAccess::get(engine);
    auto *original = host.clips.at(first).wave.get();

    WorkerObserver observer;
    const int expectedWorkers = std::max(0, host.engine.getEngineBehaviour().getNumberOfCPUsToUseForAudio() - 1);
    REQUIRE(expectedWorkers <= WorkerObserver::maxWorkers);
    observer.expectedWorkers.store(expectedWorkers, std::memory_order_release);
    WorkerObserver::active.store(&observer, std::memory_order_release);

    int skippedBlocks = 0;
    std::jthread device;
    struct Teardown
    {
        PlaybackEngine &engine;
        te::Edit *edit;
        std::jthread &device;
        WorkerObserver &observer;
        ~Teardown()
        {
            if (device.joinable())
            {
                device.request_stop();
                device.join();
            }
            observer.blockActive.store(false, std::memory_order_release);
            observer.phase.store(0, std::memory_order_release);
            WorkerObserver::active.store(nullptr, std::memory_order_release);
            engine.stop();
            if (edit)
            {
                if (auto *ctx = edit->getCurrentPlaybackContext())
                    ctx->setInsertOptionalLastStageNodeForDeviceCallback({});
                edit->getTransport().freePlaybackContext();
            }
        }
    } teardown{engine, host.edit.get(), device, observer};

    engine.prepare();
    REQUIRE(waitUntil([&] {
        auto *out = host.engine.getDeviceManager().getDefaultWaveOutDevice();
        return out && out->isEnabled() && host.edit->getCurrentPlaybackContext() != nullptr;
    }));
    auto *context = host.edit->getCurrentPlaybackContext();
    REQUIRE(context);
    context->setInsertOptionalLastStageNodeForDeviceCallback(
        [&](te::OutputDevice &, const te::CreateNodeParams &, std::unique_ptr<tracktion::graph::Node> input) {
            std::vector<std::unique_ptr<tracktion::graph::Node>> nodes;
            nodes.push_back(std::move(input));
            const int probes = std::max(1, expectedWorkers + 2);
            for (int i = 0; i < probes; ++i)
                nodes.push_back(std::make_unique<WorkerProbeNode>(observer));
            return tracktion::graph::makeNode<tracktion::graph::SummingNode>(std::move(nodes));
        });
    host.edit->restartPlayback();
    REQUIRE(waitUntil([&] { return context->isPlaybackGraphAllocated(); }));

    engine.seek(rate);
    engine.play();
    Counts steady, editing, liveEdits;
    std::atomic<int> phase{0};
    std::atomic<int> blocks[5]{};
    std::atomic<bool> audioFlowing{false};
    std::atomic<float> minimum{1.0f}, maximum{0.0f}, level{0.0f};
    device = std::jthread([&](std::stop_token token) {
        observer.deviceThread = std::this_thread::get_id();
        float left[block], right[block];
        while (!token.stop_requested())
        {
            const auto current = phase.load(std::memory_order_acquire);
            const auto &manager = host.engine.getDeviceManager();
            const auto stream = manager.getCurrentStreamTime();
            observer.phase.store(current, std::memory_order_release);
            activeCounts = current == 2 ? &steady : current == 3 ? &editing : current == 4 ? &liveEdits : nullptr;
            observer.blockActive.store(current >= 1, std::memory_order_release);
            engine.process(left, right);
            observer.blockActive.store(false, std::memory_order_release);
            activeCounts = nullptr;
            observer.completedPhase.store(current, std::memory_order_release);
            level.store(left[block - 1], std::memory_order_relaxed);
            blocks[current].fetch_add(1, std::memory_order_relaxed);
            if (current == 0 && left[0] > 0.18f && right[0] > 0.18f)
                audioFlowing.store(true, std::memory_order_release);
            if (current == 2 || current == 3)
            {
                // CPU muting skips the stream clock. A silent graph still advances it.
                skippedBlocks += manager.getCurrentStreamTime() == stream;
                float lo = minimum.load(std::memory_order_relaxed);
                float hi = maximum.load(std::memory_order_relaxed);
                for (int i = 0; i < block; ++i)
                {
                    lo = std::min({lo, left[i], right[i]});
                    hi = std::max({hi, left[i], right[i]});
                }
                minimum.store(lo, std::memory_order_relaxed);
                maximum.store(hi, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    auto &transport = host.edit->getTransport();
    REQUIRE(waitUntil([&] {
        return audioFlowing.load(std::memory_order_acquire) && transport.isPlaying() &&
               transport.getPosition().inSeconds() > 1.0 && blocks[0].load(std::memory_order_relaxed) > 10 &&
               observer.registeredWorkers.load(std::memory_order_acquire) >= expectedWorkers;
    }));

    if (expectedWorkers > 0)
    {
        phase.store(1, std::memory_order_release);
        observer.controlArmed.store(true, std::memory_order_release);
        REQUIRE(waitUntil([&] { return observer.controlDone.load(std::memory_order_acquire); }));
        // End phase 1 and wait for a full non-phase-1 block to finish before reading worker counters.
        phase.store(0, std::memory_order_release);
        REQUIRE(waitUntil([&] {
            return observer.completedPhase.load(std::memory_order_acquire) == 0 &&
                   !observer.blockActive.load(std::memory_order_acquire);
        }));
        const auto workerControl = observer.sum(1);
        REQUIRE(workerControl.allocations == 1);
        REQUIRE(workerControl.mallocCalls == 1);
        REQUIRE(workerControl.frees == 2);
    }

    phase.store(2, std::memory_order_release);
    REQUIRE(waitUntil([&] {
        return blocks[2].load(std::memory_order_relaxed) >= 15 &&
               (expectedWorkers == 0 || observer.workerNodes[2].load(std::memory_order_relaxed) > 0);
    }));

    phase.store(3, std::memory_order_release);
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
        // The next song goes to another speed, then to its original, and then gives way to another one and leaves with
        // its media.
        auto &next = project.tracks[2].clips.front();
        const bool leaves = i % 4 == 3;
        next.mediaId = leaves ? media : nextId;
        next.speed = std::array{0.9, 1.1, 1.0, 1.0}[i % 4];
        project.media.resize(2);
        if (!leaves)
            project.media.push_back(nextMedia);
        const int before = blocks[3].load(std::memory_order_relaxed);
        engine.apply(project);
        REQUIRE(waitUntil([&] { return blocks[3].load(std::memory_order_relaxed) >= before + 2; }));
    }
    const int afterEdits = blocks[3].load(std::memory_order_relaxed);
    REQUIRE(waitUntil([&] { return blocks[3].load(std::memory_order_relaxed) >= afterEdits + 10; }));

    // Edit the clip currently under the playhead and change project BPM while playing.
    // An audible discontinuity is inherent to modifying the playing clip or tempo,
    // so only allocation/free freedom is checked for this phase.
    phase.store(4, std::memory_order_release);
    for (int i = 0; i < 6; ++i)
    {
        clips[0].startBeat = (i % 2 == 0) ? 0.05 : 0.0;
        clips[0].sourceOffsetSamples = i * 64;
        clips[0].lengthSamples = length - i * 128;
        clips[0].fadeInBeats = 0.01 * (i + 1);
        project.tempo.bpm = 120.0 + (i % 2 == 0 ? 12.0 : -8.0);
        const int before = blocks[4].load(std::memory_order_relaxed);
        engine.apply(project);
        REQUIRE(waitUntil([&] { return blocks[4].load(std::memory_order_relaxed) >= before + 3; }));
    }

    // Include transport changes in the same device and worker allocation probes.
    for (auto action : {&PlaybackEngine::pause, &PlaybackEngine::play, &PlaybackEngine::stop, &PlaybackEngine::play})
    {
        (engine.*action)();
        const int before = blocks[4].load();
        REQUIRE(waitUntil([&] { return blocks[4].load() >= before + 3; }));
    }
    engine.seek(2 * rate);
    REQUIRE(
        waitUntil([&] { return engine.position().sample > 2 * rate && transport.getPosition().inSeconds() > 1.0; }));

    // Keep both the device and graph worker probes armed through publication and retirement.
    auto mix = CommandBus::fromSnapshot(project);
    REQUIRE(mix.bus);
    for (const auto &target : {project.tracks.front().id, Id{"master"}})
    {
        for (int i = 0; i < 4; ++i)
        {
            REQUIRE(mix.bus->execute(SetVolumeCommand{target, -2.0 * (i + 1)}).ok);
            if (i == 1 || i == 2)
                editCurve(*mix.bus, target, {wire::Array{0, -12}, wire::Array{16, i * 3}});
            if (i == 3)
                editCurve(*mix.bus, target, {});
            engine.apply(mix.bus->snapshot());
            const int before = blocks[4].load();
            REQUIRE(waitUntil([&] { return blocks[4].load() >= before + 4; }));
        }
    }

    // Make the master limiter work under the same probes: attack, sustained gain reduction,
    // a jump in the middle of it and the release. The mix reaches 2.2 without a limiter.
    const auto playLoud = [&](double db) {
        for (const auto &target : {project.tracks.front().id, Id{"master"}})
            REQUIRE(mix.bus->execute(SetVolumeCommand{target, db}).ok);
        engine.apply(mix.bus->snapshot());
    };
    const auto settle = [&] {
        const int before = blocks[4].load();
        REQUIRE(waitUntil([&] { return blocks[4].load() >= before + 8; }));
    };
    playLoud(12);
    settle();
    // Between -2 and -1 dBFS: reduced, but not silenced.
    CHECK(level.load() > 0.794f);
    CHECK(level.load() < 0.8913f);
    engine.seek(2 * rate);
    settle();
    CHECK(level.load() > 0.794f);
    CHECK(level.load() < 0.8913f);
    playLoud(0);
    settle();

    // The same for an EQ: add it, move a gain, move a corner, follow a curve and remove it.
    auto withEq = mix.bus->snapshot();
    const auto eqId = generateId();
    const auto editEq = [&](std::vector<Effect> effects, std::vector<AutomationCurve> curves) {
        for (auto *channel : {&withEq.tracks.front().effects, &withEq.master.effects})
            *channel = effects;
        for (auto *channel : {&withEq.tracks.front().automation, &withEq.master.automation})
            *channel = curves;
        engine.apply(withEq);
        settle();
    };
    editEq({{eqId, "eq3", {{"lowGainDb", -6}}}}, {});
    // The mix is constant, so all of it is bass, and both channels turn it down.
    CHECK(level.load() < 0.08f);
    editEq({{eqId, "eq3", {{"lowGainDb", -48}, {"highGainDb", 3}}}}, {});
    editEq({{eqId, "eq3", {{"lowGainDb", -48}, {"lowFreqHz", 400}}}}, {});
    editEq({{eqId, "eq3", {}}}, {{eqId + ".lowGainDb", {{0, 0}, {16, -48}}}});
    engine.seek(2 * rate);
    settle();
    editEq({}, {});

    device.request_stop();
    device.join();
    auto *deviceOut = host.engine.getDeviceManager().getDefaultWaveOutDevice();
    REQUIRE(deviceOut);
    CHECK(deviceOut->isEnabled());
    CHECK(transport.isPlaying());
    CHECK(transport.getPosition().inSeconds() > 1.0);
    engine.stop();
    CHECK(host.clips.at(first).wave.get() == original);
    CHECK(blocks[2].load() > 5);
    CHECK(blocks[3].load() > 20);
    CHECK(blocks[4].load() > 10);
    CHECK(steady.totalAllocations() == 0);
    CHECK(steady.frees == 0);
    CHECK(editing.totalAllocations() == 0);
    CHECK(editing.frees == 0);
    CAPTURE(liveEdits.totalLocks(), liveEdits.waits);
    CHECK(liveEdits.totalAllocations() == 0);
    CHECK(liveEdits.frees == 0);
    REQUIRE_FALSE(observer.overflow.load(std::memory_order_acquire));
    if (expectedWorkers > 0)
    {
        const auto workerSteady = observer.sum(2);
        const auto workerEditing = observer.sum(3);
        const auto workerLive = observer.sum(4);
        CHECK(observer.workerNodes[2].load() > 0);
        CHECK(observer.workerNodes[3].load() > 0);
        CHECK(observer.workerNodes[4].load() > 0);
        CHECK(workerSteady.totalAllocations() == 0);
        CHECK(workerSteady.frees == 0);
        CHECK(workerEditing.totalAllocations() == 0);
        CHECK(workerEditing.frees == 0);
        CAPTURE(workerLive.totalLocks(), workerLive.waits);
        CHECK(workerLive.totalAllocations() == 0);
        CHECK(workerLive.frees == 0);
    }
    CHECK(skippedBlocks == 0);
    // Unity gain on an exactly representable constant, allowing float gain rounding.
    CHECK(minimum.load() > 0.18749f);
    CHECK(maximum.load() < 0.18751f);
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

double gain(double db)
{
    return std::pow(10.0, db / 20.0);
}

TEST_CASE_METHOD(Fixture, "A v1 project without automation plays its saved track and master levels", "[volume]")
{
    writeWave(file.getFile());
    // A frozen v1 document must stay readable even if the current writer changes.
    auto loaded = storage::deserializeProject(R"({
        "formatVersion":1,"id":"00000000-0000-4000-8000-000000000001","name":"Mix","sampleRate":48000,
        "tempo":{"bpm":120,"timeSignature":[4,4]},"buses":[],"master":{"volumeDb":-3,"effects":[]},
        "media":[{"id":"00000000-0000-4000-8000-000000000002","path":"a.wav","hash":"abc","durationSamples":384000}],
        "tracks":[{"id":"00000000-0000-4000-8000-000000000003","name":"A","effects":[],
            "mixer":{"volumeDb":-6,"pan":0,"mute":false,"solo":false,"output":"master"},
            "clips":[{"id":"00000000-0000-4000-8000-000000000004","mediaId":"00000000-0000-4000-8000-000000000002",
                "startBeat":0,"lengthSamples":384000,"sourceOffsetSamples":0,"fadeInBeats":0,"fadeOutBeats":0}]}]
    })");
    REQUIRE(loaded.ok);
    auto result = CommandBus::fromSnapshot(loaded.snapshot);
    REQUIRE(result.bus);
    PlaybackEngine reopened([&](const std::string &) { return toPath(file.getFile()); });
    reopened.apply(result.bus->snapshot());
    checkSamples(reopened, rate, block, [](int) { return 0.125 * gain(-9); });
}

TEST_CASE_METHOD(Fixture, "Saved volume curves follow absolute beats through moves and tempo changes", "[volume]")
{
    writeWave(file.getFile());
    const auto track = project.tracks.front().id;
    auto result = CommandBus::fromSnapshot(project);
    REQUIRE(result.bus);
    auto &bus = *result.bus;
    REQUIRE(bus.execute(SetVolumeCommand{track, -3}).ok);
    REQUIRE(bus.execute(SetVolumeCommand{"master", 2}).ok);
    editCurve(bus, track, {wire::Array{1, -18}, wire::Array{3, 0}, wire::Array{3.5, -6}});
    editCurve(bus, "master", {wire::Array{1.5, -2}, wire::Array{2.5, -8}});
    REQUIRE(bus.execute(MoveClipCommand{first, track, 0.25}).ok);
    const auto saved = storage::serializeProject(bus.snapshot());
    REQUIRE(saved.ok);
    const auto loaded = storage::deserializeProject(saved.jsonText);
    REQUIRE(loaded.ok);
    auto reopened = CommandBus::fromSnapshot(loaded.snapshot);
    REQUIRE(reopened.bus);
    REQUIRE(reopened.bus->snapshot() == bus.snapshot());
    for (int bpm : {120, 90})
    {
        CAPTURE(bpm);
        REQUIRE(reopened.bus->execute(SetProjectTempoCommand{double(bpm)}).ok);
        engine.apply(reopened.bus->snapshot());
        // Check every sample, including block edges. A gain held for one block misses this tolerance.
        checkSamples(engine, rate / 4, rate * 3, [=](int sample) {
            const double beat = double(sample) * bpm / (60 * rate);
            const double a = -18 + 9 * std::clamp(beat - 1, 0.0, 2.0) - 12 * std::clamp(beat - 3, 0.0, 0.5);
            const double master = -2 - 6 * std::clamp(beat - 1.5, 0.0, 1.0);
            return 0.125 * gain(-3 + a + 2 + master);
        });
    }
}

TEST_CASE_METHOD(Fixture, "The volume floor silences a channel even with positive gain elsewhere", "[volume]")
{
    const bool automated = GENERATE(false, true);
    CAPTURE(automated);
    writeWave(file.getFile());
    auto result = CommandBus::fromSnapshot(project);
    REQUIRE(result.bus);
    const auto track = project.tracks.front().id;
    REQUIRE(result.bus->execute(SetVolumeCommand{"master", 12}).ok);
    // A lone point needs an explicit Json: MSVC reads {Array{...}} as a copy of the point.
    if (automated)
        editCurve(*result.bus, track, {wire::Json{wire::Array{1, -120}}});
    else
        REQUIRE(result.bus->execute(SetVolumeCommand{track, -120}).ok);
    engine.apply(result.bus->snapshot());
    const auto audio = engine.render(rate, block);
    // Above 32-bit PCM rounding, below the 5e-7 residual of a literal -120 dB gain.
    for (const auto &channel : audio)
        for (float sample : channel)
            REQUIRE(std::abs(sample) < 1e-8f);
}

TEST_CASE_METHOD(Fixture, "Live edits affect only the intended tracks and preserve continuity", "[volume]")
{
    // Independent channels distinguish a track fader from a second master fader.
    juce::TemporaryFile other(".wav");
    writeWave(file.getFile(), 0.125f, rate, false, length, 2, 0);
    writeWave(other.getFile(), 0, rate, false, length, 2, 0.125f);
    const auto track = project.tracks.front().id;
    const auto source = generateId();
    project.media.push_back({source, other.getFile().getFileName().toStdString(), "b", length});
    project.tracks.push_back({generateId(), "B", {}, {}, {{second, source, 0, length}}});
    auto result = CommandBus::fromSnapshot(project);
    REQUIRE(result.bus);
    auto &bus = *result.bus;
    engine.apply(bus.snapshot());
    engine.prepare();
    REQUIRE(waitUntil([&] {
        auto *ctx = PlaybackTestAccess::get(engine).edit->getCurrentPlaybackContext();
        return ctx && ctx->isPlaybackGraphAllocated();
    }));
    engine.seek(rate);
    engine.play();
    float samples[2][block]{};
    auto process = [&] { engine.process(samples[0], samples[1]); };
    REQUIRE(waitUntil([&] {
        process();
        return samples[0][block - 1] > 0.12f && samples[1][block - 1] > 0.12f;
    }));
    auto measure = [&](double leftDb, double rightDb) {
        const auto start = engine.position().sample;
        double previous[]{samples[0][block - 1], samples[1][block - 1]};
        const double target[]{0.125 * gain(leftDb), 0.125 * gain(rightDb)};
        double largestStep = 0;
        bool continuous = true;
        engine.apply(bus.snapshot());
        for (int n = 0; n < 8; ++n)
        {
            pump(1);
            process();
            for (int ch = 0; ch < 2; ++ch)
                for (float x : samples[ch])
                {
                    continuous &= x >= std::min(previous[ch], target[ch]) - tolerance &&
                                  x <= std::max(previous[ch], target[ch]) + tolerance;
                    largestStep = std::max(largestStep, std::abs(x - previous[ch]));
                    previous[ch] = x;
                }
        }
        CAPTURE(leftDb, rightDb);
        CHECK(engine.position().sample == start + 8 * block);
        // DC has no natural steps. Bound them to 1/48 of full input (a 1 ms full-scale ramp)
        // and require the new level within eight blocks (~43 ms), allowing float rounding.
        CHECK(largestStep <= 0.125 / 48 + tolerance);
        CHECK(continuous);
        for (int ch = 0; ch < 2; ++ch)
            CHECK(std::abs(previous[ch] - target[ch]) <= tolerance);
    };
    REQUIRE(bus.execute(SetVolumeCommand{track, -6}).ok);
    measure(-6, 0);
    REQUIRE(bus.execute(SetVolumeCommand{"master", -3}).ok);
    measure(-9, -3);
    editCurve(bus, track, {wire::Json{wire::Array{0, -9}}});
    measure(-18, -3);
    editCurve(bus, "master", {wire::Json{wire::Array{0, -6}}});
    measure(-24, -9);
    editCurve(bus, track, {});
    measure(-15, -9);
    engine.stop();
}

TEST_CASE_METHOD(TransportFixture, "A seek into both curves scales even the first attack", "[volume]")
{
    auto result = CommandBus::fromSnapshot(project);
    REQUIRE(result.bus);
    editCurve(*result.bus, project.tracks.front().id, {wire::Array{10, -12}, wire::Array{14, 0}});
    editCurve(*result.bus, "master", {wire::Array{11, -6}, wire::Array{13, 0}});
    engine.apply(result.bus->snapshot());
    pump(10);
    engine.seek(6 * rate);
    process();
    // Transport preserves the 0.75 impulse at beat 12 and fades in the 0.125 DC bed over 192 samples.
    CHECK(std::abs(right[delay] - 0.75 * gain(-9)) <= tolerance);
    for (int i = 192; i < block - delay; ++i)
        REQUIRE(std::abs(right[delay + i] - 0.125 * gain(-9 + 6.0 * i / 24000)) <= tolerance);
}

// Live playback of a constant, so each output sample shows the gain it was given.
struct LevelFixture : Fixture
{
    std::unique_ptr<CommandBus> bus;
    const Id track = project.tracks.front().id;
    LevelFixture()
    {
        writeWave(file.getFile());
        auto result = CommandBus::fromSnapshot(project);
        REQUIRE(result.bus);
        bus = std::move(result.bus);
        engine.apply(bus->snapshot());
        engine.prepare();
        REQUIRE(waitUntil([&] {
            auto *ctx = PlaybackTestAccess::get(engine).edit->getCurrentPlaybackContext();
            return ctx && ctx->isPlaybackGraphAllocated();
        }));
        engine.play();
        REQUIRE(waitUntil([&] { return std::abs(process(block).back()) > 0.12f; }));
    }
    std::vector<float> process(int frames)
    {
        std::vector<float> left(frames), right(frames);
        engine.process(left.data(), right.data(), frames, 0);
        CHECK(left == right);
        return left;
    }
    // The next sample to be heard is `start`, with the transport's own fade already finished.
    // An edit made now is heard after `delay` samples.
    void playFrom(std::int64_t start)
    {
        engine.seek(start + delay - block);
        process(block);
        REQUIRE(engine.position().sample == start);
    }
    void setVolume(double db)
    {
        REQUIRE(bus->execute(SetVolumeCommand{track, db}).ok);
        engine.apply(bus->snapshot());
    }
    void setCurve(wire::Array points)
    {
        editCurve(*bus, track, std::move(points));
        engine.apply(bus->snapshot());
    }
};

TEST_CASE_METHOD(LevelFixture, "Rendering beside playback uses the new level at once and leaves the live ramp alone",
                 "[volume]")
{
    // At 120 BPM a beat lasts 24000 samples. The curve rises 12 dB over 8 beats.
    const auto expected = [](std::int64_t sample) { return 0.125 * gain(-6 - 12 + 1.5 * double(sample) / 24000); };
    const auto run = [&](bool rendering) {
        setVolume(0);
        setCurve({});
        playFrom(rate);
        REQUIRE(bus->execute(SetVolumeCommand{track, -6}).ok);
        setCurve({wire::Array{0, -12}, wire::Array{8, 0}});
        std::vector<float> heard;
        // Once before the live graph sees the edit, once in the middle of its ramp and once after it.
        for (int frames : {64, 64, 512})
        {
            if (rendering)
                checkSamples(engine, 2 * rate, 2 * block, expected);
            const auto audio = process(frames);
            heard.insert(heard.end(), audio.begin(), audio.end());
        }
        return heard;
    };
    const auto alone = run(false);
    CHECK(run(true) == alone);
    // The live sound still starts from the old level, a 1 ms full-scale ramp away at most, and lands on the curve.
    CHECK(std::abs(alone.front() - 0.125) <= 0.125 / 48 + tolerance);
    for (int i = delay + 192; i < int(alone.size()); ++i)
        REQUIRE(std::abs(alone[i] - expected(rate + i)) <= tolerance);
}

TEST_CASE_METHOD(LevelFixture, "A steep curve plays as drawn in any block size and beside edits elsewhere", "[volume]")
{
    // Drops of 48 samples, a jump between two samples and a silent stretch, none aligned to a block.
    const std::vector<AutomationPoint> points{{2, 0},     {3, 0},        {3.002, -60}, {3.01, -60}, {3.0100001, -3},
                                              {3.02, -3}, {3.022, -120}, {3.03, -120}, {3.04, 0},   {10, 0}};
    const auto drawn = [&](std::int64_t sample, double volumeDb) {
        const double beat = double(sample) / 24000;
        auto after = std::find_if(points.begin(), points.end(), [&](const auto &p) { return p.beat > beat; });
        if (after == points.begin() || after == points.end())
            return 0.125 * gain(volumeDb);
        const auto &a = *std::prev(after);
        const double db = a.value + (after->value - a.value) * (beat - a.beat) / (after->beat - a.beat);
        return db <= -120 ? 0.0 : 0.125 * gain(db + volumeDb);
    };
    wire::Array curve;
    for (const auto &point : points)
        curve.push_back(wire::Array{point.beat, point.value});
    setCurve(curve);
    constexpr int start = 71900, frames = 1280;
    checkSamples(engine, start, frames, [&](int sample) { return drawn(sample, 0); });

    const auto [editing, size] = GENERATE(table<bool, int>({{false, 1}, {false, 100}, {true, 17}, {true, 256}}));
    CAPTURE(editing, size);
    playFrom(start);
    for (int done = 0; done < frames; done += size)
    {
        // Moving a point far away must not smooth what is playing now.
        if (editing)
            setCurve({wire::Json{wire::Array{15, -double(done % 7)}}});
        const auto audio = process(size);
        for (int i = 0; i < size; ++i)
        {
            CAPTURE(done, i);
            REQUIRE(std::abs(audio[i] - drawn(start + done + i, 0)) <= tolerance);
        }
    }

    // An edit that does change this spot fades for 4 ms and then follows the drop exactly.
    playFrom(71900);
    setVolume(-6);
    const auto audio = process(1280);
    CHECK(std::abs(audio.front() - 0.125) <= 0.125 / 48 + tolerance);
    for (int i = delay + 192; i < 1280; ++i)
    {
        CAPTURE(i);
        REQUIRE(std::abs(audio[i] - drawn(71900 + i, -6)) <= tolerance);
    }
}

TEST_CASE_METHOD(LevelFixture, "An edit elsewhere on the curve leaves the ramp in progress alone", "[volume]")
{
    const auto run = [&](bool editing) {
        setCurve({wire::Array{0, 0}, wire::Array{8, 0}, wire::Array{12, 0}});
        playFrom(rate);
        // Beat 2 is playing. The channel goes silent there and the ramp starts.
        setCurve({wire::Array{0, -120}, wire::Array{8, -120}, wire::Array{12, 0}});
        auto heard = process(64);
        if (editing)
            setCurve({wire::Array{0, -120}, wire::Array{8, -120}, wire::Array{12, -3}});
        const auto rest = process(block);
        heard.insert(heard.end(), rest.begin(), rest.end());
        return heard;
    };
    const auto alone = run(false);
    CHECK(alone[63] > 0.01f);
    // 4 ms after the first edit nothing may be heard, however many edits came in between.
    for (int i = delay + 192; i < int(alone.size()); ++i)
        REQUIRE(alone[i] == 0);
    CHECK(run(true) == alone);
}

TEST_CASE_METHOD(LevelFixture, "A tempo change during playback keeps the curve on the beat that is playing", "[volume]")
{
    // Playback is at beat 3. At 180 BPM the same sample would be beat 4.5, where the curve is silent.
    setCurve({wire::Array{4, 0}, wire::Array{4.1, -120}});
    playFrom(3 * 24000);
    REQUIRE(bus->execute(SetProjectTempoCommand{180}).ok);
    engine.apply(bus->snapshot());
    for (int n = 0; n < 20; ++n)
    {
        for (float sample : process(block))
            REQUIRE(std::abs(sample - 0.125f) <= tolerance);
        pump(5);
    }
    // Beat 4.5 at the new tempo.
    playFrom(72000);
    for (float sample : process(block))
        REQUIRE(sample == 0);
}

TEST_CASE_METHOD(LevelFixture, "A time signature change during playback keeps the sample that is playing", "[sync]")
{
    using Change = std::pair<TimeSignature, TimeSignature>;
    const auto [from, to] = GENERATE(Change{{4, 4}, {6, 8}}, Change{{6, 8}, {3, 4}}, Change{{4, 4}, {7, 16}});
    CAPTURE(from.numerator, from.denominator, to.numerator, to.denominator);
    const auto setSignature = [&](TimeSignature signature) {
        REQUIRE(bus->execute(SetTimeSignatureCommand{signature.numerator, signature.denominator}).ok);
        engine.apply(bus->snapshot());
    };
    // 24 dB per beat of 24000 samples. In the stretch played here, one sample changes the level by more than
    // 0.000005, over twice the tolerance, so every output sample tells its own position.
    setCurve({wire::Array{2.9, 0}, wire::Array{3.9, -24}});
    setSignature(from);
    pump(5);
    constexpr std::int64_t start = 72000;
    playFrom(start);
    setSignature(to);
    CHECK(engine.position().sample == start);
    // The first block comes before any message is handled, the others after.
    for (int n = 0; n < 20; ++n)
    {
        const auto audio = process(block);
        CAPTURE(n);
        CHECK(engine.position().sample == start + (n + 1) * block);
        for (int i = 0; i < block; ++i)
        {
            CAPTURE(i);
            const double beat = double(start + n * block + i) / 24000;
            REQUIRE(std::abs(audio[i] - 0.125 * gain(-24 * (beat - 2.9))) <= tolerance);
        }
        pump(5);
    }
}

TEST_CASE_METHOD(LevelFixture, "Changing tempo and time signature together keeps the beat that is playing", "[sync]")
{
    const auto signature = GENERATE(TimeSignature{3, 4}, TimeSignature{6, 8});
    CAPTURE(signature.numerator, signature.denominator);
    // Sound only around beat 3, which is playing. At 180 BPM the old sample would be beat 4.5, in silence.
    setCurve({wire::Array{2.9, -120}, wire::Array{2.91, 0}, wire::Array{4, 0}, wire::Array{4.1, -120}});
    playFrom(3 * 24000);
    REQUIRE(bus->execute(SetProjectTempoCommand{180}).ok);
    REQUIRE(bus->execute(SetTimeSignatureCommand{signature.numerator, signature.denominator}).ok);
    engine.apply(bus->snapshot());
    for (int n = 0; n < 20; ++n)
    {
        const auto audio = process(block);
        CAPTURE(n);
        // Beat 3 is sample 48000 now. What the limiter still held was counted at the old tempo, so allow its delay.
        CHECK(std::abs(engine.position().sample - (3 * 16000 + (n + 1) * block)) <= delay);
        for (float sample : audio)
            REQUIRE(std::abs(sample - 0.125f) <= tolerance);
        pump(5);
    }
}

TEST_CASE_METHOD(Fixture, "A curve stays on its beat after two days of music", "[volume]")
{
    // The timeline ends at 48 hours. A position that gathered rounding errors would be far off by then.
    constexpr std::int64_t start = (48 * 3600 - 60) * std::int64_t{rate};
    constexpr double beat = double(start) / 24000;
    writeWave(file.getFile());
    project.tracks.front().clips.front().startBeat = beat;
    auto result = CommandBus::fromSnapshot(project);
    REQUIRE(result.bus);
    editCurve(*result.bus, project.tracks.front().id, {wire::Array{beat, 0}, wire::Array{beat + 0.01, -48}});
    engine.apply(result.bus->snapshot());
    const auto audio = engine.render(start, 2 * block);
    for (int i = 0; i < 2 * block; ++i)
    {
        CAPTURE(i);
        REQUIRE(std::abs(audio[0][i] - 0.125 * gain(-std::min(48.0, 0.2 * i))) <= tolerance);
    }
}

TEST_CASE_METHOD(Fixture, "Replacement invalidates a mapped reader despite identical timestamps", "[media]")
{
    writeWave(file.getFile());
    const auto alias = generateId();
    project.media.push_back({alias, project.media.front().path, "sha256:alias", length});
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
    // The open handle still references the old file. An unrelated change must
    // preserve it even when two media IDs disagree about the hash.
    project.tracks.front().clips.front().startBeat = 0.01;
    engine.apply(project);
    REQUIRE(read() == 0.125f);
    std::reverse(project.media.begin(), project.media.end());
    engine.apply(project);
    REQUIRE(read() == 0.125f);
    SECTION("hash changed")
    {
        project.media.back().hash = "sha256:b";
        engine.apply(project);
    }
    SECTION("explicit notification")
    {
        engine.apply(project, {media});
    }
    CHECK(read() == 0.25f);
    checkSamples(engine, 1024, 2048, [](int) { return 0.25f; });
}

TEST_CASE_METHOD(Fixture, "Dragging skips path resolution and missing sources until notified", "[media]")
{
    int resolutions = 0;
    PlaybackEngine player([&](const auto &path) {
        ++resolutions;
        return resolve(path);
    });
    player.apply(project);
    REQUIRE(player.mediaStatus(media) == MediaStatus::missing);
    writeWave(file.getFile());
    for (int i = 1; i <= 10; ++i)
    {
        project.tracks.front().clips.front().startBeat = i * 0.1;
        player.apply(project);
    }
    CHECK(resolutions == 1);
    CHECK(player.mediaStatus(media) == MediaStatus::missing);
    player.apply(project, {media});
    CHECK(player.mediaStatus(media) == MediaStatus::ready);
    checkSamples(player, 24000, 512, [](int) { return 0.125f; });
}

TEST_CASE_METHOD(Fixture, "UTF-8 file names survive resolution", "[media]")
{
    const std::u8string name = u8"\u00e1udio-\U0001f3b5-";
    const auto path =
        std::filesystem::temp_directory_path() / (name + std::filesystem::path(generateId() + ".wav").u8string());
    const auto utf8 = path.u8string();
    juce::File wav(juce::String::fromUTF8(reinterpret_cast<const char *>(utf8.c_str())));
    juce::TemporaryFile cleanup(wav.getSiblingFile("unused.wav"), wav);
    writeWave(wav);
    PlaybackEngine player([&](const auto &) { return path; });
    player.apply(project);
    REQUIRE(player.mediaStatus(media) == MediaStatus::ready);
    checkSamples(player, 0, 512, [](int) { return 0.125f; });
}

TEST_CASE_METHOD(Fixture, "Media transitioning from non-ready to ready invalidates stale cache", "[media]")
{
    writeWave(file.getFile(), 0.125f, 44100);
    const auto time = file.getFile().getLastModificationTime();

    // Project A at 44.1 kHz populates Tracktion's AudioFileInfo and reader cache for the path.
    auto projectA = project;
    projectA.id = generateId();
    projectA.sampleRate = 44100;
    engine.apply(projectA);
    REQUIRE(engine.mediaStatus(media) == MediaStatus::ready);
    auto &impl = PlaybackTestAccess::get(engine);
    const te::AudioFile source(impl.engine, file.getFile());
    auto reader = impl.engine.getAudioFileManager().cache.createReader(source);
    REQUIRE(reader);
    checkSamples(engine, 0, 512, [](int) { return 0.125f; });

    // Project B at 48 kHz references the same path, media ID and hash -> wrongRate.
    auto projectB = project;
    projectB.id = generateId();
    projectB.sampleRate = 48000;
    engine.apply(projectB);
    REQUIRE(engine.mediaStatus(media) == MediaStatus::wrongRate);

    // Replace the file with a 48 kHz WAV keeping the exact same modification timestamp and hash.
    juce::TemporaryFile old(".wav"), replacement(".wav");
    writeWave(replacement.getFile(), 0.25f, 48000);
    REQUIRE(replacement.getFile().setLastModificationTime(time));
    REQUIRE(file.getFile().moveFileTo(old.getFile()));
    REQUIRE(replacement.getFile().moveFileTo(file.getFile()));
    REQUIRE(file.getFile().getLastModificationTime() == time);

    // Trigger media inspection without explicit replacedMedia notification (unrelated media added).
    juce::TemporaryFile extra(".wav");
    projectB.media.push_back({generateId(), extra.getFile().getFileName().toStdString(), "sha256:extra", length});
    engine.apply(projectB);
    REQUIRE(engine.mediaStatus(media) == MediaStatus::ready);
    CHECK(source.getSampleRate() == 48000.0);
    checkSamples(engine, 0, 512, [](int) { return 0.25f; });
}

TEST_CASE_METHOD(Fixture, "Replacing a file with a longer one plays immediately past the old end", "[media]")
{
    constexpr int shortLength = 4096;
    constexpr int longLength = 16384;
    writeWave(file.getFile(), 0.125f, rate, false, shortLength);
    const auto time = file.getFile().getLastModificationTime();
    project.media.front().durationSamples = shortLength;
    project.tracks.front().clips.front().lengthSamples = longLength;
    engine.apply(project);
    auto &impl = PlaybackTestAccess::get(engine);
    REQUIRE(std::llround(impl.clips.at(first).wave->getSourceLength().inSeconds() * rate) == shortLength);
    checkSamples(engine, 0, 1024, [](int) { return 0.125f; });
    checkSamples(engine, shortLength + 512, 1024, [](int) { return 0.0f; });

    juce::TemporaryFile old(".wav"), replacement(".wav");
    writeWave(replacement.getFile(), 0.25f, rate, false, longLength);
    REQUIRE(replacement.getFile().setLastModificationTime(time));
    REQUIRE(file.getFile().moveFileTo(old.getFile()));
    REQUIRE(replacement.getFile().moveFileTo(file.getFile()));

    project.media.front().durationSamples = longLength;
    engine.apply(project, {media});
    CHECK(std::llround(impl.clips.at(first).wave->getSourceLength().inSeconds() * rate) == longLength);
    checkSamples(engine, shortLength + 512, 2048, [](int) { return 0.25f; });
}

TEST_CASE_METHOD(Fixture, "Replacing mono and stereo while prepared and stopped updates playback", "[media]")
{
    writeWave(file.getFile(), 0.125f, rate, false, length, 1);
    const auto time = file.getFile().getLastModificationTime();
    engine.apply(project);
    engine.prepare();
    auto &host = PlaybackTestAccess::get(engine);
    REQUIRE(waitUntil([&] {
        auto *out = host.engine.getDeviceManager().getDefaultWaveOutDevice();
        return out && out->isEnabled() && host.edit->getCurrentPlaybackContext() != nullptr &&
               host.edit->getCurrentPlaybackContext()->isPlaybackGraphAllocated();
    }));

    auto readHostedBlock = [&] {
        engine.seek(rate);
        engine.play();
        float left[block]{}, right[block]{};
        bool gotAudio = waitUntil([&] {
            engine.process(left, right);
            return std::abs(left[block - 1]) > 0.01f || std::abs(right[block - 1]) > 0.01f;
        });
        REQUIRE(gotAudio);
        for (int i = 0; i < 4; ++i)
        {
            pump(10);
            engine.process(left, right);
        }
        engine.stop();
        return std::pair{left[block - 1], right[block - 1]};
    };

    // Replace mono -> stereo (L=0.25, R=0.5) while prepared and stopped.
    {
        juce::TemporaryFile old(".wav"), replacement(".wav");
        writeWave(replacement.getFile(), 0.25f, rate, false, length, 2, 0.5f);
        REQUIRE(replacement.getFile().setLastModificationTime(time));
        REQUIRE(file.getFile().moveFileTo(old.getFile()));
        REQUIRE(replacement.getFile().moveFileTo(file.getFile()));
    }
    engine.apply(project, {media});
    pump(50);
    const auto [stereoL, stereoR] = readHostedBlock();
    CHECK(std::abs(stereoL - 0.25f) <= 0.001f);
    CHECK(std::abs(stereoR - 0.5f) <= 0.001f);

    // Replace stereo -> mono (0.125 on both channels) while prepared and stopped.
    {
        juce::TemporaryFile old(".wav"), replacement(".wav");
        writeWave(replacement.getFile(), 0.125f, rate, false, length, 1);
        REQUIRE(replacement.getFile().setLastModificationTime(time));
        REQUIRE(file.getFile().moveFileTo(old.getFile()));
        REQUIRE(replacement.getFile().moveFileTo(file.getFile()));
    }
    engine.apply(project, {media});
    pump(50);
    const auto [monoL, monoR] = readHostedBlock();
    CHECK(std::abs(monoL - 0.125f) <= 0.001f);
    CHECK(std::abs(monoR - 0.125f) <= 0.001f);
}

TEST_CASE_METHOD(Fixture, "Replacing integer and float WAVs while playing avoids corrupt samples", "[media]")
{
    writeWave(file.getFile(), 0.125f, rate, false, length, 2, std::numeric_limits<float>::quiet_NaN(), false);
    const auto time = file.getFile().getLastModificationTime();
    engine.apply(project);
    engine.prepare();
    auto &host = PlaybackTestAccess::get(engine);
    REQUIRE(waitUntil([&] {
        auto *out = host.engine.getDeviceManager().getDefaultWaveOutDevice();
        return out && out->isEnabled() && host.edit->getCurrentPlaybackContext() != nullptr &&
               host.edit->getCurrentPlaybackContext()->isPlaybackGraphAllocated();
    }));

    engine.seek(rate);
    engine.play();

    std::atomic<bool> outOfRange{false};
    std::atomic<float> badSample{0.0f};
    std::atomic<float> steadyTarget{0.125f};
    std::atomic<bool> sawTarget{false};
    int skippedBlocks = 0;
    std::jthread device([&](std::stop_token token) {
        float left[block], right[block];
        while (!token.stop_requested())
        {
            const auto &manager = host.engine.getDeviceManager();
            const auto stream = manager.getCurrentStreamTime();
            engine.process(left, right);
            skippedBlocks += manager.getCurrentStreamTime() == stream;
            const float target = steadyTarget.load(std::memory_order_acquire);
            bool matchesTarget = true;
            for (int i = 0; i < block; ++i)
            {
                for (float s : {left[i], right[i]})
                {
                    if (!std::isfinite(s) || s < -0.002f || s > 0.252f)
                    {
                        badSample.store(s, std::memory_order_relaxed);
                        outOfRange.store(true, std::memory_order_release);
                    }
                    if (std::abs(s - target) > 0.001f)
                        matchesTarget = false;
                }
            }
            if (matchesTarget)
                sawTarget.store(true, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    REQUIRE(waitUntil([&] { return sawTarget.load(std::memory_order_acquire); }));
    for (int round = 0; round < 3; ++round)
    {
        for (bool asFloat : {true, false})
        {
            const float level = asFloat ? 0.25f : 0.125f;
            juce::TemporaryFile old(".wav"), replacement(".wav");
            writeWave(replacement.getFile(), level, rate, false, length, 2, std::numeric_limits<float>::quiet_NaN(),
                      asFloat);
            REQUIRE(replacement.getFile().setLastModificationTime(time));
            REQUIRE(file.getFile().moveFileTo(old.getFile()));
            REQUIRE(replacement.getFile().moveFileTo(file.getFile()));

            sawTarget.store(false, std::memory_order_release);
            steadyTarget.store(level, std::memory_order_release);
            engine.apply(project, {media});
            REQUIRE(waitUntil([&] { return sawTarget.load(std::memory_order_acquire); }));
        }
    }

    device.request_stop();
    device.join();
    engine.stop();
    CAPTURE(badSample.load());
    CHECK(skippedBlocks == 0);
    REQUIRE_FALSE(outOfRange.load(std::memory_order_acquire));
}

TEST_CASE_METHOD(Fixture, "Importing new media and aliasing an existing file during playback keeps playback continuous",
                 "[media]")
{
    initObserver();
    writeWave(file.getFile(), 0.125f);
    engine.apply(project);
    engine.prepare();
    auto &host = PlaybackTestAccess::get(engine);
    REQUIRE(waitUntil([&] {
        auto *out = host.engine.getDeviceManager().getDefaultWaveOutDevice();
        return out && out->isEnabled() && host.edit->getCurrentPlaybackContext() != nullptr &&
               host.edit->getCurrentPlaybackContext()->isPlaybackGraphAllocated();
    }));

    auto *initialContext = host.edit->getCurrentPlaybackContext();
    auto *initialWave = host.clips.at(first).wave.get();
    engine.seek(rate);
    engine.play();

    Counts liveCounts;
    std::atomic<bool> measure{false};
    std::atomic<bool> flowing{false};
    std::atomic<int> measuredBlocks{0};
    int skippedBlocks = 0;
    std::atomic<float> minimum{1.0f}, maximum{0.0f};
    std::jthread device([&](std::stop_token token) {
        float left[block], right[block];
        while (!token.stop_requested())
        {
            const bool active = measure.load(std::memory_order_acquire);
            const auto &manager = host.engine.getDeviceManager();
            const auto stream = manager.getCurrentStreamTime();
            activeCounts = active ? &liveCounts : nullptr;
            engine.process(left, right);
            activeCounts = nullptr;
            if (!active && std::abs(left[0] - 0.125f) <= 0.001f && std::abs(right[0] - 0.125f) <= 0.001f)
                flowing.store(true, std::memory_order_release);
            if (active)
            {
                skippedBlocks += manager.getCurrentStreamTime() == stream;
                measuredBlocks.fetch_add(1, std::memory_order_relaxed);
                float lo = minimum.load(std::memory_order_relaxed);
                float hi = maximum.load(std::memory_order_relaxed);
                for (int i = 0; i < block; ++i)
                {
                    lo = std::min({lo, left[i], right[i]});
                    hi = std::max({hi, left[i], right[i]});
                }
                minimum.store(lo, std::memory_order_relaxed);
                maximum.store(hi, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    auto &transport = host.edit->getTransport();
    REQUIRE(waitUntil([&] { return flowing.load(std::memory_order_acquire) && transport.isPlaying(); }));
    const double posBefore = host.edit->getCurrentPlaybackContext()->getPosition().inSeconds();
    measure.store(true, std::memory_order_release);

    // Import an unrelated new media file while playing.
    juce::TemporaryFile extra(".wav");
    writeWave(extra.getFile(), 0.25f);
    project.media.push_back({generateId(), extra.getFile().getFileName().toStdString(), "sha256:extra", length});
    engine.apply(project);
    const int afterNew = measuredBlocks.load(std::memory_order_relaxed);
    REQUIRE(waitUntil([&] { return measuredBlocks.load(std::memory_order_relaxed) >= afterNew + 5; }));

    // Add a second UUID pointing to the same unchanged playing file, then remove that alias.
    const auto alias = generateId();
    project.media.push_back({alias, project.media.front().path, "sha256:alias", length});
    engine.apply(project);
    const int afterAlias = measuredBlocks.load(std::memory_order_relaxed);
    REQUIRE(waitUntil([&] { return measuredBlocks.load(std::memory_order_relaxed) >= afterAlias + 5; }));

    project.media.pop_back();
    engine.apply(project);
    const int afterDrop = measuredBlocks.load(std::memory_order_relaxed);
    REQUIRE(waitUntil([&] { return measuredBlocks.load(std::memory_order_relaxed) >= afterDrop + 5; }));

    const bool stillPlaying = transport.isPlaying();
    auto *finalContext = host.edit->getCurrentPlaybackContext();
    const double posAfter = finalContext ? finalContext->getPosition().inSeconds() : 0.0;
    device.request_stop();
    device.join();
    engine.stop();

    CHECK(stillPlaying);
    CHECK(finalContext == initialContext);
    CHECK(host.clips.at(first).wave.get() == initialWave);
    CHECK(posAfter > posBefore + 0.05);
    CHECK(skippedBlocks == 0);
    CHECK(minimum.load() > 0.1249f);
    CHECK(maximum.load() < 0.1251f);
    CHECK(liveCounts.totalAllocations() == 0);
    CHECK(liveCounts.frees == 0);
}

TEST_CASE_METHOD(Fixture, "Back-to-back apply removing a clip and replacing its file frees the old context", "[media]")
{
    writeWave(file.getFile(), 0.125f);
    const auto time = file.getFile().getLastModificationTime();
    juce::TemporaryFile other(".wav");
    writeWave(other.getFile(), 0.0625f);
    const auto otherId = generateId();
    project.media.push_back({otherId, other.getFile().getFileName().toStdString(), "sha256:b", length});
    project.tracks.push_back({generateId(), "B", {}, {}, {{generateId(), otherId, 0, length}}});

    engine.apply(project);
    engine.prepare();
    auto &host = PlaybackTestAccess::get(engine);
    REQUIRE(waitUntil([&] {
        auto *out = host.engine.getDeviceManager().getDefaultWaveOutDevice();
        return out && out->isEnabled() && host.edit->getCurrentPlaybackContext() != nullptr &&
               host.edit->getCurrentPlaybackContext()->isPlaybackGraphAllocated();
    }));

    engine.seek(rate);
    engine.play();
    float left[block]{}, right[block]{};
    REQUIRE(waitUntil([&] {
        engine.process(left, right);
        return std::abs(left[block - 1] - 0.1875f) <= 0.001f && std::abs(right[block - 1] - 0.1875f) <= 0.001f;
    }));

    bool contextDestroyed = false;
    struct Watch
    {
        bool *flag;
        ~Watch()
        {
            *flag = true;
        }
    };
    auto *ctx = host.edit->getCurrentPlaybackContext();
    REQUIRE(ctx);
    ctx->setInsertOptionalLastStageNodeForDeviceCallback(
        [watch = std::make_shared<Watch>(&contextDestroyed)](te::OutputDevice &, const te::CreateNodeParams &,
                                                             std::unique_ptr<tracktion::graph::Node> in) {
            return in;
        });

    auto replaceA = [&](float level) {
        juce::TemporaryFile old(".wav"), replacement(".wav");
        writeWave(replacement.getFile(), level);
        REQUIRE(replacement.getFile().setLastModificationTime(time));
        REQUIRE(file.getFile().moveFileTo(old.getFile()));
        REQUIRE(replacement.getFile().moveFileTo(file.getFile()));
    };

    SECTION("file stays in media list")
    {
        auto withoutClipA = project;
        withoutClipA.tracks[0].clips.clear();
        // First apply removes clip A; Tracktion's graph rebuild is async so the old graph can still read A.
        engine.apply(withoutClipA);
        REQUIRE_FALSE(contextDestroyed);

        // Immediately replace A without pumping messages: the old context must be freed before touching cache.
        replaceA(0.25f);
        engine.apply(withoutClipA, {media});
        REQUIRE(contextDestroyed);
        REQUIRE(host.edit->getTransport().isPlaying());
        REQUIRE(waitUntil([&] {
            engine.process(left, right);
            return std::abs(left[block - 1] - 0.0625f) <= 0.001f && std::abs(right[block - 1] - 0.0625f) <= 0.001f;
        }));
    }

    SECTION("file leaves media list after clip removal then returns with new content")
    {
        auto withoutClipA = project;
        withoutClipA.tracks[0].clips.clear();
        engine.apply(withoutClipA);
        REQUIRE_FALSE(contextDestroyed);

        auto withoutA = withoutClipA;
        withoutA.media.erase(withoutA.media.begin());
        engine.apply(withoutA);
        REQUIRE(contextDestroyed);

        replaceA(0.25f);
        engine.apply(project);
        REQUIRE(host.edit->getTransport().isPlaying());
        REQUIRE(waitUntil([&] {
            engine.process(left, right);
            return std::abs(left[block - 1] - 0.3125f) <= 0.001f && std::abs(right[block - 1] - 0.3125f) <= 0.001f;
        }));
    }

    SECTION("clip and file leave together then file returns with new content")
    {
        auto withoutA = project;
        withoutA.tracks[0].clips.clear();
        withoutA.media.erase(withoutA.media.begin());
        engine.apply(withoutA);
        REQUIRE(contextDestroyed);

        bool nextContextDestroyed = false;
        auto *nextCtx = host.edit->getCurrentPlaybackContext();
        REQUIRE(nextCtx);
        nextCtx->setInsertOptionalLastStageNodeForDeviceCallback(
            [watch = std::make_shared<Watch>(&nextContextDestroyed)](te::OutputDevice &, const te::CreateNodeParams &,
                                                                     std::unique_ptr<tracktion::graph::Node> in) {
                return in;
            });

        // Importing and removing a file that has not been in a live graph since the last release keeps the context.
        juce::TemporaryFile unused(".wav");
        writeWave(unused.getFile(), 0.5f);
        auto withUnused = withoutA;
        withUnused.media.push_back({generateId(), unused.getFile().getFileName().toStdString(), "sha256:u", length});
        engine.apply(withUnused);
        engine.apply(withoutA);
        CHECK_FALSE(nextContextDestroyed);

        replaceA(0.25f);
        engine.apply(project);
        CHECK_FALSE(nextContextDestroyed);
        REQUIRE(host.edit->getTransport().isPlaying());
        REQUIRE(waitUntil([&] {
            engine.process(left, right);
            return std::abs(left[block - 1] - 0.3125f) <= 0.001f && std::abs(right[block - 1] - 0.3125f) <= 0.001f;
        }));
    }

    engine.stop();
}

TEST_CASE_METHOD(Fixture, "Replacing an active file preserves a pending seek position", "[media]")
{
    writeWave(file.getFile(), 0.125f);
    const auto time = file.getFile().getLastModificationTime();
    engine.apply(project);
    engine.prepare();
    auto &host = PlaybackTestAccess::get(engine);
    REQUIRE(waitUntil([&] {
        auto *out = host.engine.getDeviceManager().getDefaultWaveOutDevice();
        return out && out->isEnabled() && host.edit->getCurrentPlaybackContext() != nullptr &&
               host.edit->getCurrentPlaybackContext()->isPlaybackGraphAllocated();
    }));

    engine.seek(0);
    engine.play();
    float left[block]{}, right[block]{};
    REQUIRE(waitUntil([&] {
        engine.process(left, right);
        return std::abs(left[block - 1] - 0.125f) <= 0.001f;
    }));
    REQUIRE(host.edit->getCurrentPlaybackContext()->getPosition().inSeconds() < 1.0);

    juce::TemporaryFile old(".wav"), replacement(".wav");
    writeWave(replacement.getFile(), 0.25f);
    REQUIRE(replacement.getFile().setLastModificationTime(time));
    REQUIRE(file.getFile().moveFileTo(old.getFile()));
    REQUIRE(replacement.getFile().moveFileTo(file.getFile()));

    // Seek to 4.0 s and immediately replace the active file without processing an audio block in between.
    engine.seek(rate * 4);
    engine.apply(project, {media});

    auto *ctx = host.edit->getCurrentPlaybackContext();
    REQUIRE(ctx);
    CHECK(ctx->getPosition().inSeconds() >= 3.99);
    REQUIRE(host.edit->getTransport().isPlaying());
    REQUIRE(waitUntil([&] {
        engine.process(left, right);
        return std::abs(left[block - 1] - 0.25f) <= 0.001f && std::abs(right[block - 1] - 0.25f) <= 0.001f;
    }));
    CHECK(ctx->getPosition().inSeconds() >= 4.0);
    engine.stop();
}

// Tracktion drops a file that nobody has read for 2 s, and a busy machine can take that long to change the graph
// (#277).
TEST_CASE_METHOD(Fixture, "A replaced file that plays has no silent block after a slow change", "[limiter]")
{
    writeWave(file.getFile(), 0.125f);
    engine.apply(project);
    engine.prepare();
    auto &host = PlaybackTestAccess::get(engine);
    REQUIRE(waitUntil([&] {
        auto *context = host.edit->getCurrentPlaybackContext();
        return context && context->isPlaybackGraphAllocated();
    }));
    engine.seek(rate);
    engine.play();
    float left[block]{}, right[block]{};
    REQUIRE(waitUntil([&] {
        engine.process(left, right);
        return std::abs(left[block - 1] - 0.125f) <= 0.001f;
    }));

    juce::TemporaryFile old(".wav"), replacement(".wav");
    writeWave(replacement.getFile(), 0.25f);
    REQUIRE(file.getFile().moveFileTo(old.getFile()));
    REQUIRE(replacement.getFile().moveFileTo(file.getFile()));

    // Stops the message thread once, after the file was opened again and before the new graph asks for it.
    struct SlowClip : juce::ValueTree::Listener
    {
        int delays = 0;
        void valueTreeChildAdded(juce::ValueTree &, juce::ValueTree &child) override
        {
            // The file is dropped at most 2 s after it has gone 2 s without a read.
            if (child.hasType(te::IDs::AUDIOCLIP) && delays++ == 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(4500));
        }
    } slowClip;
    host.edit->state.addListener(&slowClip);
    engine.apply(project, {media});
    host.edit->state.removeListener(&slowClip);
    REQUIRE(slowClip.delays == 1);

    // One digit for each block: 1 if it has sound. No pause, so that Tracktion has no time to open the file again.
    std::string audible;
    for (int i = 0; i < 12; ++i)
    {
        engine.process(left, right);
        audible += std::ranges::any_of(left, [](float sample) { return std::abs(sample) > 0.1f; }) ? '1' : '0';
    }
    CHECK(audible == "111111111111");
    CHECK(std::abs(left[block - 1] - 0.25f) <= 0.001f);
    engine.stop();
}

TEST_CASE_METHOD(Fixture, "A failed media resolution is recoverable on the next apply", "[media]")
{
    writeWave(file.getFile());
    bool fail = false;
    PlaybackEngine player([&](const auto &path) {
        if (fail)
            throw std::runtime_error("Transient resolver failure");
        return resolve(path);
    });
    player.apply(project);
    REQUIRE(player.mediaStatus(media) == MediaStatus::ready);
    auto next = project;
    next.media.front().hash = "sha256:changed";
    fail = true;
    REQUIRE_THROWS_AS(player.apply(next), std::runtime_error);
    CHECK(player.mediaStatus(media) == MediaStatus::ready);
    fail = false;
    player.apply(next);
    CHECK(player.mediaStatus(media) == MediaStatus::ready);
    checkSamples(player, 0, 512, [](int) { return 0.125f; });
}

TEST_CASE_METHOD(Fixture, "A failed track move is recoverable on the next apply", "[sync]")
{
    writeWave(file.getFile());
    project.tracks.push_back({generateId(), "Other"});
    engine.apply(project);
    auto &impl = PlaybackTestAccess::get(engine);
    // Force Tracktion to reject moveTo by putting the clip in the destination early.
    auto *destination = impl.tracks.at(project.tracks.back().id).get();
    REQUIRE(impl.clips.at(first).wave->moveTo(*destination));
    auto moved = project;
    moved.tempo.bpm = 140.0;
    moved.tempo.timeSignature = {3, 4};
    std::swap(moved.tracks[0].clips, moved.tracks[1].clips);
    REQUIRE_THROWS_AS(engine.apply(moved), std::runtime_error);
    // Re-applying with the same tempo attempted in the failed sync must rebuild tempoSequence too.
    engine.apply(moved);
    REQUIRE(impl.clips.at(first).wave->getTrack() == impl.tracks.at(moved.tracks.back().id).get());
    REQUIRE(impl.edit->tempoSequence.getTempos()[0]->getBpm() == 140.0);
    REQUIRE(impl.edit->tempoSequence.getTimeSig(0)->numerator.get() == 3);
    REQUIRE(impl.edit->tempoSequence.getTimeSig(0)->denominator.get() == 4);
    engine.apply(project);
    REQUIRE(impl.clips.at(first).wave->getTrack() == impl.tracks.at(project.tracks.front().id).get());
    checkSamples(engine, 0, 512, [](int) { return 0.125f; });
}

TEST_CASE_METHOD(Fixture, "Timeline 48h limit accepts the boundary and rejects overflow intact", "[sync]")
{
    writeWave(file.getFile());
    engine.apply(project);
    auto &impl = PlaybackTestAccess::get(engine);
    auto *originalEdit = impl.edit.get();

    // 48 h at 120 BPM = 345600 beats; 345599 beats leaves 0.5 s = 24000 samples at 48 kHz.
    auto atLimit = project;
    atLimit.tracks.front().clips.front().startBeat = 345599.0;
    atLimit.tracks.front().clips.front().lengthSamples = 24000;
    REQUIRE_NOTHROW(engine.apply(atLimit));
    CHECK(impl.edit.get() == originalEdit);

    auto overLimit = atLimit;
    overLimit.tracks.front().clips.front().lengthSamples = 24001;
    REQUIRE_THROWS_AS(engine.apply(overLimit), std::out_of_range);
    CHECK(impl.edit.get() == originalEdit);
    CHECK_FALSE(impl.rebuild);
    CHECK(impl.clips.at(first).model.lengthSamples == 24000);
    checkSamples(engine, 0, 512, [](int) { return 0.0f; });
}

// Without its stretched file, silence is the defined result: the song at its original speed would be out of time and
// end somewhere else.
TEST_CASE_METHOD(Fixture, "A clip at another speed is silent and leaves the rest of the mix alone", "[sync]")
{
    writeWave(file.getFile());
    auto &original = project.tracks.front().clips.front();
    original.lengthSamples = 9600;
    project.tracks.push_back({generateId(), "B", {}, {}, {{second, media, 0.2, 9600}}});
    auto &changed = project.tracks.back().clips.front();
    const auto hear = [&](bool a, bool b) {
        engine.apply(project);
        checkSamples(engine, 0, 16000, [&](int i) {
            return (a && i < 9600 ? 0.125f : 0.f) + (b && i >= 4800 && i < 14400 ? 0.125f : 0.f);
        });
    };
    changed.speed = 1.25;
    hear(true, false);
    changed.speed = 1;
    hear(true, true);
    changed.speed = 0.8;
    hear(true, false);
    original.speed = 1.000000001;
    hear(false, false);
    changed.speed = 1;
    hear(false, true);

    // The timeline has 48 hours, and only half a second is left here: 24000 samples as heard, whatever the speed.
    changed.startBeat = 345599;
    changed.lengthSamples = 30000;
    changed.speed = 1.25;
    CHECK_NOTHROW(engine.apply(project));
    changed.speed = 1.2;
    CHECK_THROWS_AS(engine.apply(project), std::out_of_range);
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

    // 0.015 beat at 60 BPM and 44.1 kHz is exactly 661.5 samples -> 662.
    juce::TemporaryFile wav441(".wav");
    writeWave(wav441.getFile(), 0.125f, 44100);
    ProjectSnapshot snap441;
    snap441.id = generateId();
    snap441.sampleRate = 44100;
    snap441.tempo.bpm = 60.0;
    const auto m441 = generateId();
    const auto c441 = generateId();
    snap441.media.push_back({m441, wav441.getFile().getFileName().toStdString(), "sha256:441", length});
    snap441.tracks.push_back({generateId(), "A", {}, {}, {{c441, m441, 0.015, 1}}});
    engine.apply(snap441);
    checkSamples(engine, 600, 128, [](int i) { return i == 662 ? 0.125f : 0.f; });
    auto &impl = PlaybackTestAccess::get(engine);
    const auto pos = impl.clips.at(c441).wave->getPosition();
    CHECK(std::llround(pos.getStart().inSeconds() * 44100) == 662);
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
    REQUIRE(impl.tracks.size() == snapshot.tracks.size());
    REQUIRE(impl.sources.size() == snapshot.media.size());
    REQUIRE(impl.edit->getMasterVolumePlugin()->getVolumeDb() == 0.0f);
    REQUIRE_FALSE(impl.edit->getUndoManager().canUndo());
    REQUIRE_FALSE(impl.edit->getUndoManager().canRedo());
    auto &sequence = impl.edit->tempoSequence;
    REQUIRE(sequence.getTempos()[0]->getBpm() == snapshot.tempo.bpm);
    REQUIRE(sequence.getTimeSig(0)->numerator.get() == snapshot.tempo.timeSignature.numerator);
    REQUIRE(sequence.getTimeSig(0)->denominator.get() == snapshot.tempo.timeSignature.denominator);
    const auto tracks = te::getAudioTracks(*impl.edit);
    REQUIRE(tracks.size() == snapshot.tracks.size());
    int index = 0;
    std::size_t expectedClips = 0;
    for (const auto &track : snapshot.tracks)
    {
        auto *actual = tracks[index++];
        REQUIRE(impl.tracks.at(track.id).get() == actual);
        REQUIRE(actual->getName().toStdString() == track.name);
        REQUIRE(actual->getClips().size() == track.clips.size());
        expectedClips += track.clips.size();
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
            REQUIRE(wave.getSyncType() == te::Clip::syncAbsolute);
            REQUIRE(wave.getGainDB() == 0.0f);
            REQUIRE_FALSE(wave.getAutoCrossfade());
            REQUIRE(wave.getFadeInType() == te::AudioFadeCurve::linear);
            REQUIRE(wave.getFadeOutType() == te::AudioFadeCurve::linear);
            REQUIRE(wave.getPlaybackFile().getFile() == impl.sources.at(clip.mediaId).file);
            REQUIRE_FALSE(
                impl.engine.getAudioFileManager().proxyGenerator.isProxyBeingGenerated(wave.getPlaybackFile()));
            const auto samples = [&](auto time) { return std::llround(time.inSeconds() * snapshot.sampleRate); };
            const auto pos = wave.getPosition();
            REQUIRE(samples(pos.getStart()) ==
                    std::llround(startSample(clip.startBeat, snapshot.sampleRate, snapshot.tempo.bpm)));
            REQUIRE(samples(pos.getLength()) == clip.lengthSamples);
            REQUIRE(samples(pos.getOffset()) == clip.sourceOffsetSamples);
            const auto fade = effectiveFades(clip, snapshot.sampleRate, snapshot.tempo.bpm);
            REQUIRE(samples(wave.getFadeIn()) == fade.inSamples);
            REQUIRE(samples(wave.getFadeOut()) == fade.outSamples);
        }
    }
    REQUIRE(impl.clips.size() == expectedClips);
}

TEST_CASE_METHOD(Fixture, "Incremental edits and rebuilds agree after command sequences", "[syncSequences]")
{
    constexpr unsigned seed = 240519;
    CAPTURE(seed);
    std::mt19937 rng(seed);
    std::mt19937 levels(seed + 1);
    writeWave(file.getFile(), 0, rate, true);
    CommandBus bus;
    const auto a = generateId(), b = generateId(), x = generateId(), y = generateId();
    const auto fx = generateId(), fx2 = generateId(), tail = generateId(), transition = generateId();
    const auto entry = generateId(), entry2 = generateId();
    std::set<std::string> covered;
    auto apply = [&] {
        const auto snapshot = bus.snapshot();
        engine.apply(snapshot);
        verifyStructure(engine, snapshot);
    };
    auto run = [&](Command cmd) {
        INFO(commandName(cmd));
        covered.emplace(commandName(cmd));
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
    // The clip leaves the edit while it has another speed. It must come back as if nothing had happened.
    REQUIRE(bus.execute(SetClipSpeedCommand{first, 1.25}).ok);
    engine.apply(bus.snapshot());
    run(SetClipSpeedCommand{first, 1});
    compare();
    const auto dry = engine.render(0, 24000);
    run(SetMediaMetadataCommand{media, "Maré", "Nina"});
    run(AddBusCommand{x, "X"});
    run(AddBusCommand{y, "Y"});
    run(RouteBusCommand{x, y});
    run(RouteTrackCommand{a, x});
    run(SetPanCommand{a, 0.3});
    run(SetMuteCommand{a, true});
    run(SetSoloCommand{b, true});
    run(AddEffectCommand{fx, a, "eq3", {}});
    run(AddEffectCommand{fx2, a, "eq3", {}});
    run(SetEffectParamsCommand{a, fx, {{"lowGainDb", 4}}});
    run(ReorderEffectCommand{a, fx, 1});
    run(RemoveEffectCommand{a, fx});
    run(SetTransitionInfoCommand{transition, TransitionType::Crossfade, first, second, 0.2});
    run(AddToQueueCommand{entry, "one.wav"});
    run(AddToQueueCommand{entry2, "two.wav"});
    run(LinkQueueEntryCommand{entry, media, first});
    run(MoveInQueueCommand{entry2});
    run(SetQueueFixedCommand{entry, true});
    run(SetQueueShuffleCommand{true});
    run(SetChosenTransitionCommand{entry, ChosenTransition{TransitionType::BassSwap, 16, entry2}});
    run(RemoveFromQueueCommand{entry2});
    // Stored for the prepared files. The playback does not use them yet (ADR 0016).
    run(SetClipPitchCommand{first, 1});
    run(SetClipStemLevelsCommand{first, {{"vocals", {{0, -120}}}}});
    const auto mixed = engine.render(0, 24000);
    for (int channel = 0; channel < 2; ++channel)
        for (int i = 0; i < 24000; ++i)
            if (!(std::abs(dry[channel][i] - mixed[channel][i]) <= tolerance))
            {
                CAPTURE(channel, i);
                FAIL("Routing, pan, mute, solo, effects, a transition, the queue, the pitch or the stems changed "
                     "playback");
            }
    // The comparisons below cover playback without it again.
    run(RemoveTransitionInfoCommand{transition});
    run(SetVolumeCommand{a, -18});
    const auto quieter = engine.render(0, 24000);
    // Only A is playing at sample 3000. B starts at 4800.
    CHECK(std::abs(quieter[0][3000] - dry[0][3000] * gain(-18)) <= tolerance);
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
        const auto eqOwner = round % 3 == 0 ? Id{"master"} : round % 3 == 1 ? a : b;
        const auto eq = generateId();
        const std::vector<AutomationPoint> bass{{0.1, -double(levels() % 49)}, {0.4, 0}};
        REQUIRE(bus.executeGroup("drag", {MoveClipCommand{first, a, 0.05}, MoveClipCommand{second, b, 0.15},
                                          AddEffectCommand{eq, eqOwner, "eq3", {}},
                                          AddAutomationPointsCommand{eqOwner, eq + ".lowGainDb", bass}})
                    .ok);
        apply();
        compare();
        REQUIRE(bus.undo().ok);
        apply();
        compare();
        REQUIRE(bus.redo().ok);
        apply();
        compare();

        const auto target = round % 2 == 0 ? a : b;
        run(SetVolumeCommand{target, -double(levels() % 20)});
        run(SetVolumeCommand{"master", -double(levels() % 6)});
        for (const auto &channel : {target, Id{"master"}})
        {
            covered.insert(editCurve(
                bus, channel, {wire::Array{0, -double(levels() % 18)}, wire::Array{0.5, -double(levels() % 12)}}));
            apply();
        }
        compare();
        covered.insert(editCurve(bus, target, {}));
        // The curve of the EQ leaves with it.
        run(RemoveEffectCommand{eqOwner, eq});
        compare();
    }
    run(DeleteClipCommand{tail});
    run(RemoveTrackCommand{a});
    run(RemoveBusCommand{x});
    compare();
    CHECK(covered.size() == std::variant_size_v<Command>);
}

TEST_CASE("Closing the engine lets a slow pool thread finish exiting", "[lifetime]")
{
    juce::WaitableEvent started;
    auto fixture = std::make_unique<TransportFixture>();
    auto &pool = PlaybackTestAccess::get(fixture->engine).engine.getBackgroundJobs().getPool();
    pool.addJob([&] {
        // On Windows, killing a thread during TLS cleanup can strand the loader lock (#327).
        struct SlowExit
        {
            ~SlowExit()
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            }
        };
        [[maybe_unused]] thread_local SlowExit slowExit;
        started.signal();
        // Closing on the message thread must cancel a job waiting for that same thread.
        te::callBlockingCatching([] {});
    });
    REQUIRE(started.wait(5000));
    const auto start = std::chrono::steady_clock::now();
    fixture.reset();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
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
            PlaybackEngine engine([&](const std::string &) { return toPath(file.getFile()); });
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

namespace
{
struct OutputFixture : Fixture
{
    TestManager manager;
    std::unique_ptr<AudioOutput> output;
    static constexpr int start = 5 * rate;
    PlaybackEngine::StereoBuffer reference;

    void connect(int channels = 2)
    {
        writeWave(file.getFile(), 0, rate, false, length, 2, 0, false, true);
        engine.apply(project);
        reference = engine.render(start, 4096);
        REQUIRE(manager.getAvailableDeviceTypes().size() == 1);
        manager.type->channels = channels;
        output = std::make_unique<AudioOutput>(engine, manager);
        output->openDefault();
        REQUIRE(manager.device().hz == 48000);
        REQUIRE(manager.device().size == 256);
        if (channels == 4)
        {
            auto setup = manager.getAudioDeviceSetup();
            setup.useDefaultOutputChannels = false;
            setup.outputChannels.setRange(0, 4, true);
            REQUIRE(manager.setAudioDeviceSetup(setup, true).isEmpty());
        }
        REQUIRE(manager.device().active.countNumberOfSetBits() == channels);
        engine.seek(rate);
        engine.play();
        REQUIRE(waitUntil([&] { return manager.device().deliver(block).getMagnitude(0, block) > 0.01f; }));
        engine.seek(start);
        manager.device().deliver(block);
    }

    // Float gain and 24-bit WAV rounding are below 1e-5, much smaller than
    // one sample of phase error at the steepest point of the 125 Hz tone.
    static constexpr float epsilon = 1e-5f;
};

TEST_CASE_METHOD(OutputFixture, "Default output follows callback sizes and cached latency", "[hosted][output]")
{
    connect();
    int offset = block - delay;
    for (int n : {17, 441, 128, 512})
    {
        auto audio = manager.device().deliver(n);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i)
                REQUIRE(std::abs(audio.getSample(ch, i) - reference[ch][offset + i]) < epsilon);
        offset += n;
        REQUIRE(engine.position().sample == start + offset);
    }
    engine.pause();
    CHECK(engine.position().sample == start + offset + delay - 317);
}

TEST_CASE_METHOD(OutputFixture, "Losing output pauses at the heard sample and reopening fades in", "[hosted][output]")
{
    connect();
    manager.device().deliver(512);
    constexpr int heard = block + 512 - 317;
    manager.type->changeTo({});
    REQUIRE(waitUntil(
        [&] { return !manager.getCurrentAudioDevice() && engine.position().state == PlaybackEngine::State::paused; }));
    REQUIRE(engine.position().sample == start + heard);
    manager.type->changeTo("A");
    REQUIRE(waitUntil([&] { return manager.getCurrentAudioDevice() && manager.device().isPlaying(); }));
    REQUIRE(engine.position().state == PlaybackEngine::State::paused);
    REQUIRE(engine.position().sample == start + heard);
    engine.play();
    auto audio = manager.device().deliver(block);
    REQUIRE(engine.position().sample == start + heard + block - delay);
    for (int ch = 0; ch < 2; ++ch)
    {
        REQUIRE(std::abs(audio.getSample(ch, 0)) < epsilon);
        // Allow the resume envelope 50% above the largest natural slope.
        for (int i = 1; i < block; ++i)
            REQUIRE(std::abs(audio.getSample(ch, i) - audio.getSample(ch, i - 1)) <
                    1.5 * std::sin(juce::MathConstants<double>::pi / 384));
        for (int i = 192; i < block - delay; ++i)
            REQUIRE(std::abs(audio.getSample(ch, delay + i) - reference[ch][heard + i]) < epsilon);
    }
}

TEST_CASE_METHOD(OutputFixture, "Play without an output cannot start sound on reconnection", "[hosted][output]")
{
    connect();
    manager.device().deliver(512);
    manager.type->changeTo({});
    REQUIRE(waitUntil(
        [&] { return !manager.getCurrentAudioDevice() && engine.position().state == PlaybackEngine::State::paused; }));
    const auto heard = engine.position().sample;
    engine.play();
    manager.type->changeTo("A");
    REQUIRE(waitUntil([&] { return manager.getCurrentAudioDevice() && manager.device().isPlaying(); }));
    REQUIRE(engine.position().state == PlaybackEngine::State::paused);
    REQUIRE(manager.device().deliver(block).getMagnitude(0, block) == 0.0f);
    REQUIRE(engine.position().sample == heard);
}

TEST_CASE_METHOD(OutputFixture, "Switching to 44.1 kHz preserves audible project time", "[hosted][output]")
{
    connect();
    manager.device().deliver(512);
    constexpr int heard = start + block + 512 - 317;
    manager.type->changeTo("B");
    REQUIRE(waitUntil([&] {
        return manager.getCurrentAudioDevice() && manager.device().hz == 44100 && manager.device().isPlaying() &&
               engine.position().state == PlaybackEngine::State::playing;
    }));
    REQUIRE(engine.position().sample == heard);
    for (int i = 0; i < 10; ++i)
    {
        auto audio = manager.device().deliver(441);
        REQUIRE(audio.getMagnitude(0, 0, 441) > 0.4f);
    }
    // 100 ms on the new device advances 4800 project samples. Allow one
    // sample for rounding the new device latency back to the project clock.
    CHECK(std::abs(engine.position().sample + delay - heard - 4800) <= 1);
    engine.pause();
    // The sinc filter's group delay is already in project (input) samples.
    constexpr auto filterDelay = juce::WindowedSincInterpolator::getBaseLatency();
    CHECK(std::abs(engine.position().sample - heard - 4800 + 91.0 * rate / 44100 + filterDelay) <= 1);
}

TEST_CASE_METHOD(OutputFixture, "Sparse output preserves channel assignments across chunks", "[hosted][output]")
{
    connect(4);
    constexpr int frames = 600;
    std::array<float, frames> data{}, extra{};
    for (int ch = 0; ch < 2; ++ch)
    {
        float *outputs[]{nullptr, nullptr, nullptr, extra.data()};
        outputs[ch] = data.data();
        extra.fill(2);
        manager.device().callback->audioDeviceIOCallbackWithContext(nullptr, 0, outputs, 4, frames, {});
        for (int i = 0; i < frames; ++i)
        {
            REQUIRE(std::abs(data[i] - reference[ch][block - delay + ch * frames + i]) < epsilon);
            REQUIRE(extra[i] == 0);
        }
    }
}

TEST_CASE_METHOD(OutputFixture, "Output folds stereo to mono or clears extra channels", "[hosted][output]")
{
    int channels = 1;
    SECTION("Mono")
    {
    }
    SECTION("Four outputs")
    {
        channels = 4;
    }
    connect(channels);
    auto audio = manager.device().deliver(block);
    REQUIRE(audio.getNumChannels() == channels);
    for (int i = 0; i < block; ++i)
    {
        const float left = reference[0][block - delay + i], right = reference[1][block - delay + i];
        if (channels == 1)
            REQUIRE(std::abs(audio.getSample(0, i) - (left + right) * 0.5f) < epsilon);
        else
        {
            REQUIRE(std::abs(audio.getSample(0, i) - left) < epsilon);
            REQUIRE(std::abs(audio.getSample(1, i) - right) < epsilon);
            REQUIRE(audio.getSample(2, i) == 0);
            REQUIRE(audio.getSample(3, i) == 0);
        }
    }
}
} // namespace
