// Nothing here opens a real dialog, touches the mouse or drags anything: the computer may be in use.
#include "SongFiles.h"
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <memory>
#include <new>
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

// The accent is there on purpose: every path of these tests goes through it. The id lets two runs share a computer.
struct TestFolder
{
    const juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile(utf8("deejAi-canções-") + juce::Uuid().toString());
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

// Like the app's, where the page is the content of a window with a frame around it.
struct Window final : juce::Component
{
    juce::Component page;
    Window()
    {
        setBounds(0, 0, 501, 403);
        page.setBounds(7, 31, 401, 303);
        addAndMakeVisible(page);
    }
};

struct Session
{
    juce::ScopedJuceInitialiser_GUI gui;
    TestFolder folder;
    std::unique_ptr<Window> window = std::make_unique<Window>();
    std::vector<SongFiles::Picker> pickers;
    std::function<void(std::vector<juce::File>)> pick;
    std::atomic<bool> mouseDown{true};
    SongFiles::System system;
    std::unique_ptr<SongFiles> songs;
    std::vector<std::optional<FoundSongs>> answers;
    SongFiles::Answer answer = [this](std::optional<FoundSongs> found) {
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
        songs = std::make_unique<SongFiles>(window->page, system);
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

    // The songs of an answer that came because the person brought something.
    Names songsIn(std::size_t index) const
    {
        REQUIRE(answers.at(index).has_value());
        return folder.names(*answers[index]);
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
    // The person chose the text itself too, and only what comes from inside a folder is filtered. Whatever they clicked
    // last comes first from the system.
    folder.add("Disco 3.txt");
    const auto at = [&](const char *name) { return folder.root.getChildFile(name); };
    CHECK(folder.names(findSongs({at("Disco 10"), at("Disco 2"), at("Disco 3.txt")}, 100, neverStop)) ==
          Names{"Disco 2/1.FLAC", "Disco 2/Extras/1.ogg", "Disco 3.txt", "Disco 10/1.mp4"});
    const auto found = findSongs({folder.root}, 100, neverStop);
    CHECK(folder.names(found) ==
          Names{utf8("2 - Coração.mp3"), "10.mp3", "Disco 2/1.FLAC", "Disco 2/Extras/1.ogg", "Disco 10/1.mp4"});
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

TEST_CASE("A folder whose name is not text still gives its songs", "[songFiles]")
{
    const TestFolder folder;
    folder.add("1.mp3");
    folder.add("Festa \xED\xA0\xBC/2.mp3"); // Half of an emoji, which Windows accepts.
    CHECK(folder.names(findSongs({folder.root}, 100, neverStop)) == Names{"1.mp3", utf8("Festa \xED\xA0\xBC/2.mp3")});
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
    const auto none = findSongs({folder.root}, 0, neverStop); // The queue is full.
    CHECK((none.paths.empty() && none.more));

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
    CHECK_FALSE(session.answers[0]);

    session.pick({folder.add("b.mp3"), folder.add("a.xyz"), folder.add("c.mp3")});
    REQUIRE(session.answered(2));
    CHECK(session.songsIn(1) == Names{"a.xyz", "b.mp3"});
    CHECK(session.answers[1]->more);

    session.songs->chooseFolder(100, session.answer);
    REQUIRE(session.pickers.size() == 2);
    CHECK(session.pickers[1].title == utf8("Escolha uma pasta com músicas"));
    CHECK(session.pickers[1].flags == (Flags::openMode | Flags::canSelectDirectories));
    session.pick({folder.root});
    REQUIRE(session.answered(3));
    CHECK(session.songsIn(2) == Names{"b.mp3", "c.mp3"});

    // Giving up says nothing. A folder without songs is an answer, because the person needs to know.
    session.songs->chooseFiles(100, session.answer);
    session.pick({});
    REQUIRE(session.answered(4));
    CHECK_FALSE(session.answers[3]);
    session.songs->chooseFolder(100, session.answer);
    session.pick({folder.add("Fotos/capa.jpg").getParentDirectory()});
    REQUIRE(session.answered(5));
    CHECK(session.songsIn(4).empty());
    CHECK_FALSE(session.answers[4]->more);
}

TEST_CASE("A request made during the search of another gets its own songs", "[songFiles]")
{
    Session session;
    std::atomic<bool> go{false};
    session.system.search = [&](auto chosen, std::size_t limit, const std::function<bool()> &stopped) {
        while (!go && !stopped())
            juce::Thread::sleep(1);
        return findSongs(std::move(chosen), limit, stopped);
    };
    session.open();
    for (const auto *name : {"B/1.mp3", "A/2.mp3"})
    {
        session.songs->chooseFolder(100, session.answer);
        session.pick({session.folder.add(name).getParentDirectory()});
    }
    CHECK(session.answered(0));
    go = true;
    REQUIRE(session.answered(2));
    CHECK(session.songsIn(0) == Names{"B/1.mp3"});
    CHECK(session.songsIn(1) == Names{"A/2.mp3"});
}

TEST_CASE("A search that breaks still answers, as if it had found nothing", "[songFiles]")
{
    Session session;
    session.system.search = [](auto, std::size_t, const auto &) -> FoundSongs { throw std::bad_alloc(); };
    session.open();
    session.songs->chooseFolder(100, session.answer);
    session.pick({session.folder.root});
    REQUIRE(session.answered(1));
    CHECK(session.songsIn(0).empty());
}

TEST_CASE("A search leaves the window free, and closing the app stops it", "[songFiles]")
{
    Session session;
    std::atomic<bool> searching{false}, ended{false};
    session.system.search = [&](auto, std::size_t, const std::function<bool()> &stopped) {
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
// The window is placed where no monitor shows it, so nothing appears on the screen.
struct DragSession : Session
{
    const float scale, scaleBefore = juce::Desktop::getInstance().getGlobalScaleFactor();

    explicit DragSession(float wanted = 1.0f) : scale(wanted)
    {
        juce::Desktop::getInstance().setGlobalScaleFactor(scale);
        putOffScreen(*window, 0);
        open();
    }

    // Another run of these tests may have its windows there too, so each one picks a place.
    static void putOffScreen(juce::Component &component, int offset)
    {
        static auto &random = juce::Random::getSystemRandom();
        static const juce::Point<int> away{901 + 1000 * random.nextInt(20), 703 + 1000 * random.nextInt(20)};
        const auto corner = juce::Desktop::getInstance().getDisplays().getTotalBounds(false).getTopLeft();
        component.setBounds((corner - away).x + offset, (corner - away).y, 501, 403);
        component.setOpaque(true); // Or the pointer would go through it.
        component.addToDesktop(juce::ComponentPeer::windowIsTemporary);
        component.setVisible(true);
    }

    ~DragSession()
    {
        songs.reset();
        window.reset();
        juce::Desktop::getInstance().setGlobalScaleFactor(scaleBefore);
    }

    // In pixels of the monitor.
    juce::Rectangle<int> pageOnScreen() const
    {
        const auto area = (window->page.getBounds().toFloat() * scale).toNearestInt();
        return area + onScreen(*window).getPosition();
    }

    static juce::Rectangle<int> onScreen(juce::Component &component)
    {
        RECT area{};
        REQUIRE(GetWindowRect(static_cast<HWND>(component.getWindowHandle()), &area));
        return {area.left, area.top, area.right - area.left, area.bottom - area.top};
    }

    // Which window gets a click or a drop there. Windows answers even outside the monitors.
    static void *under(juce::Point<int> pointer)
    {
        return WindowFromPoint({pointer.x, pointer.y});
    }

    static bool coverIsUnder(juce::Point<int> pointer)
    {
        return waitUntil([&] { return cover() != nullptr && under(pointer) == cover()->getWindowHandle(); });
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
    session.drag.files = {folder.root.getChildFile("Pasta").getFullPathName(),
                          folder.add("avulsa.xyz").getFullPathName()};

    // Twice, because the person may bring more songs later.
    for (std::size_t drop = 1; drop <= 2; ++drop)
    {
        session.songs->dragEntered(100, session.answer);
        session.over();
        const auto page = session.pageOnScreen(), above = session.onScreen(*cover());
        // One pixel of slack, because at 150% the window and the page are rounded to whole pixels separately.
        CHECK(page.expanded(1).contains(above));
        CHECK(above.expanded(1).contains(page));
        CHECK(session.coverIsUnder(page.getCentre()));
        CHECK(session.under(page.getTopLeft() - juce::Point<int>(4, 4)) == session.window->getWindowHandle());

        // It never has the keyboard, and tells Windows not to give it even with a click.
        auto *handle = static_cast<HWND>(cover()->getWindowHandle());
        CHECK((GetForegroundWindow() != handle && GetFocus() != handle));
        CHECK(SendMessageW(handle, WM_MOUSEACTIVATE, 0, MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN)) == MA_NOACTIVATE);

        CHECK(cover()->getPeer()->handleDragDrop(session.drag));
        session.mouseDown = false;
        REQUIRE(session.answered(drop));
        CHECK(session.uncovered());
        CHECK(session.under(page.getCentre()) == session.window->getWindowHandle());
        CHECK(session.songsIn(drop - 1) == Names{"avulsa.xyz", utf8("Pasta/2 - Coração.mp3"), "Pasta/10.mp3"});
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
    SECTION("the window closes")
    {
        session.over();
        session.window.reset();
    }
    REQUIRE(session.answered(1));
    CHECK_FALSE(session.answers[0]);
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
    CHECK_FALSE(session.answers[0]);

    session.pump(5 * session.system.patienceMs);
    REQUIRE(cover() != nullptr);
    cover()->getPeer()->handleDragDrop(session.drag);
    REQUIRE(session.answered(2));
    CHECK(session.songsIn(1) == Names{"1.mp3"});
}

TEST_CASE("The window over the page does not cover a program in front of the app", "[songDrag]")
{
    DragSession session;
    juce::Component other; // Over the right half of the page.
    session.putOffScreen(other, 200);
    session.songs->dragEntered(100, session.answer);
    const auto page = session.pageOnScreen();
    CHECK(session.coverIsUnder(page.getTopLeft().translated(20, 20)));
    CHECK(session.under(page.getBottomRight().translated(-20, -20)) == other.getWindowHandle());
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
    CHECK_FALSE(session.answers[0]);
    CHECK(cover() == nullptr);
}
