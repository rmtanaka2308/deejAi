// Nothing here opens a real dialog, touches the mouse or drags anything: the computer may be in use.
#include "SongFiles.h"
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <memory>
#if JUCE_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace
{
using namespace deejai;
using Names = std::vector<juce::String>;

juce::String utf8(const char *text)
{
    return juce::String::fromUTF8(text);
}

// The accent is there on purpose: every path of these tests goes through it.
struct TestFolder
{
    const juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getNonexistentChildFile(utf8("deejAi-canções"), {}, false);
    ~TestFolder()
    {
        root.deleteRecursively();
    }

    juce::File add(const char *name) const
    {
        const auto file = root.getChildFile(utf8(name));
        REQUIRE(file.create().wasOk());
        return file;
    }

    // Relative to the folder, with the same separator on every system.
    Names names(const FoundSongs &found) const
    {
        Names result;
        for (const auto &path : found.paths)
        {
            const auto text = utf8(path.c_str());
            REQUIRE(juce::File::isAbsolutePath(text));
            result.push_back(juce::File(text).getRelativePathFrom(root).replaceCharacter('\\', '/'));
        }
        return result;
    }
};

bool neverStop()
{
    return false;
}

#if JUCE_WINDOWS
bool run(const juce::StringArray &command)
{
    juce::ChildProcess process;
    return process.start(command) && process.waitForProcessToFinish(10000) && process.getExitCode() == 0;
}
#endif

// A junction on Windows, because creating a symbolic link there asks for an administrator.
bool linkFolder(const juce::File &link, const juce::File &target)
{
#if JUCE_WINDOWS
    return run({"cmd", "/c", "mklink", "/J", link.getFullPathName(), target.getFullPathName()});
#else
    return target.createSymbolicLink(link, false);
#endif
}

// Nobody can list the folder while this lives.
struct Locked
{
    const juce::File folder;
    ~Locked()
    {
        allow(true);
    }
    bool allow(bool allowed) const
    {
#if JUCE_WINDOWS
        const juce::String everyone = "*S-1-1-0";
        return allowed ? run({"icacls", folder.getFullPathName(), "/remove:d", everyone})
                       : run({"icacls", folder.getFullPathName(), "/deny", everyone + ":(RX)"});
#else
        using std::filesystem::perms;
        std::filesystem::permissions(folder.getFullPathName().toStdString(), allowed ? perms::owner_all : perms::none);
        return true;
#endif
    }
};

struct Session
{
    juce::ScopedJuceInitialiser_GUI gui;
    TestFolder folder;
    std::unique_ptr<juce::Component> window = std::make_unique<juce::Component>();
    std::vector<SongFiles::Picker> pickers;
    std::function<void(std::vector<juce::File>)> pick;
    std::atomic<bool> mouseDown{true};
    SongFiles::System system;
    std::unique_ptr<SongFiles> songs;
    std::vector<FoundSongs> answers;
    SongFiles::Answer answer = [this](FoundSongs found) {
        CHECK(juce::MessageManager::getInstance()->isThisTheMessageThread());
        answers.push_back(std::move(found));
    };

    Session()
    {
        system.openPicker = [this](const auto &picker, auto done) {
            pickers.push_back(picker);
            pick = std::move(done);
        };
        system.mouseIsDown = [this] { return mouseDown.load(); };
        system.patienceMs = 100;
    }

    void open()
    {
        songs = std::make_unique<SongFiles>(*window, system);
    }

    static void pump(int ms)
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
    }

    template <class Condition> static bool waitUntil(Condition &&condition)
    {
        for (const auto start = juce::Time::getMillisecondCounter();
             !condition() && juce::Time::getMillisecondCounter() - start < 5000;)
            pump(5);
        return condition();
    }

    // Then waits longer than the patience, so that a second answer would show up too.
    bool answered(std::size_t count)
    {
        const bool enough = waitUntil([&] { return answers.size() >= count; });
        pump(250);
        return enough && answers.size() == count;
    }
};

