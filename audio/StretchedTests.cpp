// Clips at another speed. They play a file stretched beforehand, and whoever uses the engine says where it is.
#include "CommandBus.h"
#include "PlaybackFixture.h"
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <fstream>
#include <numbers>
#include <random>
#include <thread>
#include <tracktion_graph/tracktion_graph.h>

namespace
{
using namespace deejai;
using namespace deejai::playback_test;
using Status = std::map<std::pair<Id, double>, MediaStatus>;

// Float gains and sums stay below this. One sample out of place changes a song by about 0.001.
constexpr float tolerance = 0.00001f;
constexpr double level = 0.2;

// Two tones without a common period, so that no two places of a song are alike. Each song has a pitch of its own.
double songAt(int song, double sample)
{
    constexpr double turn = 2 * std::numbers::pi;
    return level * (0.7 * std::sin(turn * sample / (384 + 40 * song)) + 0.3 * std::sin(turn * sample / 1009.3));
}
// The most that a song changes from one sample to the next, in the fastest file of these tests.
const double slope = level * 1.25 * 2 * std::numbers::pi * (0.7 / 384 + 0.3 / 1009.3);

void writeFile(const juce::File &file, std::int64_t frames, const std::function<double(std::int64_t)> &sample,
               int sampleRate = rate)
{
    juce::AudioBuffer<float> audio(2, static_cast<int>(frames));
    for (int i = 0; i < audio.getNumSamples(); ++i)
        for (int ch = 0; ch < 2; ++ch)
            audio.setSample(ch, i, static_cast<float>(sample(i)));
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = juce::WavAudioFormat{}.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}
                    .withSampleRate(sampleRate)
                    .withNumChannels(2)
                    .withBitsPerSample(32)
                    .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
}

// The user of the engine: has the songs and knows which stretched files are ready.
struct Songs
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::File folder =
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("deejai-" + juce::Uuid().toString());
    ProjectSnapshot project;
    std::map<Id, int> songs;
    std::map<std::pair<Id, double>, StretchedFile> ready;
    PlaybackEngine::ResolvePath resolve = [this](const std::string &path) { return toPath(folder.getChildFile(path)); };
    PlaybackEngine::FindStretched find = [this](const Id &media, double speed) -> std::optional<StretchedFile> {
        const auto file = ready.find({media, speed});
        return file == ready.end() ? std::nullopt : std::optional(file->second);
    };
    int files = 0;

    Songs()
    {
        REQUIRE(folder.createDirectory());
        project.id = generateId();
        project.tempo.bpm = 124;
    }
    ~Songs()
    {
        folder.deleteRecursively();
    }

    juce::File newFile()
    {
        return folder.getChildFile(juce::String(++files) + ".wav");
    }
    Id addSong(int seconds)
    {
        const auto id = generateId();
        const int song = songs[id] = static_cast<int>(songs.size());
        const auto file = newFile();
        writeFile(file, seconds * rate, [&](std::int64_t i) { return songAt(song, double(i)); });
        project.media.push_back({id, file.getFileName().toStdString(), "sha256:" + id, seconds * rate});
        return id;
    }
    // What a perfect stretcher would write, which is what makes every sample of the result known.
    juce::File stretch(const Id &media, double speed)
    {
        const auto file = newFile();
        const auto length = std::ranges::find(project.media, media, &MediaItem::id)->durationSamples;
        writeFile(file, std::llround(double(length) / speed),
                  [&](std::int64_t i) { return songAt(songs.at(media), double(i) * speed); });
        ready[{media, speed}] = {toPath(file), nullptr};
        return file;
    }
    Clip &addClip(Clip clip)
    {
        project.tracks.push_back({generateId(), "Track", {}, {}, {std::move(clip)}});
        return project.tracks.back().clips.front();
    }

    // Every sample of a project, worked out from the rules and not from the engine's own code.
    double mix(const ProjectSnapshot &wanted, std::int64_t sample) const
    {
        const double beat = 60.0 * rate / wanted.tempo.bpm;
        double sum = 0;
        for (const auto &track : wanted.tracks)
            for (const auto &clip : track.clips)
            {
                if (clip.speed != 1 && !ready.contains({clip.mediaId, clip.speed}))
                    continue;
                const auto first = std::llround(double(clip.sourceOffsetSamples) / clip.speed);
                const auto length =
                    std::llround(double(clip.sourceOffsetSamples + clip.lengthSamples) / clip.speed) - first;
                const auto at = sample - std::llround(clip.startBeat * beat);
                if (at < 0 || at >= length)
                    continue;
                const double in = std::round(clip.fadeInBeats * beat), out = std::round(clip.fadeOutBeats * beat);
                const double gain = std::min(at < in ? at / in : 1, length - at < out ? (length - at) / out : 1);
                sum += gain * float(songAt(songs.at(clip.mediaId), double(first + at) * clip.speed));
            }
        return sum;
    }
    void checkRender(PlaybackEngine &engine, int first, int frames)
    {
        const auto audio = engine.render(first, frames);
        for (int i = 0; i < frames; ++i)
        {
            const double wanted = mix(project, first + i);
            if (std::abs(audio[0][i] - wanted) > tolerance || std::abs(audio[1][i] - wanted) > tolerance)
            {
                CAPTURE(first + i, wanted, audio[0][i], audio[1][i]);
                FAIL("Unexpected output sample");
            }
        }
    }
    Status status(const PlaybackEngine &engine)
    {
        Status all;
        for (const auto &[media, speed, state] : engine.stretched())
            REQUIRE(all.emplace(std::pair{media, speed}, state).second);
        return all;
    }

    // Leaves the engine playing the whole project, with its next sample at a known place.
    void start(PlaybackEngine &engine, std::int64_t sample)
    {
        engine.apply(project);
        engine.prepare();
        auto &host = PlaybackTestAccess::get(engine);
        REQUIRE(waitUntil([&] {
            auto *context = host.edit->getCurrentPlaybackContext();
            return context && context->isPlaybackGraphAllocated();
        }));
        playFrom(engine, sample);
    }
    void playFrom(PlaybackEngine &engine, std::int64_t sample)
    {
        engine.seek(sample);
        engine.play();
        // Tracktion opens the files in another thread, and until then they are silent.
        REQUIRE(waitUntil([&] {
            float left[block], right[block];
            const auto next = engine.position().sample;
            engine.process(left, right, block, 0);
            for (int i = 0; i < block; ++i)
                if (std::abs(left[i] - mix(project, next + i)) > tolerance)
                    return false;
            return true;
        }));
    }
};

