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
    // A beat of the project is always a quarter note, whatever the time signature (ClipTime.h).
    bool lengthOfOneBeatDependsOnTimeSignature() override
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

juce::File toFile(const std::filesystem::path &path)
{
    if (!path.is_absolute())
        return {};
    const auto utf8 = path.u8string();
    return juce::File(juce::String::fromUTF8(reinterpret_cast<const char *>(utf8.c_str())));
}

MediaStatus inspect(const juce::File &file, int rate, std::int64_t length = 0)
{
    if (!file.existsAsFile())
        return MediaStatus::missing;
    auto reader = readWav(file);
    if (!reader || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        return MediaStatus::unreadable;
    if (reader->sampleRate != rate)
        return MediaStatus::wrongRate;
    return reader->lengthInSamples < length ? MediaStatus::tooShort : MediaStatus::ready;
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

struct PlaybackEngine::Impl::PoolCloser::ExitJob final : juce::ThreadPoolJob
{
    ExitJob() : ThreadPoolJob("Exit")
    {
    }
    JobStatus runJob() override
    {
        // The pool checks this flag before taking another job, so each job gets a different worker.
        worker = juce::Thread::getCurrentThread();
        worker->signalThreadShouldExit();
        return jobHasFinished;
    }
    juce::Thread *worker = nullptr;
};

PlaybackEngine::Impl::PoolCloser::PoolCloser(te::Engine &engine)
    : jobs(engine.getBackgroundJobs()), exits(jobs.getPool().getNumThreads())
{
}

PlaybackEngine::Impl::PoolCloser::~PoolCloser()
{
    // Cancel first: Tracktion jobs waiting for the message thread can then return.
    jobs.stopAndDeleteAllRunningJobs();
    auto &pool = jobs.getPool();
    for (auto &job : exits)
        pool.addJob(&job, false);

    // A worker may have failed to start. Don't wait for each unclaimed job in turn.
    for (auto &job : exits)
        if (!pool.waitForJobToFinish(&job, 5000))
            break;

    for (auto &job : exits)
    {
        // Cancel unclaimed jobs and let any runJob already in progress finish writing worker.
        pool.removeJob(&job, false, -1);
        // JUCE's pool destructor kills a worker after 500 ms, possibly inside the Windows loader lock (#327).
        if (job.worker)
            job.worker->waitForThreadToExit();
    }
}

PlaybackEngine::Impl::Impl(ResolvePath fn, int size, FindStretched finder, MissingFiles policy)
    : resolve(std::move(fn)), findStretched(std::move(finder)), block(size), missingFiles(policy),
      engine(std::make_unique<Settings>(workspace.folder), nullptr, std::make_unique<Behaviour>(transport)),
      hosted(engine.getDeviceManager().getHostedAudioDeviceInterface())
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
    stretched.clear();
    tracks.clear();
    edit.reset();
    for (auto &[file, state] : opened)
        state.played.reset();
    if (rate == 0)
    {
        te::HostedAudioDeviceInterface::Parameters params;
        params.sampleRate = snapshot.sampleRate;
        params.blockSize = block;
        params.inputChannels = 0;
        hosted.initialise(params);
    }
    rate = snapshot.sampleRate;
    hosted.prepareToPlay(rate, block);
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
    // Only a good file counts as back, because another program may still be copying it.
    const bool isBack =
        std::ranges::any_of(gone, [&](const auto &file) { return inspect(file, rate) == MediaStatus::ready; });
    if (replaced.empty() && media && *media == snapshot.media && !isBack)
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
            file = toFile(resolve(item.path));
        }
        catch (const std::filesystem::filesystem_error &)
        {
            plan.nextSources.emplace(item.id, Source{{}, MediaStatus::unreadable, {}});
            continue;
        }
        if (file == juce::File{})
        {
            plan.nextSources.emplace(item.id, Source{{}, MediaStatus::missing, {}});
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
            plan.nextSources.emplace(id, Source{file, state.status, {}});
    }
    for (const auto &[file, state] : files)
        if (!plan.next.contains(file))
            plan.removed.insert(file);
    return plan;
}

