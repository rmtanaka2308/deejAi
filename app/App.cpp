#include "App.h"

#include "BridgeAgentLink.h"
#include "BundledBridge.h"
#include "CoverArt.h"
#include "ImportJob.h"
#include "PathUtils.h"
#include "PlatformFile.h"
#include "SeparatorProgram.h"
#include "ThreadPriority.h"
#include "Version.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <variant>

namespace deejai
{
namespace
{
class Window final : public juce::DocumentWindow
{
  public:
    Window(const Browser::Options &options, ProjectSession &session, BridgeServices &services,
           std::function<void()> askToClose)
        : DocumentWindow("deejAi", juce::Colours::darkslategrey, allButtons), closePressed(std::move(askToClose))
    {
        setUsingNativeTitleBar(true);
        setResizable(true, false);
        auto *browser = new AppBrowser(options, session, services);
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
        closePressed();
    }

  private:
    const std::function<void()> closePressed;
};

std::filesystem::path toPath(const juce::File &file)
{
    return media::detail::utf8ToPath(file.getFullPathName().toStdString());
}

juce::File besideProgram(const char *name)
{
    return juce::File::getSpecialLocation(juce::File::hostApplicationPath).getSiblingFile(name);
}

// For what is large and only of this computer. On Windows, it never roams to another one (#236).
juce::File localFolder()
{
#if JUCE_WINDOWS
    return juce::File::getSpecialLocation(juce::File::windowsLocalAppData).getChildFile("deejAi");
#else
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("deejAi");
#endif
}
} // namespace

AppBrowser::AppBrowser(const Browser::Options &options, ProjectSession &project, BridgeServices &offered)
    : Browser(options), session(project), services(offered)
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
    if (session.bus().hasActiveTransaction())
        session.bus().commitTransaction();
    if (services.jobs != nullptr)
        services.jobs->transactionClosed();
    return true;
}

void AppBrowser::newWindowAttemptingToLoad(const juce::String &url)
{
    if (url.contains("view=lyrics") && onOpenLyricsWindow)
    {
        onOpenLyricsWindow(url);
        return;
    }
    if (isAllowedHelpUrl(url))
        juce::URL(url).launchInDefaultBrowser();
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
    preferences = std::make_unique<Preferences>(preferencesFile());
    ordering = std::make_unique<juce::ThreadPool>(
        juce::ThreadPoolOptions{}.withThreadName("Queue order").withNumberOfThreads(1));
    startStemModel();
    separator = createStemSeparator();
    startJobManager();
    services.jobs = jobs.get();
    services.stemModel = [this] { return stemModel->status(); };
    services.chooseMediaFile = [this](auto done) { chooseMediaFile(std::move(done)); };
    services.chooseSongs = [this](auto source, auto done) { chooseSongs(source, std::move(done)); };
    // They speak to the preferences, which stay from one project to the next and tell the engine that is open.
    services.outputVolume = [this] { return OutputVolume{preferences->volumeDb(), preferences->muted()}; };
    services.setOutputVolume = [this](const OutputVolume &volume) {
        preferences->setVolumeDb(volume.volumeDb);
        preferences->setMuted(volume.muted);
    };
    services.keepOrderWaits = [this](bool on) { preferences->setOrderWaits(on); };
    services.chatLayout = [this] { return preferences->chatLayout(); };
    services.keepChatLayout = [this](const ChatLayout &layout) { preferences->setChatLayout(layout); };
    startChat();
    startProject();
    if (room != nullptr)
    {
        saver = std::make_unique<ProjectSaver>(
            *session, [this](const std::string &name, auto done) { chooseProjectFolder(name, std::move(done)); },
            [this] { roomChanged = true; },
            ProjectSaver::Change{
                [this](auto done) { chooseProjectToOpen(std::move(done)); },
                [this](auto change, auto then) { replaceProject(std::move(change), std::move(then)); }});
        saver->checkRecovery(projectDirectory().parent_path(), legacyProjectsRoot());
        if (playback != nullptr)
            if (const auto missing = playback->missingMedia())
                saver->setEngineMissing(*missing);
    }
    if (sessionFolder != nullptr)
        sessionFolder->startCleanup();
    services.project = saver.get();
    window = std::make_unique<Window>(options, *session, services, [this] { closePressed(); });
    if (auto *b = browser())
        b->onOpenLyricsWindow = [this](const juce::String &url) { openLyricsWindow(url); };
    songFiles = std::make_unique<SongFiles>(*browser());
}

