#include "ClipFades.h"
#include "PlaybackImpl.h"
#include <set>

namespace deejai
{
namespace te = tracktion;
namespace
{
struct Behaviour final : te::EngineBehaviour
{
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

double startSample(const Clip &clip, int rate, double bpm)
{
    return std::round(clip.startBeat * 60.0 * rate / bpm);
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
      engine(std::make_unique<Settings>(workspace.folder), nullptr, std::make_unique<Behaviour>()),
      hosted(engine.getDeviceManager().getHostedAudioDeviceInterface())
{
    if (!resolve || block <= 0)
        throw std::invalid_argument("Invalid playback configuration");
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
    clips.clear();
    tracks.clear();
    edit.reset();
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
    edit->playInStopEnabled = false;
    // The hosted graph includes the default -3 dB master, unlike the offline graph.
    edit->getMasterVolumePlugin()->setVolumeDb(0.0f);
    for (auto *track : te::getAudioTracks(*edit))
        edit->deleteTrack(track);
    project = snapshot.id;
    tempo.bpm = 0;
}

void PlaybackEngine::Impl::updateMedia(const ProjectSnapshot &snapshot, const std::vector<Id> &replaced)
{
    sources.clear();
    std::set<juce::File> used;
    std::set<juce::File> invalidated;
    for (const auto &item : snapshot.media)
    {
        juce::File file;
        try
        {
            const auto path = resolve(item.path);
            if (path.is_absolute())
                file = juce::File(juce::String(path.c_str()));
        }
        catch (const std::filesystem::filesystem_error &)
        {
            sources.emplace(item.id, Source{{}, MediaStatus::unreadable});
            continue;
        }
        if (file == juce::File{})
        {
            sources.emplace(item.id, Source{{}, MediaStatus::missing});
            continue;
        }
        used.insert(file);
        auto [it, created] = files.try_emplace(file);
        auto &cached = it->second;
        const auto modified = file.getLastModificationTime();
        const bool notified = std::find(replaced.begin(), replaced.end(), item.id) != replaced.end();
        const bool changed = notified || (!created && (cached.hash != item.hash || cached.modified != modified));
        if (created || changed || cached.rate != rate || cached.status != MediaStatus::ready)
            cached = {item.hash, modified, rate, inspect(file, rate)};
        if (changed && invalidated.insert(file).second)
        {
            te::AudioFile audio(engine, file);
            auto &manager = engine.getAudioFileManager();
            manager.releaseFile(audio);
            if (cached.status == MediaStatus::ready)
                manager.validateFile(audio, true);
            if (edit->getTransport().isPlaying())
                edit->restartPlayback();
        }
        sources.emplace(item.id, Source{file, cached.status});
    }
    // A forgotten path can reappear after undo or a project switch, with new content.
    std::erase_if(files, [&](const auto &entry) {
        if (used.contains(entry.first))
            return false;
        engine.getAudioFileManager().releaseFile(te::AudioFile(engine, entry.first));
        return true;
    });
}

void PlaybackEngine::Impl::updateClip(const Clip &model, const Id &trackId, bool tempoChanged)
{
    auto &source = sources.at(model.mediaId);
    auto &track = *tracks.at(trackId);
    auto &instance = clips[model.id];
    auto &wave = instance.wave;
    if (wave && instance.file != source.file)
    {
        wave->removeFromParent();
        wave = nullptr;
    }
    if (wave && instance.track != trackId && !wave->moveTo(track))
        throw std::runtime_error("Cannot move clip");
    instance.track = trackId;
    if (wave && !tempoChanged && instance.model == model)
        return;

    const auto seconds = [this](std::int64_t n) { return te::TimeDuration::fromSeconds(double(n) / rate); };
    const double start = startSample(model, rate, tempo.bpm);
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
    instance.file = source.file;
    instance.model = model;
}

void PlaybackEngine::Impl::sync(const ProjectSnapshot &snapshot)
{
    const bool changed = tempo != snapshot.tempo;
    if (changed)
    {
        tempo = snapshot.tempo;
        auto &sequence = edit->tempoSequence;
        sequence.getTempos()[0]->set({}, tempo.bpm, 0, false);
        auto *sig = sequence.getTimeSig(0);
        sig->numerator = tempo.timeSignature.numerator;
        sig->denominator = tempo.timeSignature.denominator;
    }
    std::set<Id> wantedTracks, wantedClips;
    te::AudioTrack *previous = nullptr;
    for (const auto &model : snapshot.tracks)
    {
        wantedTracks.insert(model.id);
        auto &track = tracks[model.id];
        const te::TrackInsertPoint point(nullptr, previous);
        if (!track)
        {
            track = edit->insertNewAudioTrack(point, nullptr, false);
            if (!track)
                throw std::runtime_error("Cannot insert track");
            track->getOutput().setOutputToDefaultDevice(false);
        }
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
            if (startSample(clip, snapshot.sampleRate, snapshot.tempo.bpm) + clip.lengthSamples > limit)
                throw std::out_of_range("Clip exceeds engine timeline");
    if (!impl->edit || impl->project != snapshot.id || impl->rate != snapshot.sampleRate)
        impl->open(snapshot);
    impl->updateMedia(snapshot, replaced);
    impl->sync(snapshot);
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
    impl->edit->getTransport().play(false);
}
void PlaybackEngine::stop()
{
    if (impl->edit)
        impl->edit->getTransport().stop(false, false);
}
void PlaybackEngine::seek(std::int64_t sample)
{
    if (!impl->edit)
        throw std::logic_error("No project loaded");
    impl->edit->getTransport().setPosition(te::TimePosition::fromSeconds(double(sample) / impl->rate));
}
void PlaybackEngine::process(float *left, float *right) noexcept
{
    float *channels[]{left, right};
    juce::AudioBuffer<float> view(channels, 2, impl->block);
    view.clear();
    impl->hosted.processBlock(view, impl->midi);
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
    params.usePlugins = false;
    params.useMasterPlugins = false;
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
    return output;
}
} // namespace deejai
