#include "CueOutput.h"
#include "AudioHandoff.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <utility>

namespace deejai
{
namespace
{
constexpr double kMaxSliceSeconds = 120.0;
constexpr std::uint64_t kMaxMirrorLagFrames = 4096;
constexpr std::uint64_t kTargetMirrorLagFrames = 1024;

struct PreloadedSlice
{
    std::uint64_t generation = 0;
    juce::AudioBuffer<float> audio;
    double sampleRate = 48000.0;
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    int numFrames = 0;
};

juce::File toJuceFile(const std::filesystem::path &path)
{
    if (path.empty())
        return {};
    const auto utf8 = path.u8string();
    return juce::File(
        juce::String::fromUTF8(reinterpret_cast<const char *>(utf8.c_str()), static_cast<int>(utf8.size())));
}
} // namespace

struct CueOutput::Impl final : juce::AudioIODeviceCallback, juce::Timer
{
    static_assert(std::atomic<bool>::is_always_lock_free);
    static_assert(std::atomic<float>::is_always_lock_free);
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<CueIdleMode>::is_always_lock_free);

    std::unique_ptr<juce::AudioDeviceManager> manager;
    AudioMirrorTap *mirrorTap = nullptr;
    juce::AudioFormatManager formats;
    juce::ThreadPool loader{juce::ThreadPoolOptions{}.withThreadName("Cue loader").withNumberOfThreads(1)};
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    // Lock-free handoff of decoded preview slices from message thread to audio thread.
    // Retired buffers are freed only on the message thread (never on the audio thread).
    AudioHandoff<PreloadedSlice> clipHandoff{PreloadedSlice{}};

    // Message-thread state.
    juce::String configuredDevice;
    bool attached = false;
    bool usingTemporaryDefault = false;
    bool playingMeta = false;
    std::string songIdMeta;
    std::string kindMeta;
    std::string labelMeta;
    double startSecondsMeta = 0.0;
    double endSecondsMeta = 0.0;
    std::uint64_t currentGeneration = 0;
    std::atomic<std::uint64_t> loadRequestId{0};

    // Atomics shared with audio thread.
    std::atomic<bool> ready{false};
    std::atomic<bool> temporaryDefault{false};
    std::atomic<CueIdleMode> idleMode{CueIdleMode::Mirror};
    std::atomic<float> wantedGain{1.0f};
    std::atomic<std::uint64_t> activeGeneration{0};
    std::atomic<std::uint64_t> finishedGeneration{0};
    std::atomic<double> positionSeconds{0.0};

    // Audio-thread-only state (initialized on message thread while device is stopped).
    double deviceRate = 48000.0;
    float gain = 1.0f, targetGain = 1.0f, gainStep = 0.0f;
    int rampFrames = 1, rampLeft = 0;
    bool firstCallback = true;

    std::uint64_t playingGeneration = 0;
    double sliceReadPos = 0.0;
    bool sliceActive = false;
    bool stoppingFade = false;
    int fadeOutTotal = 1;
    int fadeOutLeft = 0;

    bool mirrorNeedsFlush = true;
    bool mirrorHavePair = false;
    float mirrorCurrL = 0.0f, mirrorCurrR = 0.0f;
    float mirrorNextL = 0.0f, mirrorNextR = 0.0f;
    double mirrorPhase = 0.0;

    static constexpr int chunk = 512;
    float scratch[2][chunk]{};

    Impl(std::unique_ptr<juce::AudioDeviceManager> deviceManager, AudioMirrorTap *tap)
        : manager(std::move(deviceManager)), mirrorTap(tap)
    {
        formats.registerBasicFormats();
    }

    ~Impl() override
    {
        alive.reset();
        stopTimer();
        loadRequestId.fetch_add(1, std::memory_order_acq_rel);
        loader.removeAllJobs(true, 5000);
        closeDevice();
        if (mirrorTap != nullptr)
            mirrorTap->setEnabled(false);
        clipHandoff.collect();
    }

    void updateMirrorTapEnabled() const noexcept
    {
        if (mirrorTap == nullptr)
            return;
        const bool shouldMirror = attached && !usingTemporaryDefault && !playingMeta &&
                                  idleMode.load(std::memory_order_relaxed) == CueIdleMode::Mirror;
        mirrorTap->setEnabled(shouldMirror);
    }

