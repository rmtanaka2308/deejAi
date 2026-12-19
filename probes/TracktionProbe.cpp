#include "Fixture.h"
#include "Observe.h"
#include "Wasapi.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string_view>
#include <thread>
#include <tracktion_engine/tracktion_engine.h>
#include <vector>

namespace te = tracktion;

namespace
{

class ProbeEngineBehaviour final : public te::EngineBehaviour
{
  public:
    bool autoInitialiseDeviceManager() override
    {
        return false;
    }
    bool addSystemAudioIODeviceTypes() override
    {
        return false;
    }
};

class ProbePropertyStorage final : public te::PropertyStorage
{
  public:
    explicit ProbePropertyStorage(const juce::File &folder)
        : te::PropertyStorage("deejai_tracktion_probe"), tempFolder(folder)
    {
    }

    void flushSettingsToDisk() override
    {
    }
    juce::File getAppPrefsFolder() override
    {
        return tempFolder;
    }

  private:
    juce::File tempFolder;
};

struct TempWorkspace
{
    juce::File dir;
    juce::File wavFile;
    juce::File editFile;
    juce::File renderFile;

    TempWorkspace()
    {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile("deejai_f04_tracktion_" + juce::Uuid().toDashedString());
        dir.createDirectory();
        wavFile = dir.getChildFile("fixture.wav");
        editFile = dir.getChildFile("probe.tracktionedit");
        renderFile = dir.getChildFile("render.wav");
    }

    ~TempWorkspace()
    {
        dir.deleteRecursively();
    }
};

struct MoveClipCommand
{
    te::EditItemID clipId;
    double targetBeats = 0.0;
    double previousBeats = 0.0;
    bool executed = false;

    static double beatsToSeconds(const te::Edit &edit, double beats)
    {
        return edit.tempoSequence.toTime(te::BeatPosition::fromBeats(beats)).inSeconds();
    }

    static double secondsToBeats(const te::Edit &edit, te::TimePosition pos)
    {
        return edit.tempoSequence.toBeats(pos).inBeats();
    }

    te::Clip *findClip(te::Edit &edit) const
    {
        return te::findClipForID(edit, clipId);
    }

    bool execute(te::Edit &edit)
    {
        if (targetBeats < 0.0 || !std::isfinite(targetBeats))
            return false;
        auto *clip = findClip(edit);
        if (!clip)
            return false;
        previousBeats = secondsToBeats(edit, clip->getPosition().getStart());
        edit.getUndoManager().beginNewTransaction("move_clip");
        const auto newStart = te::TimePosition::fromSeconds(beatsToSeconds(edit, targetBeats));
        clip->setStart(newStart, false, true);
        executed = true;
        return true;
    }

    bool undo(te::Edit &edit)
    {
        if (!executed)
            return false;
        if (!edit.getUndoManager().canUndo())
            return false;
        return edit.getUndoManager().undo();
    }

    bool redo(te::Edit &edit)
    {
        if (!executed)
            return false;
        if (!edit.getUndoManager().canRedo())
            return false;
        return edit.getUndoManager().redo();
    }
};

struct TracktionSession
{
    TempWorkspace workspace;
    std::unique_ptr<te::Engine> engine;
    std::unique_ptr<te::Edit> edit;
    te::WaveAudioClip *clip = nullptr;
    te::HostedAudioDeviceInterface *audioIf = nullptr;