// The window over the page: the visible one on the desktop that takes files.
juce::Component *cover()
{
    auto &desktop = juce::Desktop::getInstance();
    for (int i = 0; i < desktop.getNumComponents(); ++i)
        if (auto *found = desktop.getComponent(i);
            found->isShowing() && dynamic_cast<juce::FileDragAndDropTarget *>(found) != nullptr)
            return found;
    return nullptr;
}
} // namespace

TEST_CASE("A folder gives its songs and those in its subfolders, in natural order", "[songFiles]")
{
    const TestFolder folder;
    for (const auto *name : {"10.mp3", "2 - Coração.mp3", "Disco 10/1.mp4", "Disco 2/1.FLAC", "Disco 2/Extras/1.ogg"})
        folder.add(name);
    for (const auto *name : {"capa.jpg", "desktop.ini", "lista.m3u", "._2 - Coração.mp3", ".cache/1.mp3"})
        folder.add(name);
#if JUCE_WINDOWS
    const auto mark = [&](const char *name, DWORD attributes) {
        folder.add(name);
        const auto path = folder.root.getChildFile(juce::String(name).upToFirstOccurrenceOf("/", false, false));
        REQUIRE(SetFileAttributesW(path.getFullPathName().toWideCharPointer(), attributes));
    };
    mark("oculta.mp3", FILE_ATTRIBUTE_HIDDEN);
    mark("sistema.mp3", FILE_ATTRIBUTE_SYSTEM);
    mark("Escondida/1.mp3", FILE_ATTRIBUTE_HIDDEN);
#endif
    // The person chose the picture itself too, and only what comes from inside a folder is filtered.
    const auto found = findSongs({folder.root.getChildFile("capa.jpg"), folder.root}, 100, neverStop);
    CHECK(folder.names(found) == Names{"capa.jpg", utf8("2 - Coração.mp3"), "10.mp3", "Disco 2/1.FLAC",
                                       "Disco 2/Extras/1.ogg", "Disco 10/1.mp4"});
    CHECK_FALSE(found.more);
}

TEST_CASE("A link back to the folder and a locked subfolder do not stop the search", "[songFiles]")
{
    const TestFolder folder;
    folder.add("1.mp3");
    folder.add("Trancada/2.mp3");
    folder.add("Zebra/3.mp3");
    const auto link = folder.root.getChildFile("Atalho");
    REQUIRE(linkFolder(link, folder.root));
    REQUIRE(link.getChildFile("Zebra/3.mp3").existsAsFile());
    const Locked locked{folder.root.getChildFile("Trancada")};
    REQUIRE(locked.allow(false));
    REQUIRE(locked.folder.getNumberOfChildFiles(juce::File::findFiles) == 0);

    CHECK(folder.names(findSongs({folder.root}, 100, neverStop)) == Names{"1.mp3", "Zebra/3.mp3"});
}

TEST_CASE("The search ends past the limit, saying there was more, and when told to stop", "[songFiles]")
{
    const TestFolder folder;
    for (const auto *name : {"1.mp3", "2.mp3", "A/3.mp3", "B/4.mp3", "C/5.mp3"})
        folder.add(name);
    const auto some = findSongs({folder.root}, 3, neverStop);
    CHECK(folder.names(some) == Names{"1.mp3", "2.mp3", "A/3.mp3"});
    CHECK(some.more);
    CHECK_FALSE(findSongs({folder.root}, 5, neverStop).more);

    int asked = 0;
    CHECK(findSongs({folder.root}, 100, [&] { return ++asked > 2; }).paths.size() < 5);
    CHECK(asked > 2);
}

