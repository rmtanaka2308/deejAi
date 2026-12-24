#include "App.h"

#include "ImportJob.h"
#include "PlatformFile.h"
#include "Version.h"
#include <algorithm>
#include <iostream>
#include <variant>

namespace deejai
{
namespace
{
class Window final : public juce::DocumentWindow
{
  public:
    Window(const Browser::Options &options, CommandBus &bus, BridgeServices &services)
        : DocumentWindow("deejAi", juce::Colours::darkslategrey, allButtons)
    {
        setUsingNativeTitleBar(true);
        setResizable(true, false);
        auto *browser = new AppBrowser(options, bus, services);
        setContentOwned(browser, false);
        // On a small screen, the window still leaves room for its title bar.
        const auto *screen = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
        const auto most = screen != nullptr ? screen->userArea * 0.9f : juce::Rectangle<int>{1280, 720};
        centreWithSize(std::min(1280, most.getWidth()), std::min(720, most.getHeight()));
        setVisible(true);
        browser->goToURL(Browser::getResourceProviderRoot());
    }

    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }
};
} // namespace

AppBrowser::AppBrowser(const Browser::Options &options, CommandBus &session, BridgeServices &offered)
    : Browser(options), bus(session), services(offered)
{
}

void AppBrowser::publish(const juce::String &text)
{
    if (isVisible())
        emitEventIfBrowserIsVisible("projectChanged", text);
    else
        pendingChange = text;
}

void AppBrowser::publishJob(const std::string &id, const juce::String &text)
{
    if (isVisible())
    {
        emitEventIfBrowserIsVisible("jobChanged", text);
        return;
    }
    // Each event carries the whole job, so only the latest one matters.
    // It keeps its place, so the page receives the jobs in the order they started.
    const auto pending =
        std::find_if(pendingJobs.begin(), pendingJobs.end(), [&](const auto &item) { return item.first == id; });
    if (pending == pendingJobs.end())
        pendingJobs.emplace_back(id, text);
    else
        pending->second = text;
}

void AppBrowser::publishRoom()
{
    roomPending = !isVisible();
    if (!roomPending)
        emitEventIfBrowserIsVisible("roomChanged", juce::String::fromUTF8(encodeRoom(services).c_str()));
}

void AppBrowser::publishRoomReading()
{
    if (!isVisible())
        return;
    if (const auto text = encodeRoomReading(services); !text.empty())
        emitEventIfBrowserIsVisible("roomReading", juce::String::fromUTF8(text.c_str()));
}

void AppBrowser::visibilityChanged()
{
    Browser::visibilityChanged();
    // JUCE tests the component flag, independently of document.visibilityState.
    // One event suffices: a revision gap triggers a full read.
    if (isVisible() && pendingChange.isNotEmpty())
        publish(std::exchange(pendingChange, juce::String{}));
    if (isVisible())
        for (const auto &[id, text] : std::exchange(pendingJobs, {}))
            publishJob(id, text);
    if (isVisible() && roomPending)
        publishRoom();
}

bool AppBrowser::pageAboutToLoad(const juce::String &url)
{
    if (url != getResourceProviderRoot())
        return false;
    ++pageLoads;
    // The previous page can no longer finish its drag.
    if (bus.hasActiveTransaction())
        bus.commitTransaction();
    if (services.jobs != nullptr)
        services.jobs->transactionClosed();
    return true;
}

const juce::String App::getApplicationName()
{
    return "deejAi";
}

const juce::String App::getApplicationVersion()
{
    return appVersion().toString();
}

void App::initialise(const juce::String &)
{
    auto options = browserOptions();
    if (!useProfile(options, profileFolder()))
    {
        setApplicationReturnValue(1);
        reportMissingWebView();
        return;
    }
    sessionFolder = std::make_unique<storage::SessionFolder>(projectDirectory());
    startJobManager();
    startPlayback();
    startStretches();
    services.jobs = jobs.get();
    services.transport = playback.get();
    analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus, projectDirectory(), beatModelPath());
    services.analyses = analyses.get();
    services.chooseMediaFile = [this](auto done) { chooseMediaFile(std::move(done)); };
    services.chooseSongs = [this](auto source, auto done) { chooseSongs(source, std::move(done)); };
    startRoom();
    window = std::make_unique<Window>(options, bus, services);
    songFiles = std::make_unique<SongFiles>(*browser());
    const juce::Component::SafePointer<AppBrowser> target(browser());
    observer = bus.addObserver([this, target, projectId = bus.snapshot().id](const ChangeEvent &event) {
        const auto text = juce::String::fromUTF8(encodeChange(bus, event, projectId).c_str());
        juce::MessageManager::callAsync([this, target, revision = event.revision, text] {
            if (target != nullptr)
                publishChange(*target, revision, text);
        });
    });
}

