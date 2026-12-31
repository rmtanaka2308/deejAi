#include "AudioOutput.h"
#include "PlaybackEngine.h"
#include <juce_audio_devices/juce_audio_devices.h>

namespace deejai
{
struct AudioOutput::Impl final : juce::AudioIODeviceCallback, juce::ChangeListener, juce::Timer
{
    PlaybackEngine &engine;
    juce::AudioDeviceManager &manager;
    static_assert(std::atomic<bool>::is_always_lock_free);
    static_assert(std::atomic<int>::is_always_lock_free);
    static_assert(std::atomic<float>::is_always_lock_free);
    std::atomic<bool> ready{false};
    std::atomic<int> latency{0};
    // The message thread asks for a new count, and only the audio thread counts: the frames without any sound that the
    // device received since then, up to a minute.
    std::atomic<bool> countAgain{false};
    std::atomic<int> silentFrames{0};
    bool attached = false;
    juce::String defaultName;
    // Configured output device name; empty means follow the system default.
    juce::String configuredDevice;

    AudioMirrorTap mirrorTap;

    // The message thread only says where the volume goes. The way there belongs to the audio thread, except that
    // refresh() prepares it while there are no callbacks.
    std::atomic<float> wantedGain{1};
    float gain = 1, targetGain = 1, gainStep = 0;
    int rampFrames = 1, rampLeft = 0;
    // Nothing was heard from this device yet, so there is no jump to smooth.
    bool firstCallback = true;

    // Tracktion runs at the project rate. Retain any input not consumed by
    // JUCE across device callbacks, including callbacks shorter than one block.
    double ratio = 1, deviceRate = 0, remainder = 0;
    int projectRate = 0;
    using Converter = juce::WindowedSincInterpolator;
    static constexpr int filterDelay = static_cast<int>(Converter::getBaseLatency());
    Converter converter[2];
    juce::AudioBuffer<float> source;
    int queued = 0;
    static constexpr int chunk = 512;
    float scratch[2][chunk]{};

    Impl(PlaybackEngine &player, juce::AudioDeviceManager &devices) : engine(player), manager(devices)
    {
        manager.addChangeListener(this);
    }

    ~Impl() override
    {
        stopTimer();
        manager.removeChangeListener(this);
        detach();
        manager.closeAudioDevice();
    }

    void detach()
    {
        if (attached)
        {
            if (auto *device = manager.getCurrentAudioDevice())
                device->stop();
            attached = false;
        }
        // Discard play requests made while there was no output, too.
        engine.pause();
    }

    juce::AudioIODeviceType *deviceType()
    {
        if (auto *type = manager.getCurrentDeviceTypeObject())
            return type;
        const auto &types = manager.getAvailableDeviceTypes();
        return types.isEmpty() ? nullptr : types[0];
    }

    juce::String currentDefault()
    {
        if (auto *type = deviceType())
            return type->getDeviceNames(false)[type->getDefaultDeviceIndex(false)];
        return {};
    }

    std::vector<std::string> listOutputDevices()
    {
        std::vector<std::string> names;
        if (auto *type = deviceType())
        {
            type->scanForDevices();
            for (const auto &name : type->getDeviceNames(false))
                names.push_back(name.toStdString());
        }
        return names;
    }

    bool openNamedDevice(const juce::String &name)
    {
        juce::AudioDeviceManager::AudioDeviceSetup preferred;
        preferred.outputDeviceName = name;
        preferred.sampleRate = 48000;
        preferred.bufferSize = 256;
        auto error = manager.initialise(0, 2, nullptr, false, name, &preferred);
        if (error.isEmpty() && usable() && manager.getCurrentAudioDevice()->getName() == name)
            return true;

        // Retry with the device's native sample rate and buffer size.
        juce::AudioDeviceManager::AudioDeviceSetup nativeSetup;
        nativeSetup.outputDeviceName = name;
        error = manager.initialise(0, 2, nullptr, false, name, &nativeSetup);
        return error.isEmpty() && usable() && manager.getCurrentAudioDevice()->getName() == name;
    }

    bool open()
    {
        if (configuredDevice.isNotEmpty())
        {
            if (openNamedDevice(configuredDevice))
                return true;
            // Named device unavailable; fall back to default so playback can still recover if needed.
            manager.closeAudioDevice();
        }
        juce::AudioDeviceManager::AudioDeviceSetup preferred;
        preferred.sampleRate = 48000;
        preferred.bufferSize = 256;
        auto error = manager.initialise(0, 2, nullptr, true, {}, &preferred);
        if (error.isNotEmpty())
            manager.initialiseWithDefaultDevices(0, 2);
        return usable();
    }

