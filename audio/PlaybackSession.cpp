#include "PlaybackSession.h"
#include "AudioOutput.h"
#include "PlaybackImpl.h"
#include <juce_audio_devices/juce_audio_devices.h>
#include <stdexcept>

namespace deejai
{
struct PlaybackSession::Impl
{
    CommandBus &bus;
    // Destroyed in reverse order: cueOutput detaches from output before output stops callbacks before engine goes away.
    std::unique_ptr<juce::AudioDeviceManager> manager;
    PlaybackEngine engine;
    std::unique_ptr<AudioOutput> output;
    std::unique_ptr<CueOutput> cueOutput;
    ObserverToken observer = 0;
    // From fadeOut() on, nothing plays again.
    bool leaving = false;
    std::unique_ptr<juce::TimedCallback> fading;
    // False after the engine rejected a snapshot, until a later one loads.
    bool loaded = false;
    // Of the app, for this output and for the next ones.
    float gain = 1;
    std::string mainDevice;
    // Last set of missing media ids reported to `onMissingMediaChanged` (nullopt until the engine loads).
    std::optional<std::vector<Id>> lastMissing;
    std::function<void()> onMissingMediaChanged;

    Impl(CommandBus &session, PlaybackEngine::ResolvePath resolve, std::unique_ptr<juce::AudioDeviceManager> devices,
         PlaybackEngine::FindStretched findStretched)
        : bus(session), manager(std::move(devices)),
          engine(std::move(resolve), 256, std::move(findStretched), PlaybackEngine::MissingFiles::retryOnEdit),
          cueOutput(std::make_unique<CueOutput>(nullptr))
    {
        sync();
        // Every change reaches the bus on the message thread, which is where the engine is updated. The engine ignores
        // the queue of the Sala, and going through the project for each song of a folder would add up. After a
        // failure, any change is a new chance.
        observer = bus.addObserver([this](const ChangeEvent &) {
            if (!loaded || !bus.onlyQueueChanged())
                sync();
        });
    }

    ~Impl()
    {
        bus.removeObserver(observer);
        cueOutput.reset();
        output.reset();
    }

    // The engine receives its own copy of the project. The audio thread never reads the bus.
    void sync()
    {
        try
        {
            engine.apply(bus.snapshot());
        }
        catch (const std::exception &)
        {
            // The engine asks for the callbacks to stop. The next snapshot rebuilds the edit.
            if (cueOutput != nullptr)
                cueOutput->setMirrorTap(nullptr);
            output.reset();
            loaded = false;
            return;
        }
        loaded = true;
        if (output == nullptr)
        {
            output = std::make_unique<AudioOutput>(engine, *manager);
            output->setGain(gain);
            // Without a device, the output keeps retrying and status() reports it.
            if (mainDevice.empty())
                output->openDefault();
            else
                output->setDevice(mainDevice);
            if (cueOutput != nullptr)
                cueOutput->setMirrorTap(&output->mirrorTap());
        }
        notifyMissingIfChanged();
    }

