// A song that already played and goes back to the queue is a new entry that replaces the old one (RF-30, #285).
#include "CommandBus.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>

namespace
{
using namespace deejai;

std::optional<Id> replacedBy(const CommandBus &bus, const Id &entry)
{
    const auto queue = bus.snapshot().queue;
    const auto found = std::ranges::find(queue, entry, &QueueEntry::id);
    REQUIRE(found != queue.end());
    return found->replacesEntryId;
}
} // namespace

TEST_CASE("An entry that replaces another one can be undone and redone, and each one is replaced only once",
          "[command_bus][replaces]")
{
    CommandBus bus;
    const Id a = generateId(), b = generateId(), c = generateId();
    REQUIRE(bus.execute(AddToQueueCommand{a, "a.mp3"}).ok);
    const auto before = bus.snapshot();
    REQUIRE(bus.execute(AddToQueueCommand{b, "a.mp3", a}).ok);
    const auto after = bus.snapshot();
    CHECK(replacedBy(bus, b) == a);
    CHECK_FALSE(replacedBy(bus, a));
    REQUIRE(bus.undo().ok);
    CHECK(bus.snapshot() == before);
    REQUIRE(bus.redo().ok);
    CHECK(bus.snapshot() == after);

    // One that the queue does not have, the new one itself, one that was already replaced, and no id at all.
    for (const auto &wrong : {generateId(), c, a, Id("song")})
    {
        INFO(wrong);
        CHECK_FALSE(bus.execute(AddToQueueCommand{c, "a.mp3", wrong}).ok);
        CHECK(bus.snapshot() == after);
        // So that a command that was accepted by mistake does not disturb the next one.
        if (bus.snapshot() != after)
            REQUIRE(bus.undo().ok);
    }
    // The new one may be replaced too, after it plays.
    REQUIRE(bus.execute(AddToQueueCommand{c, "a.mp3", b}).ok);
    CHECK(replacedBy(bus, c) == b);
}

TEST_CASE("When the replaced entry leaves the queue, the new one stays and replaces nothing", "[command_bus][replaces]")
{
    CommandBus bus;
    const Id media = generateId(), track = generateId(), clip = generateId(), a = generateId(), b = generateId();
    REQUIRE(bus.executeGroup("Song", {ImportMediaCommand{media, "media/a.wav", "", 480000}, AddTrackCommand{track, "a"},
                                      CreateClipCommand{clip, track, media, 0, 0, 480000},
                                      AddToQueueCommand{a, "a.wav"}, LinkQueueEntryCommand{a, media, clip},
                                      AddToQueueCommand{b, "a.wav", a}, LinkQueueEntryCommand{b, media}})
                .ok);
    const auto before = bus.snapshot();
    REQUIRE(replacedBy(bus, b) == a);
    // By itself, and with its part of the mix.
    for (const Command &removal :
         {Command(RemoveFromQueueCommand{a}), Command(DeleteClipCommand{clip}), Command(RemoveTrackCommand{track})})
    {
        INFO(commandName(removal));
        REQUIRE(bus.execute(removal).ok);
        REQUIRE(bus.snapshot().queue.size() == 1);
        CHECK_FALSE(replacedBy(bus, b));
        REQUIRE(bus.undo().ok);
        CHECK(bus.snapshot() == before);
    }
}
