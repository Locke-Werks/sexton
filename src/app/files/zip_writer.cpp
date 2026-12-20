// SPDX-License-Identifier: GPL-3.0-or-later
#include "zip_writer.h"

#include "com_util.h"

#include <zlib.h>

#include <algorithm>
#include <memory>

namespace sexton::files {

namespace {

constexpr std::uint32_t kLocalHeader = 0x04034b50;
constexpr std::uint32_t kCentralHeader = 0x02014b50;
constexpr std::uint32_t kEnd = 0x06054b50;
constexpr std::uint32_t kEnd64 = 0x06064b50;
constexpr std::uint32_t kEnd64Locator = 0x07064b50;
constexpr std::uint16_t kUtf8Names = 0x0800;
constexpr std::uint16_t kStored = 0;
constexpr std::uint16_t kDeflated = 8;
constexpr std::uint16_t kVersion = 20;
constexpr std::uint16_t kVersionZip64 = 45;
constexpr std::uint32_t kMax32 = 0xFFFFFFFFu;
// A file this large may deflate to more than 4 GB (deflate can grow data a
// little), so its local header carries the Zip64 fields from the start.
constexpr std::uint64_t kZip64Threshold = 0xF0000000u;
constexpr std::size_t kChunk = 256 * 1024;

class Bytes {
public:
    void u16(std::uint16_t v)
    {
        b_.push_back(static_cast<unsigned char>(v));
        b_.push_back(static_cast<unsigned char>(v >> 8));
    }
    void u32(std::uint32_t v)
    {
        u16(static_cast<std::uint16_t>(v));
        u16(static_cast<std::uint16_t>(v >> 16));
    }
    void u64(std::uint64_t v)
    {
        u32(static_cast<std::uint32_t>(v));
        u32(static_cast<std::uint32_t>(v >> 32));
    }
    void raw(const std::string& s) { b_.insert(b_.end(), s.begin(), s.end()); }
    void append(const Bytes& o) { b_.insert(b_.end(), o.b_.begin(), o.b_.end()); }
    [[nodiscard]] const unsigned char* data() const { return b_.data(); }
    [[nodiscard]] std::size_t size() const { return b_.size(); }

private:
    std::vector<unsigned char> b_;
};

void DosTime(const FILETIME& ft, std::uint16_t& time, std::uint16_t& date)
{
    FILETIME local{};
    WORD d = 0x21;  // 1980-01-01, the earliest a zip can say
    WORD t = 0;
    if (FileTimeToLocalFileTime(&ft, &local)) {
        FileTimeToDosDateTime(&local, &d, &t);
    }
    time = t;
    date = d;
}

std::string Utf8(const QString& s)
{
    return s.toUtf8().toStdString();
}

class Deflater {
public:
    Deflater() { ok_ = deflateInit2(&zs_, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK; }
    ~Deflater()
    {
        if (ok_) {
            deflateEnd(&zs_);
        }
    }
    Deflater(const Deflater&) = delete;
    Deflater& operator=(const Deflater&) = delete;
    [[nodiscard]] bool ok() const { return ok_; }
    z_stream* get() { return &zs_; }

private:
    z_stream zs_{};
    bool ok_ = false;
};

}  // namespace

std::uint32_t ZipWriter::Crc32(const void* data, std::size_t size, std::uint32_t crc)
{
    return static_cast<std::uint32_t>(
        crc32(crc, static_cast<const Bytef*>(data), static_cast<uInt>(size)));
}

ZipWriter::ZipWriter(QString path) : path_(std::move(path)) {}

ZipWriter::~ZipWriter()
{
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
    }
}

HRESULT ZipWriter::open()
{
    const std::wstring w = path_.toStdWString();
    file_ = CreateFileW(w.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    return file_ == INVALID_HANDLE_VALUE ? HRESULT_FROM_WIN32(GetLastError()) : S_OK;
}

void ZipWriter::discard()
{
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    const std::wstring w = path_.toStdWString();
    DeleteFileW(w.c_str());
}

HRESULT ZipWriter::write(const void* data, std::size_t size)
{
    const auto* p = static_cast<const unsigned char*>(data);
    while (size > 0) {
        const DWORD n = static_cast<DWORD>(std::min<std::size_t>(size, 1u << 30));
        DWORD written = 0;
        if (!WriteFile(file_, p, n, &written, nullptr) || written != n) {
            return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);
        }
        p += n;
        size -= n;
        at_ += n;
    }
    return S_OK;
}

HRESULT ZipWriter::seek(std::uint64_t at)
{
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(at);
    return SetFilePointerEx(file_, li, nullptr, FILE_BEGIN) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

HRESULT ZipWriter::writeLocalHeader(const Entry& e)
{
    Bytes b;
    b.u32(kLocalHeader);
    b.u16(e.zip64 ? kVersionZip64 : kVersion);
    b.u16(kUtf8Names);
    b.u16(e.method);
    b.u16(e.time);
    b.u16(e.date);
    b.u32(e.crc);
    b.u32(e.zip64 ? kMax32 : static_cast<std::uint32_t>(e.compressed));
    b.u32(e.zip64 ? kMax32 : static_cast<std::uint32_t>(e.size));
    b.u16(static_cast<std::uint16_t>(e.name.size()));
    b.u16(e.zip64 ? 20 : 0);
    b.raw(e.name);
    if (e.zip64) {
        b.u16(0x0001);
        b.u16(16);
        b.u64(e.size);
        b.u64(e.compressed);
    }
    return write(b.data(), b.size());
}

HRESULT ZipWriter::addFolder(const QString& name, const FILETIME& modified, DWORD attributes)
{
    Entry e;
    e.name = Utf8(name) + '/';
    e.method = kStored;
    e.offset = at_;
    e.attributes = attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY);
    DosTime(modified, e.time, e.date);
    const HRESULT hr = writeLocalHeader(e);
    if (SUCCEEDED(hr)) {
        entries_.push_back(std::move(e));
    }
    return hr;
}

HRESULT ZipWriter::addFile(const QString& source, const QString& name, const WIN32_FILE_ATTRIBUTE_DATA& info,
                           const std::atomic_bool& cancel, const Progress& progress)
{
    const std::wstring w = source.toStdWString();
    HANDLE in = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) {
        failures_.push_back({source, HRESULT_FROM_WIN32(GetLastError())});
        return S_OK;
    }
    Entry e;
    e.name = Utf8(name);
    e.method = kDeflated;
    e.offset = at_;
    e.attributes = info.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE);
    e.zip64 = ((static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow) >= kZip64Threshold;
    DosTime(info.ftLastWriteTime, e.time, e.date);
    HRESULT hr = writeLocalHeader(e);

    Deflater deflater;
    if (SUCCEEDED(hr) && !deflater.ok()) {
        hr = E_OUTOFMEMORY;
    }
    std::vector<unsigned char> input(kChunk);
    std::vector<unsigned char> output(kChunk);
    z_stream* zs = deflater.get();
    bool done = false;
    while (SUCCEEDED(hr) && !done) {
        if (cancel.load()) {
            hr = E_ABORT;
            break;
        }
        DWORD got = 0;
        if (!ReadFile(in, input.data(), static_cast<DWORD>(input.size()), &got, nullptr)) {
            // Unreadable partway (a lock range, a device gone): the entry is
            // cut off where it started and the archive carries on without it.
            failures_.push_back({source, HRESULT_FROM_WIN32(GetLastError())});
            CloseHandle(in);
            read_total_ -= static_cast<qint64>(e.size);
            hr = seek(e.offset);
            if (SUCCEEDED(hr) && !SetEndOfFile(file_)) {
                hr = HRESULT_FROM_WIN32(GetLastError());
            }
            at_ = e.offset;
            return hr;
        }
        e.crc = Crc32(input.data(), got, e.crc);
        e.size += got;
        read_total_ += got;
        const int flush = got == 0 ? Z_FINISH : Z_NO_FLUSH;
        zs->next_in = input.data();
        zs->avail_in = got;
        int z = Z_OK;
        do {
            zs->next_out = output.data();
            zs->avail_out = static_cast<uInt>(output.size());
            z = deflate(zs, flush);
            if (z == Z_STREAM_ERROR) {
                hr = E_FAIL;
                break;
            }
            const std::size_t produced = output.size() - zs->avail_out;
            e.compressed += produced;
            hr = write(output.data(), produced);
        } while (SUCCEEDED(hr) && zs->avail_out == 0);
        done = z == Z_STREAM_END;
        if (SUCCEEDED(hr) && progress && !progress(read_total_)) {
            hr = E_ABORT;
        }
    }
    CloseHandle(in);
    if (FAILED(hr)) {
        return hr;
    }
    if (!e.zip64 && (e.size >= kMax32 || e.compressed >= kMax32)) {
        return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);  // grew past the threshold while being read
    }
    // Back to the header for what is only known now.
    const std::uint64_t end = at_;
    Bytes fix;
    fix.u32(e.crc);
    fix.u32(e.zip64 ? kMax32 : static_cast<std::uint32_t>(e.compressed));
    fix.u32(e.zip64 ? kMax32 : static_cast<std::uint32_t>(e.size));
    hr = seek(e.offset + 14);
    if (SUCCEEDED(hr)) {
        hr = write(fix.data(), fix.size());
    }
    if (SUCCEEDED(hr) && e.zip64) {
        Bytes sizes;
        sizes.u64(e.size);
        sizes.u64(e.compressed);
        hr = seek(e.offset + 30 + e.name.size() + 4);
        if (SUCCEEDED(hr)) {
            hr = write(sizes.data(), sizes.size());
        }
    }
    at_ = end;
    if (SUCCEEDED(hr)) {
        hr = seek(end);
    }
    if (SUCCEEDED(hr)) {
        entries_.push_back(std::move(e));
    }
    return hr;
}

