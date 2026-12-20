// SPDX-License-Identifier: GPL-3.0-or-later
// sexton-shellhost.exe and its protocol.
//
// The helper admits exactly one client: sexton.exe from its own directory,
// the process named on its command line. So the round trip copies the real
// helper and this test (as sexton.exe) into a scratch directory and runs
// the copy, which drives the helper through the library's client and reports
// on stdout. The refusals are checked from this process, which is not
// sexton.exe, and from a second connection.

#include "image_provider.h"
#include "shell_host_client.h"
#include "shellhost/protocol.h"
#include "test_util.h"

#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtTest>

#include <chrono>
#include <cstring>
#include <future>

using namespace sexton::files;

namespace {

constexpr char kHelperName[] = "sexton-shellhost.exe";

wire::Pixels Checker(std::uint32_t w, std::uint32_t h)
{
    wire::Pixels p;
    p.width = w;
    p.height = h;
    p.bgra.resize(std::size_t{w} * h * 4);
    for (std::size_t i = 0; i < p.bgra.size(); ++i) {
        p.bgra[i] = static_cast<std::uint8_t>(i * 7);
    }
    return p;
}

wire::MenuItem Item(std::uint32_t id, const wchar_t* text, const wchar_t* verb, std::uint32_t flags = 0)
{
    wire::MenuItem m;
    m.id = id;
    m.text = text;
    m.verb = verb;
    m.flags = flags;
    return m;
}

wire::Reply Ask(ShellHostClient& client, wire::Op op, std::vector<std::uint8_t> payload, DWORD timeout_ms = 30000)
{
    auto promise = std::make_shared<std::promise<wire::Reply>>();
    auto future = promise->get_future();
    client.request(op, std::move(payload), [promise](const wire::Reply& r) { promise->set_value(r); }, timeout_ms);
    if (future.wait_for(std::chrono::milliseconds(timeout_ms + 5000)) != std::future_status::ready) {
        wire::Reply r;
        r.status = wire::kTimedOut;
        return r;
    }
    return future.get();
}

std::vector<std::uint8_t> ImagePayload(const QString& path, std::uint32_t size, std::uint32_t flags)
{
    wire::ImageRequest req;
    req.path = path.toStdWString();
    req.size = size;
    req.flags = flags;
    wire::Writer w;
    req.write(w);
    return w.take();
}

// ---------------------------------------------------------------------------
// Run as sexton.exe, beside a copy of the helper.
// ---------------------------------------------------------------------------

int RoundTrip(const QString& file, QTextStream& out)
{
    const std::wstring helper =
        QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + u'/' + QLatin1String(kHelperName)).toStdWString();
    ShellHostClient client(helper);
    auto fail = [&out](const char* step) {
        out << "FAIL " << step << Qt::endl;
        return 1;
    };

    wire::Reply r = Ask(client, wire::Op::Hello, {});
    if (!r.ok()) {
        return fail("hello");
    }
    wire::HelloReply hello;
    wire::Reader hr(r.payload);
    if (!hello.read(hr) || hello.version != wire::kVersion || hello.pid != client.helperPid()) {
        return fail("hello body");
    }
    out << "hello ok" << Qt::endl;

    r = Ask(client, wire::Op::Image, ImagePayload(file, 32, wire::kImageIconOnly));
    wire::ImageReply image;
    wire::Reader ir(r.payload);
    if (!r.ok() || !image.read(ir) || image.pixels.width == 0 || image.pixels.width > 32 || image.pixels.height > 32) {
        return fail("icon");
    }
    const QImage qimage = ImageFromPixels(image.pixels);
    if (qimage.isNull() || qimage.width() != static_cast<int>(image.pixels.width)) {
        return fail("icon to QImage");
    }
    out << "icon ok " << image.pixels.width << "x" << image.pixels.height << Qt::endl;

    r = Ask(client, wire::Op::Image, ImagePayload(QStringLiteral(".txt"), 48, wire::kImageTypeIcon | wire::kImageIconOnly));
    if (!r.ok()) {
        return fail("type icon");
    }
    r = Ask(client, wire::Op::Image, ImagePayload(QStringLiteral("folder"), 16, wire::kImageTypeIcon));
    if (!r.ok()) {
        return fail("folder type icon");
    }
    out << "type ok" << Qt::endl;