    bool usable() const
    {
        auto *device = manager->getCurrentAudioDevice();
        return device != nullptr && device->isOpen() && device->getCurrentSampleRate() > 0.0;
    }

    bool openNamedDevice(const juce::String &name)
    {
        juce::AudioDeviceManager::AudioDeviceSetup preferred;
        preferred.outputDeviceName = name;
        preferred.sampleRate = 48000;
        preferred.bufferSize = 256;
        auto error = manager->initialise(0, 2, nullptr, false, name, &preferred);
        if (error.isEmpty() && usable() && manager->getCurrentAudioDevice()->getName() == name)
            return true;

        juce::AudioDeviceManager::AudioDeviceSetup nativeSetup;
        nativeSetup.outputDeviceName = name;
        error = manager->initialise(0, 2, nullptr, false, name, &nativeSetup);
        return error.isEmpty() && usable() && manager->getCurrentAudioDevice()->getName() == name;
    }

    bool openDefaultDevice()
    {
        juce::AudioDeviceManager::AudioDeviceSetup preferred;
        preferred.sampleRate = 48000;
        preferred.bufferSize = 256;
        auto error = manager->initialise(0, 2, nullptr, true, {}, &preferred);
        if (error.isNotEmpty())
            manager->initialiseWithDefaultDevices(0, 2);
        return usable();
    }

    void detachDevice()
    {
        if (attached)
        {
            if (auto *device = manager->getCurrentAudioDevice())
                device->stop();
            attached = false;
        }
        ready.store(false, std::memory_order_release);
    }

    void closeDevice()
    {
        detachDevice();
        manager->closeAudioDevice();
        usingTemporaryDefault = false;
        temporaryDefault.store(false, std::memory_order_release);
        updateMirrorTapEnabled();
    }

    bool startCurrentDevice()
    {
        auto *device = manager->getCurrentAudioDevice();
        if (device == nullptr || !usable())
            return false;
        device->stop();
        deviceRate = device->getCurrentSampleRate();
        rampFrames = std::max(1, juce::roundToInt(deviceRate * 0.02));
        fadeOutTotal = std::max(1, juce::roundToInt(deviceRate * 0.01));
        firstCallback = true;
        mirrorNeedsFlush = true;
        mirrorHavePair = false;
        mirrorPhase = 0.0;
        ready.store(true, std::memory_order_release);
        device->start(this);
        if (!device->isPlaying())
        {
            ready.store(false, std::memory_order_release);
            manager->closeAudioDevice();
            return false;
        }
        attached = true;
        startTimer(50);
        updateMirrorTapEnabled();
        return true;
    }

    void setMirrorTapPtr(AudioMirrorTap *nextTap)
    {
        if (mirrorTap == nextTap)
            return;
        auto *device = attached ? manager->getCurrentAudioDevice() : nullptr;
        if (device != nullptr)
            device->stop();
        if (mirrorTap != nullptr)
            mirrorTap->setEnabled(false);
        mirrorTap = nextTap;
        mirrorNeedsFlush = true;
        mirrorHavePair = false;
        mirrorPhase = 0.0;
        if (device != nullptr)
        {
            ready.store(true, std::memory_order_release);
            device->start(this);
            attached = device->isPlaying();
        }
        updateMirrorTapEnabled();
    }

    bool selectDevice(const std::string &name)
    {
        const auto next = juce::String::fromUTF8(name.c_str());
        if (next.isEmpty())
        {
            configuredDevice.clear();
            clearPreviewState();
            closeDevice();
            stopTimer();
            clipHandoff.collect();
            return true;
        }

        const auto previous = configuredDevice;
        const bool wasAttached = attached && !usingTemporaryDefault;
        detachDevice();
        manager->closeAudioDevice();
        usingTemporaryDefault = false;
        temporaryDefault.store(false, std::memory_order_release);

        if (!openNamedDevice(next) || !startCurrentDevice())
        {
            manager->closeAudioDevice();
            configuredDevice = previous;
            if (wasAttached && previous.isNotEmpty() && openNamedDevice(previous))
                startCurrentDevice();
            updateMirrorTapEnabled();
            return false;
        }
        configuredDevice = next;
        updateMirrorTapEnabled();
        return true;
    }