HRESULT ZipWriter::add(const QString& source, const QString& name, const std::atomic_bool& cancel,
                       const Progress& progress)
{
    const std::wstring w = source.toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &info)) {
        failures_.push_back({source, HRESULT_FROM_WIN32(GetLastError())});
        return S_OK;
    }
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return addFile(source, name, info, cancel, progress);
    }
    HRESULT hr = addFolder(name, info.ftLastWriteTime, info.dwFileAttributes);
    struct Dir {
        QString path;
        QString name;
    };
    std::vector<Dir> pending{{source, name}};
    while (SUCCEEDED(hr) && !pending.empty()) {
        const Dir dir = std::move(pending.back());
        pending.pop_back();
        const std::wstring pattern = JoinPath(dir.path, QStringLiteral("*")).toStdWString();
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                       FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE) {
            failures_.push_back({dir.path, HRESULT_FROM_WIN32(GetLastError())});
            continue;
        }
        do {
            if (cancel.load()) {
                hr = E_ABORT;
                break;
            }
            if (fd.cFileName[0] == L'.'
                && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
                continue;
            }
            const QString leaf = QString::fromWCharArray(fd.cFileName);
            const QString child = JoinPath(dir.path, leaf);
            const QString child_name = dir.name + u'/' + leaf;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                // A junction or directory link would pull in whatever it
                // points at, possibly the archive's own folder.
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    continue;
                }
                hr = addFolder(child_name, fd.ftLastWriteTime, fd.dwFileAttributes);
                pending.push_back({child, child_name});
            } else {
                WIN32_FILE_ATTRIBUTE_DATA child_info{};
                child_info.dwFileAttributes = fd.dwFileAttributes;
                child_info.ftLastWriteTime = fd.ftLastWriteTime;
                child_info.nFileSizeHigh = fd.nFileSizeHigh;
                child_info.nFileSizeLow = fd.nFileSizeLow;
                hr = addFile(child, child_name, child_info, cancel, progress);
            }
        } while (SUCCEEDED(hr) && FindNextFileW(find, &fd));
        FindClose(find);
    }
    return hr;
}

