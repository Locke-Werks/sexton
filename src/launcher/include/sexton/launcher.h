// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Win key launcher: a lone Win press opens a text box; Enter opens the
// best match (app, Settings page, file, folder) or, when nothing matches
// well, searches the web with the text exactly as typed.
//
// Pieces, from the bottom up:
//   - ranking functions, pure and testable (SearchKey, MatchScore, ...);
//   - WinKeyFilter, the pure decision logic for the keyboard hook;
//   - KeyHook, the WH_KEYBOARD_LL hook that delivers the lone Win press and
//     buffers what is typed until the launcher window has the keyboard;
//   - AppCatalog, the Start menu's apps plus ms-settings: pages;
//   - FileProvider, the interface the index lane implements for files;
//   - LaunchSink, what actually opens things (ShellLaunchSink in production);
//   - LauncherController and ResultsModel, which QML binds to.

#include <QAbstractListModel>
#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace sexton::launcher {

// ---------------------------------------------------------------- items ---

enum class ItemKind { App, Setting, File, Folder, Archive, Web };

struct Item {
    ItemKind kind = ItemKind::File;
    QString name;    // what is shown and matched: app name, page name, file name
    QString detail;  // second line: "app", "settings", or the parent folder
    // App: the shell:AppsFolder parsing name. Setting: the ms-settings: URI.
    // File, Folder, Archive: the full path. Web: the query or URL.
    QString target;
    QString key;          // SearchKey(name); filled by the catalog or ranker
    bool program = false; // a File that is an executable (.exe, .lnk, .bat...)
    QString hueKey;       // design-system kind: code, docs, image, ..., program
    QString meta;         // right-hand text: "2 days ago", the browser name
};

// ------------------------------------------------------------- ranking ---

// Case-folded, accent-stripped, whitespace-simplified.
[[nodiscard]] QString SearchKey(const QString& text);

namespace match {
inline constexpr int kNone = -1;
inline constexpr int kInitials = 100;   // "vsc" -> "visual studio code"
inline constexpr int kSubstring = 200;  // "pad" -> "notepad"
inline constexpr int kAllWords = 250;   // "stu code" -> "visual studio code"
inline constexpr int kWordPrefix = 300; // "code" -> "visual studio code"
inline constexpr int kPrefix = 400;     // "note" -> "notepad"
inline constexpr int kExact = 500;
}  // namespace match

// Both arguments already SearchKey'd. Negative means no match.
[[nodiscard]] int MatchScore(const QString& key, const QString& needle);
// Every typed word starts a word of the name.
[[nodiscard]] bool IsStrongMatch(const QString& key, const QString& needle);
// Starts with how/what/why/who/when/where/can/is/does, or ends in '?'.
[[nodiscard]] bool LooksLikeQuestion(const QString& text);
// Already a web address: has an http(s) scheme, or is host.tld[/path] with
// no spaces. Returns the URL to open (scheme added) or empty.
[[nodiscard]] QString AsWebAddress(const QString& text);
// Classifies a path by extension into Archive / program / hue key.
void ClassifyPath(Item& item, bool isDir);

struct Ranked {
    std::vector<Item> items;  // includes the web row
    int webRow = -1;
    int defaultSelection = 0;
};
// Ranks candidates for `text`. Installed apps always sit above program files;
// the web row is last unless nothing matches strongly or the text is a
// question no name matches whole, in which case it is first and selected.
[[nodiscard]] Ranked Rank(const QString& text, const std::vector<Item>& candidates, const QString& browserName,
                          int limit = 8);

// ------------------------------------------------------------ providers ---

// Supplies file and folder results. The index lane implements this. Called on
// the GUI thread for every keystroke, and synchronously on Enter if the
// visible results are stale, so it has to answer from memory in well under
// a frame. Return Items with kind File or Folder and target = full path; the
// launcher classifies archives and programs itself.
class FileProvider {
public:
    virtual ~FileProvider() = default;
    virtual std::vector<Item> query(const QString& text, int limit) = 0;
};