bool PlaybackEngine::Impl::map(const juce::File &file, OpenReaders &readers)
{
    if (!file.existsAsFile())
        return false;
    auto &manager = engine.getAudioFileManager();
    te::AudioFile audio(engine, file);
    manager.validateFile(audio, true);
    // CachedFile::info only refreshes when a new mapped reader is created.
    // Force a 1-sample read so WaveNode sees the new rate, channels, length and format immediately.
    auto reader = manager.cache.createReader(audio);
    if (reader)
    {
        juce::AudioBuffer<float> probe(1, 1);
        // In short reads, because the file can be deleted meanwhile, and then the wait would be for nothing (#329).
        const auto start = juce::Time::getMillisecondCounter();
        const auto read = [&] {
            reader->setReadPosition(0);
            return reader->readSamples(1, probe, te::ChannelConfiguration::mono(), 0, te::ChannelConfiguration::mono(),
                                       50);
        };
        while (!read() && juce::Time::getMillisecondCounter() - start < 5000)
            if (!file.existsAsFile())
                return false;
        readers.push_back(std::move(reader));
    }
    return true;
}

// Its clips are silent, as with any missing file, until an edit finds it again.
void PlaybackEngine::Impl::markGone(const juce::File &file)
{
    for (auto &[id, source] : sources)
        if (source.file == file)
            source.status = MediaStatus::missing;
    for (auto &[song, source] : stretched)
        if (source.file == file)
            source.status = MediaStatus::missing;
    if (const auto state = files.find(file); state != files.end())
    {
        state->second.status = MediaStatus::missing;
        gone.insert(file);
    }
}

// Tracktion waits for the next turn of the message thread to build the graph of an edit, and opens the files of the new
// clips on another thread after that. Playing cannot wait for it, or it would start with the sound from before the edit
// (#384), and a jump to a new clip cannot wait for either, or it would start in silence.
void PlaybackEngine::Impl::buildGraphFor(std::int64_t sample)
{
    auto &control = edit->getTransport();
    if (!isGraphLate || !control.isPlayContextActive())
        return;
    OpenReaders readers;
    bool hasNewFile = false;
    for (const auto &[id, instance] : clips)
    {
        const auto start = static_cast<std::int64_t>(startSample(instance.model.startBeat, rate, tempo.bpm));
        if (sample < start || sample >= start + heardRange(instance.model).length() ||
            engine.getAudioFileManager().cache.hasMappedReader(te::AudioFile(engine, instance.file), 0))
            continue;
        if (map(instance.file, readers))
            hasNewFile = true;
        else
            markGone(instance.file);
    }
    // A graph can take most of a second to build (ADR 0009), so without a new file it is only built if Tracktion still
    // has not had its turn, which this takes.
    if (hasNewFile)
        control.ensureContextAllocated(true);
    else
        edit->dispatchPendingUpdatesSynchronously();
}

PlaybackEngine::Impl::OpenReaders PlaybackEngine::Impl::holdPlayed(const MediaPlan &plan)
{
    std::set<juce::File> played;
    for (const auto &[id, instance] : clips)
        if (!plan.invalidated.contains(instance.file) && !plan.removed.contains(instance.file))
            played.insert(instance.file);
    OpenReaders readers;
    for (const auto &file : played)
        readers.push_back(engine.getAudioFileManager().cache.createReader(te::AudioFile(engine, file)));
    return readers;
}

