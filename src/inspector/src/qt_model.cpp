// SPDX-License-Identifier: GPL-3.0-or-later
#include <windows.h>

#include <QCoreApplication>
#include <QMetaObject>

#include <format>
#include <thread>

#include "bounded.h"
#include "sexton/inspector.h"

namespace sexton::inspector {

namespace {

QString humanSize(uint64_t n) {
    const char* units[] = {"bytes", "kb", "mb", "gb", "tb"};
    double v = static_cast<double>(n);
    int u = 0;
    while (v >= 1024 && u < 4) {
        v /= 1024;
        ++u;
    }
    return u == 0 ? QStringLiteral("%1 bytes").arg(n) : QStringLiteral("%1 %2").arg(v, 0, 'f', v < 10 ? 1 : 0).arg(units[u]);
}

QString hex(uint64_t v) { return QStringLiteral("0x%1").arg(v, 0, 16); }

QString lower(const std::string& s) { return QString::fromStdString(s).toLower(); }

double strengthOf(const std::string& kind) {
    if (kind == "header" || kind == "table" || kind == "record" || kind == "marker") return 1.0;
    if (kind == "data" || kind == "stub" || kind == "group" || kind == "tensor") return 0.4;
    return 0.7;
}

QVariantList fieldList(const strata::Node& n, const QString& prefix) {
    QVariantList out;
    for (const auto& f : n.fields) {
        QVariantMap m;
        m["name"] = prefix + lower(f.name);
        m["value"] = QString::fromStdString(f.display);
        m["offset"] = f.range ? hex(f.range->offset) : QString();
        m["size"] = f.range ? QVariant::fromValue<qulonglong>(f.range->size) : QVariant(-1);
        out.push_back(m);
    }
    return out;
}

const strata::Node* nodeOf(const QModelIndex& i) { return static_cast<const strata::Node*>(i.internalPointer()); }

}  // namespace

// ---------------------------------------------------------------- model

InspectorModel::InspectorModel(QObject* parent) : QAbstractItemModel(parent) {}

void InspectorModel::setReport(std::shared_ptr<const Report> r) {
    beginResetModel();
    report_ = std::move(r);
    endResetModel();
}

QModelIndex InspectorModel::index(int row, int column, const QModelIndex& parent) const {
    if (!report_ || !report_->analysis.root || column != 0 || row < 0) return {};
    const strata::Node* p = parent.isValid() ? nodeOf(parent) : nullptr;
    if (!p) return row == 0 ? createIndex(0, 0, report_->analysis.root.get()) : QModelIndex();
    if (row >= static_cast<int>(p->children.size())) return {};
    return createIndex(row, 0, p->children[static_cast<size_t>(row)].get());
}

QModelIndex InspectorModel::parent(const QModelIndex& child) const {
    const strata::Node* n = child.isValid() ? nodeOf(child) : nullptr;
    if (!n || !n->parent) return {};
    const strata::Node* p = n->parent;
    if (!p->parent) return createIndex(0, 0, const_cast<strata::Node*>(p));
    const auto& sib = p->parent->children;
    for (size_t i = 0; i < sib.size(); ++i)
        if (sib[i].get() == p) return createIndex(static_cast<int>(i), 0, const_cast<strata::Node*>(p));
    return {};
}

int InspectorModel::rowCount(const QModelIndex& parent) const {
    if (!report_ || !report_->analysis.root) return 0;
    if (!parent.isValid()) return 1;
    return static_cast<int>(nodeOf(parent)->children.size());
}

int InspectorModel::columnCount(const QModelIndex&) const { return 1; }

QVariant InspectorModel::data(const QModelIndex& idx, int role) const {
    const strata::Node* n = idx.isValid() ? nodeOf(idx) : nullptr;
    if (!n) return {};
    switch (role) {
        case Qt::DisplayRole:
        case NameRole: return lower(n->name);
        case LabelRole: return lower(n->label);
        case KindRole: return QString::fromStdString(n->kind);
        case OffsetRole: return QVariant::fromValue<qulonglong>(n->range.offset);
        case SizeRole: return QVariant::fromValue<qulonglong>(n->range.size);
        case OffsetHexRole: return hex(n->range.offset);
        case HeaderSizeRole: return QVariant::fromValue<qulonglong>(n->headerSize);
        case FieldsRole: return fieldList(*n, {});
        case TruncatedRole: return n->truncated;
        case ChildCountRole: return static_cast<int>(n->children.size());
        default: return {};
    }
}

QHash<int, QByteArray> InspectorModel::roleNames() const {
    return {{NameRole, "name"},       {LabelRole, "label"},           {KindRole, "kind"},
            {OffsetRole, "offset"},   {SizeRole, "size"},             {OffsetHexRole, "offsetHex"},
            {HeaderSizeRole, "headerSize"}, {FieldsRole, "fields"},   {TruncatedRole, "truncated"},
            {ChildCountRole, "childCount"}};
}

// ---------------------------------------------------------------- inspector

Inspector::Inspector(QObject* parent) : QObject(parent), model_(this) {}

Inspector::~Inspector() { current_.cancel(); }

void Inspector::setOptions(const InspectOptions& o) { opt_ = o; }

void Inspector::inspect(const QString& path) {
    current_.cancel();
    current_ = CancelToken{};
    const uint64_t gen = ++generation_;
    path_ = path;
    busy_ = true;
    error_.clear();
    report_.reset();
    model_.setReport(nullptr);
    selected_ = -1;
    Q_EMIT changed();
    Q_EMIT selectionChanged();

    QPointer<Inspector> self(this);
    CancelToken tok = current_;
    InspectOptions opt = opt_;
    std::wstring wpath = path.toStdWString();
    // Off the UI thread by construction: a share can block any call here.
    std::thread([self, gen, tok, opt, wpath]() {
        auto r = sexton::inspector::inspect(wpath, opt, tok);
        QMetaObject::invokeMethod(
            qApp ? static_cast<QObject*>(qApp) : nullptr,
            [self, gen, r = std::move(r)]() mutable {
                if (self) self->deliver(gen, std::move(r));
            },
            Qt::QueuedConnection);
    }).detach();
}

void Inspector::deliver(uint64_t gen, Result<std::shared_ptr<Report>> r) {
    if (gen != generation_) return;  // superseded by a newer selection
    busy_ = false;
    if (r) {
        report_ = *r;
        model_.setReport(report_);
        if (report_->readError) error_ = QString::fromStdString(report_->readError->message);
        selected_ = layers().isEmpty() ? -1 : 0;
    } else {
        error_ = QString::fromStdString(r.error().message);
    }
    Q_EMIT changed();
    Q_EMIT selectionChanged();
    Q_EMIT finished();
}

void Inspector::cancel() {
    current_.cancel();
    if (busy_) {
        busy_ = false;
        ++generation_;
        error_ = QStringLiteral("cancelled");
        Q_EMIT changed();
    }
}

QString Inspector::format() const {
    if (!report_) return {};
    if (report_->metadataOnly) return QStringLiteral("online-only file, not downloaded");
    return lower(report_->analysis.formatDetail.empty() ? report_->analysis.format : report_->analysis.formatDetail);
}

QString Inspector::kindKey() const { return report_ ? QString::fromStdString(report_->kindKey) : QString(); }

double Inspector::fileSize() const { return report_ ? static_cast<double>(report_->disk.size) : 0; }

QVariantList Inspector::layers() const {
    QVariantList out;
    if (!report_ || !report_->analysis.root) return out;
    const auto& root = *report_->analysis.root;
    int i = 0;
    auto add = [&](const strata::Node& n) {
        QVariantMap m;
        m["index"] = i++;
        m["name"] = lower(n.name);
        m["label"] = lower(n.label);
        m["kind"] = QString::fromStdString(n.kind);
        m["offset"] = static_cast<double>(n.range.offset);
        m["size"] = static_cast<double>(n.range.size);
        m["offsetHex"] = hex(n.range.offset);
        m["sizeText"] = humanSize(n.range.size);
        m["strength"] = strengthOf(n.kind);
        m["truncated"] = n.truncated;
        out.push_back(m);
    };
    if (root.children.empty()) add(root);
    // Very wide files (a zip with 20 000 entries) would draw thousands of
    // 20px layers; the first 200 by offset are drawn and the rest summarised.
    for (const auto& c : root.children) {
        if (i >= 200) break;
        add(*c);
    }
    return out;
}

void Inspector::selectLayer(int i) {
    if (i == selected_) return;
    selected_ = i;
    Q_EMIT selectionChanged();
}

QVariantList Inspector::fields() const {
    QVariantList out;
    if (!report_ || !report_->analysis.root || selected_ < 0) return out;
    const auto& root = *report_->analysis.root;
    const strata::Node* n = root.children.empty() ? &root
                            : selected_ < static_cast<int>(root.children.size()) ? root.children[static_cast<size_t>(selected_)].get()
                                                                                 : nullptr;
    if (!n) return out;
    QVariantMap range;
    range["name"] = QStringLiteral("range");
    range["value"] = QStringLiteral("%1 to %2").arg(hex(n->range.offset), hex(n->range.end()));
    range["offset"] = hex(n->range.offset);
    range["size"] = static_cast<double>(n->range.size);
    out.push_back(range);
    out.append(fieldList(*n, {}));
    // One level of children, flattened, so a header group shows its parts.
    for (const auto& c : n->children) {
        if (out.size() > 400) break;
        if (c->fields.empty()) {
            QVariantMap m;
            m["name"] = lower(c->name);
            m["value"] = humanSize(c->range.size);
            m["offset"] = hex(c->range.offset);
            m["size"] = static_cast<double>(c->range.size);
            out.push_back(m);
        } else {
            out.append(fieldList(*c, lower(c->name) + QStringLiteral(" / ")));
        }
    }
    return out;
}

QVariantList Inspector::disk() const {
    QVariantList out;
    if (!report_) return out;
    const DiskFacts& f = report_->disk;
    auto row = [&](const QString& name, const QString& value, bool loss = false) {
        QVariantMap m;
        m["name"] = name;
        m["value"] = value;
        m["loss"] = loss;  // crimson: blocked or lost
        out.push_back(m);
    };
    if (f.cloud) row(QStringLiteral("availability"), QStringLiteral("online-only, not read"));
    if (f.zoneId) {
        static const char* zones[] = {"this computer", "local intranet", "trusted sites", "internet", "restricted sites"};
        int z = *f.zoneId;
        row(QStringLiteral("came from"), z >= 0 && z <= 4 ? QString::fromLatin1(zones[z]) : QString::number(z));
        if (!f.hostUrl.empty()) row(QStringLiteral("downloaded from"), QString::fromStdString(f.hostUrl));
        if (!f.referrerUrl.empty()) row(QStringLiteral("referrer"), QString::fromStdString(f.referrerUrl));
    }
    for (const auto& s : f.streams)
        row(QStringLiteral("stream"), QStringLiteral("%1, %2").arg(QString::fromStdWString(s.name), humanSize(s.size)));
    if (f.linkCount) row(QStringLiteral("hard links"), QString::number(f.linkCount));
    for (const auto& p : f.linkPaths) row(QStringLiteral("link"), QString::fromStdWString(p).toLower());
    if (!f.access.empty()) {
        QStringList a;
        for (const auto& s : f.access) a << QString::fromStdString(s);
        bool none = f.access.size() == 1 && f.access[0] == "none";
        row(QStringLiteral("you can"), a.join(QStringLiteral(", ")), none);
    }
    if (f.fileId.valid()) {
        QString id;
        for (auto b : f.fileId.id) id += QStringLiteral("%1").arg(b, 2, 16, QLatin1Char('0'));
        row(QStringLiteral("file id"), id);
    }
    QStringList attrs;
    if (f.attributes & FILE_ATTRIBUTE_READONLY) attrs << QStringLiteral("read-only");
    if (f.attributes & FILE_ATTRIBUTE_HIDDEN) attrs << QStringLiteral("hidden");
    if (f.attributes & FILE_ATTRIBUTE_SYSTEM) attrs << QStringLiteral("system");
    if (f.attributes & FILE_ATTRIBUTE_COMPRESSED) attrs << QStringLiteral("compressed");
    if (f.attributes & FILE_ATTRIBUTE_ENCRYPTED) attrs << QStringLiteral("encrypted");
    if (f.attributes & FILE_ATTRIBUTE_SPARSE_FILE) attrs << QStringLiteral("sparse");
    if (f.attributes & FILE_ATTRIBUTE_REPARSE_POINT) attrs << QStringLiteral("reparse point");
    if (!attrs.isEmpty()) row(QStringLiteral("attributes"), attrs.join(QStringLiteral(", ")));
    for (const auto& n : f.notes) row(QStringLiteral("unavailable"), QString::fromStdString(n));
    return out;
}

QString Inspector::headHex() const {
    if (!report_) return {};
    QString s;
    for (size_t i = 0; i < report_->head.size() && i < 64; ++i) {
        if (i && i % 16 == 0) s += QLatin1Char('\n');
        else if (i) s += QLatin1Char(' ');
        s += QStringLiteral("%1").arg(report_->head[i], 2, 16, QLatin1Char('0'));
    }
    return s;
}

}  // namespace sexton::inspector
