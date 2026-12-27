#include "Preview.h"

#include "Draft.h"
#include "QueueChanges.h"
#include "Timeline.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <variant>

namespace deejai::chat
{
namespace
{
std::optional<std::string> songName(const ProjectSnapshot &project, const Id &song)
{
    const auto entry = std::ranges::find(project.queue, song, &QueueEntry::id);
    if (entry == project.queue.end())
        return {};
    const auto media =
        std::ranges::find_if(project.media, [&](const MediaItem &item) { return item.id == entry->mediaId; });
    return room::shownName(media == project.media.end() ? nullptr : &*media, entry->fileName);
}

struct PieceText
{
    std::string operator()(const Words &words) const
    {
        return words.text;
    }
    std::string operator()(const SongMention &song) const
    {
        return "“" + song.name + "” (songId " + song.id + ")";
    }
    std::string operator()(const TransitionMention &change) const
    {
        return "“" + change.name + "” (songId " + change.from + " → songId " + change.to + ")";
    }
};

std::string reasonOf(Turn::State state)
{
    switch (state)
    {
    case Turn::State::Stopped:
        return "a pessoa parou";
    case Turn::State::Declined:
        return "a pessoa recusou";
    case Turn::State::Expired:
        return "o prazo da proposta acabou";
    case Turn::State::Undone:
        return "a pessoa desfez";
    default:
        return "não deu para aplicar";
    }
}

// Enough for the agent to know which request it is.
std::string startOf(std::string text)
{
    constexpr std::size_t longest = 80;
    if (text.size() <= longest)
        return text;
    auto end = longest;
    // Never in the middle of a character.
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        --end;
    text.resize(end);
    return text + "…";
}
} // namespace

std::optional<Preview> previewOf(const ProjectSnapshot &project, const std::vector<Command> &commands,
                                 const room::Held &held, const room::PlannedTransitions &playing)
{
    // A group cannot be empty.
    if (commands.empty())
        return Preview{};
    const auto copy = Draft::open(project, 0);
    if (!copy || !copy.draft->executeGroup("Preview", commands).ok)
        return {};
    const auto after = copy.draft->snapshot();
    return Preview{room::queueChanges(project, after, commands, held, playing),
                   room::whenHeard(project, after, held, playing)};
}

std::vector<StartedSong> startedSongs(const ProjectSnapshot &project, const std::vector<Id> &songs)
{
    std::vector<StartedSong> started;
    for (const auto &song : songs)
        started.push_back({song, songName(project, song).value_or("")});
    return started;
}

std::string conflictText(const std::vector<DraftConflict> &conflicts,
                         const std::vector<const ProjectSnapshot *> &projects)
{
    std::vector<std::string> names;
    for (const auto &conflict : conflicts)
    {
        auto name = conflict.name;
        if (conflict.kind == ConflictKind::QueueEntry)
            for (const auto *project : projects)
                if (const auto shown = songName(*project, conflict.id))
                {
                    name = *shown;
                    break;
                }
        if (!name.empty() && std::ranges::find(names, name) == names.end())
            names.push_back(std::move(name));
    }
    std::string what = names.empty() ? "A fila" : "";
    for (std::size_t i = 0; i < names.size(); ++i)
        what += (i == 0 ? "" : i + 1 == names.size() ? " e " : ", ") + ("“" + names[i] + "”");
    return what + (names.size() > 1 ? " mudaram" : " mudou") + " enquanto a IA trabalhava, então o pedido não entrou.";
}

std::string promptOf(const std::vector<Piece> &request)
{
    std::string text;
    for (const auto &piece : request)
        text += std::visit(PieceText{}, piece);
    return text;
}

std::string noteAbout(const std::vector<const Turn *> &gone)
{
    if (gone.empty())
        return {};
    std::string note = "[Nota do deejAi: as mudanças destes pedidos não estão no projeto: ";
    for (std::size_t i = 0; i < gone.size(); ++i)
        note += (i == 0 ? "“" : "; “") + startOf(promptOf(gone[i]->request)) + "” (" + reasonOf(gone[i]->state) + ")";
    return note + ". Confira a fila antes de mudar algo.]\n\n";
}

std::chrono::milliseconds timeToAnswer(const ProjectSnapshot &project, const Transport::Status &playback)
{
    using namespace std::chrono_literals;
    // The automatic order no longer changes the next song this close to the change, so the proposal ends before.
    constexpr std::chrono::milliseconds slack = 30s, shortest = 20s, longest = 120s;
    const auto mix = room::readTimeline(project);
    if (mix.songs.empty() || playback.sample >= mix.songs.back().end)
        return longest;
    auto change = mix.songs.back().end;
    for (std::size_t i = 1; i < mix.songs.size(); ++i)
        // One that already started is not the next.
        if (const auto start = room::changeStart(mix, i); start > playback.sample)
        {
            change = start;
            break;
        }
    const std::chrono::milliseconds left{(change - playback.sample) * 1000 / mix.sampleRate};
    return std::clamp(left - slack, shortest, longest);
}
} // namespace deejai::chat