TEST_CASE("Each picker answers once, with what the person chose or with nothing", "[songFiles]")
{
    Session session;
    session.open();
    const auto &folder = session.folder;
    using Flags = juce::FileBrowserComponent;

    session.songs->chooseFiles(2, session.answer);
    REQUIRE(session.pickers.size() == 1);
    CHECK(session.pickers[0].title == utf8("Escolha as músicas"));
    CHECK(session.pickers[0].formats == songFormats);
    CHECK(session.pickers[0].flags == (Flags::openMode | Flags::canSelectFiles | Flags::canSelectMultipleItems));

    // Only one dialog at a time. The request in the way must not break the first one.
    session.songs->chooseFolder(2, session.answer);
    CHECK(session.pickers.size() == 1);
    REQUIRE(session.answered(1));
    CHECK(session.answers[0].paths.empty());

    session.pick({folder.add("b.mp3"), folder.add("a.xyz"), folder.add("c.mp3")});
    REQUIRE(session.answered(2));
    CHECK(folder.names(session.answers[1]) == Names{"b.mp3", "a.xyz"});
    CHECK(session.answers[1].more);

    session.songs->chooseFolder(100, session.answer);
    REQUIRE(session.pickers.size() == 2);
    CHECK(session.pickers[1].title == utf8("Escolha uma pasta com músicas"));
    CHECK(session.pickers[1].flags == (Flags::openMode | Flags::canSelectDirectories));
    session.pick({folder.root});
    REQUIRE(session.answered(3));
    CHECK(folder.names(session.answers[2]) == Names{"b.mp3", "c.mp3"});

    session.songs->chooseFiles(100, session.answer);
    session.pick({});
    REQUIRE(session.answered(4));
    CHECK(session.answers[3].paths.empty());
}

TEST_CASE("A search leaves the window free, and closing the app stops it", "[songFiles]")
{
    Session session;
    std::atomic<bool> searching{false}, ended{false};
    session.system.search = [&](const auto &, std::size_t, const std::function<bool()> &stopped) {
        if (juce::MessageManager::getInstance()->isThisTheMessageThread())
            return FoundSongs{}; // Waiting here would hang the test instead of failing it.
        searching = true;
        while (!stopped())
            juce::Thread::sleep(1);
        ended = true;
        return FoundSongs{{"late"}};
    };
    session.open();
    session.songs->chooseFolder(100, session.answer);
    REQUIRE(session.pickers.size() == 1);
    session.pick({session.folder.root});
    REQUIRE(session.waitUntil([&] { return searching.load(); }));
    session.pump(50); // The messages of the window still run.
    CHECK_FALSE(ended);

    session.songs.reset();
    CHECK(ended);
    CHECK(session.answered(0));
}

TEST_CASE("A picker that answers after the app closed finds nobody", "[songFiles]")
{
    Session session;
    session.open();
    session.songs->chooseFiles(100, session.answer);
    REQUIRE(session.pickers.size() == 1);
    session.songs.reset();
    session.pick({session.folder.add("1.mp3")});
    CHECK(session.answered(0));
}

#if JUCE_WINDOWS
namespace
{
// The page is placed where no monitor shows it, so nothing appears on the screen.
struct DragSession : Session
{
    const float scale;

    explicit DragSession(float wanted = 1.0f) : scale(juce::Desktop::getInstance().getGlobalScaleFactor())
    {
        auto &desktop = juce::Desktop::getInstance();
        desktop.setGlobalScaleFactor(wanted);
        const auto corner = desktop.getDisplays().getTotalBounds(false).getTopLeft();
        window->setBounds(corner.x - 901, corner.y - 703, 401, 303);
        window->setOpaque(true); // Or the pointer would go through it.
        window->addToDesktop(juce::ComponentPeer::windowIsTemporary);
        window->setVisible(true);
        open();
    }
    ~DragSession()
    {
        songs.reset();
        window.reset();
        juce::Desktop::getInstance().setGlobalScaleFactor(scale);
    }

    static RECT onScreen(juce::Component &component)
    {
        RECT area{};
        REQUIRE(GetWindowRect(static_cast<HWND>(component.getWindowHandle()), &area));
        return area;
    }

    // Who gets a click or a drop in the middle of the page. Windows answers even outside the monitors.
    static HWND underPointer(const RECT &area)
    {
        return WindowFromPoint({(area.left + area.right) / 2, (area.top + area.bottom) / 2});
    }

    // What JUCE does when Windows reports the drag, which ends up in fileDragEnter, fileDragExit and filesDropped.
    juce::ComponentPeer::DragInfo drag;
    void over()
    {
        REQUIRE(cover() != nullptr);
        drag.position = cover()->getLocalBounds().getCentre();
        CHECK(cover()->getPeer()->handleDragMove(drag));
    }