// The Start menu's "All apps" (shell:AppsFolder merges Start menu shortcuts
// from both trees with every packaged app) plus the ms-settings: pages.
class AppCatalog : public QObject {
    Q_OBJECT
public:
    explicit AppCatalog(QObject* parent = nullptr);
    ~AppCatalog() override;
    // Enumerates on a worker thread; ready() fires on the GUI thread.
    void load();
    // For tests: replaces the apps without touching COM.
    void setApps(std::vector<Item> apps);
    [[nodiscard]] const std::vector<Item>& items() const { return items_; }
    [[nodiscard]] static std::vector<Item> SettingsPages();
Q_SIGNALS:
    void ready();

private:
    std::vector<Item> items_;
    std::thread worker_;
};

// -------------------------------------------------------------- actions ---

// Where activation ends up. The controller decides what to do; the sink does
// it. Tests use a fake that records calls.
class LaunchSink {
public:
    virtual ~LaunchSink() = default;
    virtual bool launchApp(const QString& appId, bool admin) = 0;
    virtual bool openUri(const QString& uri) = 0;  // ms-settings:, http(s)
    virtual bool openFile(const QString& path, bool admin) = 0;  // default verb
    virtual bool searchWeb(const QString& query) = 0;
};

// Production sink. Non-admin launches go through Explorer's own
// IShellDispatch2::ShellExecute so the child gets Explorer's token: a
// uiAccess or elevated Sexton never hands its privileges on.
class ShellLaunchSink : public LaunchSink {
public:
    bool launchApp(const QString& appId, bool admin) override;
    bool openUri(const QString& uri) override;
    bool openFile(const QString& path, bool admin) override;
    bool searchWeb(const QString& query) override;
};

// Launch helpers, usable on their own.
// Runs through the desktop shell window (Explorer) at its integrity. Falls
// back to ShellExecuteEx if no shell window answers. Empty verb = default.
bool ShellExecuteUnelevated(const QString& file, const QString& args = {}, const QString& verb = {},
                            const QString& dir = {});
bool ShellExecuteAsAdmin(const QString& file, const QString& args = {});

// The default browser, from the https UserChoice ProgId.
struct DefaultBrowser {
    QString progId;
    QString name;  // short lowercase label for the web row: "edge", "firefox"
    bool isEdge = false;
};
[[nodiscard]] DefaultBrowser DetectDefaultBrowser();
// Engine URL for non-Edge browsers; %s is the percent-encoded query.
void SetSearchUrlTemplate(const QString& tmpl);
[[nodiscard]] QString SearchUrlTemplate();
// Edge: msedge.exe "? <query>", which uses Edge's own engine. Others: the
// template URL through the default browser.
bool SearchWeb(const QString& query);

// ---------------------------------------------------------- controller ---

class ResultsModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Role { NameRole = Qt::UserRole + 1, NameRichRole, DetailRole, KindRole, HueRole, MetaRole, IsWebRole };
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex& = {}) const override { return int(items_.size()); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    [[nodiscard]] int count() const { return rowCount(); }
    void setItems(std::vector<Item> items, const QString& needle);
    [[nodiscard]] const std::vector<Item>& items() const { return items_; }
Q_SIGNALS:
    void countChanged();

private:
    std::vector<Item> items_;
    QString needle_;
};

class LauncherController : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY textChanged)
    Q_PROPERTY(QObject* results READ resultsObject CONSTANT)
    Q_PROPERTY(int selectedIndex READ selectedIndex NOTIFY selectedIndexChanged)
    Q_PROPERTY(QString browserName READ browserName NOTIFY browserNameChanged)
public:
    // The sink is not owned; it must outlive the controller.
    explicit LauncherController(LaunchSink* sink, QObject* parent = nullptr);

    void setAppCatalog(AppCatalog* catalog);           // not owned
    void setFileProvider(FileProvider* provider);      // not owned; may be null
    void setBrowserName(const QString& name);

    [[nodiscard]] QString text() const { return text_; }
    void setText(const QString& text);
    [[nodiscard]] ResultsModel* results() { return &model_; }
    [[nodiscard]] QObject* resultsObject() { return &model_; }
    [[nodiscard]] int selectedIndex() const { return selected_; }
    [[nodiscard]] QString browserName() const { return browser_; }
    // Generation of the text vs the generation the visible results were
    // computed for; equal when fresh.
    [[nodiscard]] quint64 textGeneration() const { return textGen_; }
    [[nodiscard]] quint64 resultsGeneration() const { return resultsGen_; }

    // Arrow keys. Locks the selection against later result updates.
    Q_INVOKABLE void moveSelection(int delta);
    // Enter with Qt::KeyboardModifiers. Acts on the text as it stands now.
    Q_INVOKABLE void activate(int modifiers);
    // Esc: clears the text, or asks to close when already empty.
    Q_INVOKABLE void escape();
    // Called when the launcher is closed or reopened: clears text and lock.
    Q_INVOKABLE void reset();
    // Recomputes results now, synchronously.
    void refreshNow();

