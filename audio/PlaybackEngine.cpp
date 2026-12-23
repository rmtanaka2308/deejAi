#include "ClipFades.h"
#include "PlaybackGain.h"
#include "PlaybackImpl.h"
#include <set>

namespace deejai
{
namespace te = tracktion;
namespace
{
struct Behaviour final : te::EngineBehaviour
{
    PlaybackTransport &transport;
    explicit Behaviour(PlaybackTransport &t) : transport(t)
    {
    }
    te::Plugin::Ptr createCustomPlugin(te::PluginCreationInfo info) override
    {
        if (info.state[te::IDs::type].toString() == PlaybackGain::type)
            return new PlaybackGain(info, transport);
        return {};
    }
    void transportBlockStarted(std::int64_t sample) noexcept override
    {
        transport.started(sample);
    }
    bool handlesTransportFades() const noexcept override
    {
        return true;
    }
    bool startsTransportFade() const noexcept override
    {
        return transport.starting();
    }
    void applyTransportFade(float *data, std::uint32_t frames, const float *history) const noexcept override
    {
        transport.fadeIn(data, static_cast<int>(frames), history);
    }
    bool autoInitialiseDeviceManager() override
    {
        return false;
    }
    bool addSystemAudioIODeviceTypes() override
    {
        return false;
    }
    ClipDefaults getClipDefaults() override
    {
        return {.useProxyFile = false};
    }
};

struct Settings final : te::PropertyStorage
{
    explicit Settings(juce::File f) : PropertyStorage("deejai_playback"), folder(std::move(f))
    {
    }
    void flushSettingsToDisk() override
    {
    }
    juce::File getAppPrefsFolder() override
    {
        return folder;
    }
    juce::File folder;
};

std::unique_ptr<juce::AudioFormatReader> readWav(const juce::File &file)
{
    auto input = file.createInputStream();
    if (!input)
        return {};
    return std::unique_ptr<juce::AudioFormatReader>(juce::WavAudioFormat{}.createReaderFor(input.release(), true));
}

MediaStatus inspect(const juce::File &file, int rate)
{
    if (!file.existsAsFile())
        return MediaStatus::missing;
    auto reader = readWav(file);
    if (!reader || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        return MediaStatus::unreadable;
    return reader->sampleRate == rate ? MediaStatus::ready : MediaStatus::wrongRate;
}
} // namespace

PlaybackEngine::Impl::Workspace::Workspace()
{
    if (folder.createDirectory().failed())
        throw std::runtime_error("Cannot create playback workspace");
}
PlaybackEngine::Impl::Workspace::~Workspace()
{
    folder.deleteRecursively();
}

PlaybackEngine::Impl::Impl(ResolvePath fn, int size)
    : resolve(std::move(fn)), block(size),
      engine(std::make_unique<Settings>(workspace.folder), nullptr, std::make_unique<Behaviour>(transport)),
      hosted(engine.getDeviceManager().getHostedAudioDeviceInterface()),
      capacity(std::max(1, size) + MasterLimiter::lookAhead), graph(2, capacity), limited(2, capacity),
      peaks(2, capacity)
{
    if (!resolve || block <= 0)
        throw std::invalid_argument("Invalid playback configuration");
    // JUCE caps load at 1.0 and Tracktion uses a strict greater-than check.
    // A late block must not discard a later one and freeze the hosted clock.
    engine.getDeviceManager().setCpuLimitBeforeMuting(1.0);
}
PlaybackEngine::Impl::~Impl()
{
    if (edit)
        edit->getTransport().stop(false, false);
}

void PlaybackEngine::Impl::open(const ProjectSnapshot &snapshot)
{
    if (edit)
        edit->getTransport().stop(false, false);
    transport.request(0, State::stopped);
    media.reset();
    clips.clear();
    liveFiles.clear();
    tracks.clear();
    edit.reset();
    if (rate == 0)
    {
        te::HostedAudioDeviceInterface::Parameters params;
        params.sampleRate = snapshot.sampleRate;
        params.blockSize = capacity;
        params.inputChannels = 0;
        hosted.initialise(params);
    }
    rate = snapshot.sampleRate;
    hosted.prepareToPlay(rate, capacity);
    edit = te::createEmptyEdit(engine, workspace.folder.getChildFile("session.tracktionedit"));
    // Keep the graph alive across pauses. Releasing it can retire nodes on audio workers.
    edit->playInStopEnabled = true;
    // Both graphs include Tracktion's separate -3 dB fader after our master plugin.
    edit->getMasterVolumePlugin()->setVolumeDb(0.0f);
    for (auto *track : te::getAudioTracks(*edit))
        edit->deleteTrack(track);
    project = snapshot.id;
    tempo.bpm = 0;
}

PlaybackEngine::Impl::MediaPlan PlaybackEngine::Impl::planMedia(const ProjectSnapshot &snapshot,
                                                                const std::vector<Id> &replaced)
{
    MediaPlan plan;
    if (replaced.empty() && media && *media == snapshot.media)
    {
        plan.unchanged = true;
        return plan;
    }

    // Group aliases before comparing revisions: input order must not reopen readers.
    std::set<juce::File> notified;
    for (const auto &item : snapshot.media)
    {
        juce::File file;
        try
        {
            const auto path = resolve(item.path);
            if (path.is_absolute())
            {
                const auto utf8 = path.u8string();
                file = juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(utf8.c_str())));
            }
        }
        catch (const std::filesystem::filesystem_error &)
        {
            plan.nextSources.emplace(item.id, Source{{}, MediaStatus::unreadable});
            continue;
        }
        if (file == juce::File{})
        {
            plan.nextSources.emplace(item.id, Source{{}, MediaStatus::missing});
            continue;
        }
        plan.next[file].hashes.emplace(item.id, item.hash);
        if (std::find(replaced.begin(), replaced.end(), item.id) != replaced.end())
            notified.insert(file);
    }