// Plays at the pace of a sound card, in a thread of its own, and keeps all that comes out.
struct SoundCard
{
    PlaybackEngine &engine;
    const std::int64_t first = engine.position().sample;
    std::vector<float> heard;
    std::atomic<int> blocks{0};
    std::jthread thread;

    explicit SoundCard(PlaybackEngine &player) : engine(player)
    {
        heard.reserve(60 * rate);
        thread = std::jthread([this](std::stop_token token) {
            auto next = std::chrono::steady_clock::now();
            while (!token.stop_requested())
            {
                float left[block], right[block];
                engine.process(left, right);
                heard.insert(heard.end(), left, left + block);
                ++blocks;
                next += std::chrono::microseconds(1000000LL * block / rate);
                std::this_thread::sleep_until(next);
            }
        });
    }
    void wait(int count)
    {
        const int target = blocks + count;
        REQUIRE(waitUntil([&] { return blocks >= target; }));
    }
    void stop()
    {
        thread.request_stop();
        thread.join();
    }
    // Follows a sound from a place on and returns the first place where the output is something else, or the end.
    std::size_t follow(std::size_t from, const std::function<double(std::int64_t)> &sound) const
    {
        while (from < heard.size() && std::abs(heard[from] - sound(first + std::int64_t(from))) <= tolerance)
            ++from;
        return from;
    }
};

TEST_CASE_METHOD(Songs, "Songs at other speeds play exactly where the project puts them", "[stretched]")
{
    const auto a = addSong(4), b = addSong(4);
    // Two speeds of one song and the original, all at the same time, trimmed and with fades.
    addClip({generateId(), a, 0.37, 120001, 31200, 0.5, 0.25, 0.963480963});
    addClip({generateId(), a, 1.1, 90007, 12345, 0.125, 1, 1.25});
    addClip({generateId(), a, 0.2, 100000, 777, 0.3, 0.3});
    addClip({generateId(), b, 2.03, 50000, 4801, 0, 0, 1.037218});
    stretch(a, 0.963480963);
    stretch(a, 1.25);
    stretch(b, 1.037218);
    PlaybackEngine engine(resolve, block, find);
    engine.apply(project);
    CHECK(status(engine) == Status{{{a, 0.963480963}, MediaStatus::ready},
                                   {{a, 1.25}, MediaStatus::ready},
                                   {{b, 1.037218}, MediaStatus::ready}});
    checkRender(engine, 0, 3 * rate);
    // A new tempo only moves the clips. Their speeds stay the same.
    project.tempo.bpm = 97.3;
    engine.apply(project);
    checkRender(engine, 0, 3 * rate);
}

TEST_CASE_METHOD(Songs, "The parts of a divided song play what the whole played", "[stretched]")
{
    const auto song = addSong(3);
    const Id whole = addClip({generateId(), song, 0.4, 130001, 4567, 0.5, 0.5, 0.963480963}).id;
    stretch(song, 0.963480963);
    auto opened = CommandBus::fromSnapshot(project);
    REQUIRE(opened.bus);
    PlaybackEngine engine(resolve, block, find);
    engine.apply(opened.bus->snapshot());
    checkRender(engine, 0, 3 * rate);
    const auto before = engine.render(0, 3 * rate);
    auto last = whole;
    // Away from the fades, because a part shorter than its fade has a shorter fade.
    for (int i = 0; i < 9; ++i)
    {
        const auto part = generateId();
        REQUIRE(opened.bus->execute(SplitClipCommand{last, part, 1 + i * 0.4321}).ok);
        engine.apply(opened.bus->snapshot());
        last = part;
    }
    const auto after = engine.render(0, 3 * rate);
    double worst = 0;
    for (int i = 0; i < 3 * rate; ++i)
        worst = std::max(worst, std::abs(double(after[0][i]) - before[0][i]));
    CHECK(worst <= tolerance);
}

TEST_CASE_METHOD(Songs, "Edited step by step, the project plays what its snapshot says", "[stretchedSteps]")
{
    constexpr unsigned seed = 180;
    CAPTURE(seed);
    std::mt19937 rng(seed);
    const std::vector<double> speeds{1, 0.95, 1.05};
    std::vector<Id> media{addSong(2), addSong(2)};
    for (int i = 0; i < 3; ++i)
        addClip({generateId(), media[i % 2], i * 0.3, 20000, 1000 * i});
    PlaybackEngine engine(resolve, block, find);
    for (int step = 0; step < 40; ++step)
    {
        CAPTURE(step);
        auto &clip = project.tracks[rng() % 3].clips.front();
        switch (rng() % 6)
        {
        case 0:
            clip.speed = speeds[rng() % 3];
            break;
        case 1:
            clip.mediaId = media[rng() % 2];
            break;
        case 2:
            clip.startBeat = (rng() % 900) / 1000.0;
            break;
        case 3:
            clip.sourceOffsetSamples = rng() % 20000;
            clip.lengthSamples = 5000 + rng() % 25000;
            break;
        case 4:
            project.tempo.bpm = 100 + (rng() % 500) / 10.0;
            break;
        default:
            // A file becomes ready, or the user no longer has it.
            const std::pair key{media[rng() % 2], speeds[1 + rng() % 2]};
            if (!ready.erase(key))
                stretch(key.first, key.second);
            break;
        }
        engine.apply(project);
        if (step % 4 == 3)
            checkRender(engine, 0, 5 * rate / 4);
    }
}

