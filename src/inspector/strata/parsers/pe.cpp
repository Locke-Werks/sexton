// SPDX-License-Identifier: GPL-3.0-or-later
// Portable Executable: DOS header, PE headers, sections, signature, overlay.
// The largest RT_ICON resource is reported as the preview.
#include <algorithm>
#include <format>

#include "parsers.hpp"

namespace strata {
namespace {

struct Section {
    std::string name;
    uint32_t vsize, va, rawSize, rawPtr, chars;
};

const char* machineName(uint16_t m) {
    switch (m) {
        case 0x14c: return "x86";
        case 0x8664: return "x64";
        case 0xaa64: return "arm64";
        case 0x1c4: return "arm";
        case 0xa641: return "arm64ec";
        default: return "other";
    }
}

const char* subsystemName(uint16_t s) {
    switch (s) {
        case 1: return "native";
        case 2: return "windows gui";
        case 3: return "windows console";
        case 10: return "efi application";
        default: return "other";
    }
}

const char* dirName(unsigned i) {
    static const char* names[] = {"export", "import", "resource", "exception", "certificate", "base relocation",
                                  "debug", "architecture", "global ptr", "tls", "load config", "bound import",
                                  "iat", "delay import", "clr runtime", "reserved"};
    return i < 16 ? names[i] : "?";
}

class PeParser final : public ContainerParser {
public:
    std::string_view id() const override { return "pe"; }

    int probe(const ByteSource& src) const override {
        if (!matchAt(src, 0, "MZ")) return 0;
        Reader r(src, 0x3c, 0x40);
        uint32_t lfanew = r.u32le();
        if (!r.ok() || lfanew > 0x10000000) return 10;
        return matchAt(src, lfanew, std::string_view("PE\0\0", 4)) ? 95 : 10;
    }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        const uint64_t size = src.size();
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "pe";
        root.range = {0, size};

        Node& dos = root.addChild("header", "dos header", {0, std::min<uint64_t>(64, size)}, 64);
        Reader r(src, 0x3c, 0x40);
        uint32_t lfanew = r.u32le();
        dos.field("e_lfanew", uint64_t{lfanew}, hexU64(lfanew), ByteRange{0x3c, 4});
        if (lfanew > 64 && lfanew < size) root.addChild("stub", "dos stub", {64, lfanew - 64});
        if (!matchAt(src, lfanew, std::string_view("PE\0\0", 4))) {
            a.formatDetail = "MS-DOS executable";
            return;
        }

        uint64_t coff = lfanew + 4;
        Reader c(src, coff, coff + 20);
        uint16_t machine = c.u16le(), nsec = c.u16le();
        uint32_t stamp = c.u32le();
        c.skip(8);
        uint16_t optSize = c.u16le(), chars = c.u16le();
        uint64_t opt = coff + 20;
        uint64_t secTable = opt + optSize;
        uint64_t hdrEnd = secTable + uint64_t{nsec} * 40;
        Node& pe = root.addChild("header", "pe headers", {lfanew, std::min(hdrEnd, size) - lfanew}, 4);
        Node& ch = pe.addChild("header", "coff header", {coff, 20}, 20);
        ch.field("machine", uint64_t{machine}, std::format("{} ({:#x})", machineName(machine), machine), ByteRange{coff, 2});
        ch.field("sections", uint64_t{nsec}, {}, ByteRange{coff + 2, 2});
        ch.field("timestamp", uint64_t{stamp}, hexU64(stamp), ByteRange{coff + 4, 4});
        ch.field("characteristics", uint64_t{chars}, std::format("{:#06x}{}", chars, (chars & 0x2000) ? " dll" : ""),
                 ByteRange{coff + 18, 2});

        Reader o(src, opt, opt + optSize);
        uint16_t magic = o.u16le();
        bool plus = magic == 0x20b;
        Node& oh = pe.addChild("header", "optional header", {opt, optSize}, optSize);
        oh.field("magic", uint64_t{magic}, plus ? "pe32+" : (magic == 0x10b ? "pe32" : hexU64(magic)), ByteRange{opt, 2});
        Reader e(src, opt + 16, opt + 20);
        uint32_t entry = e.u32le();
        oh.field("entry point", uint64_t{entry}, hexU64(entry), ByteRange{opt + 16, 4});
        Reader ib(src, opt + (plus ? 24 : 28), opt + 32);
        uint64_t imageBase = plus ? ib.u64le() : ib.u32le();
        oh.field("image base", imageBase, hexU64(imageBase), ByteRange{opt + (plus ? 24u : 28u), plus ? 8u : 4u});
        Reader ss(src, opt + 68, opt + 70);
        uint16_t subsystem = ss.u16le();
        oh.field("subsystem", uint64_t{subsystem}, subsystemName(subsystem), ByteRange{opt + 68, 2});
        uint64_t nrvaAt = opt + (plus ? 108 : 92);
        Reader nr(src, nrvaAt, nrvaAt + 4);
        uint32_t ndirs = std::min<uint32_t>(nr.u32le(), 16);
        struct Dir { uint32_t rva, size; };
        std::vector<Dir> dirs(16, Dir{0, 0});
        Reader dr(src, nrvaAt + 4, opt + optSize);
        for (uint32_t i = 0; i < ndirs; ++i) {
            dirs[i].rva = dr.u32le();
            dirs[i].size = dr.u32le();
            if (!dr.ok()) break;
            if (dirs[i].size)
                oh.field(std::string("dir: ") + dirName(i), uint64_t{dirs[i].size},
                         std::format("rva {:#x}, {} bytes", dirs[i].rva, dirs[i].size), ByteRange{nrvaAt + 4 + i * 8ull, 8});
        }