    for (auto &[file, state] : plan.next)
    {
        state.modified = file.getLastModificationTime();
        state.status = inspect(file, rate);
        auto previous = files.find(file);
        bool existingHashChanged = false;
        if (previous != files.end())
            for (const auto &[id, hash] : state.hashes)
                if (auto prevHash = previous->second.hashes.find(id);
                    prevHash != previous->second.hashes.end() && prevHash->second != hash)
                {
                    existingHashChanged = true;
                    break;
                }
        const bool changed =
            notified.contains(file) || (previous == files.end() && state.status == MediaStatus::ready) ||
            (previous != files.end() && (existingHashChanged || previous->second.modified != state.modified ||
                                         previous->second.status != state.status));
        if (changed)
            plan.invalidated.insert(file);
        for (const auto &[id, hash] : state.hashes)
            plan.nextSources.emplace(id, Source{file, state.status});
    }
    for (const auto &[file, state] : files)
        if (!plan.next.contains(file))
            plan.removed.insert(file);
    return plan;
}

void PlaybackEngine::Impl::commitMedia(MediaPlan &&plan, const ProjectSnapshot &snapshot)
{
    if (plan.unchanged)
        return;
    auto &manager = engine.getAudioFileManager();
    for (const auto &file : plan.invalidated)
    {
        te::AudioFile audio(engine, file);
        manager.releaseFile(audio);
        if (plan.next.at(file).status == MediaStatus::ready)
        {
            manager.validateFile(audio, true);
            // CachedFile::info only refreshes when a new mapped reader is created.
            // Force a 1-sample read so WaveNode sees the new rate, channels, length and format immediately.
            if (auto reader = manager.cache.createReader(audio))
            {
                juce::AudioBuffer<float> probe(1, 1);
                reader->setReadPosition(0);
                reader->readSamples(1, probe, te::ChannelConfiguration::mono(), 0, te::ChannelConfiguration::mono(),
                                    5000);
            }
        }
    }
    for (const auto &file : plan.removed)
        manager.releaseFile(te::AudioFile(engine, file));
    sources = std::move(plan.nextSources);
    files = std::move(plan.next);
    media = snapshot.media;
}

