// SPDX-License-Identifier: GPL-3.0-or-later
// JPEG (marker segments, EXIF via the TIFF walker) and PNG (chunks).
#include <algorithm>
#include <format>

#include "parsers.hpp"

namespace strata {
namespace {

std::string markerName(uint8_t m) {
    if (m >= 0xe0 && m <= 0xef) return std::format("app{}", m - 0xe0);
    if (m >= 0xd0 && m <= 0xd7) return std::format("rst{}", m - 0xd0);
    switch (m) {
        case 0xd8: return "soi";
        case 0xd9: return "eoi";
        case 0xda: return "sos";
        case 0xdb: return "dqt";
        case 0xc4: return "dht";
        case 0xdd: return "dri";
        case 0xfe: return "com";
        case 0xc0: return "sof0 baseline";
        case 0xc1: return "sof1 extended";
        case 0xc2: return "sof2 progressive";
        case 0xc3: return "sof3 lossless";
        default: return std::format("marker {:02x}", m);
    }
}

class JpegParser final : public ContainerParser {
public:
    std::string_view id() const override { return "jpeg"; }
    int probe(const ByteSource& src) const override { return matchAt(src, 0, "\xff\xd8\xff") ? 90 : 0; }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        const uint64_t size = src.size();
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "jpeg";
        root.range = {0, size};
        root.addChild("marker", "soi", {0, 2}, 2);
        uint64_t p = 2;
        for (int guard = 0; guard < 4096 && p + 2 <= size; ++guard) {
            Reader r(src, p, size);
            if (r.u8() != 0xff) {
                a.addDiagnostic({"jpeg-bad-marker", Severity::Warning, "segment does not start with a marker",
                                 "the file is damaged after this point", {}, ByteRange{p, 1}, -1},
                                &root);
                break;
            }
            uint8_t m = r.u8();
            while (m == 0xff && r.ok()) m = r.u8();  // fill bytes
            uint64_t at = r.pos() - 2;
            if (m == 0xd9) {
                root.addChild("marker", "eoi", {at, 2}, 2);
                p = at + 2;
                break;
            }
            uint16_t len = r.u16be();
            if (!r.ok() || len < 2) break;
            Node& seg = root.addChild("segment", markerName(m), {at, std::min<uint64_t>(2ull + len, size - at)}, 4);
            seg.field("length", uint64_t{len}, {}, ByteRange{at + 2, 2});
            if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
                Reader f(src, at + 4, at + 2 + len);
                seg.field("precision", uint64_t{f.u8()}, {}, ByteRange{at + 4, 1});
                seg.field("height", uint64_t{f.u16be()}, {}, ByteRange{at + 5, 2});
                seg.field("width", uint64_t{f.u16be()}, {}, ByteRange{at + 7, 2});
                seg.field("components", uint64_t{f.u8()}, {}, ByteRange{at + 9, 1});
            }
            if (m == 0xe1 && matchAt(src, at + 4, std::string_view("Exif\0\0", 6))) {
                seg.label = "exif";
                parseTiffStructure(src, a, seg, at + 10, at + 2 + len);
            }
            if (m == 0xe0 && matchAt(src, at + 4, std::string_view("JFIF\0", 5))) seg.label = "jfif";
            p = at + 2 + len;
            if (m == 0xda) {
                // Entropy-coded data runs to the next non-RST marker.
                uint64_t q = p;
                bool found = false;
                while (q < size && !found) {
                    auto b = src.view(q, 1 << 20);
                    if (b.empty()) break;
                    for (size_t i = 0; i + 1 < b.size(); ++i) {
                        if (b[i] == 0xff && b[i + 1] != 0 && !(b[i + 1] >= 0xd0 && b[i + 1] <= 0xd7)) {
                            q += i;
                            found = true;
                            break;
                        }
                    }
                    if (!found) q += b.size() > 1 ? b.size() - 1 : 1;
                }
                q = std::min(q, size);
                root.addChild("data", "scan data", {p, q - p});
                p = q;
            }
        }
        if (p < size) root.addChild("data", "trailing data", {p, size - p});
        a.formatDetail = "jpeg";
    }
};

class PngParser final : public ContainerParser {
public:
    std::string_view id() const override { return "png"; }
    int probe(const ByteSource& src) const override { return matchAt(src, 0, "\x89PNG\r\n\x1a\n") ? 95 : 0; }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        const uint64_t size = src.size();
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "png";
        root.range = {0, size};
        root.addChild("header", "signature", {0, 8}, 8);
        uint64_t p = 8;
        Node* idat = nullptr;
        for (int guard = 0; guard < 100000 && p + 12 <= size; ++guard) {
            Reader r(src, p, size);
            uint32_t len = r.u32be();
            std::string type = r.fourcc();
            uint64_t total = 12ull + len;
            // Consecutive IDAT chunks are one image stream; one layer reads better.
            if (type == "IDAT" && idat && idat->range.end() == p) {
                idat->range.size += std::min(total, size - p);
                p += total;
                continue;
            }
            Node& c = root.addChild("chunk", type, {p, std::min(total, size - p)}, 8);
            c.field("length", uint64_t{len}, {}, ByteRange{p, 4});
            if (type == "IHDR") {
                Reader h(src, p + 8, p + 8 + 13);
                c.field("width", uint64_t{h.u32be()}, {}, ByteRange{p + 8, 4});
                c.field("height", uint64_t{h.u32be()}, {}, ByteRange{p + 12, 4});
                c.field("bit depth", uint64_t{h.u8()}, {}, ByteRange{p + 16, 1});
                c.field("color type", uint64_t{h.u8()}, {}, ByteRange{p + 17, 1});
                c.field("interlace", uint64_t{(h.skip(2), h.u8())}, {}, ByteRange{p + 20, 1});
            }
            if (type == "IDAT") idat = &c;
            if (p + total > size) c.truncated = true;
            p += total;
            if (type == "IEND") break;
        }
        if (p < size) root.addChild("data", "trailing data", {p, size - p});
        a.formatDetail = "png";
    }
};

}  // namespace

std::unique_ptr<ContainerParser> makeJpegParser() { return std::make_unique<JpegParser>(); }
std::unique_ptr<ContainerParser> makePngParser() { return std::make_unique<PngParser>(); }

}  // namespace strata
