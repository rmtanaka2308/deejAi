// Acceptance tests for the first separation (#483, RF-21, RNF-12): the notice, the download and the separator, as the
// page sees them. The Node is the one of the app. The server, the weights and the separator are false, and nothing here
// leaves this computer.
#include "CommandBridge.h"
#include "Json.h"
#include "PlatformFile.h"
#include "Preferences.h"
#include "ProcessAlive.h"
#include "ProjectStems.h"
#include "SeparatorProgram.h"
#include "Sha256.h"
#include "StemModel.h"
#include "WavWriter.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h.
#include <sddl.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
using namespace deejai;
using namespace deejai::wire;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

const std::string noInternet = "Não foi possível baixar o modelo. Confira a internet e tente de novo.",
                  wrongFile = "O modelo chegou com defeito e foi apagado. Tente baixar de novo.",
                  noAnswer = "O endereço oficial do modelo não respondeu como esperado. Tente de novo mais tarde.",
                  diskFull = "Não foi possível guardar o modelo. Libere espaço no disco e tente de novo.",
                  noModel = "Falta baixar o modelo que separa a voz e os instrumentos. Baixe e tente de novo.",
                  notAccepted = "Antes de baixar o modelo, é preciso aceitar o uso pessoal e de pesquisa.",
                  notHere = "A separação de voz e instrumentos ainda não está disponível neste computador.";

// Large enough to arrive in many pieces.
std::string falseWeights()
{
    std::string bytes = "weights";
    while (bytes.size() < 3'000'000)
        bytes += std::to_string(bytes.size());
    return bytes;
}
const std::string weights = falseWeights();

std::string read(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Whether this person may read the file. It says nothing about replacing it, which depends on the folder.
void letRead(const fs::path &file, bool allowed)
{
#if defined(_WIN32)
    PSECURITY_DESCRIPTOR rules = nullptr;
    // Full access to everyone, or only to delete it, which the folder of a person also gives.
    REQUIRE(::ConvertStringSecurityDescriptorToSecurityDescriptorW(allowed ? L"D:P(A;;FA;;;WD)" : L"D:P(A;;SD;;;WD)",
                                                                   SDDL_REVISION_1, &rules, nullptr));
    const auto done = ::SetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, rules);
    ::LocalFree(rules);
    REQUIRE(done);
#else
    if (::geteuid() == 0)
        SKIP("Root reads every file");
    REQUIRE(::chmod(file.c_str(), allowed ? 0600 : 0) == 0);
#endif
}

// Whether this process is reading the file right now.
bool isOpen(const fs::path &file)
{
#if defined(_WIN32)
    const HANDLE alone = ::CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (alone == INVALID_HANDLE_VALUE)
        return true;
    ::CloseHandle(alone);
    return false;
#else
    std::error_code ignored;
    return std::ranges::any_of(fs::directory_iterator("/proc/self/fd"),
                               [&](const auto &open) { return fs::equivalent(open.path(), file, ignored); });
#endif
}

// For the programs that the app starts, until the end of the test.
class NodeOptions
{
  public:
    explicit NodeOptions(const char *value)
    {
        set(value);
    }
    ~NodeOptions()
    {
        set(nullptr);
    }
    NodeOptions(const NodeOptions &) = delete;
    NodeOptions &operator=(const NodeOptions &) = delete;

  private:
    static void set(const char *value)
    {
#if defined(_WIN32)
        ::SetEnvironmentVariableA("NODE_OPTIONS", value);
#else
        value != nullptr ? ::setenv("NODE_OPTIONS", value, 1) : ::unsetenv("NODE_OPTIONS");
#endif
    }
};

// In the place of the official address.
class Server
{
  public:
    enum class Answer
    {
        Whole,
        // Half of the file, and then nothing until release().
        Holds,
        CutsHalfway,
        WrongBytes,
        TooLong,
        NotFound,
        SendsElsewhere,
    };
    std::atomic<Answer> answer = Answer::Whole;
    std::atomic_int requests = 0;

    Server()
    {
        REQUIRE(listener_.createListener(0, "127.0.0.1"));
        thread_ = std::jthread([this](const std::stop_token &stop) {
            std::vector<std::jthread> visits;
            while (!stop.stop_requested())
                if (std::shared_ptr<juce::StreamingSocket> visit{listener_.waitForNextConnection()})
                    visits.emplace_back([this, visit](const std::stop_token &over) { serve(*visit, over); });
        });
    }
    ~Server()
    {
        thread_.request_stop();
        // Wakes the thread that waits for a visit.
        juce::StreamingSocket().connect("127.0.0.1", listener_.getBoundPort(), 1000);
    }
    std::string url() const
    {
        return "http://127.0.0.1:" + std::to_string(listener_.getBoundPort()) + "/weights.th";
    }