void PlaybackEngine::Impl::updateClip(const Clip &model, const Id &trackId, bool tempoChanged)
{
    auto &source = sources.at(model.mediaId);
    auto &track = *tracks.at(trackId);
    auto it = clips.find(model.id);
    te::WaveAudioClip::Ptr wave = it == clips.end() ? nullptr : it->second.wave;
    if (wave && it->second.file != source.file)
    {
        wave->removeFromParent();
        wave = nullptr;
        clips.erase(it);
        it = clips.end();
    }
    if (wave && it->second.track != trackId && !wave->moveTo(track))
        throw std::runtime_error("Cannot move clip");
    if (wave)
        it->second.track = trackId;
    if (wave && !tempoChanged && it->second.model == model)
        return;

    const auto seconds = [this](std::int64_t n) { return te::TimeDuration::fromSeconds(double(n) / rate); };
    const double start = startSample(model.startBeat, rate, tempo.bpm);
    const te::ClipPosition pos{{te::TimePosition::fromSeconds(start / rate), seconds(model.lengthSamples)},
                               seconds(model.sourceOffsetSamples)};
    if (!wave)
    {
        wave = track.insertWaveClip(model.id, source.file, pos, false);
        if (!wave)
            throw std::runtime_error("Cannot insert clip");
        wave->setUsesProxy(false);
        wave->setTimeStretchMode(te::TimeStretcher::disabled);
        wave->setAutoTempo(false);
        wave->setAutoPitch(false);
        if (wave->isLooping())
            wave->disableLooping();
        wave->setSpeedRatio(1);
        wave->setSyncType(te::Clip::syncAbsolute);
        wave->setGainDB(0);
        wave->setAutoCrossfade(false);
        wave->setFadeInType(te::AudioFadeCurve::linear);
        wave->setFadeOutType(te::AudioFadeCurve::linear);
    }
    wave->setPosition(pos);
    const auto fades = effectiveFades(model, rate, tempo.bpm);
    // Each setter can rescale the opposite edge. Discard the old pair first.
    wave->setFadeOut({});
    wave->setFadeIn(seconds(fades.inSamples));
    wave->setFadeOut(seconds(fades.outSamples));
    auto &instance = clips[model.id];
    instance.wave = wave;
    instance.track = trackId;
    instance.file = source.file;
    instance.model = model;
}

void PlaybackEngine::Impl::sync(const ProjectSnapshot &snapshot)
{
    PlaybackGain::publish(edit->getMasterPluginList(), snapshot.master.volumeDb, snapshot.master.automation);
    const bool changed = tempo != snapshot.tempo;
    if (changed)
    {
        tempo = snapshot.tempo;
        auto &sequence = edit->tempoSequence;
        sequence.getTempos()[0]->set({}, tempo.bpm, 0, false);
        auto *sig = sequence.getTimeSig(0);
        sig->numerator = tempo.timeSignature.numerator;
        sig->denominator = tempo.timeSignature.denominator;
        // Tracktion applies the change on the next message or query. Query now, so that a render or a seek
        // right after this call already finds the curves at the new tempo.
        sequence.getBpmAt({});
    }
    std::set<Id> wantedTracks, wantedClips;
    te::AudioTrack *previous = nullptr;
    for (const auto &model : snapshot.tracks)
    {
        wantedTracks.insert(model.id);
        const te::TrackInsertPoint point(nullptr, previous);
        auto trackIt = tracks.find(model.id);
        if (trackIt == tracks.end())
        {
            auto inserted = edit->insertNewAudioTrack(point, nullptr, false);
            if (!inserted)
                throw std::runtime_error("Cannot insert track");
            inserted->getOutput().setOutputToDefaultDevice(false);
            trackIt = tracks.emplace(model.id, std::move(inserted)).first;
        }
        auto &track = trackIt->second;
        PlaybackGain::publish(track->pluginList, model.mixer.volumeDb, model.automation);
        const auto order = te::getAudioTracks(*edit);
        if (order.indexOf(track.get()) != order.indexOf(previous) + 1)
            edit->moveTrack(track.get(), point);
        previous = track.get();
        if (track->getName().toStdString() != model.name)
            track->setName(model.name);
        for (const auto &clip : model.clips)
        {
            if (sources.at(clip.mediaId).status != MediaStatus::ready)
                continue;
            wantedClips.insert(clip.id);
            updateClip(clip, model.id, changed);
        }
    }
    // A surviving clip can move out of a track deleted in the same group.
    std::erase_if(clips, [&](auto &pair) {
        if (wantedClips.contains(pair.first))
            return false;
        pair.second.wave->removeFromParent();
        return true;
    });
    std::erase_if(tracks, [&](auto &pair) {
        if (wantedTracks.contains(pair.first))
            return false;
        edit->deleteTrack(pair.second.get());
        return true;
    });
    for (const auto &[id, instance] : clips)
        liveFiles.insert(instance.file);
    edit->getUndoManager().clearUndoHistory();
}

