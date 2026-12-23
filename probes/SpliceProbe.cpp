// Listening program of F1-18: joins two songs in a WAV. See Splice.h, which also says why it is disposable.
#include "PlatformFile.h"
#include "Splice.h"

#include <charconv>
#include <iostream>
#include <string>
#include <vector>
#if defined(_WIN32)
#define NOMINMAX
#include <windows.h>
#endif

namespace
{
namespace fs = std::filesystem;

constexpr auto usage = "Uso: splice_probe primeira segunda saida.wav [opções]\n"
                       "  --batidas N          tamanho da transição: 8, 16 (padrão) ou 32 batidas\n"
                       "  --saida N            velocidades distantes: batidas em que a primeira some (padrão 8)\n"
                       "  --entrada N          velocidades distantes: batidas em que a segunda sobe (padrão 4)\n"
                       "  --clique             toca um clique em cada batida da primeira música\n"
                       "  --temporarios PASTA  onde ficam os arquivos temporários, apagados no fim\n";

// Returns 0 when the WAV was written, 1 when it was not and 2 when the arguments are wrong.
int run(const std::vector<fs::path> &arguments)
{
    deejai::probe::SpliceOptions options;
    std::vector<fs::path> files;
    auto &transition = options.transition;
    for (std::size_t i = 0; i < arguments.size(); ++i)
    {
        const auto name = deejai::media::detail::pathToUtf8(arguments[i]);
        int *number = name == "--batidas"   ? &transition.beats
                      : name == "--saida"   ? &transition.fadeOutBeats
                      : name == "--entrada" ? &transition.fadeInBeats
                                            : nullptr;
        if (name == "--clique")
            options.clicks = true;
        else if (name == "--temporarios" && i + 1 < arguments.size())
            options.workFolder = arguments[++i];
        else if (number && i + 1 < arguments.size())
        {
            const auto value = deejai::media::detail::pathToUtf8(arguments[++i]);
            const auto *end = value.data() + value.size();
            if (const auto parsed = std::from_chars(value.data(), end, *number);
                parsed.ec != std::errc{} || parsed.ptr != end)
                *number = 0; // refused below
        }
        else if (name.starts_with("--"))
            files.clear(), files.resize(4);
        else
            files.push_back(arguments[i]);
    }
    const auto fits = [&](int beats) { return beats >= 1 && beats <= transition.beats; };
    if (files.size() != 3 || (transition.beats != 8 && transition.beats != 16 && transition.beats != 32) ||
        !fits(transition.fadeOutBeats) || !fits(transition.fadeInBeats))
    {
        std::cerr << usage << "As batidas de --saida e --entrada vão de 1 até o valor de --batidas.\n";
        return 2;
    }
    options.first = files[0];
    options.second = files[1];
    options.output = files[2];
    std::cout << "Lendo e analisando as duas músicas. Leva cerca de um minuto..." << std::endl;
    const auto report = deejai::probe::spliceSongs(options);
    std::cout << report.text << std::flush;
    return report.written ? 0 : 1;
}
} // namespace

#if defined(_WIN32)
int wmain(int count, wchar_t **values)
{
    // The messages are in UTF-8.
    SetConsoleOutputCP(CP_UTF8);
#else
int main(int count, char **values)
{
#endif
    return run({values + 1, values + count});
}
