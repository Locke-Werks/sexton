// SPDX-License-Identifier: GPL-3.0-or-later
#include "windows_search.h"

#include "com_util.h"

#include <QDebug>

#include <windows.h>

#include <oledb.h>
#include <oledberr.h>
#include <searchapi.h>
#include <wrl/client.h>

#include <cstddef>

using Microsoft::WRL::ComPtr;

namespace sexton::files {

namespace {

constexpr std::size_t kBatch = 200;
constexpr ULONGLONG kFlushMs = 100;
constexpr DBCOUNTITEM kRowChunk = 64;

// oledb.h only declares it; the definition lives in a library the app does
// not otherwise need.
constexpr GUID kDbGuidDefault = {0xc8b521fb, 0x5cf3, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};

QString Quoted(QString s)
{
    s.replace(u'\'', QStringLiteral("''"));
    return u'\'' + s + u'\'';
}

// The index's URL form of a folder: file:C:/Users/me
QString ScopeUrl(const QString& root)
{
    QString path = root;
    path.replace(u'\\', u'/');
    while (path.endsWith(u'/') && path.size() > 3) {
        path.chop(1);
    }
    return QStringLiteral("file:") + path;
}

struct Row {
    BSTR path;
    DBLENGTH length;
    DBSTATUS status;
};

class Rowset {
public:
    ~Rowset()
    {
        if (accessor_ && handle_) {
            accessor_->ReleaseAccessor(handle_, nullptr);
        }
    }

    HRESULT open(const QString& sql)
    {
        CLSID clsid{};
        HRESULT hr = CLSIDFromProgID(L"Search.CollatorDSO", &clsid);
        if (FAILED(hr)) {
            return hr;
        }
        ComPtr<IDBInitialize> init;
        hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&init));
        if (FAILED(hr)) {
            return hr;
        }
        hr = init->Initialize();
        if (FAILED(hr)) {
            return hr;
        }
        ComPtr<IDBCreateSession> sessions;
        hr = init.As(&sessions);
        if (FAILED(hr)) {
            return hr;
        }
        ComPtr<IDBCreateCommand> commands;
        hr = sessions->CreateSession(nullptr, __uuidof(IDBCreateCommand),
                                     reinterpret_cast<IUnknown**>(commands.GetAddressOf()));
        if (FAILED(hr)) {
            return hr;
        }
        ComPtr<ICommandText> command;
        hr = commands->CreateCommand(nullptr, __uuidof(ICommandText), reinterpret_cast<IUnknown**>(command.GetAddressOf()));
        if (FAILED(hr)) {
            return hr;
        }
        const std::wstring text = sql.toStdWString();
        hr = command->SetCommandText(kDbGuidDefault, text.c_str());
        if (FAILED(hr)) {
            return hr;
        }
        hr = command->Execute(nullptr, __uuidof(IRowset), nullptr, nullptr,
                              reinterpret_cast<IUnknown**>(rows_.GetAddressOf()));
        if (FAILED(hr) || !rows_) {
            return FAILED(hr) ? hr : E_UNEXPECTED;
        }
        hr = rows_.As(&accessor_);
        if (FAILED(hr)) {
            return hr;
        }
        DBBINDING binding{};
        binding.iOrdinal = 1;
        binding.obValue = offsetof(Row, path);
        binding.obLength = offsetof(Row, length);
        binding.obStatus = offsetof(Row, status);
        binding.dwPart = DBPART_VALUE | DBPART_LENGTH | DBPART_STATUS;
        binding.dwMemOwner = DBMEMOWNER_CLIENTOWNED;
        binding.eParamIO = DBPARAMIO_NOTPARAM;
        binding.cbMaxLen = sizeof(BSTR);
        binding.wType = DBTYPE_BSTR;
        return accessor_->CreateAccessor(DBACCESSOR_ROWDATA, 1, &binding, sizeof(Row), &handle_, nullptr);
    }

    // Up to kRowChunk paths; S_FALSE once the rowset is exhausted.
    HRESULT next(std::vector<QString>& out)
    {
        HROW handles[kRowChunk] = {};
        HROW* p = handles;
        DBCOUNTITEM got = 0;
        const HRESULT hr = rows_->GetNextRows(DB_NULL_HCHAPTER, 0, static_cast<DBROWCOUNT>(kRowChunk), &got, &p);
        if (FAILED(hr)) {
            return hr;
        }
        for (DBCOUNTITEM i = 0; i < got; ++i) {
            Row row{};
            if (SUCCEEDED(rows_->GetData(handles[i], handle_, &row)) && row.status == DBSTATUS_S_OK && row.path) {
                out.push_back(QString::fromWCharArray(row.path, static_cast<qsizetype>(SysStringLen(row.path))));
            }
            if (row.path) {
                SysFreeString(row.path);
            }
        }
        if (got) {
            rows_->ReleaseRows(got, handles, nullptr, nullptr, nullptr);
        }
        return hr == DB_S_ENDOFROWSET || got == 0 ? S_FALSE : S_OK;
    }

private:
    ComPtr<IRowset> rows_;
    ComPtr<IAccessor> accessor_;
    HACCESSOR handle_ = 0;
};

}  // namespace