    // A second client cannot even connect: the pipe has one instance, and it
    // is taken.
    const std::wstring name = client.pipeName();
    HANDLE second = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    const DWORD second_error = GetLastError();
    if (second != INVALID_HANDLE_VALUE) {
        CloseHandle(second);
        return fail("second client admitted");
    }
    out << "second refused " << second_error << Qt::endl;

    wire::MenuRequest menu_req;
    menu_req.paths = {file.toStdWString()};
    wire::Writer mw;
    menu_req.write(mw);
    r = Ask(client, wire::Op::Menu, mw.take());
    wire::MenuReply menu;
    wire::Reader mr(r.payload);
    if (!r.ok() || !menu.read(mr) || menu.items.empty()) {
        return fail("menu");
    }
    bool has_open = false;
    for (const auto& item : menu.items) {
        has_open = has_open || item.verb == L"open";
    }
    out << "menu ok " << menu.items.size() << (has_open ? " open" : "") << Qt::endl;
    wire::Writer rel;
    rel.u64(menu.token);
    if (!Ask(client, wire::Op::ReleaseMenu, rel.take()).ok()) {
        return fail("release menu");
    }

    wire::PathsRequest ow_req;
    ow_req.paths = {file.toStdWString()};
    wire::Writer oww;
    ow_req.write(oww);
    r = Ask(client, wire::Op::OpenWithList, oww.take());
    wire::OpenWithReply ow;
    wire::Reader owr(r.payload);
    if (!r.ok() || !ow.read(owr)) {
        return fail("open with list");
    }
    out << "openwith ok " << ow.handlers.size() << Qt::endl;

    // A drop into a zip, carried out by the zip folder's own drop target in
    // the helper. The zip folder copies on a thread of its own, so the
    // archive is watched until the file's name is in it.
    {
        const QString folder = QFileInfo(file).absolutePath();
        const QString payload = QDir::toNativeSeparators(folder + QStringLiteral("/into zip.txt"));
        const QString zip = QDir::toNativeSeparators(folder + QStringLiteral("/target.zip"));
        QFile p(payload);
        if (!p.open(QIODevice::WriteOnly) || p.write("dropped into a zip") < 0) {
            return fail("zip payload");
        }
        p.close();
        QFile z(zip);
        static const char kEmptyZip[22] = {'P', 'K', 5, 6};
        if (!z.open(QIODevice::WriteOnly) || z.write(kEmptyZip, sizeof(kEmptyZip)) != sizeof(kEmptyZip)) {
            return fail("empty zip");
        }
        z.close();
        wire::DropRequest drop;
        drop.target = zip.toStdWString();
        drop.effect = DROPEFFECT_COPY;
        drop.paths = {payload.toStdWString()};
        wire::Writer dw;
        drop.write(dw);
        r = Ask(client, wire::Op::DropInto, dw.take(), 30000);
        if (!r.ok()) {
            out << "drop status " << Qt::hex << static_cast<quint32>(r.status) << Qt::endl;
            return fail("zip drop");
        }
        bool landed = false;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!landed && std::chrono::steady_clock::now() < until) {
            QFile check(zip);
            if (check.open(QIODevice::ReadOnly)) {
                landed = check.readAll().contains("into zip.txt");
            }
            if (!landed) {
                Sleep(200);
            }
        }
        if (!landed) {
            return fail("zip contents");
        }
        // The source stays: this was a copy.
        if (!QFile::exists(payload)) {
            return fail("copy removed the source");
        }
        out << "zip drop ok" << Qt::endl;