    bool uncovered()
    {
        return waitUntil([] { return cover() == nullptr; });
    }
};
} // namespace

TEST_CASE("Dropped files and folders arrive with their full paths", "[songDrag]")
{
    DragSession session(GENERATE(1.0f, 1.5f));
    const auto &folder = session.folder;
    folder.add("Pasta/10.mp3");
    folder.add("Pasta/2 - Coração.mp3");
    folder.add("Pasta/capa.jpg");
    session.drag.files = {folder.add("avulsa.xyz").getFullPathName(),
                          folder.root.getChildFile("Pasta").getFullPathName()};

    // Twice, because the person may bring more songs later.
    for (std::size_t drop = 1; drop <= 2; ++drop)
    {
        session.songs->dragEntered(100, session.answer);
        session.over();
        const auto page = session.onScreen(*session.window), above = session.onScreen(*cover());
        CHECK(EqualRect(&page, &above));
        CHECK(session.waitUntil([&] { return session.underPointer(page) == cover()->getWindowHandle(); }));

        CHECK(cover()->getPeer()->handleDragDrop(session.drag));
        session.mouseDown = false;
        REQUIRE(session.answered(drop));
        CHECK(session.uncovered());
        CHECK(session.underPointer(page) == session.window->getWindowHandle());
        CHECK(folder.names(session.answers.back()) ==
              Names{"avulsa.xyz", utf8("Pasta/2 - Coração.mp3"), "Pasta/10.mp3"});
        session.mouseDown = true;
    }
}

TEST_CASE("The window over the page always leaves and the request is always answered", "[songDrag]")
{
    DragSession session;
    session.drag.files = {session.folder.add("1.mp3").getFullPathName()};
    session.songs->dragEntered(100, session.answer);
    REQUIRE(cover() != nullptr);

    SECTION("the drag leaves the page, or the person presses Esc")
    {
        session.over();
        cover()->getPeer()->handleDragExit(session.drag);
    }
    SECTION("the drag ended before the window appeared")
    {
        session.mouseDown = false;
    }
    SECTION("the drag never reaches the window")
    {
    }
    SECTION("the drag ends without a word, as when the other program closes")
    {
        session.over();
        session.mouseDown = false;
    }
    SECTION("the app moves")
    {
        session.over();
        session.window->setTopLeftPosition(session.window->getPosition().translated(30, 0));
    }
    SECTION("the app is minimised")
    {
        session.over();
        session.window->getPeer()->setMinimised(true);
    }
    SECTION("the app closes the page")
    {
        session.over();
        session.window.reset();
    }
    REQUIRE(session.answered(1));
    CHECK(session.answers[0].paths.empty());
    CHECK(session.uncovered());
}

TEST_CASE("A drag held still over the page is not given up", "[songDrag]")
{
    DragSession session;
    session.drag.files = {session.folder.add("1.mp3").getFullPathName()};
    session.songs->dragEntered(100, session.answer);
    session.over();
    // The page may repeat its warning before the window covers it.
    session.songs->dragEntered(100, session.answer);
    REQUIRE(session.answered(1));
    CHECK(session.answers[0].paths.empty());

    session.pump(5 * session.system.patienceMs);
    REQUIRE(cover() != nullptr);
    cover()->getPeer()->handleDragDrop(session.drag);
    REQUIRE(session.answered(2));
    CHECK(session.folder.names(session.answers[1]) == Names{"1.mp3"});
}

TEST_CASE("Closing the app takes the window over the page with it", "[songDrag]")
{
    DragSession session;
    session.songs->dragEntered(100, session.answer);
    REQUIRE(cover() != nullptr);
    session.songs.reset();
    CHECK(cover() == nullptr);
    CHECK(session.answered(0));
}
#else
using DragSession = Session; // There the files dropped on the page are not received yet.
#endif

TEST_CASE("With no drag left to receive, the request is still answered", "[songDrag]")
{
    DragSession session;
    session.open();
    session.mouseDown = false;
    session.songs->dragEntered(100, session.answer);
    REQUIRE(session.answered(1));
    CHECK(session.answers[0].paths.empty());
    CHECK(cover() == nullptr);
}