void App::startProject()
{
    // A new project has no place yet. The folder of the one before goes first, so that this one finds it free and
    // deletes it.
    if (session->files().directory().empty())
    {
        sessionFolder.reset();
        const auto dir = projectDirectory();
        // On initial startup (`saver == nullptr`), defer cleanup until after `checkRecovery()` runs so the cleanup
        // thread never holds a folder lock while `findRecoverableMixes()` scans the same root.
        sessionFolder = std::make_unique<storage::SessionFolder>(dir, legacyProjectsRoot(), saver == nullptr);
        session->setUnsavedFolder(dir, sessionFolder->lock());
    }
    else
    {
        // A saved project or a recovered unsaved mix already owns its folder (and its lock in ProjectSession).
        sessionFolder.reset();
    }
    startPlayback();
    startStretches();
    startStems();
    services.transport = playback.get();
    analyses = std::make_unique<media::ProjectAnalyses>(*jobs, bus(), session->files(), beatModelPath());
    services.analyses = analyses.get();
    startRoom();
    if (chat != nullptr && room != nullptr)
        chat->open({bus(), *room, *playback, *analyses});
    projectAlive = std::make_shared<bool>(true);
    observer = bus().addObserver([this](const ChangeEvent &event) { projectChanged(event); });
}

// The order matters: the engine closes the files before their owners go.
void App::stopProject()
{
    bus().removeObserver(observer);
    projectAlive.reset();
    roomClock.stopTimer();
    preparationClock.stopTimer();
    if (chat != nullptr)
        chat->close();
    services.reviewHistory = nullptr;
    services.room = nullptr;
    services.transport = nullptr;
    services.analyses = nullptr;
    room.reset();
    // Missing when the app closes without having opened a project.
    if (preferences != nullptr)
        preferences->applyVolumeTo({});
    playback.reset();
    stretches.reset();
    stems.reset();
    analyses.reset();
}

void App::replaceProject(std::function<void()> change, std::function<void()> then)
{
    auto replace = [this, change = std::move(change), then = std::move(then)] {
        stopProject();
        change();
        jobs->projectReplaced(bus());
        startProject();
        projectReplaced(bus(), services);
        // Nothing was edited, but this says that the project is another one, and whoever follows it reads it again.
        projectChanged({bus().revision(), {}});
        roomChanged = true;
        // The last thing here, because the app may close.
        then();
    };
    // Without the engine there is nothing to hear.
    if (playback == nullptr)
        return replace();
    playback->fadeOut(std::move(replace));
}

void App::shutdown()
{
    messageBox.close();
    questionBox.close();
    questionClock.stopTimer();
    chooser.reset();
    folderChooser.reset();
    songFiles.reset();
    lyricsWindow.reset();
    window.reset();
    services.chooseMediaFile = nullptr;
    services.chooseSongs = nullptr;
    services.outputVolume = nullptr;
    services.setOutputVolume = nullptr;
    services.keepOrderWaits = nullptr;
    services.chatLayout = nullptr;
    services.keepChatLayout = nullptr;
    services.stemModel = nullptr;
    services.project = nullptr;
    services.jobs = nullptr;
    // An answer from a picker that is still closing finds no session.
    services.picker = std::make_shared<BridgeServices::PickerState>();
    stopProject();
    // Ends the program of the agent too.
    chat.reset();
    // Waits for an order that is still being chosen. It only has its own copy of the queue, and nobody reads the
    // answer.
    ordering.reset();
    // Saves the last change, if it is still waiting.
    preferences.reset();
    // Waits for the running jobs to stop, so nothing can ask for another update afterwards.
    jobs.reset();
    stemModel.reset();
    saver.reset();
    // Write a final unsaved copy if needed before draining the I/O queue (non-blocking enqueue; session.reset() waits).
    if (session != nullptr)
        (void)session->flushUnsavedAutosave();
    // A save that is still copying ends first, so the project in the folder that the person chose is whole.
    session.reset();
    sessionFolder.reset();
    cancelPendingUpdate();
}

std::filesystem::path App::beatModelPath()
{
    return toPath(besideProgram("models/beat_this_final0.onnx"));
}