PlaybackEngine::Impl::OpenReaders PlaybackEngine::Impl::commitMedia(MediaPlan &&plan, const ProjectSnapshot &snapshot,
                                                                    bool closeRemoved)
{
    OpenReaders readers;
    if (plan.unchanged)
        return readers;
    auto &manager = engine.getAudioFileManager();
    std::vector<juce::File> lost;
    for (const auto &file : plan.invalidated)
    {
        manager.releaseFile(te::AudioFile(engine, file));
        if (plan.next.at(file).status == MediaStatus::ready && !map(file, readers))
            lost.push_back(file);
    }
    // While a graph has the file, Tracktion would only open it again. closeUnused() takes care of it later.
    if (closeRemoved)
        for (const auto &file : plan.removed)
            manager.releaseFile(te::AudioFile(engine, file));
    sources = std::move(plan.nextSources);
    files = std::move(plan.next);
    media = snapshot.media;
    std::erase_if(gone, [&](const auto &file) {
        const auto state = files.find(file);
        return state == files.end() || state->second.status == MediaStatus::ready;
    });
    if (missingFiles == MissingFiles::retryOnEdit)
        for (const auto &[file, state] : files)
            if (state.status == MediaStatus::missing || state.status == MediaStatus::unreadable)
                gone.insert(file);
    for (const auto &file : lost)
        markGone(file);
    return readers;
}

std::map<PlaybackEngine::Impl::SongAtSpeed, PlaybackEngine::Impl::Source> PlaybackEngine::Impl::planStretched(
    const ProjectSnapshot &snapshot) const
{
    std::map<SongAtSpeed, Source> plan;
    for (const auto &track : snapshot.tracks)
        for (const auto &clip : track.clips)
        {
            const SongAtSpeed song{clip.mediaId, clip.speed};
            if (clip.speed == 1.0 || plan.contains(song))
                continue;
            auto &source = plan[song] = {{}, MediaStatus::missing, {}};
            auto found = findStretched ? findStretched(clip.mediaId, clip.speed) : std::nullopt;
            const auto file = found ? toFile(found->path) : juce::File{};
            if (file == juce::File{})
                continue;
            const auto previous = stretched.find(song);
            const bool known = previous != stretched.end() && previous->second.file == file &&
                               previous->second.status == MediaStatus::ready;
            // The same rounding that gives the stretcher the length of its file.
            const auto media = std::ranges::find(snapshot.media, clip.mediaId, &MediaItem::id);
            const auto length =
                media == snapshot.media.end() ? 0 : heardRange(0, media->durationSamples, clip.speed).end;
            source = {file, known ? MediaStatus::ready : inspect(file, rate, length), std::move(found->inUse)};
        }
    return plan;
}

PlaybackEngine::Impl::OpenReaders PlaybackEngine::Impl::commitStretched(std::map<SongAtSpeed, Source> &&plan)
{
    OpenReaders readers;
    stretched = std::move(plan);
    auto &cache = engine.getAudioFileManager().cache;
    for (const auto &[song, source] : stretched)
        if (source.status == MediaStatus::ready)
        {
            auto &open = opened[source.file];
            // An answer without it does not take back the copy of a file that is still open.
            if (source.inUse)
                open.inUse = source.inUse;
            // Held before asking, or Tracktion could close the file right after the answer.
            const te::AudioFile audio(engine, source.file);
            readers.push_back(cache.createReader(audio));
            // Before any clip has it, so that a change under the cursor leaves no gap.
            if (!cache.hasMappedReader(audio, 0) && !map(source.file, readers))
                markGone(source.file);
        }
    return readers;
}

PlaybackEngine::Impl::OpenReaders PlaybackEngine::Impl::holdOriginals(const ProjectSnapshot &snapshot)
{
    std::set<juce::File> originals;
    for (const auto &track : snapshot.tracks)
        for (const auto &clip : track.clips)
        {
            if (clip.speed != 1.0)
                continue;
            const auto &source = sources.at(clip.mediaId);
            if (source.status == MediaStatus::ready)
                originals.insert(source.file);
        }
    OpenReaders readers;
    auto &cache = engine.getAudioFileManager().cache;
    for (const auto &file : originals)
    {
        // Held before asking, or Tracktion could close the file right after the answer.
        const te::AudioFile audio(engine, file);
        readers.push_back(cache.createReader(audio));
        // Before any clip has it, so that a change under the cursor leaves no gap.
        if (!cache.hasMappedReader(audio, 0) && !map(file, readers))
            markGone(file);
    }
    return readers;
}

