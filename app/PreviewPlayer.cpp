#include "PreviewPlayer.h"

#include "AudioOutput.h"
#include "Commands.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace deejai
{
namespace
{
constexpr auto kOpenDeviceFailed = "Não foi possível abrir a saída de som para a prévia.";
constexpr auto kDiskFull = "Sem espaço em disco para preparar a prévia.";
constexpr auto kWriteFailed = "Não foi possível gravar o áudio da prévia.";
constexpr auto kStretchFailed = "Não foi possível preparar o áudio da prévia.";
constexpr auto kRenderFailed = "Não foi possível montar o áudio da prévia.";
constexpr int kMaxWaitSilenceMs = 300;
constexpr int kPollTimerMs = 20;

juce::File toJuceFile(const std::filesystem::path &path)
{
    const auto utf8 = path.u8string();
    return juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(utf8.c_str())));
}

std::string stretchErrorMessage(const media::StretchCacheResult &result)
{
    if (result.error && result.error->message.find("space") != std::string::npos)
        return kDiskFull;
    if (result.error && result.error->message.find("disk") != std::string::npos)
        return kDiskFull;
    return kStretchFailed;
}

bool writeStereoWavAtomic(const std::filesystem::path &targetPath, const PlaybackEngine::StereoBuffer &buffer,
                          int sampleRate, std::string &errorOut)
{
    const auto frames = static_cast<int>(buffer[0].size());
    if (frames <= 0 || buffer[1].size() != buffer[0].size() || sampleRate <= 0)
    {
        errorOut = kRenderFailed;
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(targetPath.parent_path(), ec);
    if (ec)
    {
        errorOut = kWriteFailed;
        return false;
    }

    const auto partPath = targetPath.parent_path() / (targetPath.filename().string() + ".part");
    std::filesystem::remove(partPath, ec);

    {
        juce::WavAudioFormat format;
        auto file = toJuceFile(partPath);
        std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
        if (!stream)
        {
            errorOut = kWriteFailed;
            return false;
        }
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate(sampleRate)
                                 .withNumChannels(2)
                                 .withBitsPerSample(24)
                                 .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::integral);
        auto writer = format.createWriterFor(stream, options);
        if (!writer)
        {
            errorOut = kWriteFailed;
            return false;
        }

        const float *ptrs[2]{buffer[0].data(), buffer[1].data()};
        if (!writer->writeFromFloatArrays(ptrs, 2, frames))
        {
            const auto space = std::filesystem::space(targetPath.parent_path(), ec);
            errorOut = (!ec && space.available < static_cast<std::uintmax_t>(frames) * 6) ? kDiskFull : kWriteFailed;
            writer.reset();
            std::filesystem::remove(partPath, ec);
            return false;
        }
        writer->flush();
    }

    std::filesystem::remove(targetPath, ec);
    std::filesystem::rename(partPath, targetPath, ec);
    if (ec)
    {
        errorOut = kWriteFailed;
        std::error_code cleanupEc;
        std::filesystem::remove(partPath, cleanupEc);
        return false;
    }
    return true;
}

std::string lockNameFor(const std::filesystem::path &folder)
{
    return "deejai-preview-" + folder.filename().string();
}
} // namespace

struct PreviewPlayer::Impl
{
    struct CancelFlag
    {
        std::atomic<bool> cancelled{false};
    };

    Options options;
    std::filesystem::path sessionDir;
    std::filesystem::path stretchDir;
    std::unique_ptr<juce::InterProcessLock> sessionLock;
    bool locked = false;

    std::atomic<float> gain{1.0f};
    std::uint64_t generation = 0;
    std::shared_ptr<CancelFlag> activeFlag;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    std::thread worker;

    // Stretched files prepared for the currently open editor (reused when only duration changes).
    std::mutex cacheMutex;
    std::map<std::pair<Id, double>, std::shared_ptr<const media::CachedStretch>> editorStretches;

