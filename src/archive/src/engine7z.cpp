// SPDX-License-Identifier: GPL-3.0-or-later
// COM glue between Sexton and sexton-7z.dll. The DLL is loaded at runtime so
// the LGPL engine stays a separately replaceable binary.

// 7-Zip's headers must see INITGUID in exactly one translation unit so the
// interface IDs it declares get storage; this is that unit.
#include "Common/MyInitGuid.h"

#include "7zip/Archive/IArchive.h"
#include "7zip/IPassword.h"
#include "7zip/PropID.h"

#include "engine7z.h"

#include <windows.h>
#include <oleauto.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <mutex>

namespace sexton::archive::detail {

namespace {

using Func_CreateObject = HRESULT(WINAPI *)(const GUID *clsid, const GUID *iid, void **out);
using Func_GetNumberOfFormats = HRESULT(WINAPI *)(UInt32 *num);
using Func_GetHandlerProperty2 = HRESULT(WINAPI *)(UInt32 index, PROPID propID, PROPVARIANT *value);

struct FormatInfo {
    std::wstring name;
    GUID clsid{};
    std::vector<std::wstring> exts;     // lowercase, no dot
    bool canUpdate = false;
};

struct EngineState {
    std::once_flag once;
    HMODULE dll = nullptr;
    Func_CreateObject createObject = nullptr;
    std::vector<FormatInfo> formats;
    std::wstring trouble;
};

EngineState &state()
{
    static EngineState s;
    return s;
}

fs::path &dllOverride()
{
    static fs::path p;
    return p;
}

std::wstring lower(std::wstring s)
{
    for (auto &c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// Owns a PROPVARIANT and clears it on scope exit.
struct Prop {
    PROPVARIANT v;
    Prop() { PropVariantInit(&v); }
    ~Prop() { clear(); }
    void clear() { VariantClear(reinterpret_cast<VARIANT *>(&v)); PropVariantInit(&v); }
    PROPVARIANT *operator&() { clear(); return &v; }
};

template <class T> struct Com {
    T *p = nullptr;
    Com() = default;
    explicit Com(T *x) : p(x) {}
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { if (p) p->Release(); }
    T *operator->() const { return p; }
    T **put() { if (p) { p->Release(); p = nullptr; } return &p; }
    explicit operator bool() const { return p != nullptr; }
};

void loadOnce()
{
    auto &s = state();
    fs::path dll = dllOverride();
    if (dll.empty()) {
        wchar_t buf[MAX_PATH * 4];
        DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
        dll = fs::path(std::wstring(buf, n)).parent_path() / L"sexton-7z.dll";
    }
    s.dll = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!s.dll) { s.trouble = L"archive engine missing (sexton-7z.dll)"; return; }
    s.createObject = reinterpret_cast<Func_CreateObject>(GetProcAddress(s.dll, "CreateObject"));
    auto numFormats = reinterpret_cast<Func_GetNumberOfFormats>(GetProcAddress(s.dll, "GetNumberOfFormats"));
    auto handlerProp = reinterpret_cast<Func_GetHandlerProperty2>(GetProcAddress(s.dll, "GetHandlerProperty2"));
    if (!s.createObject || !numFormats || !handlerProp) {
        s.trouble = L"archive engine is the wrong version";
        return;
    }
    UInt32 n = 0;
    numFormats(&n);
    for (UInt32 i = 0; i < n; ++i) {
        FormatInfo f;
        Prop p;
        if (handlerProp(i, NArchive::NHandlerPropID::kName, &p) == S_OK && p.v.vt == VT_BSTR)
            f.name = p.v.bstrVal;
        if (handlerProp(i, NArchive::NHandlerPropID::kClassID, &p) == S_OK && p.v.vt == VT_BSTR
            && SysStringByteLen(p.v.bstrVal) == sizeof(GUID))
            memcpy(&f.clsid, p.v.bstrVal, sizeof(GUID));
        if (handlerProp(i, NArchive::NHandlerPropID::kExtension, &p) == S_OK && p.v.vt == VT_BSTR) {
            std::wstring all = lower(p.v.bstrVal);
            size_t pos = 0;
            while (pos <= all.size()) {
                size_t sp = all.find(L' ', pos);
                if (sp == std::wstring::npos) sp = all.size();
                if (sp > pos) f.exts.push_back(all.substr(pos, sp - pos));
                pos = sp + 1;
            }
        }
        if (handlerProp(i, NArchive::NHandlerPropID::kUpdate, &p) == S_OK && p.v.vt == VT_BOOL)
            f.canUpdate = p.v.boolVal != VARIANT_FALSE;
        s.formats.push_back(std::move(f));
    }
}

const FormatInfo *formatByName(const std::wstring &name)
{
    for (auto &f : state().formats)
        if (lower(f.name) == lower(name)) return &f;
    return nullptr;
}

std::vector<const FormatInfo *> formatsForExt(const std::wstring &ext)
{
    std::vector<const FormatInfo *> out;
    for (auto &f : state().formats)
        if (std::find(f.exts.begin(), f.exts.end(), ext) != f.exts.end()) out.push_back(&f);
    return out;
}

std::wstring extOf(const fs::path &p)
{
    std::wstring e = lower(p.extension().wstring());
    return e.empty() ? e : e.substr(1);
}

bool isNumericExt(const std::wstring &e)
{
    return e.size() == 3 && std::all_of(e.begin(), e.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}

// ---- streams ---------------------------------------------------------------

#define SX_IUNKNOWN_REFCOUNT                                                     \
    std::atomic<ULONG> refs_{1};                                                 \
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }                   \
    STDMETHODIMP_(ULONG) Release() override                                      \
    {                                                                            \
        ULONG r = --refs_;                                                       \
        if (r == 0) delete this;                                                 \
        return r;                                                                \
    }

// Reads one file, or a ".001 .002 ..." set as if it were one file.
class InStream final : public IInStream {
public:
    struct Part { HANDLE h; UInt64 size; };
    std::vector<Part> parts;
    UInt64 total = 0, pos = 0;

    ~InStream()
    {
        for (auto &p : parts) CloseHandle(p.h);
    }
    bool addPart(const fs::path &file)
    {
        HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER sz{};
        GetFileSizeEx(h, &sz);
        parts.push_back({h, static_cast<UInt64>(sz.QuadPart)});
        total += static_cast<UInt64>(sz.QuadPart);
        return true;
    }

    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (iid == IID_IUnknown || iid == IID_ISequentialInStream || iid == IID_IInStream) {
            *out = static_cast<IInStream *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    SX_IUNKNOWN_REFCOUNT

    Z7_COM7F_IMF(Read(void *data, UInt32 size, UInt32 *processed)) override
    {
        if (processed) *processed = 0;
        if (size == 0 || pos >= total) return S_OK;
        UInt64 base = 0;
        for (auto &p : parts) {
            if (pos < base + p.size) {
                UInt64 off = pos - base;
                UInt32 want = static_cast<UInt32>(std::min<UInt64>(size, p.size - off));
                LARGE_INTEGER li;
                li.QuadPart = static_cast<LONGLONG>(off);
                if (!SetFilePointerEx(p.h, li, nullptr, FILE_BEGIN)) return HRESULT_FROM_WIN32(GetLastError());
                DWORD got = 0;
                if (!ReadFile(p.h, data, want, &got, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
                pos += got;
                if (processed) *processed = got;
                return S_OK;
            }
            base += p.size;
        }
        return S_OK;
    }
    Z7_COM7F_IMF(Seek(Int64 offset, UInt32 origin, UInt64 *newPos)) override
    {
        Int64 base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? static_cast<Int64>(pos)
                                                                                : static_cast<Int64>(total);
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        Int64 np = base + offset;
        if (np < 0) return HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);
        pos = static_cast<UInt64>(np);
        if (newPos) *newPos = pos;
        return S_OK;
    }
};

// Writes one file, or splits into name.001, name.002 ... of volumeSize each.
class OutStream final : public IOutStream {
public:
    fs::path base;
    UInt64 volumeSize = 0;              // 0 = single file
    struct Vol { fs::path path; HANDLE h; UInt64 size; };
    std::vector<Vol> vols;
    UInt64 pos = 0, length = 0;
    bool failed = false;

    ~OutStream() { closeAll(); }
    void closeAll()
    {
        for (auto &v : vols)
            if (v.h != INVALID_HANDLE_VALUE) { CloseHandle(v.h); v.h = INVALID_HANDLE_VALUE; }
    }
    fs::path volPath(size_t i) const
    {
        if (volumeSize == 0) return base;
        wchar_t num[16];
        swprintf_s(num, L".%03zu", i + 1);
        return fs::path(base.wstring() + num);
    }
    HANDLE vol(size_t i)
    {
        while (vols.size() <= i) {
            fs::path p = volPath(vols.size());
            // CREATE_NEW: an archive write must never replace an existing file.
            HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE) return h;
            vols.push_back({p, h, 0});
        }
        return vols[i].h;
    }

    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (iid == IID_IUnknown || iid == IID_ISequentialOutStream || iid == IID_IOutStream) {
            *out = static_cast<IOutStream *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    SX_IUNKNOWN_REFCOUNT

    Z7_COM7F_IMF(Write(const void *data, UInt32 size, UInt32 *processed)) override
    {
        if (processed) *processed = 0;
        const char *src = static_cast<const char *>(data);
        UInt32 done = 0;
        while (done < size) {
            size_t idx = volumeSize ? static_cast<size_t>(pos / volumeSize) : 0;
            UInt64 off = volumeSize ? pos % volumeSize : pos;
            UInt32 chunk = size - done;
            if (volumeSize) chunk = static_cast<UInt32>(std::min<UInt64>(chunk, volumeSize - off));
            HANDLE h = vol(idx);
            if (h == INVALID_HANDLE_VALUE) { failed = true; return HRESULT_FROM_WIN32(GetLastError()); }
            LARGE_INTEGER li;
            li.QuadPart = static_cast<LONGLONG>(off);
            SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
            DWORD wrote = 0;
            if (!WriteFile(h, src + done, chunk, &wrote, nullptr) || wrote != chunk) {
                failed = true;
                return HRESULT_FROM_WIN32(GetLastError());
            }
            vols[idx].size = std::max<UInt64>(vols[idx].size, off + wrote);
            done += wrote;
            pos += wrote;
            length = std::max(length, pos);
            if (processed) *processed = done;
        }
        return S_OK;
    }
    Z7_COM7F_IMF(Seek(Int64 offset, UInt32 origin, UInt64 *newPos)) override
    {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        Int64 from = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? static_cast<Int64>(pos)
                                                                                : static_cast<Int64>(length);
        Int64 np = from + offset;
        if (np < 0) return HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);
        pos = static_cast<UInt64>(np);
        if (newPos) *newPos = pos;
        return S_OK;
    }
    Z7_COM7F_IMF(SetSize(UInt64 newSize)) override
    {
        if (volumeSize == 0) {
            HANDLE h = vol(0);
            if (h == INVALID_HANDLE_VALUE) return E_FAIL;
            LARGE_INTEGER li;
            li.QuadPart = static_cast<LONGLONG>(newSize);
            SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
            SetEndOfFile(h);
            vols[0].size = newSize;
        }
        // Split volumes only ever grow during a 7-Zip update, so truncation
        // beyond the last volume is not needed.
        length = newSize;
        return S_OK;
    }
};

// Counts what the archive engine reads from one source so "delete originals"
// can prove the whole file went in.
class SourceStream final : public ISequentialInStream {
public:
    HANDLE h = INVALID_HANDLE_VALUE;
    UInt64 read = 0, expected = 0;
    bool eof = false;
    std::vector<bool> *fullyRead = nullptr;
    size_t index = 0;

    ~SourceStream()
    {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (fullyRead) (*fullyRead)[index] = eof && read == expected;
    }
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (iid == IID_IUnknown || iid == IID_ISequentialInStream) {
            *out = static_cast<ISequentialInStream *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    SX_IUNKNOWN_REFCOUNT

    Z7_COM7F_IMF(Read(void *data, UInt32 size, UInt32 *processed)) override
    {
        DWORD got = 0;
        if (!ReadFile(h, data, size, &got, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        read += got;
        if (got == 0 && size > 0) eof = true;
        if (processed) *processed = got;
        return S_OK;
    }
};

class FileOutStream final : public ISequentialOutStream {
public:
    HANDLE h = INVALID_HANDLE_VALUE;
    UInt64 written = 0;
    ~FileOutStream() { close(); }
    void close()
    {
        if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); h = INVALID_HANDLE_VALUE; }
    }
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (iid == IID_IUnknown || iid == IID_ISequentialOutStream) {
            *out = static_cast<ISequentialOutStream *>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    SX_IUNKNOWN_REFCOUNT
    Z7_COM7F_IMF(Write(const void *data, UInt32 size, UInt32 *processed)) override
    {
        DWORD wrote = 0;
        if (!WriteFile(h, data, size, &wrote, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        written += wrote;
        if (processed) *processed = wrote;
        return S_OK;
    }
};

// ---- open callback -----------------------------------------------------------

class OpenCallback final : public IArchiveOpenCallback,
                           public IArchiveOpenVolumeCallback,
                           public ICryptoGetTextPassword {
public:
    fs::path first;                     // the file being opened
    fs::path current;
    std::wstring password;
    bool askedPassword = false;
    std::vector<fs::path> volumes;
    std::stop_token stop;

    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (iid == IID_IUnknown || iid == IID_IArchiveOpenCallback)
            *out = static_cast<IArchiveOpenCallback *>(this);
        else if (iid == IID_IArchiveOpenVolumeCallback)
            *out = static_cast<IArchiveOpenVolumeCallback *>(this);
        else if (iid == IID_ICryptoGetTextPassword)
            *out = static_cast<ICryptoGetTextPassword *>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    SX_IUNKNOWN_REFCOUNT

    Z7_COM7F_IMF(SetTotal(const UInt64 *, const UInt64 *)) override { return S_OK; }
    Z7_COM7F_IMF(SetCompleted(const UInt64 *, const UInt64 *)) override
    {
        return stop.stop_requested() ? E_ABORT : S_OK;
    }
    Z7_COM7F_IMF(GetProperty(PROPID propID, PROPVARIANT *value)) override
    {
        PropVariantInit(value);
        if (propID == kpidName) {
            value->vt = VT_BSTR;
            value->bstrVal = SysAllocString(current.filename().c_str());
        }
        return S_OK;
    }
    Z7_COM7F_IMF(GetStream(const wchar_t *name, IInStream **inStream)) override
    {
        *inStream = nullptr;
        fs::path p = first.parent_path() / name;
        auto *s = new InStream;
        if (!s->addPart(p)) { s->Release(); return S_FALSE; }
        current = p;
        if (std::find(volumes.begin(), volumes.end(), p) == volumes.end()) volumes.push_back(p);
        *inStream = s;
        return S_OK;
    }
    Z7_COM7F_IMF(CryptoGetTextPassword(BSTR *pw)) override
    {
        askedPassword = true;
        if (password.empty()) return E_ABORT;
        *pw = SysAllocString(password.c_str());
        return S_OK;
    }
};

struct Opened {
    Com<IInArchive> arc;
    std::wstring format;
    std::vector<fs::path> volumes;
    std::wstring trouble;
};

std::vector<fs::path> numberedParts(const fs::path &first)
{
    std::vector<fs::path> parts;
    std::wstring stem = first.parent_path().wstring() + L"\\" + first.stem().wstring();
    for (int i = 1; i < 1000; ++i) {
        wchar_t num[16];
        swprintf_s(num, L".%03d", i);
        fs::path p(stem + num);
        std::error_code ec;
        if (!fs::exists(p, ec)) break;
        parts.push_back(p);
    }
    return parts;
}

bool openArchive(const fs::path &archive, const std::wstring &password, std::stop_token stop, Opened &out)
{
    std::wstring err;
    if (!loadEngine(&err)) { out.trouble = err; return false; }
    std::wstring ext = extOf(archive);
    fs::path logical = archive;
    std::vector<fs::path> parts{archive};
    const bool numbered = isNumericExt(ext);
    if (numbered) {
        // name.7z.001: the parts concatenated are the inner archive.
        parts = numberedParts(archive);
        if (parts.empty() || parts.front() != archive) {
            out.trouble = L"open the .001 volume of this set";
            return false;
        }
        logical = archive.parent_path() / archive.stem();
        ext = extOf(logical);
    }
    std::vector<const FormatInfo *> candidates = formatsForExt(ext);
    if (candidates.empty()) {
        for (auto &f : state().formats) candidates.push_back(&f);
    }
    bool sawPassword = false;
    for (const FormatInfo *f : candidates) {
        Com<IInArchive> arc;
        if (state().createObject(&f->clsid, &IID_IInArchive, reinterpret_cast<void **>(arc.put())) != S_OK)
            continue;
        auto *in = new InStream;
        bool okParts = true;
        for (auto &p : parts) okParts = okParts && in->addPart(p);
        if (!okParts) {
            in->Release();
            out.trouble = L"cannot read the archive";
            return false;
        }
        auto *cb = new OpenCallback;
        cb->first = archive;
        cb->current = archive;
        cb->password = password;
        cb->stop = stop;
        cb->volumes = parts;
        const UInt64 scan = 1 << 23;
        HRESULT hr = arc->Open(in, &scan, static_cast<IArchiveOpenCallback *>(cb));
        in->Release();
        bool asked = cb->askedPassword;
        std::vector<fs::path> vols = cb->volumes;
        cb->Release();
        if (hr == S_OK) {
            Prop ef;
            if (arc->GetArchiveProperty(kpidErrorFlags, &ef) == S_OK && ef.v.vt == VT_UI4 && ef.v.ulVal != 0) {
                arc->Close();
                out.trouble = (ef.v.ulVal & kpv_ErrorFlags_UnexpectedEnd) ? L"archive ends early, a volume may be missing"
                                                                          : L"corrupt archive";
                return false;
            }
            out.arc.p = arc.p;
            arc.p = nullptr;
            out.format = f->name;
            out.volumes = vols;
            return true;
        }
        if (stop.stop_requested()) { out.trouble = L"cancelled"; return false; }
        if (asked) sawPassword = true;
    }
    if (numbered && !sawPassword) {
        out.trouble = L"archive is incomplete or corrupt, a volume may be missing";
        return false;
    }
    if (sawPassword) out.trouble = password.empty() ? L"password required" : L"wrong password";
    else out.trouble = L"not an archive or corrupt";
    return false;
}

Entry readEntry(IInArchive *arc, UInt32 i)
{
    Entry e;
    Prop p;
    if (arc->GetProperty(i, kpidPath, &p) == S_OK && p.v.vt == VT_BSTR) e.path = p.v.bstrVal;
    if (arc->GetProperty(i, kpidIsDir, &p) == S_OK && p.v.vt == VT_BOOL) e.isDir = p.v.boolVal != VARIANT_FALSE;
    if (arc->GetProperty(i, kpidSize, &p) == S_OK) {
        if (p.v.vt == VT_UI8) { e.size = p.v.uhVal.QuadPart; e.sizeKnown = true; }
        else if (p.v.vt == VT_UI4) { e.size = p.v.ulVal; e.sizeKnown = true; }
    }
    if (arc->GetProperty(i, kpidPackSize, &p) == S_OK) {
        if (p.v.vt == VT_UI8) e.packedSize = p.v.uhVal.QuadPart;
        else if (p.v.vt == VT_UI4) e.packedSize = p.v.ulVal;
    }
    if (arc->GetProperty(i, kpidEncrypted, &p) == S_OK && p.v.vt == VT_BOOL) e.encrypted = p.v.boolVal != VARIANT_FALSE;
    if (arc->GetProperty(i, kpidCRC, &p) == S_OK && p.v.vt == VT_UI4) { e.hasCrc = true; e.crc = p.v.ulVal; }
    if (arc->GetProperty(i, kpidMTime, &p) == S_OK && p.v.vt == VT_FILETIME)
        e.mtime = (static_cast<std::int64_t>(p.v.filetime.dwHighDateTime) << 32) | p.v.filetime.dwLowDateTime;
    // Some single-stream formats (gzip without a name) report no path.
    if (e.path.empty()) e.path = L"[no name]";
    return e;
}

std::wstring entryTrouble(Int32 res, const Entry &e)
{
    using namespace NArchive::NExtract::NOperationResult;
    const std::wstring at = L" at entry " + e.path;
    switch (res) {
    case kWrongPassword: return L"wrong password";
    case kCRCError: return e.encrypted ? L"wrong password" : L"checksum failed" + at;
    case kDataError: return e.encrypted ? L"wrong password" : L"corrupt" + at;
    case kUnsupportedMethod: return L"unsupported method" + at;
    case kUnexpectedEnd: return L"archive ends early" + at;
    case kUnavailable: return L"data unavailable" + at;
    default: return L"corrupt" + at;
    }
}

// ---- extract callback --------------------------------------------------------

class ExtractCallback final : public IArchiveExtractCallback, public ICryptoGetTextPassword {
public:
    const ExtractRequest *req = nullptr;
    IInArchive *arc = nullptr;
    std::vector<Entry> *entries = nullptr;
    UInt64 total = 0;
    UInt32 currentIndex = 0;
    bool haveCurrent = false;
    FileOutStream *currentOut = nullptr;
    fs::path currentPath;
    std::wstring trouble;
    bool askedPassword = false;
    std::vector<fs::path> written;

    ~ExtractCallback()
    {
        if (currentOut) currentOut->Release();
    }

    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (iid == IID_IUnknown || iid == IID_IArchiveExtractCallback || iid == IID_IProgress)
            *out = static_cast<IArchiveExtractCallback *>(this);
        else if (iid == IID_ICryptoGetTextPassword)
            *out = static_cast<ICryptoGetTextPassword *>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    SX_IUNKNOWN_REFCOUNT

    Z7_COM7F_IMF(SetTotal(UInt64 t)) override { total = t; return S_OK; }
    Z7_COM7F_IMF(SetCompleted(const UInt64 *done)) override
    {
        if (req->stop.stop_requested()) return E_ABORT;
        if (req->progress && done) {
            Progress p;
            p.done = *done;
            p.total = total;
            if (haveCurrent) p.current = (*entries)[currentIndex].path;
            req->progress(p);
        }
        return S_OK;
    }
    Z7_COM7F_IMF(GetStream(UInt32 index, ISequentialOutStream **outStream, Int32 askMode)) override
    {
        *outStream = nullptr;
        if (req->stop.stop_requested()) return E_ABORT;
        currentIndex = index;
        haveCurrent = true;
        if (askMode != NArchive::NExtract::NAskMode::kExtract || req->testOnly) return S_OK;
        if (index >= req->destinations.size() || req->destinations[index].empty()) return S_OK;
        const fs::path &dest = req->destinations[index];
        const Entry &e = (*entries)[index];
        std::error_code ec;
        if (e.isDir) {
            fs::create_directories(dest, ec);
            if (ec) { trouble = L"cannot create folder " + e.path; return E_ABORT; }
            return S_OK;
        }
        fs::create_directories(dest.parent_path(), ec);
        HANDLE h = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            trouble = GetLastError() == ERROR_FILE_EXISTS ? L"duplicate entry " + e.path
                                                          : L"cannot write entry " + e.path;
            return E_ABORT;
        }
        written.push_back(dest);
        currentOut = new FileOutStream;
        currentOut->h = h;
        currentPath = dest;
        currentOut->AddRef();
        *outStream = currentOut;
        return S_OK;
    }
    Z7_COM7F_IMF(PrepareOperation(Int32)) override { return S_OK; }
    Z7_COM7F_IMF(SetOperationResult(Int32 res)) override
    {
        const Entry &e = (*entries)[currentIndex];
        UInt64 wrote = 0;
        bool hadFile = currentOut != nullptr;
        if (currentOut) {
            wrote = currentOut->written;
            if (e.mtime) {
                FILETIME ft;
                ft.dwLowDateTime = static_cast<DWORD>(e.mtime);
                ft.dwHighDateTime = static_cast<DWORD>(e.mtime >> 32);
                SetFileTime(currentOut->h, nullptr, nullptr, &ft);
            }
            currentOut->close();
            currentOut->Release();
            currentOut = nullptr;
        }
        if (res != NArchive::NExtract::NOperationResult::kOK) {
            trouble = askedPassword && req->password.empty() ? L"password required" : entryTrouble(res, e);
            return E_ABORT;
        }
        if (hadFile && e.sizeKnown && wrote != e.size) {
            trouble = L"size mismatch at entry " + e.path;
            return E_ABORT;
        }
        if (hadFile) {
            if (!req->motw.empty()) {
                std::wstring ads = currentPath.wstring() + L":Zone.Identifier";
                HANDLE h = CreateFileW(ads.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h == INVALID_HANDLE_VALUE) { trouble = L"cannot mark " + e.path + L" as downloaded"; return E_ABORT; }
                DWORD w = 0;
                WriteFile(h, req->motw.data(), static_cast<DWORD>(req->motw.size()), &w, nullptr);
                CloseHandle(h);
            }
            Prop a;
            if (arc->GetProperty(currentIndex, kpidAttrib, &a) == S_OK && a.v.vt == VT_UI4) {
                DWORD keep = a.v.ulVal & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE);
                if (keep) SetFileAttributesW(currentPath.c_str(), keep);
            }
        }
        haveCurrent = false;
        return S_OK;
    }
    Z7_COM7F_IMF(CryptoGetTextPassword(BSTR *pw)) override
    {
        askedPassword = true;
        if (req->password.empty()) return E_ABORT;
        *pw = SysAllocString(req->password.c_str());
        return S_OK;
    }
};

// ---- update callback ---------------------------------------------------------

class UpdateCallback final : public IArchiveUpdateCallback, public ICryptoGetTextPassword2 {
public:
    const UpdateRequest *req = nullptr;
    std::vector<bool> fullyRead;
    UInt64 total = 0;
    std::wstring trouble;
    std::wstring current;

    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        if (iid == IID_IUnknown || iid == IID_IArchiveUpdateCallback || iid == IID_IProgress)
            *out = static_cast<IArchiveUpdateCallback *>(this);
        else if (iid == IID_ICryptoGetTextPassword2)
            *out = static_cast<ICryptoGetTextPassword2 *>(this);
        else { *out = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    SX_IUNKNOWN_REFCOUNT

    Z7_COM7F_IMF(SetTotal(UInt64 t)) override { total = t; return S_OK; }
    Z7_COM7F_IMF(SetCompleted(const UInt64 *done)) override
    {
        if (req->stop.stop_requested()) return E_ABORT;
        if (req->progress && done) req->progress({*done, total, current});
        return S_OK;
    }
    Z7_COM7F_IMF(GetUpdateItemInfo(UInt32, Int32 *newData, Int32 *newProps, UInt32 *indexInArchive)) override
    {
        if (newData) *newData = 1;
        if (newProps) *newProps = 1;
        if (indexInArchive) *indexInArchive = static_cast<UInt32>(-1);
        return S_OK;
    }
    Z7_COM7F_IMF(GetProperty(UInt32 index, PROPID propID, PROPVARIANT *value)) override
    {
        PropVariantInit(value);
        const UpdateItem &it = req->items[index];
        auto setTime = [&](std::int64_t t) {
            if (!t) return;
            value->vt = VT_FILETIME;
            value->filetime.dwLowDateTime = static_cast<DWORD>(t);
            value->filetime.dwHighDateTime = static_cast<DWORD>(t >> 32);
        };
        switch (propID) {
        case kpidIsAnti: value->vt = VT_BOOL; value->boolVal = VARIANT_FALSE; break;
        case kpidPath: value->vt = VT_BSTR; value->bstrVal = SysAllocString(it.archivePath.c_str()); break;
        case kpidIsDir: value->vt = VT_BOOL; value->boolVal = it.isDir ? VARIANT_TRUE : VARIANT_FALSE; break;
        case kpidSize: value->vt = VT_UI8; value->uhVal.QuadPart = it.size; break;
        case kpidAttrib: value->vt = VT_UI4; value->ulVal = it.attrib; break;
        case kpidMTime: setTime(it.mtime); break;
        case kpidCTime: setTime(it.ctime); break;
        case kpidATime: setTime(it.atime); break;
        default: break;
        }
        return S_OK;
    }
    Z7_COM7F_IMF(GetStream(UInt32 index, ISequentialInStream **inStream)) override
    {
        *inStream = nullptr;
        if (req->stop.stop_requested()) return E_ABORT;
        const UpdateItem &it = req->items[index];
        current = it.archivePath;
        if (it.isDir) return S_OK;
        HANDLE h = CreateFileW(it.source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            trouble = L"cannot read " + it.source.wstring();
            return E_ABORT;
        }
        auto *s = new SourceStream;
        s->h = h;
        s->expected = it.size;
        s->fullyRead = &fullyRead;
        s->index = index;
        *inStream = s;
        return S_OK;
    }
    Z7_COM7F_IMF(SetOperationResult(Int32)) override { return S_OK; }
    Z7_COM7F_IMF(CryptoGetTextPassword2(Int32 *defined, BSTR *pw)) override
    {
        *defined = req->password.empty() ? 0 : 1;
        *pw = SysAllocString(req->password.c_str());
        return S_OK;
    }
};

} // namespace

bool loadEngine(std::wstring *trouble)
{
    auto &s = state();
    std::call_once(s.once, loadOnce);
    if (!s.createObject) {
        if (trouble) *trouble = s.trouble;
        return false;
    }
    return true;
}

void setDllPath(const fs::path &p) { dllOverride() = p; }

std::vector<std::wstring> engineFormats()
{
    std::vector<std::wstring> out;
    if (!loadEngine(nullptr)) return out;
    for (auto &f : state().formats) out.push_back(f.name);
    return out;
}

OpenOutcome openAndList(const fs::path &archive, const std::wstring &password)
{
    OpenOutcome r;
    Opened o;
    if (!openArchive(archive, password, {}, o)) { r.trouble = o.trouble; return r; }
    UInt32 n = 0;
    o.arc->GetNumberOfItems(&n);
    for (UInt32 i = 0; i < n; ++i) r.entries.push_back(readEntry(o.arc.p, i));
    o.arc->Close();
    r.ok = true;
    r.format = o.format;
    r.volumes = o.volumes;
    return r;
}

ExtractOutcome extractEntries(const ExtractRequest &req)
{
    ExtractOutcome r;
    Opened o;
    if (!openArchive(req.archive, req.password, req.stop, o)) {
        r.trouble = o.trouble;
        r.cancelled = req.stop.stop_requested();
        return r;
    }
    r.volumes = o.volumes;
    UInt32 n = 0;
    o.arc->GetNumberOfItems(&n);
    std::vector<Entry> entries;
    for (UInt32 i = 0; i < n; ++i) entries.push_back(readEntry(o.arc.p, i));
    auto *cb = new ExtractCallback;
    cb->req = &req;
    cb->arc = o.arc.p;
    cb->entries = &entries;
    HRESULT hr = o.arc->Extract(nullptr, static_cast<UInt32>(-1), req.testOnly ? 1 : 0,
                                static_cast<IArchiveExtractCallback *>(cb));
    r.written = cb->written;
    std::wstring trouble = cb->trouble;
    bool asked = cb->askedPassword;
    cb->Release();
    o.arc->Close();
    if (req.stop.stop_requested()) { r.cancelled = true; r.trouble = L"cancelled"; return r; }
    if (!trouble.empty()) { r.trouble = trouble; return r; }
    if (hr != S_OK) {
        r.trouble = asked && req.password.empty() ? L"password required"
                  : hr == E_OUTOFMEMORY        ? L"not enough memory"
                                               : L"extraction failed";
        return r;
    }
    r.ok = true;
    return r;
}

UpdateOutcome writeArchive(const UpdateRequest &req)
{
    UpdateOutcome r;
    std::wstring err;
    if (!loadEngine(&err)) { r.trouble = err; return r; }
    const FormatInfo *f = formatByName(req.format);
    if (!f || !f->canUpdate) { r.trouble = L"format cannot be written: " + req.format; return r; }
    Com<IOutArchive> out;
    if (state().createObject(&f->clsid, &IID_IOutArchive, reinterpret_cast<void **>(out.put())) != S_OK) {
        r.trouble = L"archive engine refused the format";
        return r;
    }
    {
        Com<ISetProperties> sp;
        if (out->QueryInterface(IID_ISetProperties, reinterpret_cast<void **>(sp.put())) == S_OK) {
            std::vector<const wchar_t *> names;
            std::vector<PROPVARIANT> values;
            PROPVARIANT v;
            PropVariantInit(&v);
            v.vt = VT_UI4;
            v.ulVal = static_cast<ULONG>(std::clamp(req.level, 0, 9));
            names.push_back(L"x");
            values.push_back(v);
            if (!req.password.empty() && lower(req.format) == L"zip") {
                PROPVARIANT em;
                PropVariantInit(&em);
                em.vt = VT_BSTR;
                em.bstrVal = SysAllocString(L"AES256");
                names.push_back(L"em");
                values.push_back(em);
            }
            sp->SetProperties(names.data(), values.data(), static_cast<UInt32>(names.size()));
            for (auto &val : values) VariantClear(reinterpret_cast<VARIANT *>(&val));
        }
    }
    auto *os = new OutStream;
    os->base = req.dest;
    os->volumeSize = req.volumeSize;
    auto *cb = new UpdateCallback;
    cb->req = &req;
    cb->fullyRead.assign(req.items.size(), false);
    for (size_t i = 0; i < req.items.size(); ++i)
        if (req.items[i].isDir) cb->fullyRead[i] = true;
    HRESULT hr = out->UpdateItems(static_cast<IOutStream *>(os), static_cast<UInt32>(req.items.size()),
                                  static_cast<IArchiveUpdateCallback *>(cb));
    os->closeAll();
    for (auto &v : os->vols) r.outputs.push_back(v.path);
    bool writeFailed = os->failed;
    os->Release();
    r.fullyRead = cb->fullyRead;
    std::wstring trouble = cb->trouble;
    cb->Release();
    if (hr != S_OK || writeFailed) {
        // Only files this call created with CREATE_NEW are removed here.
        for (auto &p : r.outputs) DeleteFileW(p.c_str());
        r.outputs.clear();
        r.cancelled = req.stop.stop_requested();
        r.trouble = r.cancelled ? L"cancelled" : !trouble.empty() ? trouble
                  : writeFailed ? L"cannot write the archive" : L"compression failed";
        return r;
    }
    r.ok = true;
    return r;
}

} // namespace sexton::archive::detail