void App::shutdown()
{
    messageBox.close();
    bus.removeObserver(observer);
    roomClock.stopTimer();
    stretchClock.stopTimer();
    chooser.reset();
    songFiles.reset();
    window.reset();
    services.chooseMediaFile = nullptr;
    services.chooseSongs = nullptr;
    services.reviewHistory = nullptr;
    services.room = nullptr;
    services.transport = nullptr;
    services.analyses = nullptr;
    services.jobs = nullptr;
    // An answer from a picker that is still closing finds no session.
    services.picker = std::make_shared<BridgeServices::PickerState>();
    room.reset();
    playback.reset();
    stretches.reset();
    analyses.reset();
    // Waits for the running jobs to stop, so nothing can ask for another update afterwards.
    jobs.reset();
    sessionFolder.reset();
    cancelPendingUpdate();
}

std::filesystem::path App::beatModelPath()
{
    return media::detail::utf8ToPath(juce::File::getSpecialLocation(juce::File::hostApplicationPath)
                                         .getSiblingFile("models/beat_this_final0.onnx")
                                         .getFullPathName()
                                         .toStdString());
}

AppBrowser *App::browser() const
{
    return window != nullptr ? static_cast<AppBrowser *>(window->getContentComponent()) : nullptr;
}

Browser::Options App::browserOptions()
{
    return pageOptions(pageFiles)
        .withNativeFunction("projectRequest",
                            [this](const juce::Array<juce::var> &args, auto complete) {
                                auto text = args.size() == 1 && args[0].isString() ? args[0].toString().toStdString()
                                                                                   : std::string{};
                                const juce::Component::SafePointer<AppBrowser> target(browser());
                                if (target == nullptr)
                                {
                                    complete(juce::var{});
                                    return;
                                }
                                answer(text, [target, page = target->pageLoads, complete](const juce::String &reply) {
                                    // A late answer from the file picker may find the page closed or reloaded.
                                    if (target != nullptr && target->pageLoads == page)
                                        complete(reply);
                                });
                            })
        .withNativeFunction("getVersion", [this](const auto &, auto complete) {
            complete(getApplicationVersion());
            if (auto *target = browser())
                target->emitEventIfBrowserIsVisible("engineStatus", readyMessage);
        });
}

juce::File App::profileFolder() const
{
#if JUCE_WINDOWS
    // The profile is a disposable cache, so it must not roam.
    return juce::File::getSpecialLocation(juce::File::windowsLocalAppData).getChildFile("deejAi/WebView2");
#else
    return {};
#endif
}

void App::reportMissingWebView()
{
    messageBox =
        juce::NativeMessageBox::showScopedAsync(juce::MessageBoxOptions{}
                                                    .withIconType(juce::MessageBoxIconType::WarningIcon)
                                                    .withTitle(juce::String::fromUTF8("Falta um componente do Windows"))
                                                    .withMessage(missingWebViewMessage())
                                                    .withButton(juce::MessageBoxButtonOptions("OK", 0)
                                                                    .withRole(juce::MessageBoxButtonRole::cancel)
                                                                    .withPreferredAction()),
                                                [](int) { quit(); });
}

void App::answer(const std::string &request, std::function<void(const juce::String &)> done)
{
    handleRequest(bus, request, services,
                  [done = std::move(done)](std::string reply) { done(juce::String::fromUTF8(reply.c_str())); });
}

void App::publishChange(AppBrowser &target, std::uint64_t, const juce::String &text)
{
    target.publish(text);
}

void App::publishJob(AppBrowser &target, const std::string &id, const juce::String &text)
{
    target.publishJob(id, text);
}

void App::publishRoom(AppBrowser &target)
{
    target.publishRoom();
}

JobManager::Preparation App::prepareSelfTestJob(const SelfTestJob &)
{
    return JobError{ErrorCode::JobUnavailable, "job.kind", "Only for the self-test"};
}

// Until the session UI opens saved projects, each untitled project owns a private directory, and the next time
// the app opens it deletes this one (SessionFolder).
std::filesystem::path App::projectDirectory() const
{
    const auto root = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                          .getChildFile("deejAi/Projects")
                          .getChildFile(juce::String::fromUTF8(bus.snapshot().id.c_str()));
    return media::detail::utf8ToPath(root.getFullPathName().toStdString());
}

