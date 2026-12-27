// The entry that replaces a song that already played, in the file of the project (RF-07, RF-30, #285).
#include "CommandBus.h"
#include "Json.h"
#include "PathUtils.h"
#include "ProjectCodec.h"
#include "ProjectSession.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>

namespace
{
using namespace deejai;
using namespace deejai::storage;

struct Project
{
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() / utf8ToPath("deejai-replaces-" + generateId());
    const std::filesystem::path file = folder / utf8ToPath(kProjectFileName);
    ProjectSession session;

    // The songs a, b and a again.
    const Id a = generateId(), b = generateId(), again = generateId();
    Project()
    {
        REQUIRE(session.createProject(folder, {generateId(), "Replaces", 48000, 120, {4, 4}}).ok);
        for (const auto &[id, name] : {std::pair{a, "a.mp3"}, std::pair{b, "b.mp3"}, std::pair{again, "a.mp3"}})
            REQUIRE(session.bus().execute(AddToQueueCommand{id, name}).ok);
        REQUIRE(session.saveProject().ok);
    }
    ~Project()
    {
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
    }

    std::string read() const
    {
        std::ifstream in(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    void write(const std::string &text) const
    {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
    }
    static wire::Json entry(const Id &id, const char *name, const std::optional<wire::Json> &replaces = {})
    {
        wire::Object fields{{"id", id}, {"fileName", name}, {"fixed", false}};
        if (replaces)
            fields["replacesEntryId"] = *replaces;
        return fields;
    }
    OpenResult open(const wire::Array &queue)
    {
        auto project = wire::parse(read()).object();
        project["queue"] = queue;
        // As the app writes it, with a line break at the end.
        write(wire::encodePretty(project) + "\n");
        return session.openProject(folder);
    }
};
} // namespace

TEST_CASE("A project without replaced songs opens the same and is saved without the field", "[storage][replaces]")
{
    Project project;
    const auto text = project.read();
    CHECK(text.find("replacesEntryId") == std::string::npos);
    REQUIRE(project.session.openProject(project.folder).ok);
    for (const auto &entry : project.session.bus().snapshot().queue)
        CHECK_FALSE(entry.replacesEntryId);
    REQUIRE(project.session.saveProject().ok);
    CHECK(project.read() == text);
}

TEST_CASE("Replaced songs survive opening and saving, also one after the other", "[storage][replaces]")
{
    Project project;
    const auto last = generateId();
    const auto opened =
        project.open({Project::entry(project.a, "a.mp3"), Project::entry(project.b, "b.mp3"),
                      Project::entry(project.again, "a.mp3", project.a), Project::entry(last, "a.mp3", project.again)});
    INFO((opened.error ? opened.error->path + ": " + opened.error->message : ""));
    REQUIRE(opened.ok);
    const auto queue = project.session.bus().snapshot().queue;
    REQUIRE(queue.size() == 4);
    CHECK_FALSE(queue[0].replacesEntryId);
    CHECK_FALSE(queue[1].replacesEntryId);
    CHECK(queue[2].replacesEntryId == project.a);
    CHECK(queue[3].replacesEntryId == project.again);
    const auto text = project.read();
    CHECK(wire::parse(text)["formatVersion"].number() == 1);
    REQUIRE(project.session.saveProject().ok);
    CHECK(project.read() == text);
}

TEST_CASE("A file whose replaced songs make no sense is refused, and the open project goes on", "[storage][replaces]")
{
    Project project;
    const auto &[a, b, again] = std::tie(project.a, project.b, project.again);
    const auto entry = [](const Id &id, const char *name, const std::optional<wire::Json> &replaces = {}) {
        return Project::entry(id, name, replaces);
    };
    struct Case
    {
        std::string what;
        wire::Array queue;
        // The field, or the entry that the message names. In a cycle it may be any of them.
        StorageErrorCode code;
        std::string says;
    };
    const auto before = project.session.bus().snapshot();
    const auto good = project.read();
    for (const auto &[what, queue, code, says] :
         {Case{"not in the queue",
               {entry(a, "a.mp3"), entry(again, "a.mp3", generateId())},
               StorageErrorCode::ModelValidationFailed,
               "Queue entry " + again},
          Case{"itself",
               {entry(a, "a.mp3"), entry(again, "a.mp3", again)},
               StorageErrorCode::ModelValidationFailed,
               "Queue entry " + again},
          Case{"the same one twice",
               {entry(a, "a.mp3"), entry(b, "a.mp3", a), entry(again, "a.mp3", a)},
               StorageErrorCode::ModelValidationFailed,
               "Queue entry " + again},
          Case{"in a circle",
               {entry(a, "a.mp3", again), entry(b, "a.mp3", a), entry(again, "a.mp3", b)},
               StorageErrorCode::ModelValidationFailed,
               "Queue entry "},
          Case{"not an id",
               {entry(a, "a.mp3"), entry(again, "a.mp3", "song")},
               StorageErrorCode::ModelValidationFailed,
               "Queue entry " + again},
          Case{"not even text",
               {entry(a, "a.mp3"), entry(again, "a.mp3", 1)},
               StorageErrorCode::SchemaViolation,
               "queue[1].replacesEntryId"}})
    {
        INFO(what);
        const auto result = project.open(queue);
        REQUIRE_FALSE(result.ok);
        const auto said = result.error->path + ": " + result.error->message;
        INFO(said);
        CHECK(result.error->code == code);
        CHECK(said.find(says) != std::string::npos);
        CHECK(project.session.bus().snapshot() == before);
        project.write(good);
    }
    // The app still opens a good one.
    CHECK(project.session.openProject(project.folder).ok);
}