    // Active playback objects (message thread only).
    std::unique_ptr<juce::AudioDeviceManager> deviceManager;
    std::unique_ptr<PlaybackEngine> playEngine;
    std::unique_ptr<AudioOutput> playOutput;
    std::filesystem::path activeWav;
    std::int64_t activeFrames = 0;
    int activeRate = 48000;
    room::PreviewCallbacks activeCallbacks;
    std::unique_ptr<juce::TimedCallback> timer;
    enum class Phase
    {
        Idle,
        WaitingSalaSilence,
        Playing,
        FadingOut,
    };
    Phase phase = Phase::Idle;
    std::uint32_t waitStartedMs = 0;
    bool pendingEndCallback = false;
    bool shuttingDown = false;

    explicit Impl(Options opts) : options(std::move(opts))
    {
        if (!options.tempRoot.empty())
        {
            sessionDir = options.tempRoot / generateId();
            stretchDir = sessionDir / "stretches";
            std::error_code ec;
            std::filesystem::create_directories(sessionDir, ec);
            sessionLock = std::make_unique<juce::InterProcessLock>(lockNameFor(sessionDir));
            locked = sessionLock->enter(0);
            cleanupStaleTempFolders(options.tempRoot, sessionDir);
        }
    }

    ~Impl()
    {
        shutdown();
    }

    void joinWorker()
    {
        if (worker.joinable())
            worker.join();
    }

    void releaseAudioObjects()
    {
        timer.reset();
        playOutput.reset();
        playEngine.reset();
        deviceManager.reset();
        phase = Phase::Idle;
        pendingEndCallback = false;
        activeCallbacks = {};
        if (!activeWav.empty())
        {
            std::error_code ec;
            std::filesystem::remove(activeWav, ec);
            activeWav.clear();
        }
    }

    void beginFadeOut(bool notifyEnded)
    {
        if (!playOutput || !playEngine)
        {
            const auto onEnded = notifyEnded ? std::move(activeCallbacks.onEnded) : std::function<void()>{};
            releaseAudioObjects();
            if (onEnded)
                onEnded();
            return;
        }
        playEngine->pause();
        if (!playOutput->isOpen())
        {
            const auto onEnded = notifyEnded ? std::move(activeCallbacks.onEnded) : std::function<void()>{};
            releaseAudioObjects();
            if (onEnded)
                onEnded();
            return;
        }
        playOutput->listenForSilence();
        phase = Phase::FadingOut;
        waitStartedMs = juce::Time::getMillisecondCounter();
        pendingEndCallback = notifyEnded;
        startPollTimer();
    }

    void cancelActive(bool notifyEnded = false)
    {
        ++generation;
        if (activeFlag)
            activeFlag->cancelled.store(true);
        activeFlag.reset();
        if (phase == Phase::Playing || phase == Phase::WaitingSalaSilence)
            beginFadeOut(notifyEnded);
        else if (phase == Phase::Idle)
            releaseAudioObjects();
    }

    void clearEditorCache()
    {
        if (activeFlag)
            activeFlag->cancelled.store(true);
        joinWorker();
        {
            std::lock_guard lock(cacheMutex);
            editorStretches.clear();
        }
        if (!stretchDir.empty())
        {
            std::error_code ec;
            std::filesystem::remove_all(stretchDir, ec);
        }
    }

    void shutdown()
    {
        if (shuttingDown)
            return;
        shuttingDown = true;
        *alive = false;
        ++generation;
        if (activeFlag)
            activeFlag->cancelled.store(true);
        activeFlag.reset();
        timer.reset();

        if (playEngine && playOutput && playOutput->isOpen())
        {
            playEngine->pause();
            playOutput->listenForSilence();
            const auto startMs = juce::Time::getMillisecondCounter();
            while (!playOutput->isSilent() && juce::Time::getMillisecondCounter() - startMs < 250)
                juce::Thread::sleep(5);
        }
        releaseAudioObjects();
        joinWorker();
        {
            std::lock_guard lock(cacheMutex);
            editorStretches.clear();
        }
        if (!sessionDir.empty())
        {
            std::error_code ec;
            std::filesystem::remove_all(sessionDir, ec);
        }
        if (locked && sessionLock)
        {
            sessionLock->exit();
            locked = false;
        }
        sessionLock.reset();
    }