    explicit TracktionSession(const Fixture &fixture)
    {
        if (!fixture.writeWavTo(workspace.wavFile))
            throw std::runtime_error("Failed to write temporary fixture WAV");

        engine = std::make_unique<te::Engine>(std::make_unique<ProbePropertyStorage>(workspace.dir), nullptr,
                                              std::make_unique<ProbeEngineBehaviour>());

        auto &hosted = engine->getDeviceManager().getHostedAudioDeviceInterface();
        te::HostedAudioDeviceInterface::Parameters params;
        params.sampleRate = Fixture::rate;
        params.blockSize = Fixture::block;
        params.useMidiDevices = false;
        params.inputChannels = 0;
        params.outputChannels = 2;
        hosted.initialise(params);
        hosted.prepareToPlay(Fixture::rate, Fixture::block);
        audioIf = &hosted;

        edit = te::createEmptyEdit(*engine, workspace.editFile);
        edit->tempoSequence.getTempos()[0]->setBpm(Fixture::bpm);
        edit->ensureNumberOfAudioTracks(1);
        auto tracks = te::getAudioTracks(*edit);
        if (tracks.isEmpty())
            throw std::runtime_error("Failed to create audio track");

        const te::TimeRange range(te::TimePosition::fromSeconds(0.0),
                                  te::TimeDuration::fromSeconds(static_cast<double>(Fixture::frames) / Fixture::rate));
        auto inserted = tracks[0]->insertWaveClip("fixture", workspace.wavFile, {range, {}}, false);
        if (!inserted)
            throw std::runtime_error("Failed to insert wave clip");
        clip = inserted.get();
        // Match unity gain and avoid pan-law attenuation for exact sample comparison.
        clip->setGainDB(0.0f);
        // false = default audio device (true would route to default MIDI device).
        tracks[0]->getOutput().setOutputToDefaultDevice(false);
        edit->playInStopEnabled = false;
        edit->getTransport().ensureContextAllocated(true);
    }

    ~TracktionSession()
    {
        if (edit)
            edit->getTransport().stop(false, false);
        edit.reset();
        engine.reset();
    }

    // A new block size makes Tracktion rebuild its device list, which leaves the output disabled.
    void enableOutput()
    {
        waitForBuffering();
        if (auto *waveOut = engine->getDeviceManager().getDefaultWaveOutDevice())
            engine->getDeviceManager().setDeviceEnabled(*waveOut, true);
        edit->getTransport().ensureContextAllocated(true);
        edit->restartPlayback();
        waitForBuffering();
    }

    void waitForBuffering()
    {
        // Pump the message loop so Tracktion finishes async graph/context and reader setup.
        for (int i = 0; i < 30; ++i)
        {
            juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
        }
    }

    std::vector<float> renderOfflineRange(double durationSeconds)
    {
        if (workspace.renderFile.existsAsFile())
            workspace.renderFile.deleteFile();
        te::Renderer::Parameters params(*edit);
        params.destFile = workspace.renderFile;
        params.audioFormat = engine->getAudioFileFormatManager().getWavFormat();
        params.bitDepth = 32;
        params.blockSizeForAudio = Fixture::block;
        params.sampleRateForAudio = Fixture::rate;
        params.time = te::TimeRange(te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(durationSeconds));
        params.tracksToDo = te::toBitSet(te::getAllTracks(*edit));
        params.mustRenderInMono = true;
        params.canRenderInMono = true;
        params.usePlugins = false;
        params.useMasterPlugins = false;
        params.ditheringEnabled = false;
        params.checkNodesForAudio = false;

        if (auto task = te::render_utils::createRenderTask(params, "probe", nullptr, nullptr))
        {
            while (task->runJob() == juce::ThreadPoolJob::jobNeedsRunningAgain)
            {
            }
        }
        if (!workspace.renderFile.existsAsFile())
            return {};

        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader(
            format.createReaderFor(workspace.renderFile.createInputStream().release(), true));
        if (!reader)
            return {};

        const int numSamples = static_cast<int>(reader->lengthInSamples);
        juce::AudioBuffer<float> buf(1, numSamples);
        if (!reader->read(&buf, 0, numSamples, 0, true, false))
            return {};

        std::vector<float> out(static_cast<std::size_t>(numSamples));
        for (int i = 0; i < numSamples; ++i)
            out[static_cast<std::size_t>(i)] = buf.getSample(0, i);
        return out;
    }
};

struct ErrorStats
{
    float maxError = 0.0f;
    double rmsError = 0.0;
};

ErrorStats compareRange(const std::vector<float> &actual, std::size_t actualOffset, const std::vector<float> &expected,
                        std::size_t expectedOffset, std::size_t count)
{
    ErrorStats stats;
    double sq = 0.0;
    for (std::size_t i = 0; i < count; ++i)
    {
        const float a = (actualOffset + i < actual.size()) ? actual[actualOffset + i] : 0.0f;
        const float e = (expectedOffset + i < expected.size()) ? expected[expectedOffset + i] : 0.0f;
        const float diff = std::abs(a - e);
        stats.maxError = std::max(stats.maxError, diff);
        sq += static_cast<double>(diff) * static_cast<double>(diff);
    }
    stats.rmsError = count > 0 ? std::sqrt(sq / static_cast<double>(count)) : 0.0;
    return stats;
}

float maxAbsInRange(const std::vector<float> &samples, std::size_t start, std::size_t count)
{
    float peak = 0.0f;
    for (std::size_t i = 0; i < count && start + i < samples.size(); ++i)
        peak = std::max(peak, std::abs(samples[start + i]));
    return peak;
}

struct TracktionCallback final : juce::AudioIODeviceCallback
{
    TracktionSession &session;
    juce::AudioBuffer<float> buffer{2, Fixture::block};
    juce::MidiBuffer midi;
    int callbacks = 0;