TEST_CASE_METHOD(Songs, "A bad stretched file silences only its clip and says why", "[stretched]")
{
    const double speed = 1.1;
    std::vector<Id> media;
    for (int i = 0; i < 6; ++i)
    {
        media.push_back(addSong(1));
        // At most four at a time, or the limiter would work.
        addClip({generateId(), media.back(), 0.35 * i, 30000, 100 * i, 0, 0, speed});
    }
    const auto &[good, notReady, absent, damaged, wrongRate, tooShort] =
        std::tie(media[0], media[1], media[2], media[3], media[4], media[5]);
    stretch(good, speed);
    std::map<std::pair<Id, double>, StretchedFile> bad;
    const auto length = std::llround(rate / speed);
    const auto put = [&](const Id &id) {
        const auto file = newFile();
        bad[{id, speed}] = {toPath(file), nullptr};
        return file;
    };
    put(absent);
    REQUIRE(put(damaged).replaceWithText("not audio"));
    writeFile(put(wrongRate), length, [](auto) { return 0.5; }, 44100);
    writeFile(put(tooShort), length - 1, [](auto) { return 0.5; });
    PlaybackEngine engine(resolve, block, [&](const Id &id, double wanted) -> std::optional<StretchedFile> {
        const auto file = bad.find({id, wanted});
        return file == bad.end() ? find(id, wanted) : std::optional(file->second);
    });
    engine.apply(project);
    CHECK(status(engine) == Status{{{good, speed}, MediaStatus::ready},
                                   {{notReady, speed}, MediaStatus::missing},
                                   {{absent, speed}, MediaStatus::missing},
                                   {{damaged, speed}, MediaStatus::unreadable},
                                   {{wrongRate, speed}, MediaStatus::wrongRate},
                                   {{tooShort, speed}, MediaStatus::tooShort}});
    // The original is another file and has its own status.
    for (const auto &id : media)
        CHECK(engine.mediaStatus(id) == MediaStatus::ready);
    checkRender(engine, 0, 3 * rate / 2);

    bad.clear();
    for (const auto &id : media)
        stretch(id, speed);
    engine.apply(project);
    for (const auto &[song, state] : status(engine))
        CHECK(state == MediaStatus::ready);
    CHECK(status(engine).size() == 6);
    checkRender(engine, 0, 3 * rate / 2);

    // Only what some clip uses is reported.
    project.tracks.resize(1);
    engine.apply(project);
    CHECK(status(engine) == Status{{{good, speed}, MediaStatus::ready}});
}

TEST_CASE_METHOD(Songs, "Playback is the same as rendering in blocks of any size", "[stretchedLive]")
{
    const auto song = addSong(3), other = addSong(3);
    addClip({generateId(), song, 0.3, 40000, 5000, 0.2, 0.2, 0.97});
    addClip({generateId(), other, 0.5, 50000, 300, 0, 0, 1.04});
    stretch(song, 0.97);
    stretch(other, 1.04);
    const int size = GENERATE(64, 256, 1024);
    CAPTURE(size);
    PlaybackEngine engine(resolve, size, find);
    start(engine, 40000);
    engine.stop();
    std::vector<float> left(4096), right(4096), heard;
    engine.process(left.data(), right.data(), 4096, 0);
    engine.seek(0);
    engine.play();
    // Sound cards also ask for blocks that change size from one to the next.
    for (int i = 0; heard.size() < std::size_t(rate + delay); ++i)
    {
        const int count = i % 3 == 0 ? size : i % 3 == 1 ? 441 : 17;
        engine.process(left.data(), right.data(), count, 0);
        heard.insert(heard.end(), left.begin(), left.begin() + count);
    }
    engine.stop();
    const auto rendered = engine.render(0, rate);
    double worst = 0, wrong = 0;
    for (int i = 0; i < rate; ++i)
    {
        worst = std::max(worst, std::abs(double(heard[i + delay]) - rendered[0][i]));
        wrong = std::max(wrong, std::abs(double(rendered[0][i]) - mix(project, i)));
    }
    CHECK(worst <= tolerance);
    CHECK(wrong <= tolerance);
}

TEST_CASE_METHOD(Songs, "Moving around a stretched song does not click", "[stretchedLive]")
{
    const auto song = addSong(8);
    addClip({generateId(), song, 1, 7 * rate, rate / 2, 0, 0, 0.97});
    stretch(song, 0.97);
    PlaybackEngine engine(resolve, block, find);
    start(engine, 2 * rate + 77);
    std::vector<float> heard;
    float left[block], right[block];
    const auto play = [&](int blocks) {
        for (int i = 0; i < blocks; ++i)
        {
            engine.process(left, right);
            heard.insert(heard.end(), left, left + block);
        }
    };
    play(3);
    for (const std::int64_t target : {3 * rate + 100, rate + 12345, 5 * rate + 7})
    {
        engine.seek(target);
        play(2);
        // After the 4 ms that the change takes, the song is where the seek asked for.
        const auto next = engine.position().sample;
        play(1);
        REQUIRE(next == target + 2 * block - delay);
        for (int i = 0; i < block; ++i)
            REQUIRE(std::abs(left[i] - mix(project, next + i)) <= tolerance);
    }
    engine.pause();
    play(3);
    CHECK(std::abs(left[block - 1]) <= tolerance);
    engine.play();
    play(3);
    engine.stop();
    play(3);
    engine.seek(4 * rate);
    engine.play();
    play(3);
    // On top of the song's own movement, the old sound leaves and the new one enters in ramps of 192 samples.
    const double limit = slope + 2 * level / 192;
    double worst = 0;
    for (std::size_t i = 1; i < heard.size(); ++i)
        worst = std::max(worst, std::abs(double(heard[i]) - heard[i - 1]));
    CHECK(worst <= limit);
}

