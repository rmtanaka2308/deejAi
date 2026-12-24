#include "PlaybackSession.h"
#include "AudioOutput.h"
#include <juce_audio_devices/juce_audio_devices.h>
#include <stdexcept>

namespace deejai
{
struct PlaybackSession::Impl
{
    CommandBus &bus;
    // Destroyed in reverse order: the output stops the callbacks before the engine goes away.
    std::unique_ptr<juce::AudioDeviceManager> manager;
    PlaybackEngine engine;
    std::unique_ptr<AudioOutput> output;
    ObserverToken observer = 0;
    // False after the engine rejected a snapshot, until a later one loads.
    bool loaded = false;

    Impl(CommandBus &session, PlaybackEngine::ResolvePath resolve, std::unique_ptr<juce::AudioDeviceManager> devices,
         PlaybackEngine::FindStretched findStretched)
        : bus(session), manager(std::move(devices)), engine(std::move(resolve), 256, std::move(findStretched))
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
            output.reset();
            loaded = false;
            return;
        }
        loaded = true;
        if (output == nullptr)
        {
            output = std::make_unique<AudioOutput>(engine, *manager);
            // Without a device, the output keeps retrying and status() reports it.
            output->openDefault();
        }
    }
};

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

static CommandError notLoaded()
{
    return {ErrorCode::InternalError,
            "O motor de som não conseguiu carregar o projeto. Desfaça a última mudança e tente de novo."};
}
std::optional<CommandError> PlaybackSession::play()
{
    if (!impl->loaded)
        return notLoaded();
    if (impl->output == nullptr || !impl->output->isOpen())
        return CommandError{ErrorCode::AudioUnavailable,
                            "Nenhuma saída de som foi encontrada. Conecte fones ou caixas de som e tente de novo."};
    impl->engine.play();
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