    bool usable()
    {
        auto *device = manager.getCurrentAudioDevice();
        return device && device->isOpen() && device->getCurrentSampleRate() > 0;
    }

    // An internal backend restart can bypass device-list notifications.
    // audioDeviceStopped clears ready so the timer can refresh on the message thread.
    bool refresh(bool force)
    {
        const bool resume = attached && engine.position().state == PlaybackEngine::State::playing;
        detach();
        if (force || !usable())
        {
            manager.closeAudioDevice();
            if (!open())
            {
                // Some drivers only report removal. Retry on the message thread,
                // without retaining a request to play after a disconnection.
                startTimer(1000);
                return false;
            }
        }
        defaultName = currentDefault();
        auto *device = manager.getCurrentAudioDevice();
        // Use the manager for discovery and setup only. Its callback multiplexer
        // takes a lock and resizes a scratch buffer. stop() drains pending calls.
        device->stop();
        projectRate = engine.sampleRate();
        deviceRate = device->getCurrentSampleRate();
        mirrorTap.setSampleRate(deviceRate);
        ratio = projectRate / deviceRate;
        // JUCE's base latency is in input (project) samples. Only the device
        // latency needs conversion, and the equal-rate path bypasses the filter.
        latency.store(juce::roundToInt(device->getOutputLatencyInSamples() * ratio) + (ratio == 1 ? 0 : filterDelay));
        source.setSize(2, static_cast<int>(std::ceil((chunk + 1) * ratio)) + 2 * filterDelay);
        queued = 0;
        remainder = 0;
        for (auto &channel : converter)
            channel.reset();
        rampFrames = std::max(1, juce::roundToInt(deviceRate * 0.02));
        firstCallback = true;
        engine.prepare();
        ready.store(true);
        device->start(this);
        if (!device->isPlaying())
        {
            manager.closeAudioDevice();
            startTimer(1000);
            return false;
        }
        attached = true;
        if (resume)
            engine.play();
        startTimer(250);
        return true;
    }

    bool selectDevice(const std::string &name)
    {
        const auto next = juce::String::fromUTF8(name.c_str());
        if (next.isEmpty())
        {
            configuredDevice.clear();
            return refresh(true);
        }
        const auto previous = configuredDevice;
        configuredDevice = next;
        const bool ok = refresh(true);
        auto *device = manager.getCurrentAudioDevice();
        if (ok && device != nullptr && device->getName() == next)
            return true;
        // Requested device could not be opened; keep previous configuration and report failure.
        configuredDevice = previous;
        if (previous.isNotEmpty() && (!ok || device == nullptr || device->getName() != previous))
            refresh(true);
        return false;
    }

    void changeListenerCallback(juce::ChangeBroadcaster *) override
    {
        if (!attached)
            return;
        if (configuredDevice.isEmpty())
        {
            const auto name = currentDefault();
            const bool switched = name.isNotEmpty() && name != defaultName;
            if (switched || !ready.load() || !usable())
                refresh(switched);
            return;
        }
        auto *device = manager.getCurrentAudioDevice();
        const bool onFallback = device == nullptr || device->getName() != configuredDevice;
        bool configuredAvailable = false;
        if (onFallback)
            if (auto *type = deviceType())
                configuredAvailable = type->getDeviceNames(false).contains(configuredDevice);
        if (configuredAvailable || !ready.load() || !usable())
            refresh(true);
    }

    void timerCallback() override
    {
        // Some backends report a stop/error without a device-list change.
        if (!attached || !usable() || !manager.getCurrentAudioDevice()->isPlaying())
            refresh(true);
        else if (!ready.load())
            changeListenerCallback(&manager);
    }

    void audioDeviceAboutToStart(juce::AudioIODevice *) override
    {
    }
    void audioDeviceStopped() override
    {
        ready.store(false);
    }
    void audioDeviceError(const juce::String &) override
    {
        ready.store(false);
    }

    void render(float *left, float *right, int frames, int delay) noexcept
    {
        if (ratio == 1)
        {
            engine.process(left, right, frames, delay);
            return;
        }
        // Carry the remainder in rate units. Multiplying by the rounded ratio
        // can request 481 samples for exactly 441 frames at 48/44.1 kHz.
        const auto numerator = remainder + frames * projectRate;
        const int requested = static_cast<int>(std::ceil(numerator / deviceRate));
        const int available = source.getNumSamples() - queued;
        jassert(requested >= 0 && requested <= available);
        const int count = std::clamp(requested, 0, available);
        remainder = numerator - count * deviceRate;
        auto *const *input = source.getArrayOfWritePointers();
        engine.process(input[0] + queued, input[1] + queued, count, delay);
        queued += count;
        const int used = converter[0].process(ratio, input[0], left, frames, queued, 0);
        converter[1].process(ratio, input[1], right, frames, queued, 0);
        queued -= used;
        for (int ch = 0; ch < 2; ++ch)
            std::memmove(input[ch], input[ch] + used, sizeof(float) * queued);
    }

