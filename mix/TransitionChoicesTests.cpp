// Acceptance tests of what fits between two songs (F1-26). What is expected follows from ADR 0009 and from what
// planTransition accepts.
#include "TestMusic.h"
#include "TransitionChoices.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <variant>

namespace
{
using namespace deejai::mix;
using namespace deejai::mix::test;
using Catch::Matchers::WithinAbs;
using enum deejai::TransitionType;

std::string durations(const TransitionChoice &choice)
{
    std::ostringstream out;
    for (const auto &[beats, seconds, plan] : choice.durations)
        out << (out.str().empty() ? "" : ", ") << beats << " = " << seconds << " s";
    return out.str();
}

// The whole passage by ADR 0009, given how long a beat of each song lasts as it is heard.
double passage(deejai::TransitionType type, double beats, double outgoingBeat, double incomingBeat)
{
    if (type != Fade)
        return beats * outgoingBeat;
    const double before = beats == 8 ? 2 : 1, rise = 1.5 * beats * std::min(outgoingBeat, incomingBeat);
    // The bass comes in around the end of the outgoing song, and may be the last thing to change.
    return std::max(before * outgoingBeat + rise, (before + beats + 0.5) * outgoingBeat);
}

bool offers(const TransitionChoice &choice, double beats)
{
    return std::ranges::find(choice.durations, beats, &Duration::beats) != choice.durations.end();
}
} // namespace

TEST_CASE("Songs at close speeds play together, for less time when their keys clash", "[transitionChoices]")
{
    const auto [key, usual, reason] = GENERATE(
        std::tuple{"9A", 16.0, "Os ritmos combinam. Só os sons mais baixos mudam de uma vez."},
        std::tuple{"2A", 8.0, "Os ritmos combinam, mas os tons não. Uma troca curta mistura menos as duas."},
        std::tuple{"", 8.0, "Os ritmos combinam. Sem saber se os tons combinam, uma troca curta arrisca menos."});
    CAPTURE(key);
    const auto choices = transitionChoices(music("a", 124), music("b", 126, key));
    for (const auto type : {Crossfade, BassSwap})
    {
        const auto &choice = choices.types.at(type);
        CHECK(durations(choice) == "8 = 4 s, 16 = 8 s, 32 = 15 s");
        CHECK(choice.usual == usual);
        CHECK_FALSE(choice.reason);
        CHECK_FALSE(choice.blocked);
    }
    CHECK(choices.types.at(Fade).durations.empty());
    CHECK(choices.types.at(Fade).blocked == "As velocidades são parecidas, e as duas já tocam no mesmo ritmo.");
    CHECK(choices.types.at(Cut).durations.empty());
    CHECK_FALSE(choices.types.at(Cut).blocked);
    CHECK(choices.best == BassSwap);
    CHECK(choices.reason == reason);
}

TEST_CASE("Between songs at distant speeds, one rises while the other falls", "[transitionChoices]")
{
    const auto choices = transitionChoices(music("a", 120), music("b", 145, "2A"));
    const auto &fade = choices.types.at(Fade);
    CHECK(durations(fade) == "2 = 2 s, 4 = 3 s, 8 = 6 s");
    CHECK(fade.usual == 4);
    CHECK(fade.reason == "Uma subida mais longa deixaria o som baixo por tempo demais.");
    for (const auto type : {Crossfade, BassSwap})
    {
        CHECK(choices.types.at(type).durations.empty());
        CHECK(choices.types.at(type).blocked == "As velocidades são distantes, e as batidas brigariam.");
    }
    CHECK(choices.best == Fade);
    CHECK(choices.reason == "As velocidades são distantes. A atual some enquanto a próxima vem subindo.");
}

TEST_CASE("Without beats to trust, only a short crossfade fits", "[transitionChoices]")
{
    const auto good = music("good", 124), none = music("none", 124, "8A", Beat::None);
    const bool first = GENERATE(true, false);
    CAPTURE(first);
    // Counted in beats of the first song as it is heard, like the transition records do.
    const double speed = 1.05;
    const auto choices = transitionChoices(first ? none : good, first ? good : none, speed);
    const auto &crossfade = choices.types.at(Crossfade);
    REQUIRE(crossfade.durations.size() == 1);
    CHECK_THAT(crossfade.durations[0].beats, WithinAbs(3 * 124 * speed / 60, 1e-9));
    CHECK(crossfade.durations[0].seconds == 3);
    CHECK(crossfade.usual == crossfade.durations[0].beats);
    CHECK(crossfade.reason == "Sem alinhar as batidas, uma troca mais longa soaria fora do ritmo.");
    for (const auto type : {BassSwap, Fade})
        CHECK(choices.types.at(type).blocked == (first ? "Não dá para confiar nas batidas da música atual."
                                                       : "Não dá para confiar nas batidas da próxima música."));
    CHECK(choices.best == Crossfade);
    CHECK(choices.reason == "Não dá para alinhar as batidas, e uma troca curta disfarça isso.");
}