        // The same with only a Shell IDList Array, as a source whose items
        // have no path offers them.
        const QString by_list = QDir::toNativeSeparators(folder + QStringLiteral("/by id list.txt"));
        QFile s(by_list);
        if (!s.open(QIODevice::WriteOnly) || s.write("dropped as an ID list") < 0) {
            return fail("id list payload");
        }
        s.close();
        PIDLIST_ABSOLUTE item = nullptr;
        SFGAOF attrs = 0;
        const std::wstring second_w = by_list.toStdWString();
        if (FAILED(SHParseDisplayName(second_w.c_str(), nullptr, &item, 0, &attrs)) || !item) {
            return fail("id list parse");
        }
        // A CIDA: the count, the offsets, the desktop (an empty list) as
        // the parent, then the item's full list.
        const UINT item_size = ILGetSize(item);
        const UINT header = sizeof(UINT) * 3;
        std::vector<std::uint8_t> cida(header + 2 + item_size, 0);
        const UINT fields[3] = {1, header, header + 2};
        std::memcpy(cida.data(), fields, sizeof(fields));
        std::memcpy(cida.data() + header + 2, item, item_size);
        CoTaskMemFree(item);
        wire::DropRequest by_id;
        by_id.target = zip.toStdWString();
        by_id.effect = DROPEFFECT_COPY;
        by_id.idList = cida;
        wire::Writer iw;
        by_id.write(iw);
        r = Ask(client, wire::Op::DropInto, iw.take(), 30000);
        if (!r.ok()) {
            out << "drop status " << Qt::hex << static_cast<quint32>(r.status) << Qt::endl;
            return fail("id list drop");
        }
        landed = false;
        const auto until2 = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!landed && std::chrono::steady_clock::now() < until2) {
            QFile check(zip);
            if (check.open(QIODevice::ReadOnly)) {
                landed = check.readAll().contains("by id list.txt");
            }
            if (!landed) {
                Sleep(200);
            }
        }
        if (!landed) {
            return fail("id list zip contents");
        }
        out << "id list drop ok" << Qt::endl;

        // A plain file takes no drops; the helper says so rather than
        // doing anything with it.
        drop.target = payload.toStdWString();
        drop.paths = {zip.toStdWString()};
        wire::Writer nw;
        drop.write(nw);
        r = Ask(client, wire::Op::DropInto, nw.take(), 30000);
        if (r.ok()) {
            return fail("drop onto a text file accepted");
        }
        out << "no drop target refused" << Qt::endl;
    }

    // Malformed requests are answered, not trusted.
    r = Ask(client, wire::Op::Image, ImagePayload(file, 0, 0));
    if (r.status != wire::kBadRequest) {
        return fail("bad request");
    }
    wire::InvokeMenuRequest stale;
    stale.token = 0xDEADBEEF;
    stale.id = 1;
    wire::Writer sw;
    stale.write(sw);
    r = Ask(client, wire::Op::InvokeMenu, sw.take());
    if (r.status != wire::kUnknownToken) {
        return fail("stale token");
    }
    // A verb no handler registers fails in the menu, and one that is not a
    // verb name at all is refused before any menu is built. Neither does
    // anything to the file.
    wire::VerbRequest verb;
    verb.paths = {file.toStdWString()};
    verb.verb = L"sexton-no-such-verb";
    wire::Writer vw;
    verb.write(vw);
    r = Ask(client, wire::Op::InvokeVerb, vw.take());
    if (r.ok()) {
        return fail("unknown verb ran");
    }
    verb.verb = L"open\" & calc";
    wire::Writer vw2;
    verb.write(vw2);
    r = Ask(client, wire::Op::InvokeVerb, vw2.take());
    if (r.status != E_INVALIDARG) {
        return fail("verb name not refused");
    }
    out << "bad requests refused" << Qt::endl;

    // A helper that dies is replaced on the next request.
    const DWORD first_pid = client.helperPid();
    client.terminateHelper();
    bool back = false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < until) {
        r = Ask(client, wire::Op::Image, ImagePayload(file, 32, wire::kImageIconOnly), 10000);
        if (r.ok()) {
            back = true;
            break;
        }
        Sleep(100);
    }
    if (!back || client.launches() < 2 || client.helperPid() == first_pid || client.helperPid() == 0) {
        return fail("restart");
    }
    out << "restart ok " << client.launches() << Qt::endl;
    return 0;
}

// Starts the helper for the parent test to connect to first.
int LaunchOnly(const QString& pipe, QTextStream& out)
{
    const std::wstring helper =
        QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + u'/' + QLatin1String(kHelperName)).toStdWString();
    std::wstring cmd = L"\"" + helper + L"\" --pipe " + pipe.toStdWString() + L" --client-pid "
        + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        out << "FAIL launch" << Qt::endl;
        return 1;
    }
    CloseHandle(pi.hThread);
    out << "helper " << pi.dwProcessId << Qt::endl;
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    out << "helper exit " << code << Qt::endl;
    return 0;
}