    // While there is sound it only looks at the last frame.
    void countSilence(float *const *out, int channels, int frames) noexcept
    {
        const auto isSilent = [&](int frame) {
            for (int ch = 0; ch < channels; ++ch)
                if (out[ch] && out[ch][frame] != 0)
                    return false;
            return true;
        };
        int silent = 0;
        while (silent < frames && isSilent(frames - 1 - silent))
            ++silent;
        const int before = silent == frames ? silentFrames.load() : 0;
        silentFrames.store(std::min(before + silent, 60 * 192000));
    }

    void audioDeviceIOCallbackWithContext(const float *const *, int, float *const *out, int channels, int frames,
                                          const juce::AudioIODeviceCallbackContext &) noexcept override
    {
        // At the start, so that no sound from before the request comes after the count.
        if (countAgain.load())
        {
            silentFrames.store(0);
            countAgain.store(false);
        }
        fill(out, channels, frames);
        applyGain(out, channels, frames);
        if (channels > 0 && out[0])
        {
            const float *right = (channels > 1 && out[1]) ? out[1] : nullptr;
            mirrorTap.write(out[0], right, frames);
        }
        countSilence(out, channels, frames);
    }

    void applyGain(float *const *out, int channels, int frames) noexcept
    {
        const float wanted = wantedGain.load();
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
        // At full volume the sound stays as it came.
        if (rampLeft == 0 && gain == 1)
            return;
        for (int i = 0; i < frames; ++i)
        {
            // The last step is the target itself. The sum of the steps would end near it, and near zero is not silence.
            if (rampLeft > 0)
                gain = --rampLeft == 0 ? targetGain : gain + gainStep;
            for (int ch = 0; ch < channels; ++ch)
                if (out[ch])
                    out[ch][i] *= gain;
        }
    }

    void fill(float *const *out, int channels, int frames) noexcept
    {
        const bool active = ready.load() && channels > 0;
        for (int ch = active ? 2 : 0; ch < channels; ++ch)
            if (out[ch])
                std::fill_n(out[ch], frames, 0.0f);
        if (!active)
            return;
        const int delay = latency.load();
        if (channels >= 2 && out[0] && out[1] && ratio == 1)
        {
            engine.process(out[0], out[1], frames, delay);
            return;
        }
        for (int pos = 0; pos < frames; pos += chunk)
        {
            const int n = std::min(chunk, frames - pos);
            auto *left = out[0] ? out[0] + pos : scratch[0];
            auto *right = channels > 1 && out[1] ? out[1] + pos : scratch[1];
            render(left, right, n, delay);
            if (channels == 1 && out[0])
                for (int i = 0; i < n; ++i)
                    left[i] = (left[i] + right[i]) * 0.5f;
        }
    }
};

AudioOutput::AudioOutput(PlaybackEngine &engine, juce::AudioDeviceManager &manager)
    : impl(std::make_unique<Impl>(engine, manager))
{
}
AudioOutput::~AudioOutput() = default;
bool AudioOutput::openDefault()
{
    impl->configuredDevice.clear();
    return impl->refresh(true);
}
std::vector<std::string> AudioOutput::outputDevices() const
{
    return impl->listOutputDevices();
}
bool AudioOutput::setDevice(const std::string &name)
{
    return impl->selectDevice(name);
}
std::string AudioOutput::currentDevice() const
{
    return impl->configuredDevice.toStdString();
}
void AudioOutput::listenForSilence()
{
    impl->countAgain.store(true);
}
bool AudioOutput::isSilent() const
{
    auto *device = isOpen() ? impl->manager.getCurrentAudioDevice() : nullptr;
    // What the device received is only heard after its latency.
    return !device || (!impl->countAgain.load() && impl->silentFrames.load() >= device->getOutputLatencyInSamples());
}
void AudioOutput::setGain(float gain)
{
    // Anything that is not a number is silence, never noise.
    impl->wantedGain.store(gain > 0 ? std::min(gain, 1.0f) : 0.0f);
}
bool AudioOutput::isOpen() const
{
    // A driver may stop on its own thread. ready falls at once, attached only on the next refresh.
    return impl->attached && impl->ready.load();
}
AudioMirrorTap &AudioOutput::mirrorTap() noexcept
{
    return impl->mirrorTap;
}
const AudioMirrorTap &AudioOutput::mirrorTap() const noexcept
{
    return impl->mirrorTap;
}
} // namespace deejai