TEST_CASE_METHOD(Songs, "A song that becomes ready enters in its place with the mix playing", "[stretchedLive]")
{
    const auto current = addSong(8), next = addSong(8);
    addClip({generateId(), current, 0, 8 * rate, 0, 0, 0, 0.97});
    addClip({generateId(), next, 0.75, 7 * rate, 9000, 0, 0, 1.04});
    stretch(current, 0.97);
    PlaybackEngine engine(resolve, block, find);
    start(engine, rate);
    CHECK(status(engine)[{next, 1.04}] == MediaStatus::missing);
    auto alone = project;
    alone.tracks.pop_back();

    SoundCard card(engine);
    card.wait(20);
    stretch(next, 1.04);
    engine.apply(project);
    CHECK(status(engine)[{next, 1.04}] == MediaStatus::ready);
    card.wait(60);
    card.stop();

    const auto entry = card.follow(0, [&](auto i) { return mix(alone, i); });
    CHECK(entry > 20 * block);
    CHECK(entry < card.heard.size() - 20 * block);
    CHECK(card.follow(entry, [&](auto i) { return mix(project, i); }) == card.heard.size());
}

TEST_CASE_METHOD(Songs, "Changing what comes next leaves every sample of the current song alone", "[stretchedNext]")
{
    // Taking media out of the project was enough to interrupt an original song too.
    const double speed = GENERATE(1.0, 0.97);
    CAPTURE(speed);
    const auto current = addSong(20);
    addClip({generateId(), current, 0, 20 * rate, 0, 0, 0, speed});
    if (speed != 1)
        stretch(current, speed);
    auto next = addSong(2);
    addClip({generateId(), next, 60, 2 * rate, 0, 1, 1, 0.9});
    stretch(next, 0.9);
    // As in a transition, another song sounds together with the current one.
    const auto together = addSong(20), later = addSong(2);
    addClip({generateId(), together, 0.5, 19 * rate, 0, 0, 0, 1.06});
    stretch(together, 1.06);
    addClip({generateId(), later, 90, 2 * rate});
    PlaybackEngine engine(resolve, block, find);
    start(engine, rate / 2);
    const auto wanted = project;

    SoundCard card(engine);
    const auto apply = [&](const std::vector<Id> &replaced = {}) {
        engine.apply(project, replaced);
        card.wait(4);
    };
    const auto nextClip = [&]() -> Clip & { return project.tracks[1].clips.front(); };
    for (int round = 0; round < 3; ++round)
    {
        // Another speed of the same song, and the user drops the file of the old one.
        nextClip().speed = 1.05;
        stretch(next, 1.05);
        ready.erase({next, 0.9});
        apply();
        // Another song in its place. The old one leaves the project, in the same edit or in the next one.
        const auto old = next;
        next = addSong(2);
        stretch(next, 0.9);
        nextClip().mediaId = next;
        nextClip().speed = 0.9;
        if (round == 1)
            apply();
        std::erase_if(project.media, [&](const auto &item) { return item.id == old; });
        ready.erase({old, 1.05});
        apply();
        // A third song, at its own speed, comes and goes with its track and its media.
        const auto before = project;
        const auto extra = addSong(2);
        addClip({generateId(), extra, 80, 2 * rate});
        apply();
        project = before;
        apply();
        // The next one is no longer ready, and then it is.
        ready.erase({next, 0.9});
        apply();
        stretch(next, 0.9);
        apply();
        // The clip leaves and comes back, as in an undo.
        auto removed = project.tracks[1].clips;
        project.tracks[1].clips.clear();
        apply();
        project.tracks[1].clips = removed;
        apply();
        // The file of an original that comes later has another song now, in the same path.
        const auto file = folder.getChildFile(juce::String(project.media[2].path));
        REQUIRE(project.media[2].id == later);
        REQUIRE(file.moveFileTo(newFile()));
        songs[later] = 20 + round;
        writeFile(file, 2 * rate, [&](std::int64_t i) { return songAt(songs[later], double(i)); });
        apply({later});
    }
    card.wait(20);
    card.stop();
    CHECK(card.follow(0, [&](auto i) { return mix(wanted, i); }) == card.heard.size());
    REQUIRE(card.first + std::int64_t(card.heard.size()) < 20 * rate);

    // After all of this, what comes next is still where the project puts it, also in the graph that is playing.
    const auto laterStart = std::llround(90 * 60.0 * rate / project.tempo.bpm);
    playFrom(engine, 30 * rate);
    playFrom(engine, laterStart + rate / 2);
    engine.stop();
    checkRender(engine, 29 * rate, 2 * rate);
    checkRender(engine, int(laterStart) - 100, rate);
}

TEST_CASE_METHOD(Songs, "Changing the speed of the song that is playing leaves no gap", "[stretchedLive]")
{
    const auto song = addSong(8), other = addSong(8);
    addClip({generateId(), song, 0, 8 * rate, 0, 0, 0, 0.97});
    addClip({generateId(), other, 0, 8 * rate, 0, 0, 0, 1.1});
    stretch(song, 0.97);
    stretch(song, 1.04);
    stretch(other, 1.1);
    PlaybackEngine engine(resolve, block, find);
    start(engine, rate);
    const auto before = project;
    SoundCard card(engine);
    card.wait(20);
    project.tracks[0].clips.front().speed = 1.04;
    engine.apply(project);
    card.wait(60);
    card.stop();
    // One sound until some sample and the other from there on. Nothing is missing, and the other song never notices.
    const auto change = card.follow(0, [&](auto i) { return mix(before, i); });
    CHECK(change > 20 * block);
    CHECK(change < card.heard.size() - 20 * block);
    CHECK(card.follow(change, [&](auto i) { return mix(project, i); }) == card.heard.size());
}

// Stops the message thread once, when a clip is made again, for longer than Tracktion keeps a file that nobody reads.
struct SlowClip : juce::ValueTree::Listener
{
    // The file is dropped at most 2 s after it has gone 2 s without a read.
    static constexpr std::chrono::milliseconds delay{4500};
    juce::ValueTree state;
    int delays = 0;
    explicit SlowClip(PlaybackEngine &engine) : state(PlaybackTestAccess::get(engine).edit->state)
    {
        state.addListener(this);
    }
    ~SlowClip() override
    {
        state.removeListener(this);
    }
    void valueTreeChildAdded(juce::ValueTree &, juce::ValueTree &child) override
    {
        if (child.hasType(tracktion::IDs::AUDIOCLIP) && delays++ == 0)
            std::this_thread::sleep_for(delay);
    }
};

// Replacing one song takes the graph down, and with it the readers of the others (#308).
TEST_CASE_METHOD(Songs, "A slow replacement of one song leaves no silent block in the other", "[slowGraph]")
{
    const double speed = GENERATE(1.0, 0.97);
    CAPTURE(speed);
    const auto replaced = addSong(8), other = addSong(8);
    addClip({generateId(), replaced, 0, 8 * rate});
    addClip({generateId(), other, 0, 8 * rate, 0, 0, 0, speed});
    if (speed != 1)
        stretch(other, speed);
    PlaybackEngine engine(resolve, block, find);
    start(engine, rate);

    const auto file = folder.getChildFile(project.media[0].path);
    REQUIRE(file.moveFileTo(newFile()));
    songs.at(replaced) = 2;
    writeFile(file, 8 * rate, [](std::int64_t i) { return songAt(2, double(i)); });
    {
        SlowClip slow(engine);
        engine.apply(project, {replaced});
        REQUIRE(slow.delays == 1);
    }

    // One digit for each block: 1 if it ends with both songs. No pause, so that Tracktion has no time to open a file.
    std::string whole;
    for (int i = 0; i < 12; ++i)
    {
        float left[block], right[block];
        const auto next = engine.position().sample;
        engine.process(left, right);
        whole += std::abs(left[block - 1] - mix(project, next + block - 1)) <= tolerance ? '1' : '0';
    }
    // The sound is still fading in at the end of the first block.
    CHECK(whole.substr(1) == "11111111111");
}

// Here the old graph plays on, and the next one is only built after apply() returns.
TEST_CASE_METHOD(Songs, "A slow change of speed leaves no gap", "[slowGraph]")
{
    const bool insideApply = GENERATE(true, false);
    CAPTURE(insideApply);
    const auto song = addSong(14);
    addClip({generateId(), song, 0, 14 * rate, 0, 0, 0, 0.97});
    stretch(song, 0.97);
    stretch(song, 1.04);
    PlaybackEngine engine(resolve, block, find);
    start(engine, rate);
    const auto before = project;
    SoundCard card(engine);
    card.wait(20);
    project.tracks[0].clips.front().speed = 1.04;
    if (insideApply)
    {
        SlowClip slow(engine);
        engine.apply(project);
        REQUIRE(slow.delays == 1);
    }
    else
    {
        engine.apply(project);
        std::this_thread::sleep_for(SlowClip::delay);
    }
    card.wait(60);
    card.stop();
    const auto change = card.follow(0, [&](auto i) { return mix(before, i); });
    CHECK(change > 20 * block);
    CHECK(change < card.heard.size() - 20 * block);
    CHECK(card.follow(change, [&](auto i) { return mix(project, i); }) == card.heard.size());
}

// Asks the system, and not the engine, whether this process has a file open.
bool isOpen(const juce::File &file)
{
#if JUCE_WINDOWS
    // Refused while there is another handle.
    return juce::MemoryMappedFile(file, juce::MemoryMappedFile::readOnly, true).getData() == nullptr;
#else
    std::ifstream maps("/proc/self/maps");
    const std::string all{std::istreambuf_iterator<char>(maps), {}};
    return all.find(file.getFullPathName().toStdString()) != std::string::npos;
#endif
}

// Returning from a stretched speed to 1.0 after Tracktion closed the original file (#315).
TEST_CASE_METHOD(Songs, "Returning from stretched speed to 1.0 leaves no gap", "[stretchedLive]")
{
    const bool insideApply = GENERATE(true, false);
    CAPTURE(insideApply);
    const auto song = addSong(16);
    const auto original = folder.getChildFile(project.media[0].path);
    addClip({generateId(), song, 0, 16 * rate, 0, 0, 0, 0.97});
    stretch(song, 0.97);
    PlaybackEngine engine(resolve, block, find);
    start(engine, rate);
    const auto before = project;
    // Let Tracktion's AudioFileCache close the unused original file before switching back to 1.0.
    auto &cache = PlaybackTestAccess::get(engine).engine.getAudioFileManager().cache;
    const tracktion::AudioFile originalAudio(PlaybackTestAccess::get(engine).engine, original);
    REQUIRE(waitUntil([&] { return !cache.hasMappedReader(originalAudio, 0) && !isOpen(original); }, 10000));

    SoundCard card(engine);
    card.wait(20);
    project.tracks[0].clips.front().speed = 1.0;
    if (insideApply)
    {
        SlowClip slow(engine);
        engine.apply(project);
        REQUIRE(slow.delays == 1);
    }
    else
    {
        engine.apply(project);
        std::this_thread::sleep_for(SlowClip::delay);
    }
    card.wait(60);
    card.stop();
    const auto change = card.follow(0, [&](auto i) { return mix(before, i); });
    CHECK(change > 20 * block);
    CHECK(change < card.heard.size() - 20 * block);
    CHECK(card.follow(change, [&](auto i) { return mix(project, i); }) == card.heard.size());
}