HRESULT ZipWriter::finish()
{
    const std::uint64_t cd_start = at_;
    for (const Entry& e : entries_) {
        const bool big_sizes = e.size >= kMax32 || e.compressed >= kMax32;
        const bool big_offset = e.offset >= kMax32;
        Bytes extra;
        if (big_sizes || big_offset) {
            Bytes fields;
            if (big_sizes) {
                fields.u64(e.size);
                fields.u64(e.compressed);
            }
            if (big_offset) {
                fields.u64(e.offset);
            }
            extra.u16(0x0001);
            extra.u16(static_cast<std::uint16_t>(fields.size()));
            extra.append(fields);
        }
        const bool zip64 = big_sizes || big_offset || e.zip64;
        Bytes b;
        b.u32(kCentralHeader);
        b.u16(kVersionZip64);  // made by: spec version 4.5, MS-DOS attributes
        b.u16(zip64 ? kVersionZip64 : kVersion);
        b.u16(kUtf8Names);
        b.u16(e.method);
        b.u16(e.time);
        b.u16(e.date);
        b.u32(e.crc);
        b.u32(big_sizes ? kMax32 : static_cast<std::uint32_t>(e.compressed));
        b.u32(big_sizes ? kMax32 : static_cast<std::uint32_t>(e.size));
        b.u16(static_cast<std::uint16_t>(e.name.size()));
        b.u16(static_cast<std::uint16_t>(extra.size()));
        b.u16(0);  // comment
        b.u16(0);  // disk
        b.u16(0);  // internal attributes
        b.u32(e.attributes);
        b.u32(big_offset ? kMax32 : static_cast<std::uint32_t>(e.offset));
        b.raw(e.name);
        HRESULT hr = write(b.data(), b.size());
        if (SUCCEEDED(hr) && extra.size() > 0) {
            hr = write(extra.data(), extra.size());
        }
        if (FAILED(hr)) {
            return hr;
        }
    }
    const std::uint64_t cd_size = at_ - cd_start;
    const std::uint64_t count = entries_.size();
    const bool zip64 = count >= 0xFFFF || cd_size >= kMax32 || cd_start >= kMax32;
    Bytes end;
    if (zip64) {
        const std::uint64_t end64_at = at_;
        end.u32(kEnd64);
        end.u64(44);
        end.u16(kVersionZip64);
        end.u16(kVersionZip64);
        end.u32(0);
        end.u32(0);
        end.u64(count);
        end.u64(count);
        end.u64(cd_size);
        end.u64(cd_start);
        end.u32(kEnd64Locator);
        end.u32(0);
        end.u64(end64_at);
        end.u32(1);
    }
    end.u32(kEnd);
    end.u16(0);
    end.u16(0);
    end.u16(zip64 ? 0xFFFF : static_cast<std::uint16_t>(count));
    end.u16(zip64 ? 0xFFFF : static_cast<std::uint16_t>(count));
    end.u32(zip64 ? kMax32 : static_cast<std::uint32_t>(cd_size));
    end.u32(zip64 ? kMax32 : static_cast<std::uint32_t>(cd_start));
    end.u16(0);
    HRESULT hr = write(end.data(), end.size());
    if (SUCCEEDED(hr) && !FlushFileBuffers(file_)) {
        hr = HRESULT_FROM_WIN32(GetLastError());
    }
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
    return hr;
}

}  // namespace sexton::files