    void startPollTimer()
    {
        if (!timer)
            timer = std::make_unique<juce::TimedCallback>([this] { tick(); });
        timer->startTimer(kPollTimerMs);
    }

    void tick()
    {
        if (phase == Phase::WaitingSalaSilence)
        {
            const bool silent = !options.isSalaSilent || options.isSalaSilent();
            const bool timedOut = juce::Time::getMillisecondCounter() - waitStartedMs >= kMaxWaitSilenceMs;
            if (!silent && !timedOut)
                return;
            if (!playEngine)
            {
                releaseAudioObjects();
                return;
            }
            playEngine->play();
            phase = Phase::Playing;
            if (activeCallbacks.onPlaying)
                activeCallbacks.onPlaying();
            return;
        }

        if (phase == Phase::Playing)
        {
            if (!playEngine)
            {
                releaseAudioObjects();
                return;
            }
            const auto pos = playEngine->position();
            if (activeCallbacks.onProgress && activeRate > 0)
            {
                const double elapsed =
                    double(std::clamp<std::int64_t>(pos.sample, 0, activeFrames)) / double(activeRate);
                activeCallbacks.onProgress(elapsed);
            }
            if (pos.state == PlaybackEngine::State::stopped || pos.sample >= activeFrames)
                beginFadeOut(true);
            return;
        }

        if (phase == Phase::FadingOut)
        {
            const bool silent = !playOutput || !playOutput->isOpen() || playOutput->isSilent();
            const bool timedOut = juce::Time::getMillisecondCounter() - waitStartedMs >= kMaxWaitSilenceMs;
            if (!silent && !timedOut)
                return;
            const auto onEnded = pendingEndCallback ? std::move(activeCallbacks.onEnded) : std::function<void()>{};
            releaseAudioObjects();
            if (onEnded)
                onEnded();
        }
    }

    void startPlaybackOnMessageThread(std::uint64_t gen, std::filesystem::path wavPath, std::int64_t frames,
                                      int sampleRate, room::PreviewCallbacks callbacks)
    {
        if (shuttingDown || gen != generation)
        {
            std::error_code ec;
            std::filesystem::remove(wavPath, ec);
            return;
        }

        // Release any previous playback objects before opening the new rendered WAV.
        releaseAudioObjects();

        try
        {
            const Id mediaId = generateId();
            MediaItem item;
            item.id = mediaId;
            const auto utf8Path = wavPath.u8string();
            item.path = std::string(utf8Path.begin(), utf8Path.end());
            item.durationSamples = frames;

            ProjectSnapshot snapshot;
            snapshot.id = generateId();
            snapshot.name = "PreviewAudio";
            snapshot.sampleRate = sampleRate;
            snapshot.tempo = Tempo{120.0};
            snapshot.media.push_back(item);

            Track track;
            track.id = generateId();
            track.name = "Preview";
            Clip clip;
            clip.id = generateId();
            clip.mediaId = mediaId;
            clip.startBeat = 0;
            clip.sourceOffsetSamples = 0;
            clip.lengthSamples = frames;
            track.clips.push_back(clip);
            snapshot.tracks.push_back(std::move(track));

            auto engine = std::make_unique<PlaybackEngine>([wavPath](const std::string &) { return wavPath; }, 256);
            engine->apply(snapshot);

            auto manager =
                options.makeDeviceManager ? options.makeDeviceManager() : std::make_unique<juce::AudioDeviceManager>();
            auto output = std::make_unique<AudioOutput>(*engine, *manager);
            output->setGain(gain.load());
            if (!output->openDefault())
            {
                std::error_code ec;
                std::filesystem::remove(wavPath, ec);
                if (callbacks.onFailed)
                    callbacks.onFailed(kOpenDeviceFailed);
                return;
            }

            playEngine = std::move(engine);
            deviceManager = std::move(manager);
            playOutput = std::move(output);
            activeWav = std::move(wavPath);
            activeFrames = frames;
            activeRate = sampleRate;
            activeCallbacks = std::move(callbacks);

            if (!options.isSalaSilent || options.isSalaSilent())
            {
                playEngine->play();
                phase = Phase::Playing;
                if (activeCallbacks.onPlaying)
                    activeCallbacks.onPlaying();
            }
            else
            {
                phase = Phase::WaitingSalaSilence;
                waitStartedMs = juce::Time::getMillisecondCounter();
            }
            startPollTimer();
        }
        catch (const std::exception &)
        {
            std::error_code ec;
            std::filesystem::remove(wavPath, ec);
            releaseAudioObjects();
            if (callbacks.onFailed)
                callbacks.onFailed(kOpenDeviceFailed);
        }
    }