PlaybackEngine::PlaybackEngine(ResolvePath fn, int block) : impl(std::make_unique<Impl>(std::move(fn), block))
{
}
PlaybackEngine::~PlaybackEngine() = default;

void PlaybackEngine::apply(const ProjectSnapshot &snapshot, const std::vector<Id> &replaced)
{
    // Tracktion silently clamps out-of-range positions. Reject before changing the Edit.
    const auto limit = te::Edit::getMaximumEditEnd().inSeconds() * snapshot.sampleRate;
    for (const auto &track : snapshot.tracks)
        for (const auto &clip : track.clips)
        {
            const double start = startSample(clip.startBeat, snapshot.sampleRate, snapshot.tempo.bpm);
            if (!std::isfinite(start) || start + double(clip.lengthSamples) > limit)
                throw std::out_of_range("Clip exceeds engine timeline");
        }
    // Tracktion may reject an insertion or a move after other changes took
    // effect. Never reconcile a subsequent snapshot against a partial Edit.
    const bool open = impl->rebuild || !impl->edit || impl->project != snapshot.id || impl->rate != snapshot.sampleRate;
    impl->rebuild = true;
    if (open)
        impl->open(snapshot);
    auto plan = impl->planMedia(snapshot, replaced);
    const bool activeFileAffected =
        !plan.unchanged && std::any_of(impl->liveFiles.begin(), impl->liveFiles.end(), [&](const auto &file) {
            return plan.invalidated.contains(file) || plan.removed.contains(file);
        });
    auto &transport = impl->edit->getTransport();
    const bool wasContextActive = activeFileAffected && transport.isPlayContextActive();
    const bool wasPlaying = wasContextActive && transport.isPlaying();
    if (wasPlaying)
        impl->transport.suspendForMediaChange();
    if (wasContextActive)
        // Synchronously unregisters the context (DeviceManager::contextLock) and destroys
        // the node graph (LockFreeMultiThreadedNodePlayer::clearNode), so no audio thread
        // reads any CachedFile while the cache is updated below.
        transport.freePlaybackContext();
    if (!transport.isPlayContextActive())
        impl->liveFiles.clear();
    if (!plan.unchanged)
    {
        std::erase_if(impl->clips, [&](auto &pair) {
            if (!plan.invalidated.contains(pair.second.file))
                return false;
            // Recreate clips backed by replaced files so Tracktion drops cached
            // sourceLength and WaveNodeRealTime's channelState (e.g. mono <-> stereo).
            pair.second.wave->removeFromParent();
            return true;
        });
        impl->commitMedia(std::move(plan), snapshot);
    }
    impl->sync(snapshot);
    if (wasContextActive)
    {
        // After unregistering the old graph, a seek is either still requested
        // or has been acknowledged by a completed callback (#84).
        transport.setPosition(te::TimePosition::fromSamples(position().sample, impl->rate));
        transport.ensureContextAllocated(false);
        if (wasPlaying)
        {
            impl->transport.resume(position().sample);
            transport.play(false);
        }
    }
    impl->rebuild = false;
}

