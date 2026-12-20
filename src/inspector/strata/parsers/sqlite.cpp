// SPDX-License-Identifier: GPL-3.0-or-later
// SQLite database: the 100-byte header, page 1 and the schema it holds
// (tables, indexes, views, triggers with their root pages).
#include <algorithm>
#include <format>

#include "parsers.hpp"

namespace strata {
namespace {

struct Varint {
    uint64_t v = 0;
    unsigned len = 0;
};

Varint varint(std::span<const uint8_t> b, size_t at) {
    Varint r;
    for (unsigned i = 0; i < 9 && at + i < b.size(); ++i) {
        uint8_t c = b[at + i];
        if (i == 8) {
            r.v = (r.v << 8) | c;
            r.len = 9;
            return r;
        }
        r.v = (r.v << 7) | (c & 0x7f);
        if (!(c & 0x80)) {
            r.len = i + 1;
            return r;
        }
    }
    r.len = 0;
    return r;
}

struct SchemaRow {
    std::string type, name, sql;
    uint64_t rootPage = 0;
};

// Decodes a sqlite_schema record. Returns false for anything not fully in `b`.
bool decodeRecord(std::span<const uint8_t> b, SchemaRow& out) {
    auto hs = varint(b, 0);
    if (!hs.len || hs.v > b.size()) return false;
    std::vector<uint64_t> types;
    size_t p = hs.len;
    while (p < hs.v) {
        auto t = varint(b, p);
        if (!t.len) return false;
        types.push_back(t.v);
        p += t.len;
    }
    size_t body = hs.v;
    for (size_t col = 0; col < types.size(); ++col) {
        uint64_t t = types[col];
        uint64_t n = 0;
        if (t >= 1 && t <= 4) n = t;
        else if (t == 5) n = 6;
        else if (t == 6 || t == 7) n = 8;
        else if (t >= 12) n = (t - 12) / 2;
        if (body + n > b.size()) return false;
        if (t >= 13 && (t & 1)) {
            std::string s(reinterpret_cast<const char*>(b.data() + body), static_cast<size_t>(n));
            if (col == 0) out.type = s;
            else if (col == 1) out.name = s;
            else if (col == 4) out.sql = s.substr(0, 200);
        } else if (col == 3 && t >= 1 && t <= 6) {
            uint64_t v = 0;
            for (uint64_t k = 0; k < n; ++k) v = (v << 8) | b[body + k];
            out.rootPage = v;
        } else if (col == 3 && (t == 8 || t == 9)) {
            out.rootPage = t - 8;
        }
        body += n;
    }
    return true;
}

class SqliteParser final : public ContainerParser {
public:
    std::string_view id() const override { return "sqlite"; }
    int probe(const ByteSource& src) const override {
        return matchAt(src, 0, std::string_view("SQLite format 3\0", 16)) ? 98 : 0;
    }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        const uint64_t size = src.size();
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "sqlite";
        root.range = {0, size};

        Reader h(src, 16, 100);
        uint64_t pageSize = h.u16be();
        if (pageSize == 1) pageSize = 65536;
        uint8_t writeVer = h.u8(), readVer = h.u8(), reserved = h.u8();
        h.skip(3);
        uint32_t changes = h.u32be(), pages = h.u32be();
        h.skip(4);
        uint32_t freePages = h.u32be();
        h.skip(16);
        uint32_t encoding = h.u32be(), userVersion = h.u32be();
        h.skip(4);
        uint32_t appId = h.u32be();
        Reader v(src, 96, 100);
        uint32_t libVersion = v.u32be();

