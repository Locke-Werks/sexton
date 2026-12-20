// SPDX-License-Identifier: GPL-3.0-or-later
// TIFF and the RAW formats built on it (CR2, NEF, ARW, DNG), plus the TIFF
// walker the JPEG parser uses for EXIF. Every IFD, sub-IFD and EXIF IFD is a
// node; the largest baseline JPEG found (thumbnail or RAW preview) is
// reported as the preview, since that is what a camera wrote for display.
#include <algorithm>
#include <format>
#include <set>

#include "parsers.hpp"

namespace strata {
namespace {

unsigned typeSize(uint16_t t) {
    switch (t) {
        case 1: case 2: case 6: case 7: return 1;
        case 3: case 8: return 2;
        case 4: case 9: case 11: case 13: return 4;
        case 5: case 10: case 12: case 16: case 17: case 18: return 8;
        default: return 0;
    }
}

const char* tagName(uint16_t t) {
    switch (t) {
        case 0xfe: return "new subfile type";
        case 0x100: return "width";
        case 0x101: return "height";
        case 0x102: return "bits per sample";
        case 0x103: return "compression";
        case 0x106: return "photometric";
        case 0x10f: return "make";
        case 0x110: return "model";
        case 0x111: return "strip offsets";
        case 0x112: return "orientation";
        case 0x115: return "samples per pixel";
        case 0x116: return "rows per strip";
        case 0x117: return "strip byte counts";
        case 0x131: return "software";
        case 0x132: return "date time";
        case 0x144: return "tile offsets";
        case 0x145: return "tile byte counts";
        case 0x14a: return "sub ifds";
        case 0x201: return "jpeg offset";
        case 0x202: return "jpeg length";
        case 0x829a: return "exposure time";
        case 0x829d: return "f number";
        case 0x8769: return "exif ifd";
        case 0x8825: return "gps ifd";
        case 0x8827: return "iso";
        case 0x9003: return "date original";
        case 0x920a: return "focal length";
        case 0x927c: return "maker note";
        case 0xa002: return "pixel x";
        case 0xa003: return "pixel y";
        case 0xc612: return "dng version";
        case 0xc614: return "unique camera model";
        default: return nullptr;
    }
}

struct Walk {
    const ByteSource& src;
    Analysis& a;
    uint64_t base, end;
    bool le = true;
    std::set<uint64_t> seen;
    uint64_t bestPreview = 0;
    int ifds = 0;

    uint64_t uint(uint64_t off, unsigned n) {
        Reader r(src, off, end);
        return le ? r.uintLE(n) : r.uintBE(n);
    }

    // True for a JPEG Qt can decode: the first frame marker is baseline,
    // extended or progressive. Lossless (SOF3) is RAW sensor data.
    bool decodableJpeg(uint64_t off) {
        if (!matchAt(src, off, "\xff\xd8")) return false;
        uint64_t p = off + 2;
        for (int i = 0; i < 64; ++i) {
            Reader r(src, p, end);
            if (r.u8() != 0xff) return false;
            uint8_t m = r.u8();
            if (m == 0xc0 || m == 0xc1 || m == 0xc2) return true;
            if ((m >= 0xc3 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) || m == 0xda) return false;
            uint16_t len = r.u16be();
            if (!r.ok()) return false;
            p += 2 + len;
        }
        return false;
    }

    void consider(uint64_t off, uint64_t len) {
        if (len <= bestPreview || off + len > src.size() || !decodableJpeg(off)) return;
        bestPreview = len;
        setPreview(a, {off, len}, "jpeg");
    }