// Stands for the pin of the cache, which can only delete a file that nobody uses.
struct PinnedSongs : Songs
{
    struct Use
    {
        bool released = false, wasOpen = false, onMessageThread = false;
    };
    std::map<double, std::shared_ptr<Use>> uses;

    void pin(const Id &media, double speed)
    {
        const auto file = stretch(media, speed);
        const auto use = uses[speed] = std::make_shared<Use>();
        ready[{media, speed}].inUse = std::shared_ptr<const void>(use.get(), [use, file](const void *) {
            *use = {true, isOpen(file), juce::MessageManager::existsAndIsCurrentThread()};
        });
    }
    // From here on only the engine knows what it uses.
    void letGo()
    {
        for (auto &[song, file] : ready)
            file.inUse.reset();
    }
    bool released(double speed) const
    {
        return uses.at(speed)->released;
    }
    void checkReleases() const
    {
        for (const auto &[speed, use] : uses)
        {
            CAPTURE(speed);
            CHECK(use->released);
            CHECK_FALSE(use->wasOpen);
            CHECK(use->onMessageThread);
        }
    }
};

TEST_CASE_METHOD(PinnedSongs, "The engine says that it uses a file until it has closed it", "[stretchedFiles]")
{
    const auto current = addSong(30), next = addSong(2);
    addClip({generateId(), current, 0, 30 * rate, 0, 0, 0, 0.97});
    addClip({generateId(), next, 60, 2 * rate, 0, 0, 0, 0.8});
    pin(current, 0.97);
    const auto playing = folder.getChildFile(juce::String(files) + ".wav");
    pin(next, 0.8);
    auto engine = std::make_unique<PlaybackEngine>(resolve, block, find);
    start(*engine, rate / 2);
    REQUIRE(isOpen(playing));
    const auto wanted = project;
    auto &clip = project.tracks[1].clips.front();

    SoundCard card(*engine);
    for (const double speed : {0.85, 0.9, 1.1})
    {
        pin(next, speed);
        clip.speed = speed;
        engine->apply(project);
        card.wait(4);
    }
    // Back to one that the engine may still have, as in an undo.
    clip.speed = 0.9;
    engine->apply(project);
    letGo();
    // With the sound playing and without another edit.
    CHECK(waitUntil([&] { return released(0.8) && released(0.85) && released(1.1); }, 15000));
    CHECK_FALSE(released(0.97));
    CHECK_FALSE(released(0.9));
    card.stop();
    CHECK(card.follow(0, [&](auto i) { return mix(wanted, i); }) == card.heard.size());

    // The rest goes with the engine.
    engine.reset();
    checkReleases();
}