  private:
    void serve(juce::StreamingSocket &visit, const std::stop_token &over)
    {
        std::string request;
        for (char letter = 0; !request.ends_with("\r\n\r\n") && visit.read(&letter, 1, true) == 1;)
            request += letter;
        if (request.empty())
            return;
        ++requests;
        const auto now = answer.load();
        auto body = weights;
        if (now == Answer::WrongBytes)
            body[body.size() / 2] ^= 1;
        if (now == Answer::TooLong)
            body += "more";
        std::string head = "HTTP/1.1 200 OK\r\n";
        if (now == Answer::NotFound)
            head = "HTTP/1.1 404 Not Found\r\n";
        if (now == Answer::SendsElsewhere)
            head = "HTTP/1.1 302 Found\r\nLocation: " + url() + "\r\n";
        head += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
        visit.write(head.data(), static_cast<int>(head.size()));
        const bool halfway = now == Answer::Holds || now == Answer::CutsHalfway;
        const auto size = halfway ? body.size() / 2 : body.size();
        for (std::size_t sent = 0; sent < size;)
        {
            const auto count =
                visit.write(body.data() + sent, static_cast<int>(std::min<std::size_t>(size - sent, 65536)));
            if (count <= 0)
                return;
            sent += static_cast<std::size_t>(count);
        }
        while (now == Answer::Holds && !over.stop_requested())
            std::this_thread::sleep_for(5ms);
    }

    juce::StreamingSocket listener_;
    std::jthread thread_;
};

