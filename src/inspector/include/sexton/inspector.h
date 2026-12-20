// SPDX-License-Identifier: GPL-3.0-or-later
// Sexton inspector and thumbnails.
//
// Three layers, usable separately:
//   FileReader      buffered, overlapped, timeout-bounded, cancellable reads.
//                   Never maps the file; never throws; errors are values.
//   inspect()       structure (vendored Strata parsers, with a signature and
//                   entropy fallback for unknown files) plus NTFS facts.
//   ThumbnailService  embedded preview, then Qt decode, then the shell.
// Qt-facing types (Inspector, InspectorModel, ThumbImageProvider) wrap these
// for QML. Nothing here may run on the UI thread: inspect() and every
// FileReader call can block up to their timeout.
#pragma once

#include <QAbstractItemModel>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QQuickAsyncImageProvider>
#include <QVariant>

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "strata/model.hpp"

namespace strata { class ByteSource; }

namespace sexton::inspector {

// ---------------------------------------------------------------- errors

struct Error {
    uint32_t code = 0;         // Win32 error, or 0
    std::string message;       // lowercase, shown as is
    bool timedOut = false;
    bool cancelled = false;
};
template <class T> using Result = std::expected<T, Error>;

// Shared cancel flag plus a Win32 event, so a blocked wait can be woken.
class CancelToken {
public:
    CancelToken();
    void cancel() const;
    [[nodiscard]] bool cancelled() const;
    [[nodiscard]] void* event() const;  // HANDLE, manual reset
private:
    struct State;
    std::shared_ptr<State> s_;
};

// ---------------------------------------------------------------- reader

struct ReaderOptions {
    uint32_t pageSize = 64 * 1024;
    size_t maxPages = 256;         // cache bound: 16 MB at the default page
    uint32_t timeoutMs = 10'000;   // per page read, and for opening
};

// Test hook: decides the fate of each page read before it is issued.
class IoFaultInjector {
public:
    enum class Fault { None, Fail, Hang };
    virtual ~IoFaultInjector() = default;
    virtual Fault before(uint64_t offset, uint32_t length) = 0;
};

class FileReader {
public:
    // Opens with FILE_SHARE_READ | WRITE | DELETE and FILE_FLAG_OVERLAPPED.
    // The open itself runs on a helper thread bounded by the timeout, since
    // CreateFileW on a dead share has none of its own.
    static Result<std::unique_ptr<FileReader>> open(const std::wstring& path, ReaderOptions opt = {},
                                                    CancelToken cancel = {},
                                                    std::shared_ptr<IoFaultInjector> faults = {});
    ~FileReader();
    FileReader(const FileReader&) = delete;
    FileReader& operator=(const FileReader&) = delete;

    [[nodiscard]] uint64_t size() const;
    // Fills `out` from `offset`; short at end of file. After a timeout,
    // cancel or I/O failure the reader is poisoned: every later call returns
    // the same error at once, so a dead share costs one timeout, not one per
    // page.
    Result<size_t> read(uint64_t offset, std::span<uint8_t> out);
    // Wakes any wait in progress and poisons the reader. Any thread.
    void cancel();
    [[nodiscard]] std::optional<Error> failure() const;

    // A Strata ByteSource over this reader. Failed reads come back as empty
    // views (Strata parsers treat that as truncation). Spans stay valid for
    // the next 64 view() calls. The reader must outlive the source.
    std::unique_ptr<strata::ByteSource> byteSource();

private:
    FileReader();
    struct Impl;
    std::unique_ptr<Impl> d;
};

// ---------------------------------------------------------------- ntfs facts

struct FileId {
    uint64_t volumeSerial = 0;
    uint8_t id[16] = {};
    [[nodiscard]] bool valid() const;
};

struct StreamInfo {
    std::wstring name;  // ":Zone.Identifier:$DATA"
    uint64_t size = 0;
};

struct DiskFacts {
    uint32_t attributes = 0;
    bool cloud = false;  // recall-on-open, recall-on-data-access or offline
    uint64_t size = 0;
    uint64_t modified = 0;  // FILETIME as integer
    FileId fileId;
    uint32_t linkCount = 0;
    std::vector<std::wstring> linkPaths;
    std::vector<StreamInfo> streams;
    std::optional<int> zoneId;
    std::string hostUrl, referrerUrl;
    std::vector<std::string> access;  // "read", "write", "execute", "delete", ...
    std::vector<std::string> notes;   // per-section failures, as values
};

// Metadata only: never reads file data and never recalls a cloud file.
// Bounded by `timeoutMs`; facts that could not be gathered are in `notes`.
Result<DiskFacts> diskFacts(const std::wstring& path, uint32_t timeoutMs = 5000, bool full = true);

// ---------------------------------------------------------------- inspect

struct InspectOptions {
    ReaderOptions reader;
    uint32_t timeoutMs = 15'000;  // whole inspection, including disk facts
    bool collectDiskFacts = true;
    std::shared_ptr<IoFaultInjector> faults;
};

struct Report {
    std::wstring path;
    DiskFacts disk;
    bool metadataOnly = false;     // cloud file: structure not read
    bool parsed = false;           // a parser claimed it; else fallback layout
    strata::Analysis analysis;     // root always set unless metadataOnly
    std::string signature;         // "pe", "zip", "unknown", ...
    std::string kindKey;           // design-system kind: code docs image video audio archive program data
    double entropy = 0;            // bits per byte over the sampled blocks
    std::vector<uint8_t> head;     // first 256 bytes
    std::optional<Error> readError;  // structure incomplete because a read failed
    std::optional<strata::ByteRange> preview;
    std::string previewFormat;     // "jpeg", "png", "ico-dib"
};

// Never throws. An error only when the file cannot be opened or stat'd at
// all; a read failure mid-parse returns a partial Report with readError.
Result<std::shared_ptr<Report>> inspect(const std::wstring& path, const InspectOptions& opt = {},
                                        CancelToken cancel = {});
// Same, over bytes already in memory (tests, fuzzers).
std::shared_ptr<Report> inspectBytes(std::span<const uint8_t> bytes);

// Signature from leading bytes: {name, kindKey}.
std::pair<std::string, std::string> sniff(std::span<const uint8_t> head);
double shannonEntropy(std::span<const uint8_t> bytes);

// ---------------------------------------------------------------- thumbnails

// The installed shell thumbnail handlers. The lead wires this to
// sexton-shellhost (ImageRequest with kImageThumbnailOnly, plus
// kImageInCacheOnly when cacheOnly is set). The in-process fallback uses
// IThumbnailCache directly and is a stopgap: a bad handler can hang or crash
// the calling process.
class ShellThumbnailSource {
public:
    virtual ~ShellThumbnailSource() = default;
    // cacheOnly: answer from the shell's cache or fail; never extract.
    virtual Result<QImage> thumbnail(const std::wstring& path, int px, bool cacheOnly, const CancelToken& cancel) = 0;
};
std::shared_ptr<ShellThumbnailSource> makeInProcessShellThumbnailSource();

enum class ThumbSource { Cache, Embedded, Decoded, Shell };

struct Thumb {
    QImage image;
    ThumbSource source = ThumbSource::Decoded;
};

class ThumbnailService : public QObject {
    Q_OBJECT
public:
    using Callback = std::function<void(Result<Thumb>)>;