void App::chooseMediaFile(std::function<void(std::optional<std::string>)> done)
{
    chooser = std::make_unique<juce::FileChooser>(juce::String::fromUTF8("Escolha uma música ou um vídeo"),
                                                  juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                                                  songFormats, true, false, window.get());
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                         [done = std::move(done)](const juce::FileChooser &picker) {
                             const auto file = picker.getResult();
                             if (file == juce::File{})
                                 done(std::nullopt);
                             else
                                 done(file.getFullPathName().toStdString());
                         });
}

void App::chooseSongs(BridgeServices::SongSource source,
                      std::function<void(std::optional<std::vector<std::string>>)> done)
{
    // One more than fits, so the Sala can tell that some were left out.
    constexpr auto limit = room::Room::maxQueued + 1;
    auto answer = [done = std::move(done)](std::optional<FoundSongs> found) {
        done(found ? std::optional(std::move(found->paths)) : std::nullopt);
    };
    switch (source)
    {
    case BridgeServices::SongSource::Files:
        songFiles->chooseFiles(limit, std::move(answer));
        break;
    case BridgeServices::SongSource::Folder:
        songFiles->chooseFolder(limit, std::move(answer));
        break;
    case BridgeServices::SongSource::Drag:
        songFiles->dragEntered(limit, std::move(answer));
        break;
    }
}

void App::startPlayback()
{
    try
    {
        playback = std::make_unique<PlaybackSession>(
            bus,
            [directory = projectDirectory()](const std::string &path) {
                return directory / media::detail::utf8ToPath(path);
            },
            [this](const Id &mediaId, double speed) -> std::optional<StretchedFile> {
                const auto file = stretches != nullptr ? stretches->find(mediaId, speed) : nullptr;
                return file != nullptr ? std::optional(StretchedFile{file->path, file}) : std::nullopt;
            });
    }
    catch (const std::exception &e)
    {
        // The engine needs a writable temporary folder. Without it the app still opens,
        // and the bridge answers transport requests with AudioEngineUnavailable.
        std::cerr << "Playback is unavailable: " << e.what() << std::endl;
    }
}

// The songs at another speed get ready by themselves, a little before they are heard.
void App::startStretches()
{
    if (playback == nullptr)
        return;
    media::ProjectStretches::Options options;
    options.projectDirectory = projectDirectory();
    options.cacheDirectory = options.projectDirectory / "cache" / "velocidade";
    options.onChange = [this] { playback->stretchedChanged(); };
    stretches = std::make_unique<media::ProjectStretches>(*jobs, bus, std::move(options));
    stretchClock.startTimerHz(4);
}

void App::startJobManager()
{
    JobManager::Options options;
    options.prepare = [this, directory = projectDirectory()](const JobRequest &request,
                                                             const CommandBus &current) -> JobManager::Preparation {
        if (std::holds_alternative<ImportJob>(request))
            return media::prepareImportJob(request, current, directory);
        if (const auto *analyze = std::get_if<AnalyzeJob>(&request); analyze && analyses)
            return analyses->prepare(*analyze);
        if (const auto *stretch = std::get_if<StretchJob>(&request); stretch && stretches)
            return stretches->prepare(*stretch);
        if (const auto *test = std::get_if<SelfTestJob>(&request))
            return prepareSelfTestJob(*test);
        return JobError{ErrorCode::JobUnavailable, "job.kind", "Not offered by this session"};
    };
    options.wake = [this] { triggerAsyncUpdate(); };
    options.onChange = [this](const JobStatus &status) {
        jobChanged(status);
        if (analyses != nullptr)
            analyses->jobChanged(status);
        if (stretches != nullptr)
            stretches->jobChanged(status);
        // After the analyses, because it reads them.
        if (room != nullptr)
            room->jobChanged(status);
    };
    jobs = std::make_unique<JobManager>(bus, std::move(options));
}

void App::startRoom()
{
    if (playback == nullptr)
        return;
    room = std::make_unique<room::Room>(
        bus, *jobs, *playback, *analyses,
        [this] {
            if (auto *target = browser())
                publishRoom(*target);
        },
        [this] {
            if (auto *target = browser())
                target->publishRoomReading();
        });
    services.room = room.get();
    services.reviewHistory = [this](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
        return room->review(current, proposed);
    };
    roomClock.startTimerHz(10);
}

void App::jobChanged(const JobStatus &status)
{
    const juce::Component::SafePointer<AppBrowser> target(browser());
    if (target == nullptr)
        return;
    const auto text = juce::String::fromUTF8(encodeJob(status).c_str());
    // Never from inside the request that caused it.
    juce::MessageManager::callAsync([this, target, id = status.id, text] {
        if (target != nullptr)
            publishJob(*target, id, text);
    });
}

void App::handleAsyncUpdate()
{
    if (jobs != nullptr)
        jobs->pump();
}
} // namespace deejai