    void ifd(Node& parent, uint64_t rel, std::string name, int depth) {
        uint64_t off = base + rel;
        if (rel == 0 || off >= end || depth > 4 || ifds >= 64 || !seen.insert(off).second) return;
        ++ifds;
        uint64_t n = uint(off, 2);
        if (n == 0 || n > 4096) return;
        uint64_t len = 2 + n * 12 + 4;
        Node& node = parent.addChild("ifd", std::move(name), {off, std::min(len, end - off)}, len);
        uint64_t jpegOff = 0, jpegLen = 0, compression = 0, subfile = 0;
        std::vector<uint64_t> strips, counts;
        std::vector<std::pair<uint64_t, std::string>> children;
        for (uint64_t i = 0; i < n; ++i) {
            uint64_t e = off + 2 + i * 12;
            uint16_t tag = static_cast<uint16_t>(uint(e, 2)), type = static_cast<uint16_t>(uint(e + 2, 2));
            uint64_t count = uint(e + 4, 4);
            unsigned ts = typeSize(type);
            uint64_t bytes = ts * count;
            uint64_t valAt = bytes <= 4 ? e + 8 : base + uint(e + 8, 4);
            auto values = [&](uint64_t max) {
                std::vector<uint64_t> v;
                if (ts != 2 && ts != 4) return v;
                for (uint64_t k = 0; k < count && k < max; ++k) v.push_back(uint(valAt + k * ts, ts));
                return v;
            };
            std::string disp;
            if (type == 2) {
                auto b = src.view(valAt, std::min<uint64_t>(count, 64));
                disp.assign(reinterpret_cast<const char*>(b.data()), b.size());
                while (!disp.empty() && disp.back() == '\0') disp.pop_back();
                if (tag == 0x10f) a.tags["tiff.make"] = disp;
            } else if (ts == 2 || ts == 4) {
                auto v = values(4);
                for (size_t k = 0; k < v.size(); ++k) disp += (k ? ", " : "") + std::to_string(v[k]);
                if (count > 4) disp += std::format(" ... ({} values)", count);
            } else if (type == 5 && count >= 1) {
                uint64_t num = uint(valAt, 4), den = uint(valAt + 4, 4);
                disp = den ? std::format("{}/{}", num, den) : std::to_string(num);
            } else {
                disp = std::format("{} bytes", bytes);
            }
            const char* tn = tagName(tag);
            node.field(tn ? tn : std::format("tag {:#06x}", tag), uint64_t{tag}, disp, ByteRange{e, 12});
            switch (tag) {
                case 0xfe: subfile = uint(valAt, ts ? ts : 4); break;
                case 0x103: compression = uint(valAt, ts ? ts : 2); break;
                case 0x111: case 0x144: strips = values(100000); break;
                case 0x117: case 0x145: counts = values(100000); break;
                case 0x201: jpegOff = uint(valAt, 4); break;
                case 0x202: jpegLen = uint(valAt, 4); break;
                case 0xc612: a.tags["tiff.dng"] = "1"; break;
                case 0x14a:
                    for (auto v : values(16)) children.emplace_back(v, "sub ifd");
                    break;
                case 0x8769: children.emplace_back(uint(valAt, 4), "exif ifd"); break;
                case 0x8825: children.emplace_back(uint(valAt, 4), "gps ifd"); break;
                default: break;
            }
        }
        if (jpegOff && jpegLen) {
            uint64_t o = base + jpegOff;
            if (o < end) node.addChild("data", "embedded jpeg", {o, std::min(jpegLen, end - o)});
            consider(o, jpegLen);
        }
        if (!strips.empty() && strips.size() == counts.size()) {
            uint64_t lo = UINT64_MAX, hi = 0;
            for (size_t k = 0; k < strips.size(); ++k) {
                lo = std::min(lo, base + strips[k]);
                hi = std::max(hi, base + strips[k] + counts[k]);
            }
            if (lo < end) {
                Node& d = node.addChild("data", "image data", {lo, std::min(hi, end) - lo});
                d.field("strips or tiles", uint64_t{strips.size()});
                d.field("compression", compression);
            }
            bool previewish = compression == 6 || (compression == 7 && subfile == 1);
            if (strips.size() == 1 && previewish) consider(base + strips[0], counts[0]);
        }
        for (auto& [rel2, nm] : children) ifd(node, rel2, nm, depth + 1);
        uint64_t next = uint(off + 2 + n * 12, 4);
        if (next && depth == 0) ifd(parent, next, std::format("ifd{}", ifds), 0);
    }
};

class TiffParser final : public ContainerParser {
public:
    std::string_view id() const override { return "tiff"; }

    int probe(const ByteSource& src) const override {
        if (matchAt(src, 0, std::string_view("II*\0", 4)) || matchAt(src, 0, std::string_view("MM\0*", 4))) return 85;
        return 0;
    }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "tiff";
        root.range = {0, src.size()};
        Node& h = root.addChild("header", "header", {0, 8}, 8);
        bool le = matchAt(src, 0, "II");
        h.field("byte order", std::string(le ? "little endian" : "big endian"), {}, ByteRange{0, 2});
        parseTiffStructure(src, a, root, 0, src.size());
        std::string detail = "tiff";
        const std::string make = a.tags.count("tiff.make") ? a.tags["tiff.make"] : "";
        if (matchAt(src, 8, "CR")) detail = "cr2 (canon raw)";
        else if (a.tags.count("tiff.dng")) detail = "dng";
        else if (make.starts_with("NIKON")) detail = "nef (nikon raw)";
        else if (make.starts_with("SONY")) detail = "arw (sony raw)";
        if (!make.empty()) detail += ", " + make;
        a.formatDetail = detail;
        a.tags["image.raw"] = detail.starts_with("tiff") ? "0" : "1";
    }
};

}  // namespace

void parseTiffStructure(const ByteSource& src, Analysis& a, Node& parent, uint64_t base, uint64_t end) {
    Walk w{src, a, base, std::min(end, src.size())};
    w.le = matchAt(src, base, "II");
    uint64_t first = w.uint(base + 4, 4);
    w.ifd(parent, first, "ifd0", 0);
}

std::unique_ptr<ContainerParser> makeTiffParser() { return std::make_unique<TiffParser>(); }

}  // namespace strata