    void clearPreviewState()
    {
        loadRequestId.fetch_add(1, std::memory_order_acq_rel);
        activeGeneration.store(0, std::memory_order_release);
        playingMeta = false;
        songIdMeta.clear();
        kindMeta.clear();
        labelMeta.clear();
        startSecondsMeta = 0.0;
        endSecondsMeta = 0.0;
        positionSeconds.store(0.0, std::memory_order_release);
    }

    bool startSlice(const std::filesystem::path &path, double startSeconds, double endSeconds,
                    const std::string &songId, const std::string &kind, const std::string &label)
    {
        const auto file = toJuceFile(path);
        if (!file.existsAsFile())
            return false;

        if (configuredDevice.isEmpty())
        {
            if (!attached || !usable())
            {
                closeDevice();
                if (!openDefaultDevice())
                    return false;
                usingTemporaryDefault = true;
                temporaryDefault.store(true, std::memory_order_release);
                if (!startCurrentDevice())
                {
                    usingTemporaryDefault = false;
                    temporaryDefault.store(false, std::memory_order_release);
                    return false;
                }
            }
        }
        else if (!attached || !usable())
        {
            detachDevice();
            manager->closeAudioDevice();
            if (!openNamedDevice(configuredDevice) || !startCurrentDevice())
                return false;
        }

        const double clampedStart = std::max(0.0, std::isfinite(startSeconds) ? startSeconds : 0.0);
        const double clampedEnd = (std::isfinite(endSeconds) && endSeconds > clampedStart) ? endSeconds : 0.0;

        const auto reqId = loadRequestId.fetch_add(1, std::memory_order_acq_rel) + 1;
        const auto gen = ++currentGeneration;

        // Pause any previous preview cleanly while the new slice decodes off-thread.
        activeGeneration.store(0, std::memory_order_release);
        playingMeta = true;
        songIdMeta = songId;
        kindMeta = kind.empty() ? "song" : kind;
        labelMeta = label;
        startSecondsMeta = clampedStart;
        endSecondsMeta = clampedEnd;
        positionSeconds.store(clampedStart, std::memory_order_release);
        updateMirrorTapEnabled();

        std::weak_ptr<bool> guard = alive;
        loader.addJob([this, guard, file, clampedStart, clampedEnd, reqId, gen] {
            if (loadRequestId.load(std::memory_order_acquire) != reqId)
                return;

            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
            std::optional<PreloadedSlice> decoded;
            if (reader != nullptr && reader->sampleRate > 0.0 && reader->lengthInSamples > 0 && reader->numChannels > 0)
            {
                const double sr = reader->sampleRate;
                const std::int64_t totalSamples = reader->lengthInSamples;
                const std::int64_t rawStart = static_cast<std::int64_t>(std::llround(clampedStart * sr));
                const std::int64_t startSample = std::clamp<std::int64_t>(rawStart, 0, totalSamples);
                if (startSample < totalSamples)
                {
                    const std::int64_t maxSliceSamples = static_cast<std::int64_t>(std::llround(kMaxSliceSeconds * sr));
                    std::int64_t endSample = totalSamples;
                    if (clampedEnd > clampedStart)
                    {
                        const std::int64_t rawEnd = static_cast<std::int64_t>(std::llround(clampedEnd * sr));
                        endSample = std::min<std::int64_t>(totalSamples, rawEnd);
                    }
                    const std::int64_t numFrames64 = std::min<std::int64_t>(endSample - startSample, maxSliceSamples);
                    if (numFrames64 > 0)
                    {
                        const int numFrames = static_cast<int>(numFrames64);
                        PreloadedSlice slice;
                        slice.generation = gen;
                        slice.sampleRate = sr;
                        slice.startSeconds = static_cast<double>(startSample) / sr;
                        slice.endSeconds = static_cast<double>(startSample + numFrames) / sr;
                        slice.numFrames = numFrames;
                        slice.audio.setSize(2, numFrames, false, true, false);
                        const bool readStereo = reader->numChannels >= 2;
                        if (reader->read(&slice.audio, 0, numFrames, startSample, true, readStereo))
                        {
                            if (!readStereo)
                                slice.audio.copyFrom(1, 0, slice.audio, 0, 0, numFrames);
                            decoded = std::move(slice);
                        }
                    }
                }
            }

            juce::MessageManager::callAsync([this, guard, reqId, gen, decoded = std::move(decoded)]() mutable {
                if (guard.expired() || loadRequestId.load(std::memory_order_acquire) != reqId)
                    return;
                if (!decoded.has_value())
                {
                    playingMeta = false;
                    activeGeneration.store(0, std::memory_order_release);
                    if (usingTemporaryDefault)
                    {
                        closeDevice();
                        stopTimer();
                    }
                    else
                    {
                        updateMirrorTapEnabled();
                    }
                    return;
                }
                startSecondsMeta = decoded->startSeconds;
                endSecondsMeta = decoded->endSeconds;
                positionSeconds.store(decoded->startSeconds, std::memory_order_release);
                clipHandoff.publish(std::move(*decoded));
                activeGeneration.store(gen, std::memory_order_release);
                updateMirrorTapEnabled();
            });
        });

        return true;
    }