int RunAsSexton(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const QStringList args = QCoreApplication::arguments();
    const QString mode = args.value(2);
    if (mode == u"roundtrip") {
        return RoundTrip(args.value(3), out);
    }
    if (mode == u"launch-only") {
        return LaunchOnly(args.value(3), out);
    }
    return 2;
}

QString PipeName()
{
    QString hex;
    for (int i = 0; i < 32; ++i) {
        hex += QString::number(QRandomGenerator::global()->bounded(16), 16);
    }
    return QString::fromWCharArray(wire::kPipePrefix) + hex;
}

DWORD RunHelper(const QString& helper, const QStringList& args, DWORD timeout_ms)
{
    std::wstring cmd = L"\"" + QDir::toNativeSeparators(helper).toStdWString() + L"\"";
    for (const QString& a : args) {
        cmd += L" " + a.toStdWString();
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const std::wstring exe = QDir::toNativeSeparators(helper).toStdWString();
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        return 0xFFFFFFFF;
    }
    CloseHandle(pi.hThread);
    DWORD code = 0xFFFFFFFE;
    if (WaitForSingleObject(pi.hProcess, timeout_ms) == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hProcess);
    return code;
}

}  // namespace

class TestShellHost : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void frames();
    void menuRoundTrip();
    void rejectsMalformed();
    void pipeNames();
    void pixelsToImage();
    void missingHelperFailsFast();
    void helperRoundTrip();
    void refusesAnotherLauncher();
    void refusesForeignClient();
    void cleanupTestCase();

private:
    QTemporaryDir tmp_;
    QString dir_;
    QString helper_;
    QString fake_sexton_;
};

void TestShellHost::initTestCase()
{
    QVERIFY(tmp_.isValid());
    dir_ = sexton_test::Native(tmp_.path());
    helper_ = dir_ + u'\\' + QLatin1String(kHelperName);
    fake_sexton_ = dir_ + QStringLiteral("\\sexton.exe");
    QVERIFY(QFile::copy(QStringLiteral(SEXTON_SHELLHOST_PATH), helper_));
    QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), fake_sexton_));
}

void TestShellHost::frames()
{
    const std::vector<std::uint8_t> payload{1, 2, 3};
    const auto frame = wire::Frame(42, wire::Op::Menu, 0, payload);
    QCOMPARE(frame.size(), wire::kHeaderSize + 3);
    wire::Header h;
    QVERIFY(wire::ParseHeader(frame.data(), frame.size(), h));
    QCOMPARE(h.id, 42u);
    QCOMPARE(h.op, wire::Op::Menu);
    QCOMPARE(h.length, 8u + 3u);

    // Unknown op, a length too small to hold the header, and one too large.
    auto bad = frame;
    bad[8] = 0x7F;
    QVERIFY(!wire::ParseHeader(bad.data(), bad.size(), h));
    bad = frame;
    bad[0] = 4;
    bad[1] = bad[2] = bad[3] = 0;
    QVERIFY(!wire::ParseHeader(bad.data(), bad.size(), h));
    bad = frame;
    bad[0] = bad[1] = bad[2] = bad[3] = 0xFF;
    QVERIFY(!wire::ParseHeader(bad.data(), bad.size(), h));
    QVERIFY(!wire::ParseHeader(frame.data(), wire::kHeaderSize - 1, h));

    // A failed reply carries no body, whatever was passed.
    const auto reply = wire::ReplyFrame(7, wire::Op::Image, E_FAIL, payload);
    QVERIFY(wire::ParseHeader(reply.data(), reply.size(), h));
    wire::Reply parsed;
    QVERIFY(wire::ParseReply(h, reply.data() + wire::kHeaderSize, reply.size() - wire::kHeaderSize, parsed));
    QCOMPARE(parsed.status, static_cast<std::int32_t>(E_FAIL));
    QVERIFY(parsed.payload.empty());
    QVERIFY(!parsed.ok());
    // Requests are not replies.
    QVERIFY(wire::ParseHeader(frame.data(), frame.size(), h));
    QVERIFY(!wire::ParseReply(h, frame.data() + wire::kHeaderSize, 3, parsed));
}