TEST_CASE_METHOD(PinnedSongs, "A song that starts while the engine takes it out sounds whole until it goes",
                 "[stretchedFiles]")
{
    const double speed = GENERATE(1.0, 0.9);
    CAPTURE(speed);
    const auto current = addSong(8), next = addSong(4);
    addClip({generateId(), current, 0, 8 * rate, 0, 0, 0, 0.97});
    pin(current, 0.97);
    if (speed != 1)
        pin(next, speed);
    PlaybackEngine engine(resolve, block, find);
    start(engine, rate);
    const double beat = 60.0 * rate / project.tempo.bpm;
    const double startBeat = double(engine.position().sample + rate) / beat;
    addClip({generateId(), next, startBeat, 3 * rate, 0, 0, 0, speed});
    engine.apply(project);
    pump(200);
    const auto before = project;
    letGo();

    SoundCard card(engine);
    // Holds the change in the middle until the song is playing, as a project with many tracks would.
    struct Hold : juce::ValueTree::Listener
    {
        std::function<bool()> started;
        void valueTreeChildRemoved(juce::ValueTree &, juce::ValueTree &, int) override
        {
            while (!started())
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } hold;
    const auto songStart = std::llround(startBeat * beat) - card.first;
    hold.started = [&] { return card.blocks * block > songStart + 20 * block; };
    auto &state = PlaybackTestAccess::get(engine).edit->state;
    state.addListener(&hold);
    project.tracks.pop_back();
    project.media.pop_back();
    engine.apply(project);
    state.removeListener(&hold);
    card.wait(60);
    card.stop();
    const auto change = card.follow(0, [&](auto i) { return mix(before, i); });
    CHECK(std::int64_t(change) > songStart + 20 * block);
    CHECK(card.follow(change, [&](auto i) { return mix(project, i); }) == card.heard.size());
    if (speed != 1)
    {
        REQUIRE(waitUntil([&] { return released(speed); }, 15000));
        CHECK_FALSE(uses.at(speed)->wasOpen);
    }
}

TEST_CASE_METHOD(Songs, "No graph reads a file that changes just before its song starts", "[stretchedFiles]")
{
    // The new graph can take 0.8 s in a large project, and the song would start in the old one.
    const auto [seconds, interrupts] = GENERATE(std::pair{1, true}, std::pair{8, false});
    CAPTURE(seconds);
    const auto current = addSong(12), next = addSong(2);
    addClip({generateId(), current, 0, 12 * rate});
    addClip({generateId(), next, 0, 2 * rate});
    PlaybackEngine engine(resolve, block, find);
    start(engine, 3 * rate);
    auto &edit = *PlaybackTestAccess::get(engine).edit;
    project.tracks[1].clips.front().startBeat =
        (double(engine.position().sample) / rate + seconds) * project.tempo.bpm / 60;
    engine.apply(project);
    pump(700);
    struct Watch : juce::ValueTree::Listener
    {
        tracktion::Edit &edit;
        std::optional<bool> hadGraph;
        explicit Watch(tracktion::Edit &e) : edit(e)
        {
            edit.state.addListener(this);
        }
        ~Watch() override
        {
            edit.state.removeListener(this);
        }
        // The clip is made again for the new content.
        void valueTreeChildRemoved(juce::ValueTree &, juce::ValueTree &, int) override
        {
            hadGraph = edit.getTransport().isPlayContextActive();
        }
    } watch(edit);
    engine.apply(project, {next});
    REQUIRE(watch.hadGraph);
    CHECK(*watch.hadGraph == !interrupts);
    CHECK(engine.position().state == PlaybackEngine::State::playing);
}

TEST_CASE_METHOD(PinnedSongs, "The engine rebuilds the graph by itself only when it has a file to close",
                 "[stretchedRest]")
{
    const auto current = addSong(4), next = addSong(2);
    addClip({generateId(), current, 0, 4 * rate, 0, 0, 0, 0.97});
    addClip({generateId(), next, 20, 2 * rate, 0, 0, 0, 0.8});
    pin(current, 0.97);
    pin(next, 0.8);
    auto engine = std::make_unique<PlaybackEngine>(resolve, block, find);
    start(*engine, rate / 2);
    int graphs = 0;
    PlaybackTestAccess::get(*engine).edit->getCurrentPlaybackContext()->setInsertOptionalLastStageNodeForDeviceCallback(
        [&](auto &, const auto &, auto node) {
            ++graphs;
            return node;
        });
    auto &clip = project.tracks[1].clips.front();
    const auto swap = [&](double speed) {
        pin(next, speed);
        clip.speed = speed;
        engine->apply(project);
        letGo();
    };

    // Every file is still in use.
    SoundCard card(*engine);
    clip.startBeat = 21;
    engine->apply(project);
    REQUIRE(waitUntil([&] { return graphs > 0; }));
    pump(200);
    const int edited = graphs;
    pump(1300);
    CHECK(graphs == edited);
    // One graph for the edit and another to close the file. That one only leaves with the sound output running.
    swap(0.85);
    REQUIRE(waitUntil([&] { return released(0.8); }, 15000));
    const int closed = graphs;
    CHECK(closed >= edited + 2);
    pump(1300);
    CHECK(graphs == closed);

    // With a file waiting to be closed: a render, a preparation, another rate, another project and the end.
    card.stop();
    engine->stop();
    swap(0.9);
    checkRender(*engine, 9 * rate, 2 * rate);
    CHECK_FALSE(released(0.85));
    swap(1.1);
    start(*engine, rate / 2);
    engine->stop();
    swap(1.15);
    project.sampleRate = 44100;
    engine->apply(project);
    for (const auto &[song, state] : status(*engine))
        CHECK(state == MediaStatus::wrongRate);
    project.sampleRate = rate;
    swap(1.2);
    auto other = project;
    other.id = generateId();
    other.tracks.pop_back();
    engine->apply(other);
    REQUIRE(waitUntil([&] { return std::ranges::count_if(uses, [](auto &use) { return use.second->released; }) == 6; },
                      15000));
    CHECK_FALSE(released(0.97));
    checkRender(*engine, 0, rate);
    other.tracks.clear();
    engine->apply(other);
    engine.reset();
    checkReleases();
    pump(1000);
}

// Opens the files of an engine as a slow disk would, or does something else in place of opening them.
struct SlowFormat final : juce::WavAudioFormat
{
    std::function<bool(const juce::File &)> beforeOpening;
    explicit SlowFormat(std::function<bool(const juce::File &)> action) : beforeOpening(std::move(action))
    {
    }
    using WavAudioFormat::createMemoryMappedReader;
    juce::MemoryMappedAudioFormatReader *createMemoryMappedReader(const juce::File &file) override
    {
        return beforeOpening(file) ? WavAudioFormat::createMemoryMappedReader(file) : nullptr;
    }
    // Before the first file, because Tracktion remembers the format of each one.
    static void install(PlaybackEngine &engine, std::function<bool(const juce::File &)> action)
    {
        auto &formats = PlaybackTestAccess::get(engine).engine.getAudioFileFormatManager().readFormatManager;
        formats.clearFormats();
        formats.registerFormat(new SlowFormat(std::move(action)), true);
    }
};

// Files deleted by another program while the engine still counts on them (#329).
struct GoneSongs : Songs
{
    static auto &cacheOf(PlaybackEngine &engine)
    {
        return PlaybackTestAccess::get(engine).engine.getAudioFileManager().cache;
    }
    static void waitUntilClosed(PlaybackEngine &engine, const juce::File &file)
    {
        const tracktion::AudioFile audio(PlaybackTestAccess::get(engine).engine, file);
        REQUIRE(waitUntil([&] { return !cacheOf(engine).hasMappedReader(audio, 0) && !isOpen(file); }, 20000));
    }
    // Tracktion records every read that gave up waiting for a file. Looking at that record, and not at a clock, tells
    // that the edit did not wait even on a busy machine.
    void editWithoutWaiting(PlaybackEngine &engine)
    {
        cacheOf(engine).hasCacheMissed(true);
        const auto before = std::chrono::steady_clock::now();
        engine.apply(project);
        const auto took =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before);
        CAPTURE(took.count());
        CHECK_FALSE(cacheOf(engine).hasCacheMissed(true));
    }
};

