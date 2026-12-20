// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstring>
#include <format>

#include "parsers.hpp"

namespace strata {

ParserList makeDocumentParsers() {
    ParserList list;
    list.push_back(makePeParser());
    list.push_back(makeZipParser());
    list.push_back(makePdfParser());
    list.push_back(makeJpegParser());
    list.push_back(makePngParser());
    list.push_back(makeTiffParser());
    list.push_back(makeSqliteParser());
    list.push_back(makeGgufParser());
    return list;
}

void setPreview(Analysis& a, ByteRange r, std::string_view format) {
    a.tags["preview.offset"] = std::to_string(r.offset);
    a.tags["preview.size"] = std::to_string(r.size);
    a.tags["preview.format"] = std::string(format);
}

bool matchAt(const ByteSource& src, uint64_t off, std::string_view lit) {
    auto b = src.view(off, lit.size());
    return b.size() == lit.size() && std::memcmp(b.data(), lit.data(), lit.size()) == 0;
}

std::string hexU64(uint64_t v) { return std::format("0x{:x}", v); }

}  // namespace strata
