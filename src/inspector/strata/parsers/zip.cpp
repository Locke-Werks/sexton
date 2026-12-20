// SPDX-License-Identifier: GPL-3.0-or-later
// ZIP and its family (OOXML, ODF, JAR, APK, EPUB, NuGet, VSIX). The central
// directory is authoritative, so the walk starts from the end record and
// visits each entry's local header from there.
#include <algorithm>
#include <format>

#include "parsers.hpp"

namespace strata {
namespace {

constexpr unsigned kMaxEntries = 20000;

const char* methodName(uint16_t m) {
    switch (m) {
        case 0: return "stored";
        case 8: return "deflate";
        case 9: return "deflate64";
        case 12: return "bzip2";
        case 14: return "lzma";
        case 93: return "zstd";
        case 99: return "aes";
        default: return "other";
    }
}

class ZipParser final : public ContainerParser {
public:
    std::string_view id() const override { return "zip"; }

    int probe(const ByteSource& src) const override {
        if (matchAt(src, 0, "PK\x03\x04")) return 90;
        if (matchAt(src, 0, "PK\x05\x06")) return 80;  // empty archive
        return 0;
    }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        const uint64_t size = src.size();
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "zip";
        root.range = {0, size};

        // End record sits within the last 64 KiB + 22 bytes (max comment).
        uint64_t scanFrom = size > 65557 ? size - 65557 : 0;
        auto tail = src.view(scanFrom, size - scanFrom);
        int64_t eocd = -1;
        for (size_t i = tail.size() >= 22 ? tail.size() - 22 + 1 : 0; i-- > 0;) {
            if (tail[i] == 'P' && tail[i + 1] == 'K' && tail[i + 2] == 5 && tail[i + 3] == 6) {
                eocd = static_cast<int64_t>(scanFrom + i);
                break;
            }
        }
        if (eocd < 0) {
            a.addDiagnostic({"zip-no-end-record", Severity::Error, "no end of central directory",
                             "the archive is truncated or not a zip; entries cannot be listed", {}, {}, -1},
                            &root);
            a.formatDetail = "zip (damaged)";
            return;
        }
        Reader e(src, static_cast<uint64_t>(eocd) + 4, size);
        e.skip(6);
        uint64_t entries = e.u16le();
        uint64_t cdSize = e.u32le(), cdOff = e.u32le();
        uint16_t commentLen = e.u16le();
        bool zip64 = false;
        if ((entries == 0xffff || cdOff == 0xffffffff) && eocd >= 20 && matchAt(src, eocd - 20, "PK\x06\x07")) {
            Reader l(src, static_cast<uint64_t>(eocd) - 20 + 8, static_cast<uint64_t>(eocd));
            uint64_t e64 = l.u64le();
            if (matchAt(src, e64, "PK\x06\x06")) {
                Reader z(src, e64 + 32, e64 + 56);
                entries = z.u64le();
                cdSize = z.u64le();
                cdOff = z.u64le();
                zip64 = true;
                root.addChild("record", "zip64 end record", {e64, static_cast<uint64_t>(eocd) - e64});
            }
        }

        std::vector<std::string> names;
        Reader cd(src, cdOff, std::min(size, cdOff + cdSize));
        unsigned shown = 0;
        uint64_t firstLocal = UINT64_MAX;
        for (uint64_t i = 0; i < entries && cd.ok(); ++i) {
            if (cd.u32le() != 0x02014b50) break;
            cd.skip(4);
            uint16_t flags = cd.u16le(), method = cd.u16le();
            cd.skip(4);
            uint32_t crc = cd.u32le();
            uint64_t csize = cd.u32le(), usize = cd.u32le();
            uint16_t nl = cd.u16le(), xl = cd.u16le(), cl = cd.u16le();
            cd.skip(8);
            uint64_t local = cd.u32le();
            std::string name = cd.str(nl);
            uint64_t xEnd = cd.pos() + xl;
            while (cd.ok() && cd.pos() + 4 <= xEnd) {
                uint16_t tag = cd.u16le(), len = cd.u16le();
                uint64_t next = cd.pos() + len;
                if (tag == 1) {
                    if (usize == 0xffffffff) usize = cd.u64le();
                    if (csize == 0xffffffff) csize = cd.u64le();
                    if (local == 0xffffffff) local = cd.u64le();
                }
                cd.seek(next);
            }
            cd.seek(xEnd + cl);
            if (names.size() < 64) names.push_back(name);
            else if (name == "[Content_Types].xml" || name == "mimetype" || name == "META-INF/MANIFEST.MF" ||
                     name == "AndroidManifest.xml")
                names.push_back(name);
            firstLocal = std::min(firstLocal, local);
            if (shown >= kMaxEntries) continue;
            ++shown;
            Reader lh(src, local, size);
            uint64_t span = 0;
            if (lh.u32le() == 0x04034b50) {
                lh.skip(22);
                uint16_t lnl = lh.u16le(), lxl = lh.u16le();
                span = 30ull + lnl + lxl + csize;
            }
            Node& n = root.addChild("entry", name.empty() ? "(unnamed)" : name,
                                    {local, std::min(span, local < size ? size - local : 0)}, span ? span - csize : 0);
            n.field("method", uint64_t{method}, methodName(method));
            n.field("compressed", csize);
            n.field("size", usize);
            n.field("crc32", uint64_t{crc}, std::format("{:08x}", crc));
            if (flags & 1) n.field("encrypted", true);
            if (!span) n.truncated = true;
        }
        if (entries > shown)
            root.field("entries not listed", entries - shown, std::format("{} (list stops at {})", entries - shown, kMaxEntries));
        root.field("entries", entries);
        if (firstLocal > 0 && firstLocal != UINT64_MAX && firstLocal < size)
            root.children.insert(root.children.begin(), [&] {
                auto n = std::make_unique<Node>();
                n->kind = "data";
                n->name = "prefix";
                n->range = {0, firstLocal};
                n->parent = &root;
                return n;
            }());
        if (cdOff < size) {
            Node& c = root.addChild("table", "central directory", {cdOff, std::min(cdSize, size - cdOff)});
            c.field("entries", entries);
        }
        Node& end = root.addChild("record", "end of central directory", {static_cast<uint64_t>(eocd), 22ull + commentLen}, 22);
        end.field("comment length", uint64_t{commentLen});
        std::sort(root.children.begin(), root.children.end(),
                  [](const auto& x, const auto& y) { return x->range.offset < y->range.offset; });

        auto has = [&](std::string_view n) { return std::find(names.begin(), names.end(), n) != names.end(); };
        auto prefixed = [&](std::string_view p) {
            return std::any_of(names.begin(), names.end(), [&](const std::string& s) { return s.starts_with(p); });
        };
        std::string family = "zip";
        if (has("[Content_Types].xml")) {
            if (prefixed("word/")) family = "docx";
            else if (prefixed("xl/")) family = "xlsx";
            else if (prefixed("ppt/")) family = "pptx";
            else if (prefixed("extension.vsixmanifest")) family = "vsix";
            else family = "opc";
        } else if (has("AndroidManifest.xml")) family = "apk";
        else if (has("mimetype")) {
            family = matchAt(src, 38, "application/epub+zip") ? "epub" : "odf";
        } else if (has("META-INF/MANIFEST.MF")) family = "jar";
        a.tags["zip.family"] = family;
        a.formatDetail = family + (zip64 ? " (zip64)" : "");
    }
};

}  // namespace

std::unique_ptr<ContainerParser> makeZipParser() { return std::make_unique<ZipParser>(); }

}  // namespace strata