const PlaybackEngine::Impl::Source &PlaybackEngine::Impl::sourceOf(const Clip &clip) const
{
    return clip.speed == 1.0 ? sources.at(clip.mediaId) : stretched.at({clip.mediaId, clip.speed});
}

// Whether a graph may read the file now or within some samples. With the sound stopped, a play or a seek can come at
// any moment, so any graph that has the file counts.
bool PlaybackEngine::Impl::mayBeRead(const juce::File &file, std::int64_t ahead) const
{
    const auto state = opened.find(file);
    if (state == opened.end() || !state->second.played)
        return false;
    if (!edit->getTransport().isPlaying())
        return true;
    const auto inside = [&, places = *state->second.played](std::int64_t sample) {
        return sample + ahead >= places.start && sample < places.end;
    };
    // The next sample is already the target of a seek that the graph may not have received.
    const auto *context = edit->getCurrentPlaybackContext();
    return inside(transport.next()) || (context && inside(te::toSamples(context->getPosition(), rate)));
}

// Adds where the clips are now to the places of each file.
void PlaybackEngine::Impl::notePlaces()
{
    for (const auto &[id, instance] : clips)
    {
        const auto start = static_cast<std::int64_t>(startSample(instance.model.startBeat, rate, tempo.bpm));
        const auto end = start + heardRange(instance.model).length();
        auto &places = opened[instance.file].played;
        places =
            places ? HeardRange{std::min(places->start, start), std::max(places->end, end)} : HeardRange{start, end};
    }
}

void PlaybackEngine::Impl::closeLater()
{
    closerTicks = 0;
    closer.startTimer(500);
}

// Lets go of the files that no clip plays any more, with the sound playing.
void PlaybackEngine::Impl::closeUnused()
{
    // Tracktion built the graph of the last edit milliseconds after it, so only the places of now count.
    isGraphLate = false;
    held.clear();
    for (auto &[file, state] : opened)
        state.played.reset();
    notePlaces();
    // It keeps the graph before that one until another comes, and with it the files.
    const int tick = closerTicks++;
    const auto &cache = engine.getAudioFileManager().cache;
    bool waiting = false;
    for (auto it = opened.begin(); it != opened.end();)
    {
        auto &[file, state] = *it;
        const bool closed = !state.played && tick > 0 && !cache.hasMappedReader(te::AudioFile(engine, file), 0);
        // Tracktion also answers that a file is closed when it is busy with it for a moment.
        state.closedChecks = closed ? state.closedChecks + 1 : 0;
        if (state.closedChecks == 2)
        {
            it = opened.erase(it);
            continue;
        }
        waiting = waiting || !state.played;
        ++it;
    }
    if (!waiting)
        closer.stopTimer();
    else if (tick % 10 == 0)
        // The same graph again, which the sound does not notice. Once is enough unless something held it back.
        edit->restartPlayback();
}