struct Folder
{
    juce::ScopedJuceInitialiser_GUI gui;
    const fs::path path = fs::temp_directory_path() /
                          media::detail::utf8ToPath("deejAi modelo é " + juce::Uuid().toString().toStdString());
    ~Folder()
    {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

// The app in one computer, without the window and the sound. It may open again on the same folder.
struct App
{
    const fs::path folder;
    CommandBus bus;
    std::unique_ptr<Preferences> preferences;
    std::unique_ptr<media::StemModel> model;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<media::ProjectStems> stems;
    BridgeServices services;
    const Id song = generateId();
    std::vector<double> progress;

    App(const Folder &computer, const Server &server, std::optional<std::uint64_t> diskSpace = {},
        const fs::path &script = media::detail::utf8ToPath(DEEJAI_DOWNLOAD_SCRIPT))
        : folder(computer.path)
    {
        fs::create_directories(folder / "project/media");
        writeSong();
        const auto file = juce::String::fromUTF8(media::detail::pathToUtf8(folder / "preferences.xml").c_str());
        preferences = std::make_unique<Preferences>(juce::File(file));
        media::detail::Sha256 hash;
        hash.update(weights.data(), weights.size());
        const media::StemModelSource source{server.url(), weights.size(), hash.hexDigest()};
        media::StemModel::Options options;
        options.folder = folder / "models";
        options.source = source;
        options.node = media::detail::utf8ToPath(DEEJAI_NODE);
        options.script = script;
        options.accepted = preferences->stemModelAccepted();
        options.keepAccepted = [this] { preferences->acceptStemModel(); };
        options.failWriteAfterBytes = diskSpace;
        model = std::make_unique<media::StemModel>(std::move(options));

        JobManager::Options running;
        running.prepare = [this](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
            if (const auto *download = std::get_if<DownloadStemModelJob>(&request))
                return model->prepare(*download);
            return stems->prepare(std::get<StemJob>(request));
        };
        running.onChange = [this](const JobStatus &status) {
            validate(parse(encodeJob(status)), definitions()["Job"]);
            if (status.kind == JobKind::DownloadStemModel && status.progress)
                progress.push_back(*status.progress);
            model->jobChanged(status);
            if (stems)
                stems->jobChanged(status);
        };
        running.wake = [] {};
        jobs = std::make_unique<JobManager>(bus, std::move(running));
        media::ProjectStems::Options separating;
        separating.projectDirectory = ProjectFolder(folder / "project");
        separating.separator = std::make_shared<media::SeparatorProgram>(
            media::detail::utf8ToPath(DEEJAI_FALSE_SEPARATOR), model->file(), source.sha256, model->whenUnreadable());
        stems = std::make_unique<media::ProjectStems>(*jobs, bus, std::move(separating));
        services.jobs = jobs.get();
        services.stemModel = [this] { return model->status(); };
    }
    ~App()
    {
        close();
    }
    // In the order of the app.
    void close()
    {
        stems.reset();
        preferences.reset();
        jobs.reset();
        model.reset();
    }

    void writeSong()
    {
        std::vector<float> sound;
        for (int i = 0; i < 2 * 48000; ++i)
            sound.push_back(static_cast<float>(0.3 * std::sin(0.05 * (i / 2))));
        const auto path = "media/" + song + ".wav";
        media::detail::WavWriter wav;
        std::string message;
        bool rf64 = false;
        REQUIRE(wav.open(folder / "project" / path, 48000, 2, 0xFFFFFFFFULL, {}, message));
        REQUIRE(wav.writeInterleavedFrames(sound.data(), sound.size() / 2, message));
        REQUIRE(wav.finalize(rf64, message));
        REQUIRE(wav.publishNoOverwrite(folder / "project" / path, message) == media::detail::PublishStatus::Ok);
        REQUIRE(bus.execute(ImportMediaCommand{song, path, "sha256:song", 48000}).ok);
    }

    Json send(const Json &request)
    {
        std::string reply;
        handleRequest(bus, encode(request), services, [&](std::string text) { reply = std::move(text); });
        INFO(reply);
        auto answer = parse(reply);
        validate(answer, definitions()["Response"]);
        return answer;
    }
    Json start(const Object &job)
    {
        return send(Object{{"op", "startJob"}, {"job", job}});
    }
    Json download(bool accepts)
    {
        Object job{{"kind", "download_stem_model"}};
        if (accepts)
            job.emplace("accepted", true);
        return start(job);
    }
    Json separate()
    {
        return start(Object{{"kind", "separate_stems"}, {"mediaId", song}});
    }
    Id started(const Json &answer)
    {
        INFO(encode(answer));
        REQUIRE(answer["ok"].boolean());
        return answer["jobId"].str();
    }
    Json status()
    {
        const auto answer = send(Object{{"op", "readStemModel"}});
        INFO(encode(answer));
        REQUIRE(answer["ok"].boolean());
        return answer["stemModel"];
    }
    Json job(const Id &id)
    {
        jobs->pump();
        const auto answer = send(Object{{"op", "listJobs"}});
        for (const auto &one : answer["jobs"].array())
            if (one["id"].str() == id)
                return one;
        FAIL("The page cannot find the job");
        return {};
    }
    template <class Pred> void wait(Pred &&pred)
    {
        for (const auto end = Clock::now() + 15s; !pred(); std::this_thread::sleep_for(5ms))
            REQUIRE(Clock::now() < end);
    }
    void waitHalfway(const Id &id)
    {
        wait([&] {
            const auto now = job(id);
            REQUIRE((now["state"].str() == "queued" || now["state"].str() == "running"));
            return now.has("progress") && now["progress"].number() > 0;
        });
    }
    // A busy disk makes a separation slow, but it still moves. Only a job that stands still is stuck.
    Json end(const Id &id)
    {
        std::string last;
        for (auto limit = Clock::now() + 15s;; std::this_thread::sleep_for(5ms))
        {
            auto now = job(id);
            if (const auto state = now["state"].str(); state != "queued" && state != "running")
                return now;
            if (auto text = encode(now); text != last)
            {
                last = std::move(text);
                limit = Clock::now() + 15s;
            }
            REQUIRE(Clock::now() < limit);
        }
    }
    std::string failure(const Id &id)
    {
        const auto ended = end(id);
        INFO(encode(ended));
        REQUIRE(ended["state"].str() == "failed");
        return ended["error"]["message"].str();
    }
    // Whatever is left of a download that did not end would be here.
    std::ptrdiff_t filesOfModel() const
    {
        return fs::exists(folder / "models") ? std::distance(fs::recursive_directory_iterator(folder / "models"), {})
                                             : 0;
    }
};
} // namespace

TEST_CASE("The first time, nothing is downloaded before the person accepts, and then a song is separated",
          "[stemModel]")
{
    const Folder computer;
    Server server;
    {
        App app(computer, server);
        const auto before = app.status();
        CHECK(before["state"].str() == "missing");
        CHECK_FALSE(before["accepted"].boolean());
        CHECK(before["downloadBytes"].number() == static_cast<double>(weights.size()));

        CHECK(app.failure(app.started(app.separate())) == noModel);
        const auto refused = app.download(false);
        REQUIRE_FALSE(refused["ok"].boolean());
        CHECK(refused["error"]["message"].str() == notAccepted);
        CHECK_FALSE(app.status()["accepted"].boolean());
        CHECK(server.requests == 0);
        CHECK(app.filesOfModel() == 0);

        const auto id = app.started(app.download(true));
        CHECK(app.end(id)["state"].str() == "done");
        REQUIRE(app.progress.size() > 2);
        CHECK(std::ranges::is_sorted(app.progress));
        CHECK(app.progress.back() == 1);
        CHECK(app.status()["state"].str() == "ready");
        CHECK((read(app.model->file()) == weights));
        CHECK(app.filesOfModel() == 1);
        CHECK(app.end(app.started(app.separate()))["state"].str() == "done");
    }
    // Another day, without internet.
    App app(computer, server);
    CHECK(app.status()["state"].str() == "ready");
    CHECK(app.status()["accepted"].boolean());
    CHECK(server.requests == 1);
}

TEST_CASE("A download can be cancelled and tried again, also another day, without a new question", "[stemModel]")
{
    const Folder computer;
    Server server;
    server.answer = Server::Answer::Holds;
    {
        App app(computer, server);
        const auto id = app.started(app.download(true));
        app.waitHalfway(id);
        const auto now = app.status();
        CHECK(now["state"].str() == "downloading");
        CHECK(now["jobId"].str() == id);
        // The same download answers whoever asks again.
        CHECK(app.started(app.download(false)) == id);

        const auto cancelled = Clock::now();
        REQUIRE(app.send(Object{{"op", "cancelJob"}, {"jobId", id}})["ok"].boolean());
        CHECK(app.end(id)["state"].str() == "cancelled");
        // The limits have room for a busy computer.
        CHECK(Clock::now() - cancelled < 5s);
        CHECK(app.status()["state"].str() == "missing");
        CHECK(app.filesOfModel() == 0);
        CHECK(server.requests == 1);
    }
    App app(computer, server);
    server.answer = Server::Answer::Whole;
    CHECK(app.status()["accepted"].boolean());
    CHECK(app.end(app.started(app.download(false)))["state"].str() == "done");
    CHECK(app.status()["state"].str() == "ready");
}

TEST_CASE("What does not arrive whole and right never becomes the model, and the person reads what to do",
          "[stemModel]")
{
    const Folder computer;
    auto server = std::make_unique<Server>();
    {
        App app(computer, *server);
        for (const auto &[answer, message] : {std::pair{Server::Answer::CutsHalfway, noInternet},
                                              {Server::Answer::WrongBytes, wrongFile},
                                              {Server::Answer::TooLong, wrongFile},
                                              {Server::Answer::NotFound, noAnswer},
                                              // Only the official address counts.
                                              {Server::Answer::SendsElsewhere, noAnswer}})
        {
            CAPTURE(static_cast<int>(answer));
            server->answer = answer;
            const auto before = server->requests.load();
            CHECK(app.failure(app.started(app.download(true))) == message);
            CHECK(app.status()["state"].str() == "missing");
            CHECK(app.filesOfModel() == 0);
            CHECK(server->requests == before + 1);
        }
        server->answer = Server::Answer::Whole;
        App full(computer, *server, weights.size() / 2);
        CHECK(full.failure(full.started(full.download(true))) == diskFull);
        CHECK(full.filesOfModel() == 0);
    }
    App app(computer, *server);
    server.reset();
    CHECK(app.failure(app.started(app.download(true))) == noInternet);
    CHECK(app.filesOfModel() == 0);
}

TEST_CASE("A model that got damaged, or half of one, is not taken for a good one", "[stemModel]")
{
    const Folder computer;
    Server server;
    App app(computer, server);
    fs::create_directories(app.model->file().parent_path());
    std::ofstream(app.model->file(), std::ios::binary) << weights.substr(0, 1000);
    CHECK(app.status()["state"].str() == "missing");
    CHECK(app.end(app.started(app.download(true)))["state"].str() == "done");

    // The size stays right, so only the separator notices.
    std::ofstream(app.model->file(), std::ios::binary) << std::string(weights.size(), 'x');
    CHECK(app.failure(app.started(app.separate())) == noModel);
    CHECK(app.status()["state"].str() == "missing");
    // They stay until there are others to put in their place, and the download does not take them for good ones.
    CHECK(app.filesOfModel() == 1);
    CHECK(app.end(app.started(app.download(false)))["state"].str() == "done");
    CHECK(server.requests == 2);
    CHECK((read(app.model->file()) == weights));
    CHECK(app.end(app.started(app.separate()))["state"].str() == "done");
}

TEST_CASE("A good model stays when the separator cannot work for another reason", "[stemModel]")
{
    const Folder computer;
    Server server;
    App app(computer, server);
    REQUIRE(app.end(app.started(app.download(true)))["state"].str() == "done");
    // As without a library of the program, which says it with the same code as without the model.
    std::ofstream(app.folder / "models/behaviour.txt") << "3 unavailable";
    CHECK(app.failure(app.started(app.separate())) == notHere);
    // Nobody is sent to download it again, which would not help.
    CHECK(app.status()["state"].str() == "ready");
    CHECK((read(app.model->file()) == weights));
    // Not even who asks for it gets it twice.
    CHECK(app.end(app.started(app.download(false)))["state"].str() == "done");
    CHECK(server.requests == 1);
}

TEST_CASE("Good weights from another open app stay when they arrive while the wrong ones are checked", "[stemModel]")
{
    const Folder computer;
    Server server;
    App app(computer, server);
    const auto file = app.model->file();
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << std::string(weights.size(), 'x');
    media::detail::Sha256 hash;
    hash.update(weights.data(), weights.size());
    const media::SeparatorProgram separator(media::detail::utf8ToPath(DEEJAI_FALSE_SEPARATOR), file, hash.hexDigest(),
                                            app.model->whenUnreadable());
    // An antivirus may look at the new file first.
    app.wait([&] { return !isOpen(file); });
    bool arrived = false;
    const auto problem = separator.missing([&] {
        if (arrived || !isOpen(file))
            return;
        // The check goes on with the wrong ones, which only changed their name.
        fs::rename(file, computer.path / "wrong.th");
        std::ofstream(file, std::ios::binary) << weights;
        arrived = true;
    });
    REQUIRE(arrived);
    REQUIRE(problem);
    CHECK(problem->code == media::SeparationErrorCode::ModelMissing);
    CHECK((read(file) == weights));
    // The download finds them and does not need the internet.
    CHECK(app.status()["state"].str() == "missing");
    CHECK(app.end(app.started(app.download(true)))["state"].str() == "done");
    CHECK(app.status()["state"].str() == "ready");
    CHECK(server.requests == 0);
}

TEST_CASE("Weights that can no longer be read are downloaded again", "[stemModel]")
{
    const Folder computer;
    Server server;
    App app(computer, server);
    REQUIRE(app.end(app.started(app.download(true)))["state"].str() == "done");
    letRead(app.model->file(), false);
    REQUIRE(read(app.model->file()).empty());

    CHECK(app.failure(app.started(app.separate())) == noModel);
    CHECK(app.status()["state"].str() == "missing");
    // They stay until there is something to put in their place.
    CHECK(app.filesOfModel() == 1);
    SECTION("With new ones")
    {
        CHECK(app.end(app.started(app.download(false)))["state"].str() == "done");
        CHECK(server.requests == 2);
    }
    SECTION("Without the internet if they can be read after all")
    {
        letRead(app.model->file(), true);
        CHECK(app.end(app.started(app.download(false)))["state"].str() == "done");
        CHECK(server.requests == 1);
    }
    CHECK(app.status()["state"].str() == "ready");
    CHECK((read(app.model->file()) == weights));
    CHECK(app.filesOfModel() == 1);
    CHECK(app.end(app.started(app.separate()))["state"].str() == "done");
}

#if defined(_WIN32)
TEST_CASE("Weights that another program holds for a moment are still good", "[stemModel]")
{
    const Folder computer;
    Server server;
    App app(computer, server);
    REQUIRE(app.end(app.started(app.download(true)))["state"].str() == "done");
    const auto hold = [&](DWORD shared) {
        const HANDLE file =
            ::CreateFileW(app.model->file().c_str(), GENERIC_READ, shared, nullptr, OPEN_EXISTING, 0, nullptr);
        REQUIRE(file != INVALID_HANDLE_VALUE);
        return std::unique_ptr<void, decltype(&::CloseHandle)>(file, &::CloseHandle);
    };
    SECTION("Whole")
    {
        const auto held = hold(0);
        CHECK(app.failure(app.started(app.separate())) == notHere);
        CHECK(app.status()["state"].str() == "ready");
    }
    SECTION("Only a part")
    {
        const auto held = hold(FILE_SHARE_READ);
        REQUIRE(::LockFile(held.get(), 1'000'000, 0, 1, 0));
        CHECK(app.failure(app.started(app.separate())) == notHere);
        CHECK(app.status()["state"].str() == "ready");
    }
    CHECK(app.end(app.started(app.separate()))["state"].str() == "done");
    CHECK((read(app.model->file()) == weights));
    CHECK(server.requests == 1);
}
#endif

TEST_CASE("The download does not depend on the Node options of the person", "[stemModel]")
{
    const Folder computer;
    Server server;
    App app(computer, server);
    const NodeOptions options("--require ./a-module-that-is-gone.cjs");
    CHECK(app.end(app.started(app.download(true)))["state"].str() == "done");
}

TEST_CASE("Two open apps that download at the same time both end with a good model", "[stemModel]")
{
    const Folder computer;
    Server server;
    server.answer = Server::Answer::Holds;
    App one(computer, server);
    const auto held = one.started(one.download(true));
    one.waitHalfway(held);

    server.answer = Server::Answer::Whole;
    App other(computer, server);
    CHECK(other.end(other.started(other.download(true)))["state"].str() == "done");
    // The slower one did not lose its file, and giving up does not touch the good one.
    CHECK(one.job(held)["state"].str() == "running");
    REQUIRE(one.send(Object{{"op", "cancelJob"}, {"jobId", held}})["ok"].boolean());
    CHECK(one.end(held)["state"].str() == "cancelled");
    CHECK(one.status()["state"].str() == "ready");
    CHECK((read(one.model->file()) == weights));
    CHECK(one.filesOfModel() == 1);
}

TEST_CASE("The app closes at once in the middle of a download or of a separation", "[stemModel]")
{
    const Folder computer;
    Server server;
    const auto closes = [](App &app) {
        const auto start = Clock::now();
        app.close();
        // The page is already gone, but the person may open the app again.
        CHECK(Clock::now() - start < 5s);
    };
    {
        // The same download, which also says who it is.
        const auto script = computer.path / "download.mjs", itself = computer.path / "node.txt";
        fs::create_directories(computer.path);
        std::ofstream(script, std::ios::binary)
            << "import { writeFileSync } from 'node:fs'\nimport { pathToFileURL } from 'node:url'\nwriteFileSync("
            << encode(media::detail::pathToUtf8(itself)) << ", String(process.pid))\nawait import(pathToFileURL("
            << encode(std::string(DEEJAI_DOWNLOAD_SCRIPT)) << "))\n";
        App app(computer, server, {}, script);
        server.answer = Server::Answer::Holds;
        app.waitHalfway(app.started(app.download(true)));
        long node = 0;
        std::ifstream(itself) >> node;
        REQUIRE(node > 0);
        REQUIRE(media::test::isAlive(node));
        closes(app);
        CHECK_FALSE(media::test::isAlive(node));
        CHECK(app.filesOfModel() == 0);
    }
    server.answer = Server::Answer::Whole;
    App app(computer, server);
    REQUIRE(app.end(app.started(app.download(false)))["state"].str() == "done");
    // It hears nobody, so only ending the program ends it.
    std::ofstream(app.folder / "models/behaviour.txt") << "stubborn";
    app.started(app.separate());
    // Not only halfway, because preparing the song comes first and is progress too.
    long pid = 0;
    app.wait([&] {
        std::ifstream(app.folder / "models/pid.txt") >> pid;
        return pid > 0;
    });
    REQUIRE(media::test::isAlive(pid));
    closes(app);
    CHECK_FALSE(media::test::isAlive(pid));
}

TEST_CASE("The app only knows the official address of the model", "[stemModel]")
{
    // ADR 0015.
    const auto source = media::officialStemModel();
    CHECK(source.url == "https://dl.fbaipublicfiles.com/demucs/hybrid_transformer/955717e8-8726e21a.th");
    CHECK(source.bytes == 84'141'911u);
    CHECK(source.sha256 == "8726e21a993978c7ba086d3872e7608d7d5bfca646ca4aca459ffda844faa8b4");
}