std::unique_ptr<ProjectSession> App::createSession()
{
    ProjectSession::Options options;
    options.dispatcher = [](std::function<void()> done) { juce::MessageManager::callAsync(std::move(done)); };
    options.stemsFolderOf = media::stemsFolderOf;
    return std::make_unique<ProjectSession>(std::move(options));
}

CommandBus &App::bus() const
{
    return session->bus();
}

AppBrowser *App::browser() const
{
    return window != nullptr ? static_cast<AppBrowser *>(window->getContentComponent()) : nullptr;
}

void App::openLyricsWindow(const juce::String &url)
{
    if (lyricsWindow != nullptr)
    {
        lyricsWindow->setMinimised(false);
        lyricsWindow->toFront(true);
        return;
    }
    struct LyricsWindow final : juce::DocumentWindow
    {
        std::function<void()> onClose;
        LyricsWindow(const Browser::Options &opts, const juce::String &targetUrl, std::function<void()> closeCb)
            : DocumentWindow("deejAi - Letras", juce::Colour(0xff0c0c0e),
                             DocumentWindow::minimiseButton | DocumentWindow::closeButton),
              onClose(std::move(closeCb))
        {
            setUsingNativeTitleBar(true);
            auto *view = new Browser(opts);
            setContentOwned(view, false);
            setResizable(true, false);
            setResizeLimits(480, 420, 1600, 1400);
            centreWithSize(860, 640);
            setVisible(true);
            view->goToURL(targetUrl);
        }
        void closeButtonPressed() override
        {
            if (onClose)
                onClose();
        }
    };
    auto opts = pageOptions(pageFiles);
    if (!useProfile(opts, profileFolder()))
        return;
    lyricsWindow = std::make_unique<LyricsWindow>(opts, url, [this] {
        juce::MessageManager::callAsync([this] { lyricsWindow.reset(); });
    });
}

Browser::Options App::browserOptions()
{
    struct CoverCache
    {
        std::mutex mutex;
        std::unordered_map<std::string, std::optional<media::CoverArt>> entries;
    };
    auto coverCache = std::make_shared<CoverCache>();

    return pageOptions(pageFiles,
                       [this, coverCache](const juce::String &rawId) -> std::optional<Browser::Resource> {
                           if (session == nullptr)
                               return std::nullopt;
                           const auto id = rawId.toStdString();
                           if (id.empty())
                               return std::nullopt;

                           const auto snapshot = session->bus().snapshot();
                           std::string mediaId;
                           for (const auto &entry : snapshot.queue)
                           {
                               if (entry.id == id && entry.mediaId.has_value())
                               {
                                   mediaId = *entry.mediaId;
                                   break;
                               }
                           }
                           if (mediaId.empty())
                               mediaId = id;

                           const MediaItem *mediaItem = nullptr;
                           for (const auto &item : snapshot.media)
                           {
                               if (item.id == mediaId)
                               {
                                   mediaItem = &item;
                                   break;
                               }
                           }
                           if (mediaItem == nullptr)
                               return std::nullopt;

                           {
                               std::scoped_lock lock(coverCache->mutex);
                               if (const auto it = coverCache->entries.find(mediaItem->id);
                                   it != coverCache->entries.end())
                               {
                                   if (!it->second.has_value())
                                       return std::nullopt;
                                   return Browser::Resource{it->second->bytes, it->second->mimeType};
                               }
                           }

                           const auto cachedCover =
                               session->files().directory() / "cache" / "covers" / (mediaItem->id + ".cover");
                           auto art = media::readCoverArtFile(cachedCover);
                           if (!art.has_value())
                           {
                               const auto path = session->files().find(mediaItem->path);
                               art = media::readCoverArt(path);
                           }

                           {
                               std::scoped_lock lock(coverCache->mutex);
                               if (coverCache->entries.size() > 64)
                                   coverCache->entries.clear();
                               coverCache->entries.emplace(mediaItem->id, art);
                           }

                           if (!art.has_value())
                               return std::nullopt;
                           return Browser::Resource{std::move(art->bytes), std::move(art->mimeType)};
                       })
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

juce::File App::preferencesFile() const
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("deejAi/preferences.xml");
}

