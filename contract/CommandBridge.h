#pragma once
#include "ChatControl.h"
#include "CommandBus.h"
#include "JobManager.h"
#include "Json.h"
#include "ProjectControl.h"
#include "RoomControl.h"
#include "SongAnalyses.h"
#include "StemModelStatus.h"
#include "Transport.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace deejai
{
// How loud the person hears the app, from kMinVolumeDb (silence) to 0 dB. Muted keeps the volume to come back to.
struct OutputVolume
{
    double volumeDb = 0;
    bool muted = false;

    bool operator==(const OutputVolume &) const = default;
};
// Where the chat is in the page and how big it is there, in pixels. A size is missing until the person chooses one.
struct ChatLayout
{
    bool beside = false;
    std::optional<int> height, width;

    bool operator==(const ChatLayout &) const = default;
};
// What the session offers besides the bus. A missing service refuses its requests.
// One per session, on the message thread, destroyed before the bus.
struct BridgeServices
{
    JobManager *jobs = nullptr;
    Transport *transport = nullptr;
    SongAnalyses *analyses = nullptr;
    deejai::room::Control *room = nullptr;
    ProjectControl *project = nullptr;
    // Without one, the page shows no chat.
    chat::Control *chat = nullptr;
    // Opens the native file picker and calls back once on the message thread, with the
    // chosen absolute path in UTF-8 or nullopt when cancelled.
    std::function<void(std::function<void(std::optional<std::string>)>)> chooseMediaFile;
    enum class SongSource
    {
        Files,
        Folder,
        // Files that the person is dragging over the page, which cannot see their paths.
        Drag,
    };
    // Lets the person choose songs for the Sala and calls back once on the message thread, with absolute paths in
    // UTF-8. An empty list says that there was no song in what they chose, and nullopt that they gave up. It can be
    // called again before it answers, because reading a folder takes time. Whoever installs it makes sure that only
    // one window opens at a time, and may answer in any order.
    std::function<void(SongSource, std::function<void(std::optional<std::vector<std::string>>)>)> chooseSongs;
    // The volume of the app. It belongs to this computer: the project, its undo and its revision never see it. Without
    // these, the page shows no volume.
    std::function<OutputVolume()> outputVolume;
    std::function<void(const OutputVolume &)> setOutputVolume;
    // Remembers in this computer whether the queue waits for the open editor, for the next Sala. The one that is open
    // hears it from the bridge.
    std::function<void(bool)> keepOrderWaits;
    // The place and the size of the chat, also of this computer. Without these, each page starts with the usual ones.
    std::function<ChatLayout()> chatLayout;
    std::function<void(const ChatLayout &)> keepChatLayout;
    // The model that separates songs, in this computer. Without it, `readStemModel` is refused.
    std::function<StemModelStatus()> stemModel;
    // Decides about each undo and redo that comes from outside. Without one, they always happen.
    HistoryReview reviewHistory;

    // Kept by the bridge: the last state of the Sala, of the project and of the volume that left, and its number.
    struct RoomSent
    {
        deejai::room::State state;
        std::optional<ProjectControl::State> project;
        std::optional<OutputVolume> output;
        std::uint64_t revision = 0;
    };
    RoomSent roomSent;

    // Kept by the bridge: the last state of the chat that left, and its number.
    struct ChatSent
    {
        chat::State state;
        std::uint64_t revision = 0;
    };
    ChatSent chatSent;

    using Reply = std::function<void(std::string)>;
    // Kept by the bridge. A late answer from a picker sees that the services are gone.
    struct PickerState
    {
        // Who asked for one file, until the answer. Empty when the file picker is closed.
        std::shared_ptr<Reply> file;
        // Who asked for songs. Each one is empty once it was given its answer.
        std::vector<std::weak_ptr<Reply>> songs;
        // Of the open project, for an answer about it that comes after the projects changed.
        CommandBus *bus = nullptr;
    };
    std::shared_ptr<PickerState> picker = std::make_shared<PickerState>();

    BridgeServices() = default;
    BridgeServices(const BridgeServices &) = delete;
    BridgeServices &operator=(const BridgeServices &) = delete;
};

// These functions run on the message thread, with the caller's existing bus. Without a manager, the
// requests about jobs are refused with JobUnavailable. Transport and picker requests are refused too.
std::string handleRequest(CommandBus &bus, std::string_view request, JobManager *jobs = nullptr);
// Replies once, synchronously except while the person chooses a file or songs, and while the project is saved. If
// the services are destroyed first, the late answer is dropped without touching the bus.
void handleRequest(CommandBus &bus, std::string_view request, BridgeServices &services,
                   std::function<void(std::string)> reply);
// Call it when another project took the place of the open one, before anything else reaches the page. Whoever still
// waits for a choice of files hears that nothing was chosen, because it was for the other project, and every answer
// from now on is about this one.
void projectReplaced(CommandBus &bus, BridgeServices &services);
// A session may cache its immutable project ID to avoid copying every clip on each drag.
std::string encodeChange(const CommandBus &bus, const ChangeEvent &event, std::string_view projectId = {});
std::string encodeJob(const JobStatus &status);
// A `SongAnalysis`, also for the tools of the AI.
wire::Json encodeAnalysis(const Id &mediaId, const SongAnalyses::Status &status);
// The `roomChanged` event, with the whole state of `services.room`, which must exist, and of the project. A state equal
// to the last one keeps its number, so the page ignores it. The numbers grow for as long as the app runs, also from one
// session to the next, because the page may stay open.
std::string encodeRoom(BridgeServices &services);
// The `roomReading` event: how much of the file being read is done, for the state that left last. It goes apart because
// it changes many times per second, and the state can have a hundred songs. Empty when there is nothing to say.
std::string encodeRoomReading(BridgeServices &services);
// The `roomPreview` event: elapsed seconds of the active editor preview, for the state that left last. Empty when no
// preview is playing.
std::string encodeRoomPreview(BridgeServices &services);

struct PageEvent
{
    // `chatChanged` or `chatText`.
    std::string name;
    std::string text;
};
// The smallest event that tells the page what changed in `services.chat`, which must exist, since the last one or the
// last answer. A piece of the text of the AI goes alone, in `chatText`, because it comes many times per second and the
// conversation can be long. Anything else is the whole state, in `chatChanged`. Nothing when nothing changed. Call it
// at most twenty times per second, and only for a page that can hear it: one that was hidden gets all it missed at
// once.
std::optional<PageEvent> encodeChat(BridgeServices &services);
} // namespace deejai
