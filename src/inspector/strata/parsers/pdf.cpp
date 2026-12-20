// SPDX-License-Identifier: GPL-3.0-or-later
// PDF: header, indirect objects, cross-reference, trailer. Objects are found
// by scanning for "N G obj" rather than trusting the xref, because damaged
// and incrementally saved files are the ones people inspect. The scan stops
// at a byte budget so a 2 GB scan does not read the whole file.
#include <algorithm>
#include <cctype>
#include <format>

#include "parsers.hpp"

namespace strata {
namespace {

constexpr uint64_t kScanBudget = 32ull << 20;
constexpr unsigned kMaxObjects = 20000;
constexpr uint64_t kChunk = 1 << 20;

// Offset of `needle` at or after `from` and before `limit`, or UINT64_MAX.
uint64_t findFwd(const ByteSource& src, uint64_t from, uint64_t limit, std::string_view needle) {
    limit = std::min(limit, src.size());
    while (from < limit) {
        uint64_t len = std::min(kChunk + needle.size(), limit - from);
        auto b = src.view(from, len);
        if (b.empty()) return UINT64_MAX;
        std::string_view s(reinterpret_cast<const char*>(b.data()), b.size());
        auto p = s.find(needle);
        if (p != std::string_view::npos) return from + p;
        if (b.size() <= needle.size()) break;
        from += b.size() - needle.size() + 1;
    }
    return UINT64_MAX;
}

std::string nameAfter(std::string_view s, std::string_view key) {
    auto p = s.find(key);
    if (p == std::string_view::npos) return {};
    p += key.size();
    while (p < s.size() && s[p] == ' ') ++p;
    if (p >= s.size() || s[p] != '/') return {};
    size_t q = p + 1;
    while (q < s.size() && (std::isalnum(static_cast<unsigned char>(s[q])) || s[q] == '_')) ++q;
    return std::string(s.substr(p + 1, q - p - 1));
}

class PdfParser final : public ContainerParser {
public:
    std::string_view id() const override { return "pdf"; }

    int probe(const ByteSource& src) const override {
        if (matchAt(src, 0, "%PDF-")) return 95;
        auto head = src.view(0, 1024);
        std::string_view s(reinterpret_cast<const char*>(head.data()), head.size());
        return s.find("%PDF-") != std::string_view::npos ? 60 : 0;
    }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        const uint64_t size = src.size();
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "pdf";
        root.range = {0, size};

        uint64_t hdr = findFwd(src, 0, 1024, "%PDF-");
        if (hdr == UINT64_MAX) return;
        auto hv = src.view(hdr + 5, 3);
        std::string version(reinterpret_cast<const char*>(hv.data()), hv.size());
        uint64_t hdrEnd = hdr + 8;
        while (hdrEnd < size && hdrEnd < hdr + 64) {
            auto c = src.view(hdrEnd, 1);
            if (c.empty() || (c[0] != '\r' && c[0] != '\n')) break;
            ++hdrEnd;
        }
        Node& h = root.addChild("header", "header", {hdr, hdrEnd - hdr}, hdrEnd - hdr);
        h.field("version", version, {}, ByteRange{hdr + 5, 3});
        a.formatDetail = "pdf " + version;

        uint64_t pos = hdrEnd;
        const uint64_t limit = std::min(size, kScanBudget);
        unsigned count = 0;
        unsigned pages = 0;
        while (count < kMaxObjects) {
            uint64_t o = findFwd(src, pos, limit, " obj");
            if (o == UINT64_MAX) break;
            // Walk back over "N G" to the object's start.
            uint64_t back = o > 24 ? o - 24 : 0;
            auto pre = src.view(back, o - back);
            std::string_view ps(reinterpret_cast<const char*>(pre.data()), pre.size());
            size_t i = ps.size();
            auto digits = [&]() {
                size_t e = i;
                while (i > 0 && std::isdigit(static_cast<unsigned char>(ps[i - 1]))) --i;
                return std::string(ps.substr(i, e - i));
            };
            std::string gen = digits();
            if (i == 0 || ps[i - 1] != ' ' || gen.empty()) {
                pos = o + 4;
                continue;
            }
            --i;
            std::string num = digits();
            if (num.empty()) {
                pos = o + 4;
                continue;
            }
            uint64_t start = back + i;
            uint64_t endObj = findFwd(src, o + 4, size, "endobj");
            uint64_t end = endObj == UINT64_MAX ? std::min(size, o + 4) : endObj + 6;
            auto body = src.view(o + 4, std::min<uint64_t>(512, end - (o + 4)));
            std::string_view bs(reinterpret_cast<const char*>(body.data()), body.size());
            Node& n = root.addChild("object", num + " " + gen, {start, end - start});
            std::string type = nameAfter(bs, "/Type");
            if (!type.empty()) {
                n.label = type;
                n.field("type", type);
                if (type == "Page") ++pages;
            }
            std::string sub = nameAfter(bs, "/Subtype");
            if (!sub.empty()) n.field("subtype", sub);
            std::string filter = nameAfter(bs, "/Filter");
            if (!filter.empty()) n.field("filter", filter);
            if (bs.find("stream") != std::string_view::npos) n.field("stream", true);
            if (endObj == UINT64_MAX) n.truncated = true;
            ++count;
            pos = end;
        }
        if (pos < size && (count >= kMaxObjects || limit < size))
            root.field("scan stopped at", pos, hexU64(pos));

        // Trailer side, located from the last startxref.
        uint64_t tailFrom = size > 2048 ? size - 2048 : 0;
        auto tail = src.view(tailFrom, size - tailFrom);
        std::string_view ts(reinterpret_cast<const char*>(tail.data()), tail.size());
        auto sx = ts.rfind("startxref");
        if (sx != std::string_view::npos) {
            uint64_t xref = std::strtoull(std::string(ts.substr(sx + 9, 24)).c_str(), nullptr, 10);
            root.field("startxref", xref, hexU64(xref));
            if (xref < size && matchAt(src, xref, "xref")) {
                uint64_t tr = findFwd(src, xref, size, "trailer");
                uint64_t xEnd = tr == UINT64_MAX ? tailFrom + sx : tr;
                if (xEnd > xref) root.addChild("table", "xref", {xref, xEnd - xref});
                if (tr != UINT64_MAX && tr < tailFrom + sx) root.addChild("record", "trailer", {tr, tailFrom + sx - tr});
            } else if (xref < size) {
                root.field("xref", std::string("stream"));
            }
            auto eof = ts.rfind("%%EOF");
            uint64_t endAt = eof == std::string_view::npos ? size : tailFrom + eof + 5;
            root.addChild("record", "startxref", {tailFrom + sx, endAt - (tailFrom + sx)});
        } else {
            a.addDiagnostic({"pdf-no-startxref", Severity::Warning, "no startxref",
                             "readers must rebuild the cross-reference by scanning", {}, {}, -1},
                            &root);
        }
        std::sort(root.children.begin(), root.children.end(),
                  [](const auto& x, const auto& y) { return x->range.offset < y->range.offset; });
        root.field("objects", uint64_t{count});
        if (pages) root.field("pages", uint64_t{pages});
    }
};

}  // namespace

std::unique_ptr<ContainerParser> makePdfParser() { return std::make_unique<PdfParser>(); }

}  // namespace strata