QString WindowsSearchProvider::LikePattern(const QString& text)
{
    const bool wild = text.contains(u'*') || text.contains(u'?');
    QString out;
    out.reserve(text.size() + 4);
    if (!wild) {
        out += u'%';
    }
    for (const QChar c : text) {
        switch (c.unicode()) {
        case u'*':
            out += u'%';
            break;
        case u'?':
            out += u'_';
            break;
        case u'%':
        case u'_':
        case u'[':
            out += u'[';
            out += c;
            out += u']';
            break;
        default:
            out += c;
        }
    }
    if (!wild) {
        out += u'%';
    }
    return out;
}

QString WindowsSearchProvider::BuildSql(const SearchQuery& query)
{
    return QStringLiteral("SELECT System.ItemPathDisplay FROM SystemIndex WHERE SCOPE=%1 AND System.FileName LIKE %2")
        .arg(Quoted(ScopeUrl(query.root)), Quoted(LikePattern(query.text)));
}

bool WindowsSearchProvider::Covers(const QString& root)
{
    if (root.size() < 2 || root.startsWith(QStringLiteral("\\\\"))) {
        return false;  // network roots are only indexed when a user adds them, and asking can stall on the share
    }
    ComPtr<ISearchManager> manager;
    if (FAILED(CoCreateInstance(__uuidof(CSearchManager), nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&manager)))) {
        return false;  // WSearch stopped or disabled
    }
    ComPtr<ISearchCatalogManager> catalog;
    if (FAILED(manager->GetCatalog(L"SystemIndex", &catalog))) {
        return false;
    }
    ComPtr<ISearchCrawlScopeManager> scope;
    if (FAILED(catalog->GetCrawlScopeManager(&scope))) {
        return false;
    }
    QString path = root;
    path.replace(u'/', u'\\');
    if (!path.endsWith(u'\\')) {
        path += u'\\';
    }
    const std::wstring url = (QStringLiteral("file:///") + path).toStdWString();
    BOOL included = FALSE;
    if (FAILED(scope->IncludedInCrawlScope(url.c_str(), &included))) {
        return false;
    }
    return included != FALSE;
}

long WindowsSearchProvider::run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink)
{
    if (!query.recursive || !Covers(query.root)) {
        return walker_.run(query, cancel, sink);
    }
    if (cancel.cancelled()) {
        return E_ABORT;
    }
    Rowset rowset;
    HRESULT hr = rowset.open(BuildSql(query));
    if (FAILED(hr)) {
        qInfo().noquote() << "files: index query failed, walking instead:" << ErrorText(hr);
        return walker_.run(query, cancel, sink);
    }
    SearchProgress progress;
    progress.indexed = true;
    std::vector<SearchHit> batch;
    ULONGLONG last = GetTickCount64();
    bool reported = false;
    const QString root_key = NameKey(ScopeUrl(query.root));
    std::vector<QString> paths;
    for (;;) {
        if (cancel.cancelled()) {
            return E_ABORT;
        }
        paths.clear();
        hr = rowset.next(paths);
        if (FAILED(hr)) {
            if (!reported) {
                qInfo().noquote() << "files: index rowset failed, walking instead:" << ErrorText(hr);
                return walker_.run(query, cancel, sink);
            }
            sink(std::move(batch), progress);
            return hr;
        }
        for (const QString& path : paths) {
            if (NameKey(ScopeUrl(path)) == root_key) {
                continue;
            }
            const QString folder = ParentPath(path);
            const std::wstring wide = path.toStdWString();
            WIN32_FIND_DATAW fd{};
            HANDLE find = FindFirstFileExW(wide.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
            if (find == INVALID_HANDLE_VALUE) {
                continue;  // gone since the index saw it
            }
            FindClose(find);
            if (!query.includeHidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) {
                continue;
            }
            FolderItem item = ItemFromFindData(fd, folder);
            if (!NameMatches(item.name, query.text)) {
                continue;
            }
            batch.push_back({std::move(item), folder});
        }
        if (hr == S_FALSE) {
            break;
        }
        if (batch.size() >= kBatch || (!batch.empty() && GetTickCount64() - last >= kFlushMs)) {
            reported = true;
            sink(std::move(batch), progress);
            batch = {};
            last = GetTickCount64();
        }
    }
    sink(std::move(batch), progress);
    return S_OK;
}

}  // namespace sexton::files