void TestShellHost::menuRoundTrip()
{
    wire::MenuReply menu;
    menu.token = 0x1122334455667788ull;
    menu.items.push_back(Item(1, L"&Open", L"open", wire::kItemDefault));
    menu.items.push_back(Item(0, L"", L"", wire::kItemSeparator));
    wire::MenuItem send_to = Item(0, L"Se&nd to", L"");
    send_to.children.push_back(Item(20, L"Desktop (create shortcut)", L""));
    wire::MenuItem nested = Item(0, L"Deeper", L"");
    nested.children.push_back(Item(21, L"\u00c9t\u00e9 \u6f22\u5b57", L"custom", wire::kItemChecked | wire::kItemRadio));
    send_to.children.push_back(nested);
    menu.items.push_back(send_to);
    wire::MenuItem with_icon = Item(3, L"Properties", L"properties", wire::kItemDisabled);
    with_icon.icon = Checker(16, 16);
    menu.items.push_back(with_icon);

    wire::Writer w;
    menu.write(w);
    const std::vector<std::uint8_t> bytes = w.data();
    wire::MenuReply back;
    wire::Reader r(bytes);
    QVERIFY(back.read(r));
    QCOMPARE(back.token, menu.token);
    QVERIFY(back.items == menu.items);

    // Every truncation fails cleanly.
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        wire::MenuReply partial;
        wire::Reader pr(bytes.data(), n);
        QVERIFY2(!partial.read(pr), qPrintable(QString::number(n)));
    }
    // Trailing bytes are refused too: a reply is exactly its length.
    auto longer = bytes;
    longer.push_back(0);
    wire::Reader lr(longer);
    wire::MenuReply extra;
    QVERIFY(!extra.read(lr));

    wire::OpenWithReply ow;
    ow.token = 9;
    wire::OpenWithHandler h;
    h.index = 0;
    h.name = L"Notepad";
    h.id = L"C:\\Windows\\notepad.exe";
    h.recommended = true;
    h.icon = Checker(32, 32);
    ow.handlers.push_back(h);
    wire::Writer oww;
    ow.write(oww);
    wire::OpenWithReply owb;
    wire::Reader owr(oww.data());
    QVERIFY(owb.read(owr));
    QCOMPARE(owb.handlers.size(), std::size_t{1});
    QVERIFY(owb.handlers[0] == h);
}

void TestShellHost::rejectsMalformed()
{
    // Nesting deeper than any real menu.
    wire::MenuItem chain = Item(1, L"leaf", L"");
    for (int i = 0; i < wire::kMaxMenuDepth + 2; ++i) {
        wire::MenuItem parent = Item(0, L"sub", L"");
        parent.children.push_back(chain);
        chain = parent;
    }
    wire::MenuReply deep;
    deep.items.push_back(chain);
    wire::Writer w;
    deep.write(w);
    wire::MenuReply back;
    wire::Reader r(w.data());
    QVERIFY(!back.read(r));

    // A count that promises more than the frame holds.
    wire::Writer liar;
    liar.u64(1);
    liar.u32(0xFFFFFFFF);
    wire::Reader lr(liar.data());
    QVERIFY(!back.read(lr));

    // A string longer than its buffer.
    wire::Writer s;
    s.u32(1000);
    s.u16(u'a');
    wire::Reader sr(s.data());
    std::wstring str;
    QVERIFY(!sr.str(str));

    // Pixels that do not add up.
    wire::Writer px;
    px.u32(4);
    px.u32(4);
    px.bytes(std::vector<std::uint8_t>(10));
    wire::Reader pr(px.data());
    wire::Pixels pixels;
    QVERIFY(!pixels.read(pr));

    // Image requests out of bounds.
    wire::ImageRequest req;
    req.path = L"C:\\x";
    req.size = 0;
    wire::Writer iw;
    req.write(iw);
    wire::Reader ir(iw.data());
    QVERIFY(!wire::ImageRequest().read(ir));
    req.size = wire::kMaxImageSide + 1;
    wire::Writer iw2;
    req.write(iw2);
    wire::Reader ir2(iw2.data());
    QVERIFY(!wire::ImageRequest().read(ir2));

    // No paths at all.
    wire::Writer none;
    none.u32(0);
    wire::Reader nr(none.data());
    QVERIFY(!wire::PathsRequest().read(nr));

    // Verb requests: round trip, then no verb, then no paths.
    wire::VerbRequest verb;
    verb.verb = L"pintohome";
    verb.paths = {L"C:\\a", L"C:\\b"};
    wire::Writer vw;
    verb.write(vw);
    wire::Reader vr(vw.data());
    wire::VerbRequest verb_back;
    QVERIFY(verb_back.read(vr));
    QVERIFY(verb_back.verb == verb.verb && verb_back.paths == verb.paths);
    verb.verb.clear();
    wire::Writer vw2;
    verb.write(vw2);
    wire::Reader vr2(vw2.data());
    QVERIFY(!wire::VerbRequest().read(vr2));
    verb.verb = L"x";
    verb.paths.clear();
    wire::Writer vw3;
    verb.write(vw3);
    wire::Reader vr3(vw3.data());
    QVERIFY(!wire::VerbRequest().read(vr3));
}