TEST_CASE_METHOD(GoneSongs, "An original deleted after it was closed does not hold an edit", "[goneOriginal]")
{
    const bool playing = GENERATE(false, true);
    CAPTURE(playing);
    const auto song = addSong(8), other = addSong(8);
    const auto original = folder.getChildFile(project.media[0].path), away = newFile();
    addClip({generateId(), song, 0, 7 * rate, 0, 0, 0, 0.97});
    addClip({generateId(), other, 0, 7 * rate});
    stretch(song, 0.97);
    PlaybackEngine engine(resolve, block, find);
    if (playing)
        start(engine, rate);
    else
        engine.apply(project);
    waitUntilClosed(engine, original);
    REQUIRE(original.copyFileTo(away));
    REQUIRE(original.deleteFile());

    project.tracks[0].clips.front().speed = 1;
    editWithoutWaiting(engine);
    CHECK(engine.mediaStatus(song) == MediaStatus::missing);
    CHECK(engine.mediaStatus(other) == MediaStatus::ready);
    project.tracks[0].clips.front().startBeat = 0.5;
    editWithoutWaiting(engine);
    CHECK(engine.mediaStatus(song) == MediaStatus::missing);
    engine.stop();
    // Only the song without a file is silent.
    const auto whole = project;
    project.tracks.erase(project.tracks.begin());
    checkRender(engine, 0, rate);
    project = whole;

    REQUIRE(away.moveFileTo(original));
    project.tracks[0].clips.front().startBeat = 0.25;
    editWithoutWaiting(engine);
    CHECK(engine.mediaStatus(song) == MediaStatus::ready);
    checkRender(engine, 0, rate);
}

// A stretched file is only counted on while a clip has it, and the graph of that clip keeps it open. So this takes the
// graph down, as Tracktion does by itself in some changes, for long enough to close the file.
TEST_CASE_METHOD(GoneSongs, "A stretched file deleted after it was closed does not hold an edit", "[goneFile]")
{
    const auto song = addSong(2), other = addSong(2);
    addClip({generateId(), song, 0, rate, 0, 0, 0, 0.97});
    addClip({generateId(), other, 0, rate, 0, 0, 0, 1.04});
    const auto file = stretch(song, 0.97), away = newFile();
    stretch(other, 1.04);
    PlaybackEngine engine(resolve, block, find);
    engine.apply(project);
    // After the engine let go of its own readers.
    pump(1000);
    PlaybackTestAccess::get(engine).edit->getTransport().freePlaybackContext();
    waitUntilClosed(engine, file);
    REQUIRE(file.copyFileTo(away));
    REQUIRE(file.deleteFile());

    for (const double beat : {0.5, 0.75})
    {
        project.tracks[0].clips.front().startBeat = beat;
        editWithoutWaiting(engine);
        CHECK(status(engine) == Status{{{song, 0.97}, MediaStatus::missing}, {{other, 1.04}, MediaStatus::ready}});
    }
    CHECK(engine.mediaStatus(song) == MediaStatus::ready);
    const auto whole = project;
    project.tracks.erase(project.tracks.begin());
    checkRender(engine, 0, rate);
    project = whole;

    REQUIRE(away.moveFileTo(file));
    project.tracks[0].clips.front().startBeat = 0.25;
    editWithoutWaiting(engine);
    CHECK(status(engine)[{song, 0.97}] == MediaStatus::ready);
    checkRender(engine, 0, rate);
}

TEST_CASE_METHOD(GoneSongs, "A file that is slow to open is waited for, not refused", "[goneFile]")
{
    const auto song = addSong(2);
    addClip({generateId(), song, 0, rate, 0, 0, 0, 0.97});
    stretch(song, 0.97);
    const auto original = folder.getChildFile(project.media[0].path);
    std::atomic<int> opened = 0;
    PlaybackEngine engine(resolve, block, find);
    SlowFormat::install(engine, [&](const juce::File &) {
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        ++opened;
        return true;
    });
    engine.apply(project);
    waitUntilClosed(engine, original);
    opened = 0;
    project.tracks[0].clips.front().speed = 1;
    engine.apply(project);
    // Open when apply() returns, so that the graph never finds it closed.
    CHECK(opened > 0);
    const tracktion::AudioFile audio(PlaybackTestAccess::get(engine).engine, original);
    CHECK(cacheOf(engine).hasMappedReader(audio, 0));
    CHECK(engine.mediaStatus(song) == MediaStatus::ready);
    checkRender(engine, 0, rate);
}

TEST_CASE_METHOD(GoneSongs, "A file deleted while the engine opens it ends the wait", "[goneFile]")
{
    const auto song = addSong(2);
    addClip({generateId(), song, 0, rate, 0, 0, 0, 0.97});
    stretch(song, 0.97);
    const auto original = folder.getChildFile(project.media[0].path);
    std::atomic<bool> deleting = false;
    PlaybackEngine engine(resolve, block, find);
    SlowFormat::install(engine, [&](const juce::File &file) { return !(deleting && file.deleteFile()); });
    engine.apply(project);
    waitUntilClosed(engine, original);
    deleting = true;
    project.tracks[0].clips.front().speed = 1;
    const auto before = std::chrono::steady_clock::now();
    engine.apply(project);
    // Here a short wait is right, so only the clock tells. Giving up on a file takes 5 s, and the rest of this
    // edit takes milliseconds, which leaves 4 s for a busy machine.
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(4));
    CHECK_FALSE(original.exists());
    CHECK(engine.mediaStatus(song) == MediaStatus::missing);
}
} // namespace
