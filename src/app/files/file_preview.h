// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

namespace sexton::files {

// What the preview pane shows for one item.
//
//   text     the start of a text file, decoded, for a read-only text view
//   image    a picture: the pane shows its thumbnail at pane size
//   other    anything else: its thumbnail (from the type's thumbnail
//            provider, in sexton-shellhost.exe) and its details
//   folder   a folder
//   none     nothing selected, or several items
//
// Preview handlers (IPreviewHandler) are not used. They draw into a window
// of their own, and that window would have to be a child of the Files
// window; a child window from another process attaches the two threads'
// input queues, so a hung handler would stall Sexton's GUI thread, which
// is the whole desktop. Thumbnails come from the same providers in the
// helper and cannot do that.
//
// Reading happens on the app pool; a newer path supersedes an older read.
class FilePreview : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString path READ path WRITE setPath NOTIFY pathChanged FINAL)
    Q_PROPERTY(bool isFolder READ isFolder WRITE setIsFolder NOTIFY pathChanged FINAL)
    Q_PROPERTY(QString kind READ kind NOTIFY changed FINAL)
    Q_PROPERTY(QString text READ text NOTIFY changed FINAL)
    // The file is longer than what was read.
    Q_PROPERTY(bool truncated READ truncated NOTIFY changed FINAL)
    Q_PROPERTY(qint64 textLimit READ textLimit CONSTANT FINAL)
    Q_PROPERTY(bool loading READ loading NOTIFY changed FINAL)
    Q_PROPERTY(QString error READ error NOTIFY changed FINAL)
    // The item's thumbnail (image://ossfiles/thumb/...), for every kind but
    // none; the pane requests it at its own size.
    Q_PROPERTY(QString imageSource READ imageSource NOTIFY pathChanged FINAL)

public:
    // How much of a text file is shown.
    static constexpr qint64 kTextLimit = 64 * 1024;

    explicit FilePreview(QObject* parent = nullptr);

    [[nodiscard]] QString path() const { return path_; }
    void setPath(const QString& path);
    [[nodiscard]] bool isFolder() const { return is_folder_; }
    void setIsFolder(bool on);
    [[nodiscard]] QString kind() const { return kind_; }
    [[nodiscard]] QString text() const { return text_; }
    [[nodiscard]] bool truncated() const { return truncated_; }
    [[nodiscard]] static qint64 textLimit() { return kTextLimit; }
    [[nodiscard]] bool loading() const { return loading_; }
    [[nodiscard]] QString error() const { return error_; }
    [[nodiscard]] QString imageSource() const;

    struct Result {
        QString kind;
        QString text;
        bool truncated = false;
        QString error;
    };
    // Pool thread; public for the tests.
    static Result Read(const QString& path, bool isFolder);
    // Bytes to text: a BOM decides, then strict UTF-8, then the system code
    // page. `ok` false means the bytes do not look like text at all. `cut`
    // says the bytes stop at the read limit rather than the end of the file.
    static QString Decode(const QByteArray& bytes, bool* ok, bool cut = false);

Q_SIGNALS:
    void pathChanged();
    void changed();

private:
    void reload();

    QString path_;
    bool is_folder_ = false;
    QString kind_ = QStringLiteral("none");
    QString text_;
    bool truncated_ = false;
    bool loading_ = false;
    QString error_;
    quint64 generation_ = 0;
};

}  // namespace sexton::files