TEST_CASE("When something does not fit, it says which song is the reason", "[transitionChoices]")
{
    const auto a = music("a", 75), brief = music("brief", 75, "8A", Beat::Steady, 20);
    for (const bool first : {true, false})
    {
        const auto choices = first ? transitionChoices(brief, a) : transitionChoices(a, brief);
        CHECK(durations(choices.types.at(BassSwap)) == "8 = 6 s, 16 = 13 s");
        CHECK(choices.types.at(BassSwap).reason == (first ? "Falta na música atual um trecho firme mais longo."
                                                          : "Falta na próxima música um trecho firme mais longo."));
    }
    // Only the first 8 beats are loud enough to rise on.
    auto fading = music("fading", 100, "8A", Beat::Steady, 20);
    for (auto &window : fading.keyEnergy.energy)
        if (window.startSample > fading.beats.beats[8])
            window.rmsDbfs = -50;
    const auto rising = transitionChoices(a, fading);
    CHECK(rising.best == Fade);
    CHECK(durations(rising.types.at(Fade)) == "2 = 3 s, 4 = 4 s");
    CHECK(rising.types.at(Fade).reason == "Falta na próxima música um trecho firme mais longo.");

    const auto choices = transitionChoices(a, music("uneven", 75, "8A", Beat::Uneven));
    CHECK(choices.best == Crossfade);
    CHECK(choices.types.at(BassSwap).blocked == "As batidas das duas se desencontram.");
}

TEST_CASE("A choice offers all that planTransition accepts and nothing else", "[transitionChoices]")
{
    std::mt19937 random(26);
    const auto any = [&](const std::string &name) {
        // Some songs are too short for the longest transitions.
        constexpr int counts[] = {18, 30, 50, 96};
        const double bpm = between(random, 80, 150);
        const auto beat = random() % 8 == 0 ? Beat::Uneven : random() % 12 == 0 ? Beat::None : Beat::Steady;
        const auto key = anyKey(random);
        return music(name, bpm, key, beat, counts[random() % 4]);
    };
    int together = 0, rising = 0, neither = 0, partial = 0;
    for (int run = 0; run < 200; ++run)
    {
        const auto a = any("a"), b = any("b");
        const double speed = between(random, 0.95, 1.05);
        CAPTURE(run, a.beats.bpm, b.beats.bpm, speed);
        const auto choices = transitionChoices(a, b, speed);
        REQUIRE(choices.types.size() == 4);

        int aligned = 0;
        for (const int beats : {8, 16, 32})
        {
            const auto plan = planTransition(a, b, {.beats = beats}, speed);
            const bool fits = std::holds_alternative<AlignedTransition>(plan);
            aligned += fits;
            CHECK(offers(choices.types.at(BassSwap), beats) == fits);
            CHECK(offers(choices.types.at(Crossfade), beats) == fits);
        }
        bool fades = false;
        for (const int shared : {2, 4, 8})
        {
            bool fits = false;
            for (const int beats : {8, 16, 32})
                fits = fits || (beats > shared &&
                                std::holds_alternative<FadeTransition>(planTransition(a, b, {beats, shared}, speed)));
            fades = fades || fits;
            CHECK(offers(choices.types.at(Fade), shared) == fits);
        }
        for (const auto &[type, choice] : choices.types)
        {
            CAPTURE(static_cast<int>(type));
            CHECK(std::ranges::is_sorted(choice.durations, {}, &Duration::beats));
            CHECK(choice.usual.has_value() == !choice.durations.empty());
            CHECK((!choice.usual || offers(choice, *choice.usual)));
            CHECK(choice.blocked.has_value() == (choice.durations.empty() && type != Cut));
            for (const auto &[beats, seconds, plan] : choice.durations)
            {
                if (type == Fade || aligned > 0)
                {
                    const double exact = passage(type, beats, 60 / (a.beats.bpm * speed), 60 / b.beats.bpm);
                    // Half a second of rounding, and the 20 ms steps of the marks.
                    CHECK_THAT(seconds, WithinAbs(exact, 0.55));
                }
                if (type == Fade)
                    CHECK(std::holds_alternative<FadeTransition>(plan));
                else if (aligned > 0)
                    CHECK(std::get<AlignedTransition>(plan).beats == beats);
            }
        }
        CHECK(choices.types.at(BassSwap).reason.has_value() == (aligned == 1 || aligned == 2));
        CHECK_FALSE(choices.types.at(choices.best).durations.empty());
        CHECK((choices.best == Crossfade) == (aligned == 0 && !fades));
        CHECK_FALSE(choices.reason.empty());
        together += choices.best == BassSwap;
        rising += choices.best == Fade;
        neither += choices.best == Crossfade;
        partial += aligned == 1 || aligned == 2;
    }
    CAPTURE(together, rising, neither, partial);
    CHECK(std::min({together, rising, neither, partial}) >= 10);
}
