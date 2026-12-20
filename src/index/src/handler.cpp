// SPDX-License-Identifier: GPL-3.0-or-later
#include "handler.h"

#include "internal.h"
#include "protocol.h"

#include <algorithm>

namespace sexton::index {

using namespace proto;

static void putResults(Out& o, const std::vector<Result>& rs) {
    size_t countAt = o.b.size();
    o.put(uint32_t(0));
    uint32_t n = 0;
    for (auto& r : rs) {
        if (o.b.size() + 32 + r.path.size() * 2 > kMaxReply) break;
        o.put(r.size);
        o.put(r.modified);
        o.put(r.attributes);
        o.put(uint8_t(r.strong));
        o.str(r.path);
        ++n;
    }
    std::memcpy(o.b.data() + countAt, &n, 4);
}

static std::wstring stateName(VolumeState s) {
    switch (s) {
    case VolumeState::scanning: return L"scanning";
    case VolumeState::ready: return L"ready";
    case VolumeState::rescanned: return L"rescanned";
    default: return L"failed";
    }
}

std::vector<uint8_t> handleRequest(Index& index, AccessContext* access, const uint8_t* msg, size_t len) {
    Out reply;
    auto finish = [&](uint32_t status, const Out& body) {
        reply.put(status);
        reply.put(uint32_t(body.b.size()));
        reply.b.insert(reply.b.end(), body.b.begin(), body.b.end());
        return reply.b;
    };
    Out body;
    In hdr(msg, len);
    uint32_t op = 0, plen = 0;
    if (!hdr.get(op) || !hdr.get(plen) || plen > kMaxPayload || plen != len - 8) return finish(stBadRequest, body);
    In in(msg + 8, plen);
    switch (op) {
    case opSearch: {
        uint32_t limit = 0;
        std::wstring q;
        if (!in.get(limit) || !in.str(q) || !in.done()) return finish(stBadRequest, body);
        SearchOptions so;
        so.limit = std::min<uint32_t>(limit, 1000);
        so.access = access;
        putResults(body, index.search(q, so));
        return finish(stOk, body);
    }
    case opSearchEx: {
        uint32_t limit = 0;
        uint8_t mode = 0;
        std::wstring q;
        if (!in.get(limit) || !in.get(mode) || !in.str(q) || !in.done() || mode > 2) return finish(stBadRequest, body);
        SearchOptions so;
        so.limit = std::min<uint32_t>(limit, 1000);
        so.access = access;
        so.mode = SearchMode(mode);
        SearchStats st;
        auto rs = index.search(q, so, &st);
        body.put(uint8_t(st.partial));
        body.str(fromUtf8(st.error));
        putResults(body, rs);
        return finish(stOk, body);
    }
    case opRecordOpen: {
        std::wstring p;
        if (!in.str(p) || !in.done()) return finish(stBadRequest, body);
        index.recordOpen(p);  // same reply whether or not the path resolves (threat model, frecency)
        return finish(stOk, body);
    }
    case opFolderSize: {
        std::wstring p;
        if (!in.str(p) || !in.done()) return finish(stBadRequest, body);
        auto s = index.folderSize(p, access);
        if (!s) return finish(stNotFound, body);
        body.put(*s);
        return finish(stOk, body);
    }
    case opJustLanded: {
        uint32_t n = 0;
        if (!in.get(n) || !in.done()) return finish(stBadRequest, body);
        putResults(body, index.justLanded(std::min<uint32_t>(n, 1000), access));
        return finish(stOk, body);
    }
    case opStatus: {
        if (!in.done()) return finish(stBadRequest, body);
        std::wstring s;
        for (auto& v : index.status()) {
            s += std::wstring(1, v.letter) + L": " + stateName(v.state) + L" " + std::to_wstring(v.entries) + L" entries";
            if (!v.detail.empty()) s += L" (" + v.detail + L")";
            s += L"\n";
        }
        body.str(s);
        return finish(stOk, body);
    }
    default:
        return finish(stBadRequest, body);
    }
}

}  // namespace sexton::index