        Node& hdr = root.addChild("header", "database header", {0, std::min<uint64_t>(100, size)}, 100);
        hdr.field("page size", pageSize, {}, ByteRange{16, 2});
        hdr.field("journal", uint64_t{writeVer}, writeVer == 2 ? "wal" : "rollback", ByteRange{18, 1});
        hdr.field("read version", uint64_t{readVer}, {}, ByteRange{19, 1});
        hdr.field("reserved per page", uint64_t{reserved}, {}, ByteRange{20, 1});
        hdr.field("change counter", uint64_t{changes}, {}, ByteRange{24, 4});
        hdr.field("pages", uint64_t{pages}, {}, ByteRange{28, 4});
        hdr.field("free pages", uint64_t{freePages}, {}, ByteRange{36, 4});
        hdr.field("text encoding", uint64_t{encoding},
                  encoding == 1 ? "utf-8" : encoding == 2 ? "utf-16le" : encoding == 3 ? "utf-16be" : "?", ByteRange{56, 4});
        hdr.field("user version", uint64_t{userVersion}, {}, ByteRange{60, 4});
        if (appId) hdr.field("application id", uint64_t{appId}, hexU64(appId), ByteRange{68, 4});
        hdr.field("sqlite version", uint64_t{libVersion},
                  std::format("{}.{}.{}", libVersion / 1000000, libVersion / 1000 % 1000, libVersion % 1000), ByteRange{96, 4});

        if (pageSize < 512 || pageSize > 65536 || size < pageSize) {
            a.formatDetail = "sqlite 3 (damaged header)";
            return;
        }
        Node& p1 = root.addChild("page", "page 1 (schema)", {100, pageSize - 100});
        const uint64_t usable = pageSize - reserved;

        std::vector<SchemaRow> rows;
        auto readLeaf = [&](uint64_t pageNo) {
            uint64_t pageOff = (pageNo - 1) * pageSize;
            auto page = src.view(pageOff, pageSize);
            if (page.size() < pageSize) return;
            size_t hb = pageNo == 1 ? 100 : 0;
            if (page[hb] != 13) return;
            unsigned cells = (page[hb + 3] << 8) | page[hb + 4];
            for (unsigned i = 0; i < cells && i < 4096; ++i) {
                size_t ptrAt = hb + 8 + i * 2;
                if (ptrAt + 2 > page.size()) break;
                size_t cell = (page[ptrAt] << 8) | page[ptrAt + 1];
                auto plen = varint(page, cell);
                if (!plen.len) continue;
                auto rowid = varint(page, cell + plen.len);
                size_t body = cell + plen.len + rowid.len;
                if (plen.v > usable - 35 || body + plen.v > page.size()) continue;  // overflow pages
                SchemaRow r;
                if (decodeRecord(page.subspan(body, static_cast<size_t>(plen.v)), r)) rows.push_back(r);
            }
        };
        // Copied: readLeaf issues further views while this one is in use.
        auto p1view = src.view(0, pageSize);
        std::vector<uint8_t> p1page(p1view.begin(), p1view.end());
        if (p1page.size() > 112 && p1page[100] == 5) {
            unsigned cells = (p1page[103] << 8) | p1page[104];
            for (unsigned i = 0; i < cells && i < 1024; ++i) {
                size_t cell = (p1page[112 + i * 2] << 8) | p1page[113 + i * 2];
                if (cell + 4 > p1page.size()) continue;
                uint32_t child = (uint32_t{p1page[cell]} << 24) | (p1page[cell + 1] << 16) | (p1page[cell + 2] << 8) | p1page[cell + 3];
                if (child >= 2) readLeaf(child);
            }
            uint32_t right = (uint32_t{p1page[108]} << 24) | (p1page[109] << 16) | (p1page[110] << 8) | p1page[111];
            if (right >= 2) readLeaf(right);
        } else {
            readLeaf(1);
        }
        p1.field("schema objects", uint64_t{rows.size()});

        if (size > pageSize) {
            Node& rest = root.addChild("group", "pages", {pageSize, size - pageSize});
            rest.field("count", (size - pageSize) / pageSize);
            for (const auto& r : rows) {
                if (r.rootPage < 2 || (r.rootPage - 1) * pageSize >= size) continue;
                Node& n = rest.addChild("btree", r.type + " " + r.name, {(r.rootPage - 1) * pageSize, pageSize});
                n.field("root page", r.rootPage);
                if (!r.sql.empty()) n.field("sql", r.sql);
            }
        }
        for (const auto& r : rows) {
            if (r.type == "table") p1.field("table", r.name);
        }
        a.formatDetail = std::format("sqlite 3, {} pages of {} bytes", pages, pageSize);
    }
};

}  // namespace

std::unique_ptr<ContainerParser> makeSqliteParser() { return std::make_unique<SqliteParser>(); }

}  // namespace strata