    void stopPlayback()
    {
        clearPreviewState();
        if (usingTemporaryDefault)
        {
            closeDevice();
            stopTimer();
        }
        else
        {
            updateMirrorTapEnabled();
        }
        clipHandoff.collect();
    }

    void timerCallback() override
    {
        clipHandoff.collect();
        if (playingMeta && currentGeneration != 0 &&
            finishedGeneration.load(std::memory_order_acquire) == currentGeneration)
        {
            playingMeta = false;
            activeGeneration.store(0, std::memory_order_release);
            if (usingTemporaryDefault)
            {
                closeDevice();
                stopTimer();
                clipHandoff.collect();
            }
            else
            {
                updateMirrorTapEnabled();
            }
        }
    }

    void audioDeviceAboutToStart(juce::AudioIODevice *) override
    {
    }
    void audioDeviceStopped() override
    {
        ready.store(false, std::memory_order_release);
    }
    void audioDeviceError(const juce::String &) override
    {
        ready.store(false, std::memory_order_release);
    }

    // Audio thread only. Zero allocations, zero locks.
    void renderMirror(float *left, float *right, int frames) noexcept
    {
        if (mirrorTap == nullptr || frames <= 0)
        {
            std::fill_n(left, frames, 0.0f);
            std::fill_n(right, frames, 0.0f);
            return;
        }

        if (mirrorNeedsFlush)
        {
            mirrorNeedsFlush = false;
            const auto avail = mirrorTap->available();
            if (avail > static_cast<std::uint64_t>(frames))
                mirrorTap->discard(avail - static_cast<std::uint64_t>(frames));
            mirrorHavePair = false;
            mirrorPhase = 0.0;
        }

        const auto avail = mirrorTap->available();
        if (avail > kMaxMirrorLagFrames)
        {
            mirrorTap->discard(avail - kTargetMirrorLagFrames);
            mirrorHavePair = false;
            mirrorPhase = 0.0;
        }

        const double srcRate = mirrorTap->sampleRate();
        if (srcRate <= 0.0 || std::abs(srcRate - deviceRate) < 1e-3)
        {
            const int got = mirrorTap->read(left, right, frames);
            if (got < frames)
            {
                std::fill_n(left + got, frames - got, 0.0f);
                std::fill_n(right + got, frames - got, 0.0f);
            }
            mirrorHavePair = false;
            mirrorPhase = 0.0;
            return;
        }

        // Linear interpolation when main output and cue output run at different sample rates.
        const double step = srcRate / deviceRate;
        if (!mirrorHavePair)
        {
            if (mirrorTap->read(&mirrorCurrL, &mirrorCurrR, 1) == 1)
            {
                if (mirrorTap->read(&mirrorNextL, &mirrorNextR, 1) == 1)
                {
                    mirrorHavePair = true;
                    mirrorPhase = 0.0;
                }
                else
                {
                    mirrorNextL = mirrorCurrL;
                    mirrorNextR = mirrorCurrR;
                    mirrorHavePair = true;
                    mirrorPhase = 0.0;
                }
            }
        }

        for (int i = 0; i < frames; ++i)
        {
            if (!mirrorHavePair)
            {
                left[i] = 0.0f;
                right[i] = 0.0f;
                continue;
            }
            const float frac = static_cast<float>(mirrorPhase);
            left[i] = mirrorCurrL + (mirrorNextL - mirrorCurrL) * frac;
            right[i] = mirrorCurrR + (mirrorNextR - mirrorCurrR) * frac;
            mirrorPhase += step;
            while (mirrorPhase >= 1.0)
            {
                mirrorPhase -= 1.0;
                mirrorCurrL = mirrorNextL;
                mirrorCurrR = mirrorNextR;
                float nl = 0.0f, nr = 0.0f;
                if (mirrorTap->read(&nl, &nr, 1) == 1)
                {
                    mirrorNextL = nl;
                    mirrorNextR = nr;
                }
                else
                {
                    mirrorHavePair = false;
                    mirrorPhase = 0.0;
                    break;
                }
            }
        }
    }

