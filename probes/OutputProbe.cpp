#include "AudioOutput.h"
#include "PlaybackEngine.h"
#include <future>
#include <iostream>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>

int main(int argc, char **argv)
{
    using namespace deejai;
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc != 2)
    {
        std::cerr << "Uso: output_probe arquivo.wav\n";
        return 1;
    }
    const auto path = std::filesystem::absolute(argv[1]);
    const auto utf8 = path.u8string();
    const juce::File file(juce::String::fromUTF8(reinterpret_cast<const char *>(utf8.c_str())));
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(file.createInputStream().release(), true));
    if (!reader)
    {
        std::cerr << "Erro ao abrir o WAV.\n";
        return 1;
    }
    ProjectSnapshot project;
    project.id = generateId();
    project.sampleRate = static_cast<int>(reader->sampleRate);
    const auto media = generateId();
    project.media.push_back({media, "probe.wav", "probe", reader->lengthInSamples});
    project.tracks.push_back({generateId(), "WAV", {}, {}, {{generateId(), media, 0, reader->lengthInSamples}}});
    PlaybackEngine engine([&](const auto &) { return path; });
    engine.apply(project);
    if (engine.mediaStatus(media) != MediaStatus::ready)
        return 1;
    juce::AudioDeviceManager manager;
    AudioOutput output(engine, manager);
    if (!output.openDefault())
        std::cerr << "Sem dispositivo. Aguardando a volta da placa.\n";
    std::cout << "Digite um comando e pressione Enter. t toca, p pausa, s salta 5 segundos, "
                 "r volta ao começo, d reabre a saída padrão, q sai.\n";
    for (;;)
    {
        auto input = std::async(std::launch::async, [] {
            std::string line;
            return std::getline(std::cin, line) ? line : "q";
        });
        while (input.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        const auto command = input.get();
        if (command == "q")
            break;
        if (command == "t" && manager.getCurrentAudioDevice())
            engine.play();
        if (command == "p")
            engine.pause();
        if (command == "s")
            engine.seek(engine.position().sample + 5 * project.sampleRate);
        if (command == "r")
            engine.seek(0);
        if (command == "d")
            output.openDefault();
    }
}
