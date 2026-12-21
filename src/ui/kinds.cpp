// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/ui/kinds.h"

#include <QHash>

#include <algorithm>

namespace sexton::ui {
namespace {

const QHash<QString, Kind> &Table()
{
    static const QHash<QString, Kind> table = [] {
        QHash<QString, Kind> t;
        auto add = [&t](Kind k, std::initializer_list<const char *> exts) {
            for (const char *e : exts)
                t.insert(QString::fromLatin1(e), k);
        };
        add(Kind::Code, {"c", "cc", "cpp", "cxx", "h", "hh", "hpp", "hxx", "inl", "ixx", "rs", "go", "py", "pyw",
                         "js", "mjs", "cjs", "ts", "tsx", "jsx", "java", "kt", "cs", "fs", "swift", "m", "mm",
                         "rb", "php", "pl", "lua", "zig", "nim", "dart", "scala", "sh", "bash", "zsh", "ps1",
                         "psm1", "psd1", "bat", "cmd", "qml", "html", "htm", "css", "scss", "less", "xml",
                         "xaml", "json", "jsonc", "toml", "yaml", "yml", "ini", "cfg", "conf", "cmake", "mk",
                         "sln", "vcxproj", "csproj", "props", "targets", "gradle", "sql", "glsl", "hlsl",
                         "wgsl", "vue", "svelte", "asm", "s", "rc", "def", "manifest", "patch", "diff"});
        add(Kind::Docs, {"txt", "md", "markdown", "rst", "pdf", "doc", "docx", "odt", "rtf", "xls", "xlsx",
                         "ods", "csv", "tsv", "ppt", "pptx", "odp", "epub", "tex", "log", "nfo", "chm",
                         "one", "pages", "numbers", "key"});
        add(Kind::Image, {"png", "jpg", "jpeg", "jfif", "gif", "bmp", "tif", "tiff", "webp", "avif", "heic",
                          "heif", "jxl", "ico", "svg", "psd", "xcf", "kra", "exr", "hdr", "tga", "dds", "raw",
                          "cr2", "cr3", "nef", "arw", "dng", "orf", "rw2", "raf"});
        add(Kind::Video, {"mp4", "m4v", "mov", "mkv", "webm", "avi", "wmv", "flv", "mpg", "mpeg", "ts", "mts",
                          "m2ts", "3gp", "ogv", "braw", "r3d", "mxf", "prores"});
        add(Kind::Audio, {"mp3", "flac", "wav", "ogg", "oga", "opus", "m4a", "aac", "wma", "aiff", "aif",
                          "alac", "mid", "midi", "ape", "wv"});
        add(Kind::Archive, {"zip", "7z", "rar", "tar", "gz", "tgz", "bz2", "tbz2", "xz", "txz", "zst", "tzst",
                            "lz", "lzma", "lz4", "cab", "iso", "img", "vhd", "vhdx", "vmdk", "dmg", "wim",
                            "esd", "cpio", "ar", "deb", "rpm", "apk", "jar", "war", "nupkg", "whl"});
        add(Kind::Program, {"exe", "dll", "sys", "msi", "msix", "msixbundle", "appx", "appxbundle", "com",
                            "scr", "cpl", "ocx", "lib", "a", "so", "dylib", "pdb", "efi", "drv", "mui",
                            "lnk", "app"});
        // Data is the fallback; these are listed so the table documents them.
        add(Kind::Data, {"db", "sqlite", "sqlite3", "mdb", "accdb", "parquet", "arrow", "feather", "h5",
                         "hdf5", "npy", "npz", "pt", "pth", "ckpt", "safetensors", "gguf", "onnx", "bin",
                         "dat", "pak", "bak", "tmp"});
        // ".ts" is both TypeScript and MPEG transport; source trees outnumber
        // raw broadcast captures on a developer's disk.
        t.insert(QStringLiteral("ts"), Kind::Code);
        return t;
    }();
    return table;
}

} // namespace

Kind KindOfName(QStringView fileName)
{
    const qsizetype slash = std::max(fileName.lastIndexOf(u'\\'), fileName.lastIndexOf(u'/'));
    const QStringView leaf = slash >= 0 ? fileName.mid(slash + 1) : fileName;
    const qsizetype dot = leaf.lastIndexOf(u'.');
    if (dot <= 0 || dot == leaf.size() - 1)
        return Kind::Data;
    const QString ext = leaf.mid(dot + 1).toString().toLower();
    return Table().value(ext, Kind::Data);
}

QString KindKey(Kind kind)
{
    static const char *const keys[kKindCount] = {"code", "docs", "image", "video", "audio", "archive", "program", "data"};
    return QString::fromLatin1(keys[static_cast<int>(kind)]);
}

QColor KindHue(Kind kind)
{
    static const QRgb hues[kKindCount] = {0x3a9be8, 0x94e2d5, 0x3fb27f, 0xb36bff, 0xe05ab0, 0xf0a030, 0xfab387, 0x7f7f7f};
    return QColor::fromRgb(hues[static_cast<int>(kind)]);
}

int Kinds::kindOf(const QString &fileName) const
{
    return static_cast<int>(KindOfName(fileName));
}

QString Kinds::keyOf(const QString &fileName) const
{
    return KindKey(KindOfName(fileName));
}

namespace {
int RoleId(const QAbstractItemModel *model, const QString &name)
{
    const auto names = model->roleNames();
    for (auto it = names.cbegin(); it != names.cend(); ++it)
        if (QString::fromUtf8(it.value()) == name)
            return it.key();
    return -1;
}
} // namespace

QVariantList Kinds::totals(QAbstractItemModel *model, const QString &nameRole, const QString &sizeRole,
                           const QString &folderRole) const
{
    double sums[kKindCount] = {};
    if (model) {
        const int name = RoleId(model, nameRole), size = RoleId(model, sizeRole), folder = RoleId(model, folderRole);
        if (name >= 0 && size >= 0) {
            const int n = model->rowCount();
            for (int r = 0; r < n; ++r) {
                const QModelIndex idx = model->index(r, 0);
                if (folder >= 0 && idx.data(folder).toBool())
                    continue;
                const double bytes = idx.data(size).toDouble();
                if (bytes > 0)
                    sums[static_cast<int>(KindOfName(idx.data(name).toString()))] += bytes;
            }
        }
    }
    QVariantList out;
    for (double v : sums)
        out.append(v);
    return out;
}

QStringList Kinds::extensionsIn(QAbstractItemModel *model, int kind, const QString &nameRole,
                                const QString &sizeRole, const QString &folderRole) const
{
    QHash<QString, double> bytes;
    if (model && kind >= 0 && kind < kKindCount) {
        const int name = RoleId(model, nameRole), size = RoleId(model, sizeRole), folder = RoleId(model, folderRole);
        if (name >= 0) {
            const int n = model->rowCount();
            for (int r = 0; r < n; ++r) {
                const QModelIndex idx = model->index(r, 0);
                if (folder >= 0 && idx.data(folder).toBool())
                    continue;
                const QString leaf = idx.data(name).toString();
                if (static_cast<int>(KindOfName(leaf)) != kind)
                    continue;
                const qsizetype dot = leaf.lastIndexOf(u'.');
                if (dot <= 0 || dot == leaf.size() - 1)
                    continue;
                bytes[leaf.mid(dot + 1).toLower()] += size >= 0 ? std::max(0.0, idx.data(size).toDouble()) : 0;
            }
        }
    }
    QStringList out = bytes.keys();
    std::sort(out.begin(), out.end(), [&bytes](const QString &a, const QString &b) {
        return bytes.value(a) != bytes.value(b) ? bytes.value(a) > bytes.value(b) : a < b;
    });
    return out;
}

double Kinds::largest(QAbstractItemModel *model, const QString &sizeRole) const
{
    double best = 0;
    if (!model)
        return best;
    const int size = RoleId(model, sizeRole);
    if (size < 0)
        return best;
    const int n = model->rowCount();
    for (int r = 0; r < n; ++r)
        best = std::max(best, model->index(r, 0).data(size).toDouble());
    return best;
}

} // namespace sexton::ui
