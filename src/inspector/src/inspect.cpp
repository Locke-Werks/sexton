// SPDX-License-Identifier: GPL-3.0-or-later
#include <windows.h>

#include <cmath>
#include <cstring>
#include <format>

#include "../strata/parsers/parsers.hpp"
#include "bounded.h"
#include "strata/bytesource.hpp"

namespace sexton::inspector {

namespace {

struct Magic {
    uint32_t at;
    std::string_view bytes;
    const char* name;
    const char* kind;
};

using namespace std::string_view_literals;
const Magic kMagic[] = {
    {0, "MZ"sv, "pe", "program"},
    {0, "\x7f" "ELF"sv, "elf", "program"},
    {0, "\xcf\xfa\xed\xfe"sv, "mach-o", "program"},
    {0, "PK\x03\x04"sv, "zip", "archive"},
    {0, "PK\x05\x06"sv, "zip", "archive"},
    {0, "7z\xbc\xaf\x27\x1c"sv, "7z", "archive"},
    {0, "Rar!\x1a\x07"sv, "rar", "archive"},
    {0, "\x1f\x8b"sv, "gzip", "archive"},
    {0, "\xfd" "7zXZ\0"sv, "xz", "archive"},
    {0, "\x28\xb5\x2f\xfd"sv, "zstd", "archive"},
    {0, "BZh"sv, "bzip2", "archive"},
    {0, "MSCF"sv, "cab", "archive"},
    {257, "ustar"sv, "tar", "archive"},
    {0, "%PDF-"sv, "pdf", "docs"},
    {0, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1"sv, "ole compound", "docs"},
    {0, "{\\rtf"sv, "rtf", "docs"},
    {0, "%!PS"sv, "postscript", "docs"},
    {0, "\xff\xd8\xff"sv, "jpeg", "image"},
    {0, "\x89PNG\r\n\x1a\n"sv, "png", "image"},
    {0, "GIF8"sv, "gif", "image"},
    {0, "BM"sv, "bmp", "image"},
    {0, "II*\0"sv, "tiff", "image"},
    {0, "MM\0*"sv, "tiff", "image"},
    {0, "\0\0\1\0"sv, "ico", "image"},
    {8, "WEBP"sv, "webp", "image"},
    {4, "ftypheic"sv, "heic", "image"},
    {4, "ftypavif"sv, "avif", "image"},
    {8, "AVI "sv, "avi", "video"},
    {4, "ftyp"sv, "mp4", "video"},
    {0, "\x1a\x45\xdf\xa3"sv, "matroska", "video"},
    {8, "WAVE"sv, "wave", "audio"},
    {0, "fLaC"sv, "flac", "audio"},
    {0, "OggS"sv, "ogg", "audio"},
    {0, "ID3"sv, "mp3", "audio"},
    {0, "SQLite format 3\0"sv, "sqlite", "data"},
    {0, "GGUF"sv, "gguf", "data"},
    {0, "\xef\xbb\xbf"sv, "utf-8 text", "docs"},
    {0, "\xff\xfe"sv, "utf-16 text", "docs"},
    {0, "#!"sv, "script", "code"},
    {0, "<?xml"sv, "xml", "code"},
};

const char* kindForFormat(const std::string& fmt, const strata::Analysis& a) {
    if (fmt == "pe") return "program";
    if (fmt == "zip") {
        auto it = a.tags.find("zip.family");
        std::string f = it == a.tags.end() ? "" : it->second;
        if (f == "docx" || f == "xlsx" || f == "pptx" || f == "odf" || f == "epub") return "docs";
        if (f == "apk" || f == "jar" || f == "vsix") return "program";
        return "archive";
    }
    if (fmt == "pdf") return "docs";
    if (fmt == "jpeg" || fmt == "png" || fmt == "tiff") return "image";
    return "data";
}

// Unknown file: a signature layer, then equal slices each carrying the
// entropy of a sample from its start, so the upright core still shows where
// the file changes character (text, compressed, padding).
void fallbackLayout(const strata::ByteSource& src, Report& r) {
    const uint64_t size = src.size();
    auto root = std::make_unique<strata::Node>();
    root->kind = "file";
    root->name = r.signature;
    root->range = {0, size};
    uint64_t sigLen = 0;
    for (const auto& m : kMagic)
        if (r.signature == m.name) sigLen = m.at + m.bytes.size();
    uint64_t start = std::min(sigLen, size);
    if (sigLen) {
        auto& s = root->addChild("header", "signature", {0, start}, start);
        s.field("matched", r.signature);
    }
    const unsigned slices = size - start >= 32 * 4096 ? 32 : static_cast<unsigned>(std::max<uint64_t>(1, (size - start) / 4096));
    const uint64_t step = (size - start) / slices;
    double sum = 0;
    unsigned counted = 0;
    for (unsigned i = 0; i < slices && step; ++i) {
        uint64_t off = start + i * step;
        uint64_t len = i + 1 == slices ? size - off : step;
        auto sample = src.view(off, std::min<uint64_t>(len, 64 * 1024));
        if (sample.empty() && len) break;  // read failed: stop rather than invent
        double e = shannonEntropy(sample);
        sum += e;
        ++counted;
        auto& n = root->addChild("data", std::format("bytes {:x}", off), {off, len});
        n.field("entropy", e, std::format("{:.2f} bits per byte", e));
        n.label = e > 7.5 ? "compressed or encrypted" : e < 1.0 ? "padding" : e < 5.0 ? "text-like" : "binary";
    }
    r.entropy = counted ? sum / counted : 0;
    r.analysis.root = std::move(root);
    r.analysis.format = "unknown";
    r.analysis.formatDetail = r.signature == "unknown" ? "no known signature" : r.signature;
}

std::shared_ptr<Report> analyse(const strata::ByteSource& src, std::shared_ptr<Report> r) {
    auto head = src.view(0, 256);
    r->head.assign(head.begin(), head.end());
    auto [sig, kind] = sniff(r->head);
    r->signature = sig;
    r->kindKey = kind;
    r->analysis.fileSize = src.size();

    static const strata::ParserList parsers = strata::makeDocumentParsers();
    const strata::ContainerParser* best = nullptr;
    int bestScore = 0;
    for (const auto& p : parsers) {
        int s = p->probe(src);
        if (s > bestScore) {
            bestScore = s;
            best = p.get();
        }
    }
    if (best && bestScore >= 50) {
        r->analysis.format = std::string(best->id());
        try {
            best->parse(src, r->analysis, {});
        } catch (const std::exception& e) {
            // Parsers must not throw; if one does (bad_alloc on a hostile
            // size), keep what was built and say so.
            r->analysis.addDiagnostic({"parser-threw", strata::Severity::Error, "parser stopped early", e.what(), {}, {}, -1});
        }
        if (!r->analysis.root) fallbackLayout(src, *r);
        else {
            r->parsed = true;
            r->kindKey = kindForFormat(r->analysis.format, r->analysis);
        }
    } else {
        fallbackLayout(src, *r);
    }
    auto& t = r->analysis.tags;
    if (t.count("preview.offset")) {
        r->preview = strata::ByteRange{std::stoull(t["preview.offset"]), std::stoull(t["preview.size"])};
        r->previewFormat = t["preview.format"];
    }
    return r;
}

}  // namespace

std::pair<std::string, std::string> sniff(std::span<const uint8_t> head) {
    for (const auto& m : kMagic) {
        if (head.size() >= m.at + m.bytes.size() && std::memcmp(head.data() + m.at, m.bytes.data(), m.bytes.size()) == 0)
            return {m.name, m.kind};
    }
    // MPEG-TS: sync byte every 188.
    if (head.size() >= 189 && head[0] == 0x47 && head[188] == 0x47) return {"mpeg-ts", "video"};
    bool text = !head.empty();
    for (auto c : head)
        if (c < 0x09 || (c > 0x0d && c < 0x20 && c != 0x1b)) {
            text = false;
            break;
        }
    if (text) return {"text", "docs"};
    return {"unknown", "data"};
}

double shannonEntropy(std::span<const uint8_t> b) {
    if (b.empty()) return 0;
    size_t counts[256] = {};
    for (auto c : b) ++counts[c];
    double e = 0;
    for (auto n : counts) {
        if (!n) continue;
        double p = static_cast<double>(n) / static_cast<double>(b.size());
        e -= p * std::log2(p);
    }
    return e;
}

std::shared_ptr<Report> inspectBytes(std::span<const uint8_t> bytes) {
    auto src = strata::ByteSource::fromMemory(bytes);
    auto r = std::make_shared<Report>();
    r->disk.size = bytes.size();
    return analyse(*src, r);
}

Result<std::shared_ptr<Report>> inspect(const std::wstring& path, const InspectOptions& opt, CancelToken cancel) {
    const DWORD started = GetTickCount();
    auto remaining = [&]() -> uint32_t {
        DWORD used = GetTickCount() - started;
        return used >= opt.timeoutMs ? 1u : opt.timeoutMs - used;
    };
    auto r = std::make_shared<Report>();
    r->path = path;

    auto facts = diskFacts(path, std::min(remaining(), opt.reader.timeoutMs), opt.collectDiskFacts);
    if (!facts) return std::unexpected(facts.error());
    r->disk = std::move(*facts);
    if (r->disk.attributes & FILE_ATTRIBUTE_DIRECTORY) return std::unexpected(Error{0, "a folder, not a file"});
    if (r->disk.cloud) {
        // Online-only: reading any byte would download it.
        r->metadataOnly = true;
        r->signature = "cloud";
        r->kindKey = "data";
        return r;
    }
    if (cancel.cancelled()) return std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true});

    ReaderOptions ro = opt.reader;
    ro.timeoutMs = std::min(ro.timeoutMs, remaining());
    auto reader = FileReader::open(path, ro, cancel, opt.faults);
    if (!reader) return std::unexpected(reader.error());
    auto src = (*reader)->byteSource();
    analyse(*src, r);
    if (auto f = (*reader)->failure()) {
        r->readError = *f;
        r->analysis.addDiagnostic({"read-failed", strata::Severity::Error, "the file stopped answering",
                                   f->message + "; the structure shown is what was read before that", {}, {}, -1});
    }
    return r;
}

}  // namespace sexton::inspector