    room::PreviewHandle start(const room::PreviewRequest &request, room::PreviewCallbacks callbacks)
    {
        cancelActive(false);
        joinWorker();

        if (shuttingDown || sessionDir.empty() || !options.resolvePath)
        {
            if (callbacks.onFailed)
                callbacks.onFailed(kRenderFailed);
            return {};
        }

        const auto gen = ++generation;
        auto flag = std::make_shared<CancelFlag>();
        activeFlag = flag;

        // Snapshot project stretches on the message thread so the worker never reads ProjectStretches directly.
        std::map<std::pair<Id, double>, std::shared_ptr<const media::CachedStretch>> readyStretches;
        for (const auto &needed : request.spec.neededStretches)
        {
            if (options.findProjectStretch)
            {
                if (auto found = options.findProjectStretch(needed.mediaId, needed.speed))
                    readyStretches.emplace(std::pair{needed.mediaId, needed.speed}, std::move(found));
            }
        }

        const auto alivePtr = alive;
        const auto resolve = options.resolvePath;
        const auto outDir = sessionDir;
        const auto outStretchDir = stretchDir;
        auto spec = request.spec;

        worker = std::thread([this, alivePtr, gen, flag, spec = std::move(spec),
                              readyStretches = std::move(readyStretches), resolve, outDir, outStretchDir,
                              callbacks = std::move(callbacks)]() mutable {
            auto postFail = [&](std::string reason) {
                juce::MessageManager::callAsync(
                    [this, alivePtr, gen, reason = std::move(reason), cb = std::move(callbacks)]() mutable {
                        if (!*alivePtr || shuttingDown || gen != generation)
                            return;
                        if (cb.onFailed)
                            cb.onFailed(std::move(reason));
                    });
            };

            // Ensure every non-1x clip speed is available (project cache -> editor temp cache -> prepareStretchedWav).
            for (const auto &needed : spec.neededStretches)
            {
                if (flag->cancelled.load())
                    return;
                const auto key = std::pair{needed.mediaId, needed.speed};
                if (readyStretches.contains(key))
                    continue;
                {
                    std::lock_guard lock(cacheMutex);
                    if (const auto cached = editorStretches.find(key); cached != editorStretches.end())
                    {
                        readyStretches.emplace(key, cached->second);
                        continue;
                    }
                }
                const auto mediaIt = std::ranges::find(spec.snapshot.media, needed.mediaId, &MediaItem::id);
                if (mediaIt == spec.snapshot.media.end())
                {
                    postFail(kStretchFailed);
                    return;
                }
                media::StretchCacheOptions stretchOpts;
                stretchOpts.sourcePath = resolve(mediaIt->path);
                stretchOpts.cacheDirectory = outStretchDir;
                stretchOpts.speedRatio = needed.speed;
                stretchOpts.projectSampleRate = spec.snapshot.sampleRate;
                stretchOpts.isCancelled = [flag] { return flag->cancelled.load(); };
                const auto result = media::prepareStretchedWav(stretchOpts);
                if (flag->cancelled.load())
                    return;
                if (result.status != media::StretchStatus::Ok || !result.file)
                {
                    postFail(stretchErrorMessage(result));
                    return;
                }
                {
                    std::lock_guard lock(cacheMutex);
                    editorStretches.emplace(key, result.file);
                }
                readyStretches.emplace(key, result.file);
            }

            if (flag->cancelled.load())
                return;

            PlaybackEngine::StereoBuffer rendered;
            try
            {
                PlaybackEngine renderer(
                    resolve, 256, [&readyStretches](const Id &mediaId, double speed) -> std::optional<StretchedFile> {
                        const auto found = readyStretches.find({mediaId, speed});
                        if (found == readyStretches.end() || !found->second)
                            return std::nullopt;
                        return StretchedFile{found->second->path, found->second};
                    });
                renderer.apply(spec.snapshot);
                rendered = renderer.render(spec.startSample, static_cast<int>(spec.frames));
            }
            catch (const std::exception &)
            {
                if (!flag->cancelled.load())
                    postFail(kRenderFailed);
                return;
            }

            if (flag->cancelled.load())
                return;

            const auto wavPath = outDir / ("preview-" + std::to_string(gen) + ".wav");
            std::string writeError;
            if (!writeStereoWavAtomic(wavPath, rendered, spec.snapshot.sampleRate, writeError))
            {
                if (!flag->cancelled.load())
                    postFail(std::move(writeError));
                return;
            }

            if (flag->cancelled.load())
            {
                std::error_code ec;
                std::filesystem::remove(wavPath, ec);
                return;
            }

            juce::MessageManager::callAsync([this, alivePtr, gen, wavPath, frames = spec.frames,
                                             rate = spec.snapshot.sampleRate, cb = std::move(callbacks)]() mutable {
                if (!*alivePtr || shuttingDown || gen != generation)
                {
                    std::error_code ec;
                    std::filesystem::remove(wavPath, ec);
                    return;
                }
                startPlaybackOnMessageThread(gen, std::move(wavPath), frames, rate, std::move(cb));
            });
        });

        return room::PreviewHandle{[this, alivePtr, gen] {
            if (!*alivePtr || gen != generation)
                return;
            cancelActive(false);
        }};
    }
};