void PlaybackEngine::Impl::updateClip(const Clip &model, const Id &trackId, bool bpmChanged)
{
    auto &source = sourceOf(model);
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
    if (wave && !bpmChanged && it->second.model == model)
        return;

    const auto seconds = [this](std::int64_t n) { return te::TimeDuration::fromSeconds(double(n) / rate); };
    const double start = startSample(model.startBeat, rate, tempo.bpm);
    const auto heard = heardRange(model);
    const te::ClipPosition pos{{te::TimePosition::fromSeconds(start / rate), seconds(heard.length())},
                               seconds(heard.start)};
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
    PlaybackGain::publish(edit->getMasterPluginList(), snapshot.master.volumeDb, snapshot.master.effects,
                          snapshot.master.automation, rate);
    // The time signature only groups beats into bars. It moves neither the clips nor what is playing.
    const bool bpmChanged = tempo.bpm != snapshot.tempo.bpm;
    if (tempo != snapshot.tempo)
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
        if (bpmChanged)
            transport.tempoChanged();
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
        PlaybackGain::publish(track->pluginList, model.mixer.volumeDb, model.effects, model.automation, rate);
        const auto order = te::getAudioTracks(*edit);
        if (order.indexOf(track.get()) != order.indexOf(previous) + 1)
            edit->moveTrack(track.get(), point);
        previous = track.get();
        if (track->getName().toStdString() != model.name)
            track->setName(model.name);
        for (const auto &clip : model.clips)
        {
            // The original in place of a missing stretched file would be out of time, so the clip is silent.
            if (sourceOf(clip).status != MediaStatus::ready)
                continue;
            wantedClips.insert(clip.id);
            updateClip(clip, model.id, bpmChanged);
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
    notePlaces();
    closeLater();
    edit->getUndoManager().clearUndoHistory();
}

PlaybackEngine::PlaybackEngine(ResolvePath fn, int block, FindStretched finder, MissingFiles policy)
    : impl(std::make_unique<Impl>(std::move(fn), block, std::move(finder), policy))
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
            if (!std::isfinite(start) || start + double(heardRange(clip).length()) > limit)
                throw std::out_of_range("Clip exceeds engine timeline");
        }
    // Tracktion may reject an insertion or a move after other changes took
    // effect. Never reconcile a subsequent snapshot against a partial Edit.
    const bool open = impl->rebuild || !impl->edit || impl->project != snapshot.id || impl->rate != snapshot.sampleRate;
    impl->rebuild = true;
    // Nothing is closed in the middle of a change, or after one that failed.
    impl->closer.stopTimer();
    if (open)
        impl->open(snapshot);
    auto plan = impl->planMedia(snapshot, replaced);
    auto stretched = impl->planStretched(snapshot);
    auto &transport = impl->edit->getTransport();
    const auto affects = [&](const std::set<juce::File> &files, std::int64_t ahead) {
        return std::ranges::any_of(files, [&](const auto &file) { return impl->mayBeRead(file, ahead); });
    };
    // Changing an open file takes the graph down, which interrupts all the sound, so it is only for what is heard.
    // A removed file stays open while a graph has it, so a song that starts while this runs is still whole. A replaced
    // one is opened again right here, and the graph that knows the new one can take 0.8 s with 202 tracks (ADR 0009).
    const bool wasContextActive = !plan.unchanged && transport.isPlayContextActive() &&
                                  (affects(plan.removed, 0) || affects(plan.invalidated, 2 * impl->rate));
    const bool wasPlaying = wasContextActive && transport.isPlaying();
    if (wasPlaying)
        impl->transport.suspendForMediaChange();
    Impl::OpenReaders readers;
    const auto hold = [&](Impl::OpenReaders &&more) {
        readers.insert(readers.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    };
    if (wasContextActive)
    {
        // The graph takes its readers with it, also those of the songs that do not change.
        hold(impl->holdPlayed(plan));
        // Synchronously unregisters the context (DeviceManager::contextLock) and destroys
        // the node graph (LockFreeMultiThreadedNodePlayer::clearNode), so no audio thread
        // reads any CachedFile while the cache is updated below.
        transport.freePlaybackContext();
    }
    const bool noGraph = !transport.isPlayContextActive();
    if (noGraph)
        for (auto &[file, state] : impl->opened)
            state.played.reset();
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
        hold(impl->commitMedia(std::move(plan), snapshot, noGraph));
    }
    hold(impl->commitStretched(std::move(stretched)));
    hold(impl->holdOriginals(snapshot));
    impl->sync(snapshot);
    if (wasContextActive)
    {
        // After unregistering the old graph, a seek is either still requested
        // or has been acknowledged by a completed callback (#84).
        const auto next = impl->transport.next();
        transport.setPosition(te::TimePosition::fromSamples(next, impl->rate));
        transport.ensureContextAllocated(false);
        if (wasPlaying)
        {
            impl->transport.resume(next);
            transport.play(false);
        }
    }
    // Without an interruption, Tracktion only builds the new graph after this returns. closeUnused() lets go of them.
    impl->held = std::move(readers);
    impl->rebuild = false;
    impl->isGraphLate = true;
}