    // Audio thread only. Zero allocations, zero locks.
    void renderSlice(const PreloadedSlice &slice, std::uint64_t wantedGen, float *left, float *right,
                     int frames) noexcept
    {
        if (slice.generation != playingGeneration || slice.numFrames <= 0 || slice.audio.getNumChannels() == 0)
        {
            sliceActive = false;
            stoppingFade = false;
            std::fill_n(left, frames, 0.0f);
            std::fill_n(right, frames, 0.0f);
            return;
        }

        const float *srcL = slice.audio.getReadPointer(0);
        const float *srcR = slice.audio.getNumChannels() > 1 ? slice.audio.getReadPointer(1) : srcL;
        const double step = slice.sampleRate / deviceRate;

        for (int i = 0; i < frames; ++i)
        {
            if (!sliceActive)
            {
                left[i] = 0.0f;
                right[i] = 0.0f;
                continue;
            }
            const int idx0 = static_cast<int>(sliceReadPos);
            if (idx0 >= slice.numFrames)
            {
                sliceActive = false;
                stoppingFade = false;
                if (wantedGen == playingGeneration)
                    finishedGeneration.store(playingGeneration, std::memory_order_release);
                left[i] = 0.0f;
                right[i] = 0.0f;
                continue;
            }
            const float frac = static_cast<float>(sliceReadPos - static_cast<double>(idx0));
            const int idx1 = std::min(idx0 + 1, slice.numFrames - 1);
            float outL = srcL[idx0] + (srcL[idx1] - srcL[idx0]) * frac;
            float outR = srcR[idx0] + (srcR[idx1] - srcR[idx0]) * frac;
            if (stoppingFade)
            {
                const float env = static_cast<float>(fadeOutLeft) / static_cast<float>(fadeOutTotal);
                outL *= env;
                outR *= env;
                if (--fadeOutLeft <= 0)
                {
                    sliceActive = false;
                    stoppingFade = false;
                }
            }
            left[i] = outL;
            right[i] = outR;
            sliceReadPos += step;
            if (sliceActive && sliceReadPos >= static_cast<double>(slice.numFrames))
            {
                sliceActive = false;
                stoppingFade = false;
                if (wantedGen == playingGeneration)
                    finishedGeneration.store(playingGeneration, std::memory_order_release);
            }
        }

        const double clampedPos = std::min(sliceReadPos, static_cast<double>(slice.numFrames));
        positionSeconds.store(slice.startSeconds + clampedPos / slice.sampleRate, std::memory_order_release);
    }

    // Audio thread only. Zero allocations, zero locks.
    void applyGain(float *const *out, int channels, int frames) noexcept
    {
        const float wanted = wantedGain.load(std::memory_order_relaxed);
        if (firstCallback)
        {
            firstCallback = false;
            gain = targetGain = wanted;
            rampLeft = 0;
        }
        else if (wanted != targetGain)
        {
            targetGain = wanted;
            rampLeft = rampFrames;
            gainStep = (targetGain - gain) / static_cast<float>(rampFrames);
        }
        if (rampLeft == 0 && gain == 1.0f)
            return;
        for (int i = 0; i < frames; ++i)
        {
            if (rampLeft > 0)
                gain = --rampLeft == 0 ? targetGain : gain + gainStep;
            for (int ch = 0; ch < channels; ++ch)
                if (out[ch])
                    out[ch][i] *= gain;
        }
    }

