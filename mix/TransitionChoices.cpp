#include "TransitionChoices.h"

#include "Passage.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace deejai::mix
{
namespace
{
std::string songToBlame(const Refusal &refusal)
{
    return refusal.song == Song::Incoming ? "a próxima música" : "a música atual";
}

std::string isTooShort(Song song)
{
    return std::string(song == Song::Outgoing ? "A música atual" : "A próxima música") + " é curta demais";
}

// Why the songs do not meet this way.
std::string whyBlocked(const TransitionPlan &plan)
{
    const auto *refusal = std::get_if<Refusal>(&plan);
    if (!refusal)
        return "As velocidades são distantes, e as batidas brigariam.";
    const auto song = songToBlame(*refusal);
    switch (refusal->reason)
    {
    case RefusalReason::NoClearBeat:
        return "Não dá para confiar nas batidas d" + song + ".";
    case RefusalReason::TempoChanges:
        return "A velocidade d" + song + " muda no caminho.";
    case RefusalReason::NotFourBeatBars:
        return "As batidas d" + song + " não vêm de quatro em quatro.";
    case RefusalReason::NoWholeBlock:
        return "Falta n" + song + " um trecho firme longo o bastante.";
    case RefusalReason::BeatsApart:
        break;
    }
    return "As batidas das duas se desencontram.";
}

// Why only some of the durations fit. The plan is the one of a duration that does not.
std::string whyNotLonger(const TransitionPlan &plan, std::string otherwise)
{
    const auto *refusal = std::get_if<Refusal>(&plan);
    if (!refusal || refusal->reason != RefusalReason::NoWholeBlock)
        return otherwise;
    return "Falta n" + songToBlame(*refusal) + " um trecho firme mais longo.";
}

int secondsOf(const AlignedTransition &plan, double rate, double speed)
{
    return static_cast<int>(std::lround(plan.beats * plan.beatSamples / rate / speed));
}

// Until the outgoing song is over and the incoming one is whole, with its bass.
int secondsOf(const FadeTransition &plan, double rate, double speed)
{
    const double entry = (plan.entrySample - plan.outgoingFadeStart) / speed;
    const double end = (plan.outgoingEnd - plan.outgoingFadeStart) / speed;
    const double whole = std::max(plan.incomingFull, plan.bassFull) - static_cast<double>(plan.incomingStart);
    return static_cast<int>(std::lround(std::max(end, entry + whole) / rate));
}

// The longest duration up to the one wanted or, when all are longer, the shortest.
void setUsual(TransitionChoice &choice, double wanted)
{
    for (const auto &duration : choice.durations)
        if (!choice.usual || duration.beats <= wanted)
            choice.usual = duration.beats;
}

// Takes out the durations that are too long for one of the songs, and says which one.
std::optional<Song> dropLongOnes(TransitionChoice &choice, const SongToMix &outgoing, const SongToMix &incoming)
{
    std::optional<Song> brief;
    std::erase_if(choice.durations, [&](const Duration &duration) {
        const auto song = tooShort(*passageOf(duration.plan, outgoing.song.clip.speed), outgoing, incoming);
        brief = song ? song : brief;
        return song.has_value();
    });
    if (!brief)
        return {};
    if (choice.durations.empty())
    {
        choice.reason.reset();
        choice.blocked = isTooShort(*brief) + " para esta troca.";
    }
    else
        choice.reason = isTooShort(*brief) + " para uma troca mais longa.";
    return brief;
}
} // namespace

TransitionChoices transitionChoices(const SongToMix &outgoing, const SongToMix &incoming)
{
    const auto &out = outgoing.analysis, &in = incoming.analysis;
    const double rate = out.sampleRate, outgoingSpeed = outgoing.song.clip.speed;
    std::map<int, TransitionPlan> plans; // By the size of the blocks.
    for (const int beats : {8, 16, 32})
        plans.emplace(beats, planTransition(out, in, {.beats = beats}, outgoingSpeed));
    // The blocks that ADR 0009 uses say how the songs meet, and the others only count when those do not fit. Near the
    // limit of 6% they may disagree, because each size measures the speed on other beats.
    int block = 0, fadeBlock = 0;
    for (const int beats : {16, 32, 8})
    {
        const auto &plan = plans.at(beats);
        if (block == 0 && !std::holds_alternative<Refusal>(plan))
            block = beats;
        if (fadeBlock == 0 && std::holds_alternative<FadeTransition>(plan))
            fadeBlock = beats;
    }

    const auto &keyOut = out.keyEnergy.key, &keyIn = in.keyEnergy.key;
    const bool keysKnown = keyOut && keyIn, keysMatch = keysKnown && media::keysCompatible(*keyOut, *keyIn);

    TransitionChoice together;
    for (const auto &[beats, plan] : plans)
        if (const auto *aligned = std::get_if<AlignedTransition>(&plan))
            together.durations.push_back({static_cast<double>(beats), secondsOf(*aligned, rate, outgoingSpeed), plan});
        else
            together.reason = whyNotLonger(plan, "Em outras durações, as batidas das duas se desencontrariam.");
    if (together.durations.empty())
    {
        together.reason.reset();
        together.blocked = whyBlocked(plans.at(fadeBlock > 0 ? fadeBlock : 8));
    }

    TransitionChoice fade;
    if (fadeBlock > 0)
    {
        for (const int shared : {2, 4, 8})
        {
            // The fall of the longest one does not fit in a block of 8.
            if (shared == fadeBlock)
                continue;
            const auto plan = planTransition(out, in, {fadeBlock, shared}, outgoingSpeed);
            const int seconds = secondsOf(std::get<FadeTransition>(plan), rate, outgoingSpeed);
            fade.durations.push_back({static_cast<double>(shared), seconds, plan});
        }
        fade.reason = fadeBlock > 8 ? "Uma subida mais longa deixaria o som baixo por tempo demais."
                                    : whyNotLonger(plans.at(16), "Uma subida mais longa não cabe entre estas músicas.");
    }
    else
        fade.blocked = together.blocked.value_or("As velocidades são parecidas, e as duas já tocam no mesmo ritmo.");
    const auto briefTogether = dropLongOnes(together, outgoing, incoming),
               briefFade = dropLongOnes(fade, outgoing, incoming);
    setUsual(together, keysMatch ? 16 : 8);
    setUsual(fade, 4);

    TransitionChoices choices;
    auto crossfade = together;
    const bool rises = block > 0 && std::holds_alternative<FadeTransition>(plans.at(block));
    if (block == 0 || (rises ? fade : together).durations.empty())
    {
        // The songs do not line up, or not in the music that plays.
        const auto brief = rises ? briefFade : briefTogether;
        // Without a single beat marked, they are counted as in a new project.
        const double bpm = out.beats.bpm > 0 ? out.beats.bpm : Tempo{}.bpm;
        const double beats = kShortCrossfadeSeconds * bpm * outgoingSpeed / 60;
        const int seconds = static_cast<int>(std::lround(kShortCrossfadeSeconds));
        crossfade = {
            .durations = {{beats, seconds, brief ? Refusal{RefusalReason::NoWholeBlock, *brief, {}} : plans.at(8)}},
            .usual = beats,
            .reason = brief ? isTooShort(*brief) + " para uma troca mais longa."
                            : "Sem alinhar as batidas, uma troca mais longa soaria fora do ritmo."};
        choices.best = TransitionType::Crossfade;
        choices.reason = brief ? isTooShort(*brief) + " para uma troca no ritmo."
                               : "Não dá para alinhar as batidas, e uma troca curta disfarça isso.";
    }
    else if (rises)
    {
        choices.best = TransitionType::Fade;
        choices.reason = "As velocidades são distantes. A atual some enquanto a próxima vem subindo.";
    }
    else
    {
        choices.best = TransitionType::BassSwap;
        choices.reason = keysMatch ? "Os ritmos combinam. Só os sons mais baixos mudam de uma vez."
                         : keysKnown
                             ? "Os ritmos combinam, mas os tons não. Uma troca curta mistura menos as duas."
                             : "Os ritmos combinam. Sem saber se os tons combinam, uma troca curta arrisca menos.";
    }
    choices.types.emplace(TransitionType::Crossfade, std::move(crossfade));
    choices.types.emplace(TransitionType::BassSwap, std::move(together));
    choices.types.emplace(TransitionType::Fade, std::move(fade));
    choices.types.emplace(TransitionType::Cut, TransitionChoice{});
    return choices;
}
} // namespace deejai::mix