MediaStatus PlaybackEngine::mediaStatus(const Id &id) const
{
    auto it = impl->sources.find(id);
    return it == impl->sources.end() ? MediaStatus::unknown : it->second.status;
}

std::vector<Id> PlaybackEngine::missingMedia() const
{
    std::vector<Id> missing;
    for (const auto &[id, source] : impl->sources)
        if (source.status == MediaStatus::missing || source.status == MediaStatus::unreadable)
            missing.push_back(id);
    return missing;
}

std::vector<PlaybackEngine::Stretched> PlaybackEngine::stretched() const
{
    std::vector<Stretched> all;
    for (const auto &[song, source] : impl->stretched)
        all.push_back({song.first, song.second, source.status});
    return all;
}

void PlaybackEngine::prepare()
{
    if (!impl->edit)
        throw std::logic_error("No project loaded");
    impl->transport.prepare(impl->rate);
    impl->limiter = MasterLimiter(impl->rate);
    auto &dm = impl->engine.getDeviceManager();
    dm.dispatchPendingUpdates();
    if (auto *out = dm.getDefaultWaveOutDevice())
        dm.setDeviceEnabled(*out, true);
    dm.dispatchPendingUpdates();
    auto &transport = impl->edit->getTransport();
    transport.ensureContextAllocated(true);
    impl->edit->restartPlayback();
    // Not in the middle of the preparation.
    if (impl->closer.isTimerRunning())
        impl->closeLater();
}
void PlaybackEngine::play()
{
    if (!impl->edit)
        throw std::logic_error("No project loaded");
    auto &transport = impl->edit->getTransport();
    if (position().state == State::playing && transport.isPlaying())
        return;
    const auto next = impl->transport.next();
    impl->buildGraphFor(next);
    transport.setPosition(te::TimePosition::fromSamples(next, impl->rate));
    impl->transport.resume(next);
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
    // Before the request, because the sound only goes to the new place when both are there.
    impl->buildGraphFor(sample);
    impl->transport.request(sample, position().state);
    const auto target = te::TimePosition::fromSamples(sample, impl->rate);
    auto &transport = impl->edit->getTransport();
    // The message-thread position may still equal the last seek target.
    if (transport.getPosition() == target && impl->edit->getCurrentPlaybackContext())
        impl->edit->getCurrentPlaybackContext()->postPosition(target);
    else
        transport.setPosition(target);
    impl->transport.confirmPosted();
}
PlaybackEngine::Position PlaybackEngine::position() const noexcept
{
    return impl->transport.position();
}
int PlaybackEngine::sampleRate() const noexcept
{
    return impl->rate;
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
        const int count = std::min(frames, impl->block);
        float *channels[]{left, right};
        juce::AudioBuffer<float> view(channels, 2, count);
        view.clear();
        impl->transport.begin();
        impl->hosted.processBlock(view, impl->midi);
        impl->transport.finish(channels, count, &impl->limiter);
        impl->limiter.process(channels, count, channels);
        left += count;
        right += count;
        frames -= count;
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
    // Room for the limiter's delay, filled with silence that pushes out the last frames.
    for (auto &channel : output)
        channel.resize(frames + MasterLimiter::lookAhead);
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
    PlaybackGain::beginRender(impl->edit->getMasterPluginList());
    for (const auto &[id, track] : impl->tracks)
        PlaybackGain::beginRender(track->pluginList);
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
    // A limiter of its own, so a render neither hears nor disturbs the live one.
    MasterLimiter(impl->rate).process(channels, frames + MasterLimiter::lookAhead, channels);
    for (auto &channel : output)
        channel.erase(channel.begin(), channel.begin() + MasterLimiter::lookAhead);
    return output;
}
} // namespace deejai