MediaStatus PlaybackEngine::mediaStatus(const Id &id) const
{
    auto it = impl->sources.find(id);
    return it == impl->sources.end() ? MediaStatus::unknown : it->second.status;
}

void PlaybackEngine::prepare()
{
    if (!impl->edit)
        throw std::logic_error("No project loaded");
    impl->transport.prepare(impl->rate);
    impl->limiter = MasterLimiter(impl->rate);
    impl->available = 0;
    auto &dm = impl->engine.getDeviceManager();
    dm.dispatchPendingUpdates();
    if (auto *out = dm.getDefaultWaveOutDevice())
        dm.setDeviceEnabled(*out, true);
    dm.dispatchPendingUpdates();
    auto &transport = impl->edit->getTransport();
    transport.ensureContextAllocated(true);
    impl->edit->restartPlayback();
}
void PlaybackEngine::play()
{
    if (!impl->edit)
        throw std::logic_error("No project loaded");
    const auto pos = position();
    auto &transport = impl->edit->getTransport();
    if (pos.state == State::playing && transport.isPlaying())
        return;
    transport.setPosition(te::TimePosition::fromSamples(pos.sample, impl->rate));
    impl->transport.resume(pos.sample);
    transport.play(false);
}
void PlaybackEngine::pause()
{
    if (position().state == State::playing)
    {
        // Publish before stopping the head so an in-flight block fades instead of committing silence.
        impl->transport.pause();
        impl->edit->getTransport().stop(false, false);
    }
}
void PlaybackEngine::stop()
{
    impl->transport.request(0, State::stopped);
    if (impl->edit)
        impl->edit->getTransport().stop(false, false);
}
void PlaybackEngine::seek(std::int64_t sample)
{
    if (!impl->edit)
        throw std::logic_error("No project loaded");
    sample = std::clamp<std::int64_t>(sample, 0, te::toSamples(te::Edit::getMaximumEditEnd(), impl->rate));
    impl->transport.request(sample, position().state);
    const auto target = te::TimePosition::fromSamples(sample, impl->rate);
    auto &transport = impl->edit->getTransport();
    // The message-thread position may still equal the last seek target.
    if (transport.getPosition() == target && impl->edit->getCurrentPlaybackContext())
        impl->edit->getCurrentPlaybackContext()->postPosition(target);
    else
        transport.setPosition(target);
}
PlaybackEngine::Position PlaybackEngine::position() const noexcept
{
    return impl->transport.position();
}
int PlaybackEngine::sampleRate() const noexcept
{
    return impl->rate;
}
PlaybackEngine::Impl::Chunk PlaybackEngine::Impl::begin(float *left, float *right, int frames) noexcept
{
    transport.begin();
    // The limiter hears a little ahead, so the graph runs ahead of the output. It gains that
    // lead in the pass that starts or jumps, which keeps the output and the position in step.
    const int lead = transport.jumping() && available == 0 ? MasterLimiter::lookAhead : 0;
    return {{left, right}, frames, std::max(1, frames - available + lead)};
}
// Returns whether the chunk still needs sound from the graph. Only a jump that arrives after
// begin() takes a second pass.
bool PlaybackEngine::Impl::pass(Chunk &chunk) noexcept
{
    juce::AudioBuffer<float> view(graph.getArrayOfWritePointers(), 2, chunk.wanted);
    view.clear();
    hosted.processBlock(view, midi);
    const auto result = transport.rendered(chunk.wanted);
    if (result == PlaybackTransport::Pass::silent)
        return false;
    if (result == PlaybackTransport::Pass::restarted)
    {
        limiter.restart();
        available = 0;
    }
    float *const out[]{limited.getWritePointer(0, available), limited.getWritePointer(1, available)};
    float *const peak[]{peaks.getWritePointer(0, available), peaks.getWritePointer(1, available)};
    available += limiter.process(view.getArrayOfReadPointers(), chunk.wanted, out, peak);
    chunk.wanted = chunk.frames - available + limiter.missing();
    return available < chunk.frames;
}
void PlaybackEngine::Impl::finish(const Chunk &chunk) noexcept
{
    for (int ch = 0; ch < 2; ++ch)
        std::copy_n(limited.getReadPointer(ch), chunk.frames, chunk.channels[ch]);
    // After a pause or a stop, the sound rendered ahead will never be heard.
    const bool heard = transport.finish(chunk.channels, chunk.frames, peaks.getArrayOfReadPointers());
    const int rest = heard ? available - chunk.frames : 0;
    for (auto *buffer : {&limited, &peaks})
        for (int ch = 0; ch < 2; ++ch)
            std::copy_n(buffer->getReadPointer(ch) + available - rest, rest, buffer->getWritePointer(ch));
    available = rest;
}
void PlaybackEngine::process(float *left, float *right) noexcept
{
    process(left, right, impl->block, 0);
}
void PlaybackEngine::process(float *left, float *right, int frames, int outputLatency) noexcept
{
    if (frames <= 0)
        return;
    impl->transport.setOutputLatency(outputLatency);
    // Keep the graph within its prepared capacity without buffering or padding
    // the final fragment. Silence padding would advance the playhead too far.
    while (frames > 0)
    {
        auto chunk = impl->begin(left, right, std::min(frames, impl->block));
        while (impl->pass(chunk))
        {
        }
        impl->finish(chunk);
        left += chunk.frames;
        right += chunk.frames;
        frames -= chunk.frames;
    }
}