    explicit TracktionCallback(TracktionSession &s) : session(s)
    {
    }

    void audioDeviceAboutToStart(juce::AudioIODevice *device) override
    {
        const double rate = device ? device->getCurrentSampleRate() : Fixture::rate;
        const int block = device ? device->getCurrentBufferSizeSamples() : Fixture::block;
        buffer.setSize(2, std::max(block, Fixture::block), false, true, true);
        session.audioIf->prepareToPlay(rate, block);
        session.enableOutput();
        auto &transport = session.edit->getTransport();
        transport.setLoopRange(
            te::TimeRange(te::TimePosition::fromSeconds(0.0),
                          te::TimeDuration::fromSeconds(static_cast<double>(Fixture::frames) / Fixture::rate)));
        transport.looping = true;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        callbacks = 0;
    }

    void audioDeviceStopped() override
    {
        session.edit->getTransport().stop(false, false);
    }

    void audioDeviceIOCallbackWithContext(const float *const *, int, float *const *outputs, int channels, int frames,
                                          const juce::AudioIODeviceCallbackContext &) override
    {
        ++callbacks;
        midi.clear();
        if (buffer.getNumSamples() >= frames)
        {
            buffer.clear(0, frames);
            juce::AudioBuffer<float> view(buffer.getArrayOfWritePointers(), 2, frames);
            session.audioIf->processBlock(view, midi);
            for (int ch = 0; ch < channels; ++ch)
            {
                if (!outputs[ch])
                    continue;
                const int srcCh = std::min(ch, 1);
                std::copy_n(view.getReadPointer(srcCh), frames, outputs[ch]);
            }
        }
        else
        {
            for (int ch = 0; ch < channels; ++ch)
                if (outputs[ch])
                    std::fill_n(outputs[ch], frames, 0.0f);
        }
    }
};

int runOffline(const Fixture &fixture, const ControlReport &controls)
{
    TracktionSession session(fixture);
    session.waitForBuffering();

    // 1. Hosted real-time callback measurement (allocations, locks, waits)
    // Run BEFORE offline render so Renderer::ScopedRenderStatus doesn't tear down the context.
    auto &dm = session.engine->getDeviceManager();
    session.enableOutput();
    auto &transport = session.edit->getTransport();
    transport.setLoopRange(te::TimeRange(te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(1.0)));
    transport.looping = true;
    transport.setPosition(te::TimePosition::fromSeconds(0.0));
    transport.play(false);
    session.waitForBuffering();
    auto *epc = transport.getCurrentPlaybackContext();
    const bool contextAllocated = epc != nullptr;
    const bool isPlaying = transport.isPlaying();
    const bool ctxPlaying = epc && epc->isPlaying();
    const int waveOutputs = dm.getNumWaveOutDevices();
    const bool waveOutEnabled = dm.getDefaultWaveOutDevice() && dm.getDefaultWaveOutDevice()->isEnabled();
    auto *track0 = te::getAudioTracks(*session.edit)[0];
    const bool hasOutputDev = track0 && track0->getOutput().getOutputDevice(false) != nullptr;
    const bool trackMuted = track0 && track0->isMuted(true);
    const bool hasAudioDev = dm.deviceManager.getCurrentAudioDevice() != nullptr;
    const bool playCtxActive = transport.isPlayContextActive();
    const int numOutCh =
        dm.deviceManager.getCurrentAudioDevice()
            ? dm.deviceManager.getCurrentAudioDevice()->getActiveOutputChannels().countNumberOfSetBits()
            : -1;
    const double posBeforeCallbacks = epc ? epc->getPosition().inSeconds() : -1.0;

    juce::AudioBuffer<float> blockBuffer(2, Fixture::block);
    juce::MidiBuffer midi;
    // Warm up a few blocks (cold start) separately from steady-state, pumping messages
    // beforehand so the audio graph is active during measurement.
    Counts coldCounts;
    int coldCallbacks = 0;
    for (int i = 0; i < 4; ++i)
    {
        blockBuffer.clear();
        midi.clear();
        activeCounts = &coldCounts;
        session.audioIf->processBlock(blockBuffer, midi);
        activeCounts = nullptr;
        ++coldCallbacks;
    }
    session.waitForBuffering();
    transport.setPosition(te::TimePosition::fromSeconds(0.0));
    blockBuffer.clear();
    midi.clear();
    session.audioIf->processBlock(blockBuffer, midi);
    session.waitForBuffering();

    Counts steadyCounts;
    std::vector<float> callbackOut(static_cast<std::size_t>(Fixture::frames), 0.0f);
    int steadyCallbacks = 0;
    double midPosS = -1.0;
    for (int offset = 0; offset < Fixture::frames; offset += Fixture::block)
    {
        const int count = std::min(Fixture::block, Fixture::frames - offset);
        blockBuffer.clear();
        midi.clear();
        juce::AudioBuffer<float> view(blockBuffer.getArrayOfWritePointers(), 2, count);
        activeCounts = &steadyCounts;
        session.audioIf->processBlock(view, midi);
        activeCounts = nullptr;
        ++steadyCallbacks;
        if (steadyCallbacks == 94 && epc)
            midPosS = epc->getPosition().inSeconds();
        for (int i = 0; i < count; ++i)
            callbackOut[static_cast<std::size_t>(offset + i)] =
                std::abs(view.getSample(0, i)) >= std::abs(view.getSample(1, i)) ? view.getSample(0, i)
                                                                                 : view.getSample(1, i);
    }
    const double posAfterCallbacks = epc ? epc->getPosition().inSeconds() : -1.0;
    const float callbackPeak = maxAbsInRange(callbackOut, 0, static_cast<std::size_t>(Fixture::frames));
    const double callbackPeakRatioDb =
        (callbackPeak > 0.0f) ? (20.0 * std::log10(static_cast<double>(callbackPeak) / (Fixture::peakInt16 / 32768.0)))
                              : -999.0;
    transport.stop(false, false);

    // 2. Offline file render comparison
    const auto rendered = session.renderOfflineRange(1.0);
    const auto renderErr = compareRange(rendered, 0, fixture.reference, 0, static_cast<std::size_t>(Fixture::frames));
    const float renderPeak = maxAbsInRange(rendered, 0, static_cast<std::size_t>(Fixture::frames));

    // 3. Minimal command bus test: move clip to beat 2 (1.0 s at 120 BPM), undo, redo
    const auto renderBefore = session.renderOfflineRange(2.0);
    const double posInitial = MoveClipCommand::secondsToBeats(*session.edit, session.clip->getPosition().getStart());

    MoveClipCommand cmd;
    cmd.clipId = session.clip->itemID;
    cmd.targetBeats = 2.0;

    const bool execOk = cmd.execute(*session.edit);
    const double posAfterMove = MoveClipCommand::secondsToBeats(*session.edit, session.clip->getPosition().getStart());
    const auto renderMoved = session.renderOfflineRange(2.0);

    const bool undoOk = cmd.undo(*session.edit);
    const double posAfterUndo = MoveClipCommand::secondsToBeats(*session.edit, session.clip->getPosition().getStart());
    const auto renderUndone = session.renderOfflineRange(2.0);

    const bool redoOk = cmd.redo(*session.edit);
    const double posAfterRedo = MoveClipCommand::secondsToBeats(*session.edit, session.clip->getPosition().getStart());
    const auto renderRedone = session.renderOfflineRange(2.0);

    const float movedFirstHalfPeak = maxAbsInRange(renderMoved, 0, static_cast<std::size_t>(Fixture::frames));
    const auto movedSecondHalfErr = compareRange(renderMoved, static_cast<std::size_t>(Fixture::frames),
                                                 fixture.reference, 0, static_cast<std::size_t>(Fixture::frames));
    const auto undoErr = compareRange(renderUndone, 0, renderBefore, 0, renderBefore.size());
    const auto redoErr = compareRange(renderRedone, 0, renderMoved, 0, renderMoved.size());

    std::cout << std::setprecision(7);
    std::cout << "{\"engine\":\"tracktion\"" << ",\"version\":\"" << te::Engine::getVersion() << "\""
              << ",\"frames\":" << Fixture::frames << ",\"rendered_frames\":" << rendered.size()
              << ",\"render_peak\":" << renderPeak << ",\"render_max_error\":" << renderErr.maxError
              << ",\"render_rms_error\":" << renderErr.rmsError
              << ",\"context_allocated\":" << (contextAllocated ? "true" : "false")
              << ",\"is_playing\":" << (isPlaying ? "true" : "false")
              << ",\"ctx_playing\":" << (ctxPlaying ? "true" : "false") << ",\"wave_outputs\":" << waveOutputs
              << ",\"wave_out_enabled\":" << (waveOutEnabled ? "true" : "false")
              << ",\"has_output_dev\":" << (hasOutputDev ? "true" : "false")
              << ",\"track_muted\":" << (trackMuted ? "true" : "false")
              << ",\"has_audio_dev\":" << (hasAudioDev ? "true" : "false")
              << ",\"play_ctx_active\":" << (playCtxActive ? "true" : "false") << ",\"num_out_ch\":" << numOutCh
              << ",\"pos_before_cb_s\":" << posBeforeCallbacks << ",\"pos_mid_cb_s\":" << midPosS
              << ",\"pos_after_cb_s\":" << posAfterCallbacks << ",\"callback_peak\":" << callbackPeak
              << ",\"callback_peak_vs_ref_db\":" << callbackPeakRatioDb << ",\"cold_callbacks\":" << coldCallbacks
              << ",\"cold_audio_thread\":";
    writeCountsJson(std::cout, coldCounts);
    std::cout << ",\"steady_callbacks\":" << steadyCallbacks << ",\"steady_audio_thread\":";
    writeCountsJson(std::cout, steadyCounts);
    std::cout << ",\"move_clip\":{\"exec_ok\":" << (execOk ? "true" : "false")
              << ",\"undo_ok\":" << (undoOk ? "true" : "false") << ",\"redo_ok\":" << (redoOk ? "true" : "false")
              << ",\"pos_initial_beats\":" << posInitial << ",\"pos_after_move_beats\":" << posAfterMove
              << ",\"pos_after_undo_beats\":" << posAfterUndo << ",\"pos_after_redo_beats\":" << posAfterRedo
              << ",\"moved_first_half_peak\":" << movedFirstHalfPeak
              << ",\"moved_second_half_max_error\":" << movedSecondHalfErr.maxError
              << ",\"undo_diff_max_error\":" << undoErr.maxError << ",\"redo_diff_max_error\":" << redoErr.maxError
              << "}" << ",\"controls\":";
    controls.writeJson(std::cout);
    std::cout << "}\n";

    const bool moveOk = execOk && undoOk && redoOk && std::abs(posInitial - 0.0) < 1e-6 &&
                        std::abs(posAfterMove - 2.0) < 1e-6 && std::abs(posAfterUndo - 0.0) < 1e-6 &&
                        std::abs(posAfterRedo - 2.0) < 1e-6 && movedFirstHalfPeak <= 1e-6f &&
                        undoErr.maxError <= 1e-6f && redoErr.maxError <= 1e-6f;
    constexpr float renderTolerance = 1e-7f;
    return (rendered.size() == static_cast<std::size_t>(Fixture::frames) && renderErr.maxError <= renderTolerance &&
            callbackPeak > 0.001f && contextAllocated && isPlaying && ctxPlaying && hasOutputDev && moveOk &&
            controls.allRequiredPassed())
               ? 0
               : 1;
}

} // namespace

int main(int argc, char **argv)
{
    initObserver();
    const auto controls = runControls();
    juce::ScopedJuceInitialiser_GUI init;
    Fixture fixture;
    if (argc == 1)
        return runOffline(fixture, controls);
#if JUCE_WINDOWS
    if (argc >= 2 && std::string_view(argv[1]) == "--wasapi")
    {
        const int seconds = (argc >= 3) ? std::atoi(argv[2]) : 0;
        const int duration = seconds > 0 ? seconds : 5;
        const bool withInput = std::string_view(argv[argc - 1]) == "--with-input";
        TracktionSession session(fixture);
        session.waitForBuffering();
        TracktionCallback callback(session);
        return runWasapi("tracktion", callback, controls, duration, withInput);
    }
#endif
    return 2;
}