void App::warn(const char *title, const juce::String &message, std::function<void(int)> closed)
{
    messageBox =
        juce::NativeMessageBox::showScopedAsync(juce::MessageBoxOptions{}
                                                    .withIconType(juce::MessageBoxIconType::WarningIcon)
                                                    .withTitle(juce::String::fromUTF8(title))
                                                    .withMessage(message)
                                                    .withButton(juce::MessageBoxButtonOptions("OK", 0)
                                                                    .withRole(juce::MessageBoxButtonRole::cancel)
                                                                    .withPreferredAction()),
                                                std::move(closed));
}

void App::reportMissingWebView()
{
    warn("Falta um componente do Windows", missingWebViewMessage(), [](int) { quit(); });
}

std::unique_ptr<agent::AgentLink> App::createAgentLink()
{
    return std::make_unique<agent::BridgeAgentLink>(agent::BridgeAgentLinkConfig{.bridge = bundledBridge()});
}

void App::answer(const std::string &request, std::function<void(const juce::String &)> done)
{
    handleRequest(bus(), request, services,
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

std::shared_ptr<media::StemSeparator> App::createStemSeparator()
{
#if JUCE_WINDOWS
    constexpr auto program = "deejai_separator.exe";
#else
    constexpr auto program = "deejai_separator";
#endif
    return std::make_shared<media::SeparatorProgram>(toPath(besideProgram(program)), stemModel->file(),
                                                     media::officialStemModel().sha256, stemModel->whenUnusable());
}

std::filesystem::path App::stemModelFolder() const
{
    return toPath(localFolder().getChildFile("models"));
}

JobManager::Preparation App::prepareSelfTestJob(const SelfTestJob &)
{
    return JobError{ErrorCode::JobUnavailable, "job.kind", "Only for the self-test"};
}

// Each untitled project owns a private directory. The next one deletes it, or the next time the app opens
// (SessionFolder).
std::filesystem::path App::projectDirectory() const
{
    return toPath(
        localFolder().getChildFile("Projects").getChildFile(juce::String::fromUTF8(bus().snapshot().id.c_str())));
}

std::filesystem::path App::legacyProjectsRoot() const
{
#if JUCE_WINDOWS
    return toPath(
        juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("deejAi/Projects"));
#else
    return {};
#endif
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

juce::File App::projectsFolder() const
{
    const auto &saved = session->projectDirectory();
    return saved ? juce::File(juce::String::fromUTF8(storage::pathToUtf8(saved->parent_path()).c_str()))
                 : juce::File::getSpecialLocation(juce::File::userMusicDirectory);
}

void App::chooseFolder(const char *title, const juce::File &start, const char *filter, int flags,
                       std::function<void(std::optional<std::filesystem::path>)> done)
{
    folderChooser =
        std::make_unique<juce::FileChooser>(juce::String::fromUTF8(title), start, filter, true, false, window.get());
    folderChooser->launchAsync(flags, [done = std::move(done)](const juce::FileChooser &picker) {
        const auto folder = picker.getResult();
        if (folder == juce::File{})
            done(std::nullopt);
        else
            done(toPath(folder));
    });
}

void App::chooseProjectFolder(const std::string &suggestedName,
                              std::function<void(std::optional<std::filesystem::path>)> done)
{
    const auto place = projectsFolder();
    // The window would take what comes after a dot for an extension, and add it to any other name.
    const auto name = juce::String::fromUTF8(suggestedName.c_str()).replaceCharacter('.', ' ');
    auto suggestion = place.getChildFile(name);
    for (int number = 2; suggestion.exists(); ++number)
        suggestion = place.getChildFile(name + " " + juce::String(number));
    using Mode = juce::FileBrowserComponent;
    chooseFolder("Escolha o nome e o lugar do projeto", suggestion, "*", Mode::saveMode | Mode::canSelectFiles,
                 std::move(done));
}

void App::chooseProjectToOpen(std::function<void(std::optional<std::filesystem::path>)> done)
{
    using Mode = juce::FileBrowserComponent;
    chooseFolder("Escolha a pasta do projeto", projectsFolder(), "", Mode::openMode | Mode::canSelectDirectories,
                 std::move(done));
}

void App::startPlayback()
{
    try
    {
        playback = std::make_unique<PlaybackSession>(
            bus(), [files = session->files()](const std::string &path) { return files.find(path); },
            [this](const Id &mediaId, double speed) -> std::optional<StretchedFile> {
                const auto file = stretches != nullptr ? stretches->find(mediaId, speed) : nullptr;
                return file != nullptr ? std::optional(StretchedFile{file->path, file}) : std::nullopt;
            });
        preferences->applyVolumeTo([this](double volumeDb, bool muted) { playback->setVolume(volumeDb, muted); });
        const auto syncMissing = [this] {
            if (saver != nullptr && playback != nullptr)
                if (const auto missing = playback->missingMedia())
                    saver->setEngineMissing(*missing);
        };
        playback->setOnMissingMediaChanged(syncMissing);
        syncMissing();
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
    options.projectDirectory = session->files();
    options.onChange = [this] { playback->stretchedChanged(); };
    stretches = std::make_unique<media::ProjectStretches>(*jobs, bus(), std::move(options));
    preparationClock.startTimerHz(4);
}

// Works without the sound engine too.
void App::startStems()
{
    media::ProjectStems::Options options;
    options.projectDirectory = session->files();
    options.separator = separator;
    stems = std::make_unique<media::ProjectStems>(*jobs, bus(), std::move(options));
}

void App::startStemModel()
{
    media::StemModel::Options options;
    options.folder = stemModelFolder();
    options.node = media::detail::utf8ToPath(bundledBridge().nodeExecutable);
    options.script = toPath(besideProgram("separator/download.mjs"));
    options.accepted = preferences->stemModelAccepted();
    options.keepAccepted = [this] { preferences->acceptStemModel(); };
    stemModel = std::make_unique<media::StemModel>(std::move(options));
}

void App::startJobManager()
{
    JobManager::Options options;
    options.prepare = [this](const JobRequest &request, const CommandBus &current) -> JobManager::Preparation {
        if (std::holds_alternative<ImportJob>(request))
            return media::prepareImportJob(request, current, session->files().directory());
        if (const auto *analyze = std::get_if<AnalyzeJob>(&request); analyze && analyses)
            return analyses->prepare(*analyze);
        if (const auto *stretch = std::get_if<StretchJob>(&request); stretch && stretches)
            return stretches->prepare(*stretch);
        if (const auto *stem = std::get_if<StemJob>(&request); stem && stems)
            return stems->prepare(*stem);
        if (const auto *download = std::get_if<DownloadStemModelJob>(&request))
            return stemModel->prepare(*download);
        if (const auto *test = std::get_if<SelfTestJob>(&request))
            return prepareSelfTestJob(*test);
        return JobError{ErrorCode::JobUnavailable, "job.kind", "Not offered by this session"};
    };
    options.wake = [this] { triggerAsyncUpdate(); };
    options.onChange = [this](const JobStatus &status) {
        jobChanged(status);
        stemModel->jobChanged(status);
        if (analyses != nullptr)
            analyses->jobChanged(status);
        if (stretches != nullptr)
            stretches->jobChanged(status);
        if (stems != nullptr)
            stems->jobChanged(status);
        // After the analyses, because it reads them.
        if (room != nullptr)
            room->jobChanged(status);
    };
    jobs = std::make_unique<JobManager>(bus(), std::move(options));
}

void App::startRoom()
{
    if (playback == nullptr)
        return;
    room = std::make_unique<room::Room>(
        bus(), *jobs, *playback, *analyses, [this] { roomChanged = true; }, [this] { roomProgressed = true; },
        room::Rhythm{[this](const Id &mediaId) { return analyses->find(mediaId); },
                     [this](const Id &mediaId, double speed) { return stretches->find(mediaId, speed) != nullptr; }},
        room::Ordering{[this](std::function<void()> work) {
            ordering->addJob([work = std::move(work)] {
                lowerThreadPriority();
                work();
            });
        }},
        std::nullopt,
        room::MashupTools{[this](const StemJob &wanted) { return stems->find(wanted); }, session->files()});
    room->setOrderWaits(preferences->orderWaits());
    services.room = room.get();
    services.reviewHistory = [this](const ProjectSnapshot &current, const ProjectSnapshot &proposed) {
        return room->review(current, proposed);
    };
    roomClock.startTimerHz(10);
}

void App::startChat()
{
    auto agent = createAgentLink();
    if (agent == nullptr)
        return;
    chat = std::make_unique<ChatHost>(
        services,
        ChatHost::Options{.agent = std::move(agent),
                          .clock = [] { return std::chrono::steady_clock::now(); },
                          .preferences = preferences->chat(),
                          .save = [this](const chat::Preferences &chosen) { preferences->setChat(chosen); },
                          .post = [](std::function<void()> work) { juce::MessageManager::callAsync(std::move(work)); },
                          .pageListens = [this] { return browser() != nullptr && browser()->isVisible(); },
                          .publish =
                              [this](const PageEvent &event) {
                                  browser()->emitEventIfBrowserIsVisible(juce::Identifier(event.name),
                                                                         juce::String::fromUTF8(event.text.c_str()));
                              }});
}

// The Sala and the project often change together, and the page hears of both at once.
void App::updateRoom()
{
    room->update();
    if (chat != nullptr)
        chat->tick();
    saver->update();
    const bool changed = std::exchange(roomChanged, false), progressed = std::exchange(roomProgressed, false);
    auto *target = browser();
    if (target == nullptr)
        return;
    if (const bool asking = saver->state().asking; std::exchange(questionOpen, asking) != asking)
    {
        questionBox.close();
        if (asking)
        {
            // The taskbar also closes a window that nobody sees.
            window->setMinimised(false);
            window->toFront(true);
            // Or the keys would stay with the window, which ignores them, until someone clicks on the page.
            target->setWantsKeyboardFocus(true);
            target->grabKeyboardFocus();
        }
    }
    // The whole state already tells the progress. The small event alone would speak of a state the page does not have.
    if (changed)
        publishRoom(*target);
    else if (progressed)
        target->publishRoomReading();
}

void App::closePressed()
{
    // Without the Sala there is nothing to save.
    if (saver == nullptr)
        return quit();
    // Whoever insists may be in front of a page that stopped, and without the question the app would never close.
    if (saver->state().asking && questionLooks == 0)
    {
        questionLooks = 8;
        questionClock.startTimerHz(4);
    }
    saver->leave([] { quit(); });
}

void App::lookForQuestion()
{
    const auto stop = [this] {
        questionLooks = 0;
        questionClock.stopTimer();
    };
    if (!saver->state().asking)
        return stop();
    if (--questionLooks > 0)
        return browser()->evaluateJavascript(
            "!!document.querySelector('[role=alertdialog]')",
            [stop, target = juce::Component::SafePointer<AppBrowser>(browser())](const auto &found) {
                const auto *shown = found.getResult();
                if (target != nullptr && shown != nullptr && static_cast<bool>(*shown))
                    stop();
            });
    stop();
    askOutsideThePage([this](ProjectControl::Choice choice) {
        saver->answerQuestion(choice, [this](const ProjectControl::Saved &saved) {
            if (saved.outcome == ProjectControl::Saved::Outcome::Failed)
                warn("A mixagem não foi salva", juce::String::fromUTF8(saved.message.c_str()), [](int) {});
        });
    });
}

void App::askOutsideThePage(std::function<void(ProjectControl::Choice)> done)
{
    using Role = juce::MessageBoxButtonRole;
    using Choice = ProjectControl::Choice;
    const auto button = [](const char *text, int code) {
        return juce::MessageBoxButtonOptions(juce::String::fromUTF8(text), code);
    };
    // The same words as in ui/components/SaveQuestion.tsx.
    questionBox = juce::NativeMessageBox::showScopedAsync(
        juce::MessageBoxOptions{}
            .withTitle("Salvar a mixagem?")
            .withMessage(juce::String::fromUTF8("Se não salvar, você perde o que mudou."))
            .withButton(button("Salvar", 1))
            .withButton(button("Não salvar", 2))
            .withButton(button("Cancelar", 0).withRole(Role::cancel).withPreferredAction())
            .withAssociatedComponent(window.get()),
        [done = std::move(done)](int code) {
            done(code == 1 ? Choice::Save : code == 2 ? Choice::Discard : Choice::Cancel);
        });
}

void App::projectChanged(const ChangeEvent &event)
{
    const auto text = juce::String::fromUTF8(encodeChange(bus(), event, session->projectId()).c_str());
    juce::MessageManager::callAsync([this, alive = std::weak_ptr(projectAlive), revision = event.revision, text] {
        if (alive.expired())
            return;
        if (auto *target = browser())
            publishChange(*target, revision, text);
    });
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