PlaybackEngine::StereoBuffer PlaybackEngine::render(std::int64_t start, int frames)
{
    if (start < 0 || frames <= 0)
        throw std::invalid_argument("Invalid render range");
    StereoBuffer output;
    for (auto &channel : output)
        channel.resize(frames);
    if (impl->clips.empty())
        return output;
    juce::TemporaryFile temp(impl->workspace.folder.getChildFile("render.wav"));
    te::Renderer::Parameters params(*impl->edit);
    params.destFile = temp.getFile();
    params.audioFormat = impl->engine.getAudioFileFormatManager().getWavFormat();
    params.bitDepth = 32;
    params.blockSizeForAudio = impl->block;
    params.sampleRateForAudio = impl->rate;
    params.time = {te::TimePosition::fromSeconds(double(start) / impl->rate),
                   te::TimeDuration::fromSeconds(double(frames) / impl->rate)};
    params.tracksToDo = te::toBitSet(te::getAllTracks(*impl->edit));
    params.canRenderInMono = false;
    params.usePlugins = true;
    params.useMasterPlugins = true;
    params.ditheringEnabled = false;
    params.checkNodesForAudio = false;
    auto task = te::render_utils::createRenderTask(params, "Playback", nullptr, nullptr);
    if (!task)
        throw std::runtime_error("Cannot create render task");
    while (task->runJob() == juce::ThreadPoolJob::jobNeedsRunningAgain)
    {
    }
    task.reset();
    auto reader = readWav(params.destFile);
    float *channels[]{output[0].data(), output[1].data()};
    juce::AudioBuffer<float> view(channels, 2, frames);
    if (!reader || reader->lengthInSamples < frames || !reader->read(&view, 0, frames, 0, true, true))
        throw std::runtime_error("Cannot read render");
    // A limiter of its own, so a render neither hears nor disturbs the live one. Silence at
    // the end pushes out the frames it still holds.
    MasterLimiter limiter(impl->rate);
    const int ready = limiter.process(channels, frames, channels);
    const std::array<float, MasterLimiter::lookAhead> silence{};
    const float *const after[]{silence.data(), silence.data()};
    float *const rest[]{channels[0] + ready, channels[1] + ready};
    limiter.process(after, MasterLimiter::lookAhead, rest);
    return output;
}
} // namespace deejai