    // cacheDir empty: %LOCALAPPDATA%\Sexton\thumbs.
    explicit ThumbnailService(std::shared_ptr<ShellThumbnailSource> shell, QString cacheDir = {}, int threads = 3,
                              QObject* parent = nullptr);
    ~ThumbnailService() override;

    // Visible requests run before invisible ones; within a tier, newest first.
    // The callback runs on a worker thread exactly once (cancelled requests
    // get an Error with cancelled = true). Returned token cancels it.
    CancelToken request(const QString& path, int px, bool visible, Callback cb);
    // Everything not in `paths` is cancelled: queued requests are dropped,
    // running ones are told to stop at their next wait.
    Q_INVOKABLE void setVisiblePaths(const QStringList& paths);

    void setInspectOptions(const InspectOptions& o);
    [[nodiscard]] QString cacheDir() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

// image://thumb/<percent-encoded path>, sized by sourceSize (default 256).
// A delegate destroyed while scrolling cancels its request.
class ThumbImageProvider : public QQuickAsyncImageProvider {
public:
    explicit ThumbImageProvider(ThumbnailService* service);
    QQuickImageResponse* requestImageResponse(const QString& id, const QSize& requestedSize) override;
private:
    QPointer<ThumbnailService> service_;
};

// ---------------------------------------------------------------- qt model

// Tree of strata nodes. Roles below; fields come as a list of maps
// {name, value, offset, size} with offset/size -1 when unknown.
class InspectorModel : public QAbstractItemModel {
    Q_OBJECT
public:
    enum Role {
        NameRole = Qt::UserRole + 1, LabelRole, KindRole, OffsetRole, SizeRole, OffsetHexRole,
        HeaderSizeRole, FieldsRole, TruncatedRole, ChildCountRole
    };
    explicit InspectorModel(QObject* parent = nullptr);
    void setReport(std::shared_ptr<const Report> r);

    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

private:
    std::shared_ptr<const Report> report_;
};

// QML entry point. Register as a context property or a singleton; the QML
// component Inspector.qml binds to it as `inspector`.
class Inspector : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString path READ path NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString format READ format NOTIFY changed)
    Q_PROPERTY(QString kindKey READ kindKey NOTIFY changed)
    Q_PROPERTY(double fileSize READ fileSize NOTIFY changed)
    Q_PROPERTY(QVariantList layers READ layers NOTIFY changed)
    Q_PROPERTY(int selectedLayer READ selectedLayer WRITE selectLayer NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList fields READ fields NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList disk READ disk NOTIFY changed)
    Q_PROPERTY(QString headHex READ headHex NOTIFY changed)
    Q_PROPERTY(bool parsed READ parsed NOTIFY changed)
    Q_PROPERTY(QObject* model READ model CONSTANT)
public:
    explicit Inspector(QObject* parent = nullptr);
    ~Inspector() override;

    Q_INVOKABLE void inspect(const QString& path);
    Q_INVOKABLE void cancel();
    void setOptions(const InspectOptions& o);

    QString path() const { return path_; }
    bool busy() const { return busy_; }
    QString error() const { return error_; }
    QString format() const;
    QString kindKey() const;
    double fileSize() const;
    QVariantList layers() const;
    int selectedLayer() const { return selected_; }
    void selectLayer(int i);
    QVariantList fields() const;
    QVariantList disk() const;
    QString headHex() const;
    bool parsed() const { return report_ && report_->parsed; }
    QObject* model() { return &model_; }
    std::shared_ptr<const Report> report() const { return report_; }

Q_SIGNALS:
    void changed();
    void selectionChanged();
    void finished();

private:
    void deliver(uint64_t generation, Result<std::shared_ptr<Report>> r);
    QString path_, error_;
    bool busy_ = false;
    int selected_ = -1;
    uint64_t generation_ = 0;
    CancelToken current_;
    InspectOptions opt_;
    std::shared_ptr<const Report> report_;
    InspectorModel model_;
};

}  // namespace sexton::inspector
