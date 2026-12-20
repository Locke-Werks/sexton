// SPDX-License-Identifier: GPL-3.0-or-later
// Small generated files for each parser. Built in memory so the tests carry
// no binary blobs and every byte is explained here.
#pragma once

#include <QBuffer>
#include <QImage>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace fixtures {

using Bytes = std::vector<uint8_t>;

inline void put16(Bytes& b, size_t at, uint16_t v) {
    if (b.size() < at + 2) b.resize(at + 2);
    b[at] = v & 0xff;
    b[at + 1] = v >> 8;
}
inline void put32(Bytes& b, size_t at, uint32_t v) {
    if (b.size() < at + 4) b.resize(at + 4);
    for (int i = 0; i < 4; ++i) b[at + i] = (v >> (8 * i)) & 0xff;
}
inline void put64(Bytes& b, size_t at, uint64_t v) {
    put32(b, at, static_cast<uint32_t>(v));
    put32(b, at + 4, static_cast<uint32_t>(v >> 32));
}
inline void putStr(Bytes& b, size_t at, std::string_view s) {
    if (b.size() < at + s.size()) b.resize(at + s.size());
    std::memcpy(b.data() + at, s.data(), s.size());
}
inline void append(Bytes& b, std::string_view s) { b.insert(b.end(), s.begin(), s.end()); }
inline void append(Bytes& b, const Bytes& s) { b.insert(b.end(), s.begin(), s.end()); }
inline void app16(Bytes& b, uint16_t v) { put16(b, b.size(), v); }
inline void app32(Bytes& b, uint32_t v) { put32(b, b.size(), v); }
inline void app64(Bytes& b, uint64_t v) { put64(b, b.size(), v); }

inline Bytes encode(const QImage& img, const char* fmt) {
    QByteArray a;
    QBuffer buf(&a);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, fmt);
    return Bytes(a.begin(), a.end());
}

inline QImage solid(int w, int h, QColor c) {
    QImage i(w, h, QImage::Format_RGB32);
    i.fill(c);
    return i;
}

// x64 console exe: one .text section, an .rsrc holding a PNG RT_ICON, and a
// 16-byte overlay.
inline Bytes pe(const Bytes& iconPng) {
    Bytes b(0x200, 0);
    putStr(b, 0, "MZ");
    put32(b, 0x3c, 0x80);
    putStr(b, 0x80, std::string_view("PE\0\0", 4));
    const size_t coff = 0x84;
    put16(b, coff, 0x8664);
    put16(b, coff + 2, 2);
    put16(b, coff + 16, 0xf0);
    put16(b, coff + 18, 0x22);
    const size_t opt = coff + 20;
    put16(b, opt, 0x20b);
    put32(b, opt + 16, 0x1000);
    put64(b, opt + 24, 0x140000000ull);
    put16(b, opt + 68, 3);
    put32(b, opt + 108, 16);
    const size_t rsrcRaw = 0x400;
    const uint32_t rsrcSize = static_cast<uint32_t>((0x58 + iconPng.size() + 0x1ff) & ~size_t{0x1ff});
    put32(b, opt + 112 + 2 * 8, 0x2000);  // resource directory rva
    put32(b, opt + 112 + 2 * 8 + 4, rsrcSize);
    size_t sec = opt + 0xf0;
    putStr(b, sec, ".text");
    put32(b, sec + 8, 0x200);
    put32(b, sec + 12, 0x1000);
    put32(b, sec + 16, 0x200);
    put32(b, sec + 20, 0x200);
    put32(b, sec + 36, 0x60000020);
    sec += 40;
    putStr(b, sec, ".rsrc");
    put32(b, sec + 8, rsrcSize);
    put32(b, sec + 12, 0x2000);
    put32(b, sec + 16, rsrcSize);
    put32(b, sec + 20, static_cast<uint32_t>(rsrcRaw));
    put32(b, sec + 36, 0x40000040);
    b.resize(rsrcRaw + rsrcSize, 0);
    // type dir -> RT_ICON (3) -> name dir -> id 1 -> lang dir -> 0x409 -> data entry
    put16(b, rsrcRaw + 14, 1);
    put32(b, rsrcRaw + 16, 3);
    put32(b, rsrcRaw + 20, 0x80000000u | 0x18);
    put16(b, rsrcRaw + 0x18 + 14, 1);
    put32(b, rsrcRaw + 0x18 + 16, 1);
    put32(b, rsrcRaw + 0x18 + 20, 0x80000000u | 0x30);
    put16(b, rsrcRaw + 0x30 + 14, 1);
    put32(b, rsrcRaw + 0x30 + 16, 0x409);
    put32(b, rsrcRaw + 0x30 + 20, 0x48);
    put32(b, rsrcRaw + 0x48, 0x2000 + 0x58);
    put32(b, rsrcRaw + 0x4c, static_cast<uint32_t>(iconPng.size()));
    std::memcpy(b.data() + rsrcRaw + 0x58, iconPng.data(), iconPng.size());
    append(b, "overlay-overlay!");
    return b;
}