        std::vector<Section> secs;
        Reader sr(src, secTable, hdrEnd);
        Node& st = pe.addChild("table", "section table", {secTable, uint64_t{nsec} * 40}, 0);
        for (unsigned i = 0; i < nsec && i < 96; ++i) {
            Section s;
            s.name = sr.str(8);
            s.vsize = sr.u32le();
            s.va = sr.u32le();
            s.rawSize = sr.u32le();
            s.rawPtr = sr.u32le();
            sr.skip(12);
            s.chars = sr.u32le();
            if (!sr.ok()) break;
            st.field(s.name, uint64_t{s.rawPtr}, std::format("raw {:#x}+{:#x}, rva {:#x}", s.rawPtr, s.rawSize, s.va),
                     ByteRange{secTable + i * 40ull, 40});
            secs.push_back(s);
        }

        uint64_t lastEnd = std::min(hdrEnd, size);
        for (const auto& s : secs) {
            if (s.rawSize == 0 || s.rawPtr >= size) continue;
            uint64_t len = std::min<uint64_t>(s.rawSize, size - s.rawPtr);
            Node& n = root.addChild("section", s.name, {s.rawPtr, len});
            n.field("virtual address", uint64_t{s.va}, hexU64(s.va));
            n.field("virtual size", uint64_t{s.vsize});
            std::string flags;
            if (s.chars & 0x20) flags += "code ";
            if (s.chars & 0x40) flags += "data ";
            if (s.chars & 0x20000000) flags += "exec ";
            if (s.chars & 0x40000000) flags += "read ";
            if (s.chars & 0x80000000) flags += "write";
            n.field("characteristics", uint64_t{s.chars}, flags);
            if (s.rawPtr + len < s.rawPtr + uint64_t{s.rawSize}) n.truncated = true;
            lastEnd = std::max(lastEnd, s.rawPtr + len);
        }

        auto rvaToOff = [&](uint32_t rva) -> std::optional<uint64_t> {
            for (const auto& s : secs) {
                uint32_t span = std::max(s.vsize, s.rawSize);
                if (rva >= s.va && rva < s.va + span) {
                    uint64_t off = uint64_t{rva} - s.va + s.rawPtr;
                    if (off < size) return off;
                }
            }
            return std::nullopt;
        };

        // Certificate directory holds a file offset, not an RVA.
        uint64_t certEnd = 0;
        if (dirs[4].size && dirs[4].rva < size) {
            uint64_t len = std::min<uint64_t>(dirs[4].size, size - dirs[4].rva);
            Node& cert = root.addChild("block", "authenticode signature", {dirs[4].rva, len});
            cert.field("size", uint64_t{dirs[4].size});
            certEnd = dirs[4].rva + len;
        }

        // A signature normally sits right after the last section; data past
        // both is an overlay (installer payloads live there).
        uint64_t from = (certEnd && dirs[4].rva == lastEnd) ? certEnd : lastEnd;
        if (from < size) root.addChild("data", "overlay", {from, size - from});

        // Resources: largest RT_ICON leaf becomes the preview.
        if (dirs[2].size) {
            if (auto base = rvaToOff(dirs[2].rva)) findIcon(src, a, *base, dirs[2].size, rvaToOff);
        }

        a.formatDetail = std::format("{} {}{}", plus ? "pe32+" : "pe32", machineName(machine), (chars & 0x2000) ? " dll" : "");
    }

private:
    template <class F>
    static void findIcon(const ByteSource& src, Analysis& a, uint64_t base, uint32_t dirSize, F rvaToOff) {
        uint64_t end = base + dirSize;
        auto entries = [&](uint64_t dirOff, auto&& fn) {
            Reader d(src, dirOff + 12, end);
            unsigned n = d.u16le() + d.u16le();
            for (unsigned i = 0; i < n && i < 512 && d.ok(); ++i) {
                uint32_t nameOrId = d.u32le(), off = d.u32le();
                fn(nameOrId, off);
            }
        };
        uint64_t bestSize = 0, bestOff = 0;
        entries(base, [&](uint32_t typeId, uint32_t off) {
            if (typeId != 3 || !(off & 0x80000000u)) return;
            entries(base + (off & 0x7fffffffu), [&](uint32_t, uint32_t off2) {
                if (!(off2 & 0x80000000u)) return;
                entries(base + (off2 & 0x7fffffffu), [&](uint32_t, uint32_t off3) {
                    if (off3 & 0x80000000u) return;
                    Reader de(src, base + off3, end);
                    uint32_t rva = de.u32le(), sz = de.u32le();
                    if (!de.ok() || sz <= bestSize) return;
                    if (auto f = rvaToOff(rva); f && *f + sz <= src.size()) {
                        bestSize = sz;
                        bestOff = *f;
                    }
                });
            });
        });
        if (bestSize) setPreview(a, {bestOff, bestSize}, matchAt(src, bestOff, "\x89PNG") ? "png" : "ico-dib");
    }
};

}  // namespace

std::unique_ptr<ContainerParser> makePeParser() { return std::make_unique<PeParser>(); }

}  // namespace strata