void TestShellHost::pipeNames()
{
    QVERIFY(wire::IsValidPipeName(PipeName().toStdWString()));
    QVERIFY(!wire::IsValidPipeName(L"\\\\.\\pipe\\sexton-shellhost-"));
    QVERIFY(!wire::IsValidPipeName(L"\\\\.\\pipe\\sexton-shellhost-0123456789ABCDEF0123456789abcdef"));
    QVERIFY(!wire::IsValidPipeName(L"\\\\.\\pipe\\other-0123456789abcdef0123456789abcdef"));
    QVERIFY(!wire::IsValidPipeName(L"\\\\server\\pipe\\sexton-shellhost-0123456789abcdef0123456789abcdef"));
}

void TestShellHost::pixelsToImage()
{
    wire::Pixels p;
    p.width = 2;
    p.height = 1;
    // Premultiplied BGRA: opaque red, half-transparent green.
    p.bgra = {0, 0, 255, 255, 0, 128, 0, 128};
    const QImage image = ImageFromPixels(p);
    QCOMPARE(image.size(), QSize(2, 1));
    QCOMPARE(image.format(), QImage::Format_ARGB32_Premultiplied);
    QCOMPARE(qRed(image.pixel(0, 0)), 255);
    QCOMPARE(qAlpha(image.pixel(1, 0)), 128);
    QVERIFY(ImageFromPixels(wire::Pixels{}).isNull());
    QVERIFY(!StockIcon(QStringLiteral("folder"), 32).isNull());
}

void TestShellHost::missingHelperFailsFast()
{
    ShellHostClient client(L"C:\\no\\such\\dir\\sexton-shellhost.exe");
    QElapsedTimer timer;
    timer.start();
    const auto promise = std::make_shared<std::promise<std::int32_t>>();
    auto future = promise->get_future();
    client.request(wire::Op::Hello, {}, [promise](const wire::Reply& r) { promise->set_value(r.status); });
    // Queuing never waits on the helper.
    QVERIFY(timer.elapsed() < 100);
    QCOMPARE(future.wait_for(std::chrono::seconds(10)), std::future_status::ready);
    QCOMPARE(future.get(), wire::kHostGone);
    QCOMPARE(client.helperPid(), DWORD{0});
}

void TestShellHost::helperRoundTrip()
{
    const QString file = dir_ + QStringLiteral("\\icon-target.txt");
    QVERIFY(sexton_test::WriteFile(file, "icon"));
    QProcess child;
    child.start(fake_sexton_, {QStringLiteral("--as-sexton"), QStringLiteral("roundtrip"), file});
    QVERIFY(child.waitForStarted(10000));
    QVERIFY(child.waitForFinished(170000));
    const QString out = QString::fromUtf8(child.readAllStandardOutput());
    const QString err = QString::fromUtf8(child.readAllStandardError());
    qInfo().noquote() << out.trimmed();
    QVERIFY2(child.exitCode() == 0, qPrintable(out + err));
    QVERIFY2(out.contains(QStringLiteral("icon ok")), qPrintable(out));
    QVERIFY2(out.contains(QStringLiteral("second refused 231")), qPrintable(out));  // ERROR_PIPE_BUSY
    QVERIFY2(out.contains(QStringLiteral("menu ok")), qPrintable(out));
    QVERIFY2(out.contains(QStringLiteral("restart ok")), qPrintable(out));
    QVERIFY2(out.contains(QStringLiteral("zip drop ok")), qPrintable(out));
    QVERIFY2(out.contains(QStringLiteral("id list drop ok")), qPrintable(out));
    QVERIFY2(out.contains(QStringLiteral("no drop target refused")), qPrintable(out));
}

