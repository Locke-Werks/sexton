// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sexton::files {

// Writes a .zip from files and folders on disk, each file streamed through
// deflate (Qt's own zlib) so size is not bounded by memory. Names are UTF-8
// (general purpose bit 11), and Zip64 records are written where a size,
// offset or entry count needs them, so archives over 4 GB open anywhere.
//
// Why not the shell's zip folder: IFileOperation refuses a .zip as a
// destination (ERROR_DIRECTORY), and the drop target that "Send to
// Compressed folder" uses runs asynchronously behind its own progress
// window. Reading archives still goes through the shell's zip folder.
//
// Operation thread only; not copyable.
class ZipWriter {
public:
    // Bytes read from sources so far, for progress. Return false to stop.
    using Progress = std::function<bool(qint64 bytes)>;

    explicit ZipWriter(QString path);
    ~ZipWriter();
    ZipWriter(const ZipWriter&) = delete;
    ZipWriter& operator=(const ZipWriter&) = delete;

    // Creates the file; fails if it exists.
    HRESULT open();
    // A file or a whole folder (recursively, links to folders not
    // followed), stored under `name` ("album", "album/inner/two.txt").
    // A file that cannot be read is left out and listed in failures(); the
    // call itself fails only when the archive cannot be written or on
    // cancel (E_ABORT).
    HRESULT add(const QString& source, const QString& name, const std::atomic_bool& cancel, const Progress& progress);
    struct Failure {
        QString path;
        HRESULT hr;
    };
    [[nodiscard]] const std::vector<Failure>& failures() const { return failures_; }
    // The central directory. Until this succeeds the file is not an archive.
    HRESULT finish();
    // Closes and deletes the file: after a failure or a cancel.
    void discard();

    // For the tests.
    static std::uint32_t Crc32(const void* data, std::size_t size, std::uint32_t crc = 0);

private:
    struct Entry {
        std::string name;  // UTF-8, '/' separated, folders end in '/'
        std::uint32_t crc = 0;
        std::uint64_t compressed = 0;
        std::uint64_t size = 0;
        std::uint64_t offset = 0;
        std::uint16_t method = 0;
        std::uint16_t time = 0;
        std::uint16_t date = 0;
        std::uint32_t attributes = 0;  // DOS
        bool zip64 = false;
    };

    HRESULT addFolder(const QString& name, const FILETIME& modified, DWORD attributes);
    HRESULT addFile(const QString& source, const QString& name, const WIN32_FILE_ATTRIBUTE_DATA& info,
                    const std::atomic_bool& cancel, const Progress& progress);
    HRESULT writeLocalHeader(const Entry& e);
    HRESULT write(const void* data, std::size_t size);
    HRESULT seek(std::uint64_t at);

    QString path_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::uint64_t at_ = 0;
    qint64 read_total_ = 0;
    std::vector<Entry> entries_;
    std::vector<Failure> failures_;
};

}  // namespace sexton::files