    // Audio thread only. Strictly compliant with RNF-02: no allocations, no frees, no locks, no I/O, no logging.
    void audioDeviceIOCallbackWithContext(const float *const *, int, float *const *out, int channels, int frames,
                                          const juce::AudioIODeviceCallbackContext &) noexcept override
    {
        const bool active = ready.load(std::memory_order_acquire) && channels > 0;
        for (int ch = active ? 2 : 0; ch < channels; ++ch)
            if (out[ch])
                std::fill_n(out[ch], frames, 0.0f);
        if (!active || frames <= 0)
            return;

        AudioHandoff<PreloadedSlice>::Reading sliceReading(clipHandoff);
        const auto &slice = *sliceReading;
        const auto wantedGen = activeGeneration.load(std::memory_order_acquire);

        if (wantedGen != 0 && wantedGen == slice.generation && wantedGen != playingGeneration)
        {
            playingGeneration = wantedGen;
            sliceReadPos = 0.0;
            stoppingFade = false;
            fadeOutLeft = 0;
            sliceActive = slice.numFrames > 0;
            if (!sliceActive)
                finishedGeneration.store(wantedGen, std::memory_order_release);
        }
        else if (wantedGen == 0 && sliceActive && !stoppingFade)
        {
            stoppingFade = true;
            fadeOutLeft = fadeOutTotal;
        }

        const bool playSliceNow = sliceActive;
        const auto mode = idleMode.load(std::memory_order_relaxed);
        const bool isTempDefault = temporaryDefault.load(std::memory_order_acquire);
        if (playSliceNow || isTempDefault || mode == CueIdleMode::Silent)
            mirrorNeedsFlush = true;

        for (int pos = 0; pos < frames; pos += chunk)
        {
            const int n = std::min(chunk, frames - pos);
            float *left = (channels >= 2 && out[0]) ? out[0] + pos : scratch[0];
            float *right = (channels >= 2 && out[1]) ? out[1] + pos : scratch[1];

            if (playSliceNow)
            {
                renderSlice(slice, wantedGen, left, right, n);
            }
            else if (!isTempDefault && mode == CueIdleMode::Mirror)
            {
                renderMirror(left, right, n);
            }
            else
            {
                std::fill_n(left, n, 0.0f);
                std::fill_n(right, n, 0.0f);
            }

            if (channels == 1 && out[0])
                for (int i = 0; i < n; ++i)
                    out[0][pos + i] = (left[i] + right[i]) * 0.5f;
        }

        applyGain(out, channels, frames);
    }
};

CueOutput::CueOutput(AudioMirrorTap *mirrorTap) : CueOutput(std::make_unique<juce::AudioDeviceManager>(), mirrorTap)
{
}

CueOutput::CueOutput(std::unique_ptr<juce::AudioDeviceManager> manager, AudioMirrorTap *mirrorTap)
    : impl(std::make_unique<Impl>(std::move(manager), mirrorTap))
{
}

CueOutput::~CueOutput() = default;

void CueOutput::setMirrorTap(AudioMirrorTap *tap)
{
    impl->setMirrorTapPtr(tap);
}

bool CueOutput::setDevice(const std::string &name)
{
    return impl->selectDevice(name);
}

std::string CueOutput::currentDevice() const
{
    return impl->configuredDevice.toStdString();
}

bool CueOutput::isOpen() const
{
    return impl->attached && impl->ready.load(std::memory_order_acquire);
}

void CueOutput::setIdleMode(CueIdleMode mode)
{
    impl->idleMode.store(mode, std::memory_order_relaxed);
    impl->updateMirrorTapEnabled();
}

CueIdleMode CueOutput::idleMode() const
{
    return impl->idleMode.load(std::memory_order_relaxed);
}

void CueOutput::setGain(float gain)
{
    impl->wantedGain.store(gain > 0.0f ? std::min(gain, 1.0f) : 0.0f, std::memory_order_relaxed);
}

float CueOutput::gain() const
{
    return impl->wantedGain.load(std::memory_order_relaxed);
}

bool CueOutput::playFileSlice(const std::filesystem::path &path, double startSeconds, double endSeconds,
                              const std::string &songId, const std::string &kind, const std::string &label)
{
    return impl->startSlice(path, startSeconds, endSeconds, songId, kind, label);
}

void CueOutput::stop()
{
    impl->stopPlayback();
}

CueStatus CueOutput::status() const
{
    CueStatus result;
    const bool finished = impl->playingMeta && impl->currentGeneration != 0 &&
                          impl->finishedGeneration.load(std::memory_order_acquire) == impl->currentGeneration;
    if (!impl->playingMeta || finished)
        return result;
    result.playing = true;
    result.songId = impl->songIdMeta;
    result.kind = impl->kindMeta;
    result.label = impl->labelMeta;
    result.startSeconds = impl->startSecondsMeta;
    result.endSeconds = impl->endSecondsMeta;
    result.positionSeconds = impl->positionSeconds.load(std::memory_order_acquire);
    return result;
}
} // namespace deejai