// Stored-only zip with OOXML word-processing names.
inline Bytes zipDocx() {
    struct E { std::string name, data; };
    std::vector<E> es = {{"[Content_Types].xml", "<Types/>"}, {"word/document.xml", "<w:document/>"}};
    Bytes b, cd;
    std::vector<uint32_t> offs;
    for (auto& e : es) {
        offs.push_back(static_cast<uint32_t>(b.size()));
        app32(b, 0x04034b50);
        app16(b, 20); app16(b, 0); app16(b, 0); app16(b, 0); app16(b, 0);
        app32(b, 0);
        app32(b, static_cast<uint32_t>(e.data.size()));
        app32(b, static_cast<uint32_t>(e.data.size()));
        app16(b, static_cast<uint16_t>(e.name.size())); app16(b, 0);
        append(b, e.name);
        append(b, e.data);
    }
    for (size_t i = 0; i < es.size(); ++i) {
        app32(cd, 0x02014b50);
        app16(cd, 20); app16(cd, 20); app16(cd, 0); app16(cd, 0); app16(cd, 0); app16(cd, 0);
        app32(cd, 0);
        app32(cd, static_cast<uint32_t>(es[i].data.size()));
        app32(cd, static_cast<uint32_t>(es[i].data.size()));
        app16(cd, static_cast<uint16_t>(es[i].name.size()));
        app16(cd, 0); app16(cd, 0); app16(cd, 0); app16(cd, 0);
        app32(cd, 0);
        app32(cd, offs[i]);
        append(cd, es[i].name);
    }
    uint32_t cdOff = static_cast<uint32_t>(b.size());
    append(b, cd);
    app32(b, 0x06054b50);
    app16(b, 0); app16(b, 0);
    app16(b, static_cast<uint16_t>(es.size())); app16(b, static_cast<uint16_t>(es.size()));
    app32(b, static_cast<uint32_t>(cd.size()));
    app32(b, cdOff);
    app16(b, 0);
    return b;
}

inline Bytes pdf() {
    std::string s = "%PDF-1.7\n";
    s += "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n";
    s += "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n";
    s += "3 0 obj\n<< /Type /Page /Parent 2 0 R >>\nendobj\n";
    size_t xref = s.size();
    s += "xref\n0 4\n0000000000 65535 f \ntrailer\n<< /Root 1 0 R /Size 4 >>\n";
    s += "startxref\n" + std::to_string(xref) + "\n%%EOF\n";
    return Bytes(s.begin(), s.end());
}

// TIFF body (little endian) whose IFD0 has orientation and links to IFD1
// carrying the thumbnail as jpeg offset/length.
inline Bytes exifTiff(const Bytes& thumb) {
    Bytes t;
    append(t, std::string_view("II*\0", 4));
    app32(t, 8);
    app16(t, 1);  // IFD0: one entry
    app16(t, 0x112); app16(t, 3); app32(t, 1); app32(t, 1);
    app32(t, 26);  // next IFD at 26
    app16(t, 2);   // IFD1
    const uint32_t thumbAt = 26 + 2 + 24 + 4;
    app16(t, 0x201); app16(t, 4); app32(t, 1); app32(t, thumbAt);
    app16(t, 0x202); app16(t, 4); app32(t, 1); app32(t, static_cast<uint32_t>(thumb.size()));
    app32(t, 0);
    append(t, thumb);
    return t;
}

inline Bytes jpegWithExif(const Bytes& mainJpeg, const Bytes& thumb) {
    Bytes tiff = exifTiff(thumb);
    Bytes b = {0xff, 0xd8, 0xff, 0xe1};
    uint16_t len = static_cast<uint16_t>(2 + 6 + tiff.size());
    b.push_back(len >> 8);
    b.push_back(len & 0xff);
    append(b, std::string_view("Exif\0\0", 6));
    append(b, tiff);
    b.insert(b.end(), mainJpeg.begin() + 2, mainJpeg.end());
    return b;
}

// RAW-shaped TIFF: IFD0 states make, a DNG version and a reduced-resolution
// JPEG strip, which is what a camera stores as its preview.
inline Bytes dngWithPreview(const Bytes& previewJpeg, bool dng, std::string_view make) {
    Bytes t;
    append(t, std::string_view("II*\0", 4));
    app32(t, 8);
    const uint16_t n = dng ? 6 : 5;
    app16(t, n);
    const uint32_t extra = 8 + 2 + n * 12 + 4;
    const uint32_t makeAt = extra;
    const uint32_t stripAt = static_cast<uint32_t>(makeAt + make.size() + 1 + 1) & ~1u;
    app16(t, 0xfe); app16(t, 4); app32(t, 1); app32(t, 1);
    app16(t, 0x103); app16(t, 3); app32(t, 1); app32(t, 7);
    app16(t, 0x10f); app16(t, 2); app32(t, static_cast<uint32_t>(make.size() + 1)); app32(t, makeAt);
    app16(t, 0x111); app16(t, 4); app32(t, 1); app32(t, stripAt);
    app16(t, 0x117); app16(t, 4); app32(t, 1); app32(t, static_cast<uint32_t>(previewJpeg.size()));
    if (dng) {
        app16(t, 0xc612); app16(t, 1); app32(t, 4);
        t.push_back(1); t.push_back(4); t.push_back(0); t.push_back(0);
    }
    app32(t, 0);
    append(t, make);
    t.push_back(0);
    t.resize(stripAt, 0);
    append(t, previewJpeg);
    return t;
}

inline Bytes gguf() {
    Bytes b;
    append(b, "GGUF");
    app32(b, 3);
    app64(b, 1);
    app64(b, 2);
    auto str = [&](std::string_view s) { app64(b, s.size()); append(b, s); };
    str("general.architecture"); app32(b, 8); str("llama");
    str("general.alignment"); app32(b, 4); app32(b, 32);
    str("tok.weight"); app32(b, 2); app64(b, 4); app64(b, 4); app32(b, 0); app64(b, 0);
    b.resize((b.size() + 31) & ~size_t{31}, 0);
    b.resize(b.size() + 64, 0x11);
    return b;
}

}  // namespace fixtures