void TestShellHost::refusesAnotherLauncher()
{
    // This test is not sexton.exe, so a helper naming it as its client
    // exits before it creates a pipe.
    const QString pipe = PipeName();
    QCOMPARE(RunHelper(helper_, {QStringLiteral("--pipe"), pipe, QStringLiteral("--client-pid"),
                                 QString::number(GetCurrentProcessId())},
                       10000),
             DWORD{4});
    const std::wstring w = pipe.toStdWString();
    QVERIFY(!WaitNamedPipeW(w.c_str(), 0));
    // Nonsense arguments end it at once.
    QCOMPARE(RunHelper(helper_, {QStringLiteral("--pipe"), QStringLiteral("\\\\.\\pipe\\anything"),
                                 QStringLiteral("--client-pid"), QString::number(GetCurrentProcessId())},
                       10000),
             DWORD{2});
    QCOMPARE(RunHelper(helper_, {}, 10000), DWORD{2});
}

void TestShellHost::refusesForeignClient()
{
    // sexton.exe starts a helper for itself; this process connects first.
    const QString pipe = PipeName();
    QProcess child;
    child.start(fake_sexton_, {QStringLiteral("--as-sexton"), QStringLiteral("launch-only"), pipe});
    QVERIFY(child.waitForStarted(10000));
    QTRY_VERIFY_WITH_TIMEOUT(child.canReadLine(), 10000);
    const QString line = QString::fromUtf8(child.readLine()).trimmed();
    QVERIFY2(line.startsWith(QStringLiteral("helper ")), qPrintable(line));
    const DWORD helper_pid = line.section(u' ', 1).toULong();
    HANDLE helper = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, helper_pid);
    QVERIFY(helper);

    const std::wstring name = pipe.toStdWString();
    HANDLE pipe_handle = INVALID_HANDLE_VALUE;
    QElapsedTimer timer;
    timer.start();
    while (pipe_handle == INVALID_HANDLE_VALUE && timer.elapsed() < 10000) {
        pipe_handle = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe_handle == INVALID_HANDLE_VALUE) {
            Sleep(10);
        }
    }
    QVERIFY(pipe_handle != INVALID_HANDLE_VALUE);
    // Connected at the pipe level, then turned away: the helper ends.
    QCOMPARE(WaitForSingleObject(helper, 10000), DWORD{WAIT_OBJECT_0});
    DWORD code = 0;
    QVERIFY(GetExitCodeProcess(helper, &code));
    QCOMPARE(code, DWORD{7});
    char byte = 0;
    DWORD read = 0;
    QVERIFY(!ReadFile(pipe_handle, &byte, 1, &read, nullptr));
    CloseHandle(pipe_handle);
    CloseHandle(helper);
    QVERIFY(child.waitForFinished(20000));
    QVERIFY(QString::fromUtf8(child.readAllStandardOutput()).contains(QStringLiteral("helper exit 7")));
}

void TestShellHost::cleanupTestCase()
{
    // Helpers end a moment after their client does; until then their image
    // is in use and the scratch directory cannot go.
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 15000) {
        QFile::remove(helper_);
        QFile::remove(fake_sexton_);
        if (!QFileInfo::exists(helper_) && !QFileInfo::exists(fake_sexton_)) {
            return;
        }
        QTest::qWait(100);
    }
    QFAIL("a helper outlived its client");
}

int main(int argc, char** argv)
{
    if (argc > 1 && std::strcmp(argv[1], "--as-sexton") == 0) {
        return RunAsSexton(argc, argv);
    }
    QCoreApplication app(argc, argv);
    TestShellHost test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_shellhost.moc"
