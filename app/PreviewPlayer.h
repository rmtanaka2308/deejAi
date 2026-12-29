#pragma once

#include "PlaybackEngine.h"
#include "StretchCache.h"
#include "TransitionPreview.h"

#include <filesystem>
#include <functional>
#include <memory>

namespace juce
{
class AudioDeviceManager;
}

namespace deejai
{
// Prepares and plays draft transition previews through an isolated PlaybackEngine + AudioOutput,
// completely separate from the Sala's PlaybackSession (zero changes to the audio thread).
// Message thread only.
class PreviewPlayer final
{
  public:
    struct Options
    {
        // Root folder for preview temp files (e.g. localAppData/deejAi/preview).
        // Each instance creates a locked subfolder and cleans up stale folders from crashes.
        std::filesystem::path tempRoot;
        // Read-only lookup into the project's existing stretched cache (ProjectStretches::find).
        std::function<std::shared_ptr<const media::CachedStretch>(const Id &mediaId, double speed)> findProjectStretch;
        // Resolves MediaItem::relativePath to an absolute WAV path on disk.
        PlaybackEngine::ResolvePath resolvePath;
        // Returns true when the Sala's output has reached silence (so preview does not click over it).
        std::function<bool()> isSalaSilent;
        // Optional factory for simulated AudioDeviceManager in tests.
        std::function<std::unique_ptr<juce::AudioDeviceManager>()> makeDeviceManager;
    };

    explicit PreviewPlayer(Options options);
    ~PreviewPlayer();
    PreviewPlayer(const PreviewPlayer &) = delete;
    PreviewPlayer &operator=(const PreviewPlayer &) = delete;

    // Removes leftover preview subfolders whose lock is no longer held by a live process.
    static void cleanupStaleTempFolders(const std::filesystem::path &tempRoot,
                                        const std::filesystem::path &keepFolder = {});

    // Matches the Sala's output volume and mute state, immediately and for future previews.
    void setVolume(double volumeDb, bool muted);

    // Starts preparing and playing a preview, cancelling any previous preview first.
    room::PreviewHandle start(const room::PreviewRequest &request, room::PreviewCallbacks callbacks);

    // Drops any stretched files cached for the open editor (call when the editor closes).
    void clearEditorCache();

    // Stops playback, joins any background worker cleanly, and removes this instance's temp folder.
    void shutdown();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai
