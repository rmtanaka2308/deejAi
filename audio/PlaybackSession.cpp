#include "PlaybackSession.h"
#include <juce_audio_devices/juce_audio_devices.h>

namespace deejai
{
// Placeholder so the acceptance tests compile. It neither plays nor follows the bus yet.
struct PlaybackSession::Impl
{
    std::unique_ptr<juce::AudioDeviceManager> manager;
};

PlaybackSession::PlaybackSession(CommandBus &, PlaybackEngine::ResolvePath,
                                 std::unique_ptr<juce::AudioDeviceManager> manager)
    : impl(std::make_unique<Impl>())
{
    impl->manager = std::move(manager);
}
PlaybackSession::~PlaybackSession() = default;
std::optional<CommandError> PlaybackSession::play()
{
    return CommandError{ErrorCode::InternalError, "Not implemented"};
}
void PlaybackSession::pause()
{
}
void PlaybackSession::stop()
{
}
void PlaybackSession::seek(std::int64_t)
{
}
Transport::Status PlaybackSession::status() const
{
    return {};
}
} // namespace deejai
