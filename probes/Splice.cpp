#include "Splice.h"

#include "CommandBus.h"
#include "MediaImporter.h"
#include "PlatformFile.h"
#include "PlaybackEngine.h"
#include "TimeStretch.h"
#include "WavWriter.h"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iomanip>
#include <numbers>
#include <span>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace deejai::probe
{
namespace
{
namespace fs = std::filesystem;
using media::AudioAnalysis;

constexpr int kRate = 48000;
constexpr double kContextSeconds = 20; // of each song alone, before and after the transition
constexpr double kPeakDb = -1;

// A reason to stop that is ready to be read by the person.
struct Problem : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

struct TempFolder
{
    fs::path path;
    explicit TempFolder(const fs::path &parent) : path(parent / ("deejai-escuta-" + generateId()))
    {
        std::error_code error;
        if (!fs::create_directory(path, error))
            throw Problem("Não consegui criar a pasta temporária.");
    }
    ~TempFolder()
    {
        std::error_code error;
        fs::remove_all(path, error);
    }
    TempFolder(const TempFolder &) = delete;
    TempFolder &operator=(const TempFolder &) = delete;
};

std::string decimal(double value, int places = 1)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(places) << value;
    auto text = out.str();
    std::ranges::replace(text, '.', ',');
    return text;
}

// Minutes and seconds, as players show them, with one more digit: 1:07,3.
std::string clock(double samples)
{
    const auto tenths = std::llround(samples / kRate * 10);
    const auto seconds = tenths / 10 % 60;
    return std::to_string(tenths / 600) + (seconds < 10 ? ":0" : ":") + std::to_string(seconds) + "," +
           std::to_string(tenths % 10);
}

std::string beatCount(int beats)
{
    return std::to_string(beats) + (beats == 1 ? " batida" : " batidas");
}

std::string tempo(const AudioAnalysis &analysis)
{
    return analysis.beats.bpm > 0 ? decimal(analysis.beats.bpm) + " BPM" : "sem batida clara";
}

// "3,7% mais devagar".
std::string speedChange(double speed)
{
    return decimal(std::abs(speed - 1) * 100) + (speed < 1 ? "% mais devagar" : "% mais rápido");
}

std::string decodeProblem(media::DecodeErrorCode code)
{
    using enum media::DecodeErrorCode;
    switch (code)
    {
    case FileNotFoundOrAccess:
        return "o arquivo não existe ou não pode ser aberto.";
    case UnsupportedFormat:
    case NoAudioStream:
        return "o arquivo não tem um áudio que o programa conheça.";
    case CorruptedData:
        return "o arquivo está danificado.";
    case WriteFailed:
        return "faltou espaço ou permissão na pasta temporária.";
    default:
        return "erro interno.";
    }
}

struct Loaded
{
    fs::path wav;
    AudioAnalysis analysis;
};

Loaded load(const fs::path &source, const std::string &name, const fs::path &wav, const fs::path &folder)
{
    const auto decoded = media::decodeToWav({source, wav, kRate, {}, {}});
    if (!decoded.ok())
        throw Problem("Não consegui ler a " + name + ": " + decodeProblem(decoded.error->code));
    auto analyzed = media::analyzeAudio({wav, folder, media::detail::utf8ToPath(DEEJAI_BEAT_MODEL), {}});
    if (!analyzed.analysis)
        throw Problem("Não consegui analisar a " + name +
                      (analyzed.error->code == media::AnalyzeErrorCode::ModelUnavailable
                           ? ": o modelo de batidas não abriu (" + analyzed.error->message + ")."
                           : ": erro interno."));
    return {wav, std::move(*analyzed.analysis)};
}

std::string refusalText(const mix::Refusal &refusal, int beats)
{
    const std::string song = refusal.song == mix::Song::Outgoing ? "A primeira música" : "A segunda música";
    using enum mix::RefusalReason;
    switch (refusal.reason)
    {
    case NoClearBeat:
        return song + " não tem uma batida clara, então não dá para alinhar as duas.";
    case TempoChanges:
        return song + " muda de velocidade no meio, então não dá para alinhar as duas.";
    case NotFourBeatBars:
        return song + " não conta as batidas de 4 em 4, então não dá para achar o começo de um bloco.";
    case NoWholeBlock:
        return song + " não tem um trecho firme de " + beatCount(beats) +
               " para a transição. Uma transição menor pode dar certo.";
    case BeatsApart:
        return "As batidas ficariam até " + decimal(refusal.worstBeatErrorMs.value_or(0), 0) +
               " ms fora do lugar, e o limite é " + decimal(mix::kMaxBeatErrorMs, 0) +
               " ms. Soaria como uma batida dupla.";
    }
    return {};
}

// One clip of the project. Every length and position is in samples.
struct Part
{
    std::string name;
    fs::path wav;
    std::int64_t fileLength = 0;
    std::int64_t offset = 0; // in the file
    std::int64_t start = 0;  // in the output
    std::int64_t length = 0;
    double fadeIn = 0, fadeOut = 0;
};

struct Assembly
{
    double bpm = 0;
    Part first, second;
    // In the output, may fall between two samples.
    double fadeOutStart = 0;
};

std::int64_t round(double value)
{
    return std::llround(value);
}

// The first song until end, with some context before the point where it starts to fade.
Assembly leave(const Loaded &song, double fadeStart, double end, double bpm)
{
    Assembly result{.bpm = bpm};
    auto &part = result.first;
    part = {"Primeira música", song.wav, song.analysis.durationSamples};
    part.offset = std::max<std::int64_t>(0, round(fadeStart - kContextSeconds * kRate));
    part.length = std::min(part.fileLength, round(end)) - part.offset;
    result.fadeOutStart = std::max(0.0, fadeStart - static_cast<double>(part.offset));
    part.fadeOut = static_cast<double>(part.length) - result.fadeOutStart;
    // The WAV starts in the middle of the song.
    if (part.offset > 0)
        part.fadeIn = 0.5 * kRate;
    return result;
}

// The second song from its start on, with some context after it reaches full volume. The WAV stops in the middle of
// the song, so the last 2 s fade.
void enter(Assembly &assembly, Part part)
{
    part.name = "Segunda música";
    part.length = std::min(part.fileLength - part.offset, round(part.fadeIn + kContextSeconds * kRate));
    part.fadeIn = std::min(part.fadeIn, static_cast<double>(part.length));
    part.fadeOut = std::min(2.0 * kRate, static_cast<double>(part.length) - part.fadeIn);
    assembly.second = std::move(part);
}

Assembly assemble(const mix::AlignedTransition &plan, const Loaded &first, const Loaded &second, const fs::path &folder)
{
    const auto wav = folder / "stretched.wav";
    const auto stretched = media::stretchWav({second.wav, wav, plan.incomingSpeed, kRate, {}, {}});
    if (!stretched.ok())
        throw Problem("Não consegui mudar a velocidade da segunda música: " + stretched.error->message);
    const double length = plan.beats * plan.beatSamples;
    auto result = leave(first, plan.entrySample, plan.entrySample + length, plan.outgoingBpm);
    // The clip starts on a whole sample, so its offset takes the fraction. That is at most half a sample of error.
    const double lineUp = plan.entrySample - static_cast<double>(result.first.offset);
    const auto start = round(result.fadeOutStart);
    const double offset =
        static_cast<double>(plan.incomingStart) / plan.incomingSpeed + static_cast<double>(start) - lineUp;
    enter(result, {.wav = wav,
                   .fileLength = stretched.info->durationSamples,
                   .offset = std::max<std::int64_t>(0, round(offset)),
                   .start = start,
                   .fadeIn = length});
    return result;
}

Assembly assemble(const mix::FadeTransition &plan, const Loaded &first, const Loaded &second, const fs::path &)
{
    auto result = leave(first, plan.outgoingFadeStart, plan.outgoingEnd, plan.outgoingBpm);
    // One clip starts on the sample where the other ends, so the songs never overlap.
    enter(result, {.wav = second.wav,
                   .fileLength = second.analysis.durationSamples,
                   .offset = plan.incomingStart,
                   .start = result.first.length,
                   .fadeIn = plan.incomingFade});
    return result;
}

void saveWav(const fs::path &path, std::span<const float> interleaved)
{
    media::detail::WavWriter writer;
    std::string error;
    bool rf64 = false;
    if (!writer.open(path, kRate, 2, 0xFFFFFFFF, {}, error) ||
        !writer.writeInterleavedFrames(interleaved.data(), interleaved.size() / 2, error) ||
        !writer.finalize(rf64, error) || writer.publishNoOverwrite(path, error) != media::detail::PublishStatus::Ok)
        throw Problem("Não consegui gravar o WAV. Confira se a pasta existe e se há espaço.");
}

// A click on each beat of the first song while it plays. The model marks the beats in steps of 20 ms, so each click
// follows a line through the 16 beats around it, like the transition does.
Part makeClicks(const Part &song, std::span<const std::int64_t> beats, const fs::path &wav)
{
    constexpr std::size_t around = 16;
    std::vector<float> stereo(2 * static_cast<std::size_t>(song.length));
    for (std::size_t i = 0; i < beats.size() && beats.size() >= around; ++i)
    {
        const auto first = std::min(i - std::min(i, around / 2), beats.size() - around);
        const auto line = mix::fitBeats(beats.subspan(first, around));
        double beat = line.start + static_cast<double>(i - first) * line.period;
        // The line means nothing across a pause in the drums.
        if (std::abs(beat - static_cast<double>(beats[i])) > 0.03 * kRate)
            beat = static_cast<double>(beats[i]);
        const auto start = round(beat) - song.offset;
        for (std::int64_t n = std::max<std::int64_t>(0, -start); n < kRate / 100 && start + n < song.length; ++n)
        {
            const double seconds = static_cast<double>(n) / kRate;
            const double value = 0.4 * std::exp(-500 * seconds) * std::sin(2 * std::numbers::pi * 2500 * seconds);
            const auto at = 2 * static_cast<std::size_t>(start + n);
            stereo[at] = stereo[at + 1] = static_cast<float>(value);
        }
    }
    saveWav(wav, stereo);
    return {.name = "Clique", .wav = wav, .fileLength = song.length, .length = song.length};
}

std::vector<Command> commandsFor(double bpm, std::span<const Part> parts)
{
    std::vector<Command> commands{SetProjectTempoCommand{bpm}};
    const auto beats = [&](double samples) { return samples * bpm / (60.0 * kRate); };
    for (const auto &part : parts)
    {
        const auto mediaId = generateId(), track = generateId();
        // The project finds its media by file name in the temporary folder. The real assembly must not register a
        // stretched song like this: it is a cache of the original (ADR 0009).
        commands.push_back(
            ImportMediaCommand{mediaId, media::detail::pathToUtf8(part.wav.filename()), "", part.fileLength});
        commands.push_back(AddTrackCommand{track, part.name});
        commands.push_back(CreateClipCommand{.id = generateId(),
                                             .trackId = track,
                                             .mediaId = mediaId,
                                             .startBeat = beats(static_cast<double>(part.start)),
                                             .sourceOffsetSamples = part.offset,
                                             .lengthSamples = part.length,
                                             .fadeInBeats = beats(part.fadeIn),
                                             .fadeOutBeats = beats(part.fadeOut)});
    }
    return commands;
}

void require(const CommandResult &result)
{
    if (!result)
        throw Problem("Não consegui montar as duas músicas: " + result.error->message);
}

// Renders the project. While the master has no limiter (F1-8), lowers its volume until the peak fits.
std::vector<float> render(CommandBus &bus, const fs::path &folder, int frames, double &loweredDb)
{
    PlaybackEngine engine([&](const std::string &name) { return folder / media::detail::utf8ToPath(name); });
    for (;;)
    {
        const auto project = bus.snapshot();
        engine.apply(project);
        for (const auto &item : project.media)
            if (engine.mediaStatus(item.id) != MediaStatus::ready)
                throw Problem("O motor de áudio não abriu uma das músicas.");
        const auto [left, right] = engine.render(0, frames);
        std::vector<float> interleaved;
        interleaved.reserve(2 * left.size());
        float peak = 0;
        for (std::size_t i = 0; i < left.size(); ++i)
        {
            interleaved.insert(interleaved.end(), {left[i], right[i]});
            peak = std::max({peak, std::abs(left[i]), std::abs(right[i])});
        }
        const double over = 20 * std::log10(std::max(peak, 1e-6f)) - kPeakDb;
        // The second pass lands on the target, give or take the rounding of the samples.
        if (over < 0.01)
            return interleaved;
        loweredDb += std::ceil(over * 10) / 10;
        require(bus.execute(SetVolumeCommand{Id(kMasterOutputId), -loweredDb}));
    }
}

std::string describe(const mix::AlignedTransition &plan, const Assembly &assembly)
{
    std::string text;
    const double tempoRatio = plan.incomingBpm / plan.outgoingBpm;
    if (tempoRatio > 1.4 || tempoRatio < 0.7)
        text += std::string("A segunda tem ") + (tempoRatio > 1 ? "o dobro" : "a metade") +
                " da velocidade da primeira, o que conta como igual.\n";
    text += std::abs(plan.incomingSpeed - 1) < 0.0005
                ? "A segunda toca na velocidade original.\n"
                : "A segunda toca " + speedChange(plan.incomingSpeed) +
                      " que o original, sem mudar o tom, para acompanhar a primeira.\n";
    text += "A transição começa em " + clock(assembly.fadeOutStart) + " do WAV e termina em " +
            clock(assembly.fadeOutStart + plan.beats * plan.beatSamples) + ". São " + beatCount(plan.beats) +
            " com as duas juntas: a primeira abaixa enquanto a segunda sobe.\n";
    text += "Pior desencontro calculado entre as batidas: " + decimal(plan.worstBeatErrorMs, 0) + " ms.\n";
    return text;
}

std::string describe(const mix::FadeTransition &plan, const Assembly &assembly)
{
    const auto change = static_cast<double>(assembly.second.start);
    return "Mesmo contando o dobro e a metade como iguais, a segunda teria que mudar " +
           decimal(std::abs(plan.neededSpeed - 1) * 100) +
           "% de velocidade para acompanhar a primeira, e o limite é 6%. Por isso elas não tocam juntas, e cada uma "
           "fica "
           "na velocidade original.\n"
           "A transição começa em " +
           clock(assembly.fadeOutStart) + " do WAV e termina em " + clock(change + plan.incomingFade) +
           ". A primeira some até " + clock(change) + ", e ali a segunda começa a subir.\n";
}

SpliceReport splice(const SpliceOptions &options)
{
    const auto output = fs::absolute(options.output);
    if (fs::exists(media::detail::toNativeLongPath(output)))
        throw Problem("O arquivo de saída já existe. Escolha outro nome.");
    if (!fs::is_directory(media::detail::toNativeLongPath(output.parent_path())))
        throw Problem("A pasta onde o WAV seria gravado não existe.");
    const TempFolder temp(options.workFolder);
    const auto first = load(options.first, "primeira música", temp.path / "first.wav", temp.path / "analysis");
    const auto second = load(options.second, "segunda música", temp.path / "second.wav", temp.path / "analysis");

    SpliceReport report;
    report.text = "Primeira música: " + tempo(first.analysis) + ". Segunda música: " + tempo(second.analysis) + ".\n";
    report.plan = mix::planTransition(first.analysis, second.analysis, options.transition);
    if (const auto *refusal = std::get_if<mix::Refusal>(&*report.plan))
    {
        report.text += refusalText(*refusal, options.transition.beats) + "\nNenhum WAV foi gravado.\n";
        return report;
    }

    const auto assembly = std::visit(
        [&](const auto &plan) -> Assembly {
            if constexpr (std::is_same_v<std::decay_t<decltype(plan)>, mix::Refusal>)
                return {};
            else
            {
                auto result = assemble(plan, first, second, temp.path);
                report.text += describe(plan, result);
                return result;
            }
        },
        *report.plan);
    std::vector parts{assembly.first, assembly.second};
    if (options.clicks)
        parts.push_back(makeClicks(assembly.first, first.analysis.beats.beats, temp.path / "clicks.wav"));
    CommandBus bus;
    require(bus.executeGroup("Juntar duas músicas", commandsFor(assembly.bpm, parts)));
    saveWav(output,
            render(bus, temp.path, static_cast<int>(assembly.second.start + assembly.second.length), report.loweredDb));
    report.fadeOutStart = round(assembly.fadeOutStart);
    report.secondStart = assembly.second.start;
    if (report.loweredDb > 0)
        report.text += "O volume ficou " + decimal(report.loweredDb) + " dB mais baixo, para o som não estourar.\n";
    report.written = true;
    return report;
}
} // namespace

SpliceReport spliceSongs(const SpliceOptions &options)
{
    const juce::ScopedJuceInitialiser_GUI gui;
    SpliceReport failed;
    try
    {
        return splice(options);
    }
    catch (const Problem &problem)
    {
        failed.text = problem.what();
    }
    catch (const std::exception &error)
    {
        failed.text = std::string("Erro interno: ") + error.what();
    }
    failed.text += "\nNenhum WAV foi gravado.\n";
    return failed;
}
} // namespace deejai::probe