    void notifyMissingIfChanged()
    {
        if (!loaded)
            return;
        auto current = std::optional<std::vector<Id>>(engine.missingMedia());
        if (current == lastMissing)
            return;
        lastMissing = std::move(current);
        if (onMissingMediaChanged)
            onMissingMediaChanged();
    }
};

PlaybackEngine &PlaybackSessionTestAccess::engine(PlaybackSession &session)
{
    return session.impl->engine;
}

PlaybackSession::PlaybackSession(CommandBus &bus, PlaybackEngine::ResolvePath resolve,
                                 PlaybackEngine::FindStretched findStretched)
    : PlaybackSession(bus, std::move(resolve), std::make_unique<juce::AudioDeviceManager>(), std::move(findStretched))
{
}
PlaybackSession::PlaybackSession(CommandBus &bus, PlaybackEngine::ResolvePath resolve,
                                 std::unique_ptr<juce::AudioDeviceManager> manager,
                                 PlaybackEngine::FindStretched findStretched)
    : impl(std::make_unique<Impl>(bus, std::move(resolve), std::move(manager), std::move(findStretched)))
{
}
PlaybackSession::~PlaybackSession() = default;

void PlaybackSession::stretchedChanged()
{
    impl->sync();
}

void PlaybackSession::fadeOut(std::function<void()> done)
{
    impl->leaving = true;
    if (impl->cueOutput != nullptr)
        impl->cueOutput->stop();
    impl->engine.pause();
    if (impl->output == nullptr || !impl->output->isOpen())
        return done();
    impl->output->listenForSilence();
    const auto start = juce::Time::getMillisecondCounter();
    impl->fading = std::make_unique<juce::TimedCallback>([this, start, done = std::move(done)] {
        // The output is gone if the engine failed meanwhile.
        if (impl->output != nullptr && !impl->output->isSilent() && juce::Time::getMillisecondCounter() - start < 1000)
            return;
        impl->fading->stopTimer();
        // It may destroy this function too.
        const auto last = done;
        last();
    });
    impl->fading->startTimer(5);
}

void PlaybackSession::setVolume(double volumeDb, bool muted)
{
    impl->gain =
        muted ? 0.0f : juce::Decibels::decibelsToGain(static_cast<float>(volumeDb), static_cast<float>(kMinVolumeDb));
    if (impl->output != nullptr)
        impl->output->setGain(impl->gain);
}

std::vector<std::string> PlaybackSession::outputDevices() const
{
    if (impl->output != nullptr)
        return impl->output->outputDevices();
    std::vector<std::string> names;
    auto *type = impl->manager->getCurrentDeviceTypeObject();
    if (type == nullptr)
    {
        const auto &types = impl->manager->getAvailableDeviceTypes();
        if (!types.isEmpty())
            type = types[0];
    }
    if (type != nullptr)
    {
        type->scanForDevices();
        for (const auto &name : type->getDeviceNames(false))
            names.push_back(name.toStdString());
    }
    return names;
}

std::string PlaybackSession::mainOutputDevice() const
{
    return impl->output != nullptr ? impl->output->currentDevice() : impl->mainDevice;
}

bool PlaybackSession::setMainOutputDevice(const std::string &name)
{
    impl->mainDevice = name;
    if (impl->output == nullptr)
        return true;
    const bool ok = impl->output->setDevice(name);
    impl->mainDevice = impl->output->currentDevice();
    return ok;
}

CueOutput &PlaybackSession::cue()
{
    return *impl->cueOutput;
}

const CueOutput &PlaybackSession::cue() const
{
    return *impl->cueOutput;
}

std::optional<std::vector<Id>> PlaybackSession::missingMedia() const
{
    if (!impl->loaded)
        return std::nullopt;
    return impl->engine.missingMedia();
}

void PlaybackSession::setOnMissingMediaChanged(std::function<void()> callback)
{
    impl->onMissingMediaChanged = std::move(callback);
    impl->lastMissing = missingMedia();
}

static CommandError notLoaded()
{
    return {ErrorCode::InternalError,
            "O motor de som não conseguiu carregar o projeto. Desfaça a última mudança e tente de novo."};
}
std::optional<CommandError> PlaybackSession::play()
{
    if (impl->leaving)
        return CommandError{ErrorCode::SessionChanged, "O projeto está sendo trocado."};
    if (!impl->loaded)
        return notLoaded();
    if (impl->output == nullptr || !impl->output->isOpen())
        return CommandError{ErrorCode::AudioUnavailable,
                            "Nenhuma saída de som foi encontrada. Conecte fones ou caixas de som e tente de novo."};
    impl->engine.play();
    impl->notifyMissingIfChanged();
    return std::nullopt;
}
std::optional<CommandError> PlaybackSession::pause()
{
    if (!impl->loaded)
        return notLoaded();
    impl->engine.pause();
    return std::nullopt;
}
std::optional<CommandError> PlaybackSession::stop()
{
    if (!impl->loaded)
        return notLoaded();
    impl->engine.stop();
    return std::nullopt;
}
std::optional<CommandError> PlaybackSession::seek(std::int64_t sample)
{
    if (!impl->loaded)
        return notLoaded();
    impl->engine.seek(sample);
    impl->notifyMissingIfChanged();
    return std::nullopt;
}
Transport::Status PlaybackSession::status() const
{
    const auto position = impl->engine.position();
    Status status;
    switch (position.state)
    {
    case PlaybackEngine::State::stopped:
        status.state = State::stopped;
        break;
    case PlaybackEngine::State::playing:
        status.state = State::playing;
        break;
    case PlaybackEngine::State::paused:
        status.state = State::paused;
        break;
    }
    status.sample = position.sample;
    status.sampleRate = impl->engine.sampleRate();
    status.outputReady = impl->loaded && impl->output != nullptr && impl->output->isOpen();
    return status;
}
} // namespace deejai