PreviewPlayer::PreviewPlayer(Options options) : impl_(std::make_unique<Impl>(std::move(options)))
{
}

PreviewPlayer::~PreviewPlayer() = default;

void PreviewPlayer::cleanupStaleTempFolders(const std::filesystem::path &tempRoot,
                                            const std::filesystem::path &keepFolder)
{
    std::error_code ec;
    if (!std::filesystem::exists(tempRoot, ec))
        return;
    for (const auto &entry : std::filesystem::directory_iterator(tempRoot, ec))
    {
        if (!entry.is_directory(ec))
            continue;
        if (!keepFolder.empty() && entry.path() == keepFolder)
            continue;
        juce::InterProcessLock lock(lockNameFor(entry.path()));
        if (!lock.enter(0))
            continue;
        std::filesystem::remove_all(entry.path(), ec);
        lock.exit();
    }
}

void PreviewPlayer::setVolume(double volumeDb, bool muted)
{
    const float target =
        muted ? 0.0f : juce::Decibels::decibelsToGain(static_cast<float>(volumeDb), static_cast<float>(kMinVolumeDb));
    impl_->gain.store(target);
    if (impl_->playOutput)
        impl_->playOutput->setGain(target);
}

room::PreviewHandle PreviewPlayer::start(const room::PreviewRequest &request, room::PreviewCallbacks callbacks)
{
    return impl_->start(request, std::move(callbacks));
}

void PreviewPlayer::clearEditorCache()
{
    impl_->clearEditorCache();
}

void PreviewPlayer::shutdown()
{
    impl_->shutdown();
}
} // namespace deejai