Q_SIGNALS:
    void textChanged();
    void selectedIndexChanged();
    void browserNameChanged();
    void openFolder(const QString& path);   // a folder, opened in Sexton
    void showInFolder(const QString& path); // reveal the item in Sexton
    void aboutToActivate(const QString& text, int modifiers);
    void activated(int kind, const QString& target, int modifiers);
    void closeRequested();

private:
    void scheduleRefresh();
    void dispatch(const Item& item, Qt::KeyboardModifiers mods);

    LaunchSink* sink_;
    AppCatalog* catalog_ = nullptr;
    FileProvider* files_ = nullptr;
    ResultsModel model_;
    QString text_;
    QString browser_ = QStringLiteral("browser");
    int selected_ = 0;
    bool userMoved_ = false;
    bool refreshQueued_ = false;
    quint64 textGen_ = 0;
    quint64 resultsGen_ = 0;
};

// ------------------------------------------------------------- Win key ---

// The pure decision logic of the hook, after Ossuary's WinKeyFilter with the
// snap keys and Ctrl+Esc removed. A Win press released with no other key in
// between is Start: its release is swallowed and replayed behind a mask key,
// so neither Explorer nor win32k ever sees a lone Win press and the Start
// menu stays shut. Every chord (Win+E, Win+R, Win+Shift+S...) passes whole.
class WinKeyFilter {
public:
    enum class Kind { Other, LeftWin, RightWin };
    struct Decision {
        bool swallow = false;
        bool replayWinUp = false;  // send mask down/up, then this Win up
        bool start = false;        // open the launcher
    };
    // canReplay: false when the foreground window is of higher integrity and
    // would drop the replayed release, leaving Win stuck; the release then
    // passes and Start is not delivered.
    Decision onKey(Kind kind, bool down, bool canReplay = true);

private:
    bool left_ = false;
    bool right_ = false;
    bool otherKey_ = false;
};

// The low-level hook, on a thread of its own so a busy GUI thread cannot push
// it past the system's hook timeout. Between a Start delivery and
// endBuffering() it swallows every key event (Win excepted) into an in-memory
// queue. endBuffering(hwnd) posts them, in order, straight to the launcher's
// focused window as WM_KEYDOWN/WM_CHAR/WM_KEYUP; posted messages are read
// before input, so later real keys cannot overtake them. Known limit of that
// path: Qt reads modifier state from the real keyboard, so a modifier typed
// inside the buffer window (Ctrl+Enter within ~50 ms of Win) arrives as text
// without its modifier. endBuffering() with no window (or the timeout)
// replays them with SendInput instead, holding back
// any real key that arrives during the replay until the replay has passed,
// so nothing is lost or reordered while the launcher takes focus. The queue
// is never logged or stored; if the launcher does not take focus within
// bufferTimeoutMs the keys are replayed to whatever has focus.
class KeyHook : public QObject {
    Q_OBJECT
public:
    explicit KeyHook(QObject* parent = nullptr);
    ~KeyHook() override;
    // False if the hook could not be installed or Sexton should step aside
    // (ShouldStepAside()).
    bool start(int bufferTimeoutMs = 1500);
    void stop();
    [[nodiscard]] bool running() const;
    // Call once the launcher window has keyboard focus.
    // window: the HWND that has keyboard focus (QWindow::winId()), or 0.
    void endBuffering(quintptr window = 0);

    struct Impl;  // public only so the hook procedure can reach it

Q_SIGNALS:
    void startPressed();  // on the GUI thread

private:
    std::unique_ptr<Impl> d_;
};

// True when Explorer is not the shell (Ossuary is): the Winlogon Shell value
// names something other than explorer.exe, or the process owning the shell
// window is ossuary.exe. Ossuary has its own launcher then.
[[nodiscard]] bool ShouldStepAside();

}  // namespace sexton::launcher
