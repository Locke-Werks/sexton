// SPDX-License-Identifier: GPL-3.0-or-later
#include "protocol.h"

#include <cstring>

static_assert(sizeof(wchar_t) == 2, "the wire format carries UTF-16 code units");

namespace sexton::files::wire {

bool IsKnownOp(std::uint16_t op)
{
    return op >= static_cast<std::uint16_t>(Op::Hello) && op <= static_cast<std::uint16_t>(Op::DropInto);
}

// ---------------------------------------------------------------------------
// Writer / Reader
// ---------------------------------------------------------------------------

void Writer::u8(std::uint8_t v)
{
    buf_.push_back(v);
}

void Writer::u16(std::uint16_t v)
{
    buf_.push_back(static_cast<std::uint8_t>(v));
    buf_.push_back(static_cast<std::uint8_t>(v >> 8));
}

void Writer::u32(std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        buf_.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

void Writer::u64(std::uint64_t v)
{
    for (int i = 0; i < 8; ++i) {
        buf_.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

void Writer::str(const std::wstring& s)
{
    u32(static_cast<std::uint32_t>(s.size()));
    for (wchar_t c : s) {
        u16(static_cast<std::uint16_t>(c));
    }
}

void Writer::bytes(const std::vector<std::uint8_t>& b)
{
    u32(static_cast<std::uint32_t>(b.size()));
    buf_.insert(buf_.end(), b.begin(), b.end());
}

bool Reader::u8(std::uint8_t& v)
{
    if (remaining() < 1) {
        return false;
    }
    v = *p_++;
    return true;
}

bool Reader::u16(std::uint16_t& v)
{
    if (remaining() < 2) {
        return false;
    }
    v = static_cast<std::uint16_t>(p_[0] | (p_[1] << 8));
    p_ += 2;
    return true;
}

bool Reader::u32(std::uint32_t& v)
{
    if (remaining() < 4) {
        return false;
    }
    v = 0;
    for (int i = 0; i < 4; ++i) {
        v |= static_cast<std::uint32_t>(p_[i]) << (8 * i);
    }
    p_ += 4;
    return true;
}

bool Reader::i32(std::int32_t& v)
{
    std::uint32_t u = 0;
    if (!u32(u)) {
        return false;
    }
    v = static_cast<std::int32_t>(u);
    return true;
}

bool Reader::u64(std::uint64_t& v)
{
    if (remaining() < 8) {
        return false;
    }
    v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<std::uint64_t>(p_[i]) << (8 * i);
    }
    p_ += 8;
    return true;
}

bool Reader::str(std::wstring& s, std::uint32_t max_units)
{
    std::uint32_t n = 0;
    if (!u32(n) || n > max_units || remaining() / 2 < n) {
        return false;
    }
    s.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        s[i] = static_cast<wchar_t>(p_[0] | (p_[1] << 8));
        p_ += 2;
    }
    return true;
}

bool Reader::bytes(std::vector<std::uint8_t>& b, std::uint32_t max_size)
{
    std::uint32_t n = 0;
    if (!u32(n) || n > max_size || remaining() < n) {
        return false;
    }
    b.assign(p_, p_ + n);
    p_ += n;
    return true;
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

std::vector<std::uint8_t> Frame(std::uint32_t id, Op op, std::uint16_t flags,
                                const std::vector<std::uint8_t>& payload)
{
    Writer w;
    w.u32(static_cast<std::uint32_t>(8 + payload.size()));
    w.u32(id);
    w.u16(static_cast<std::uint16_t>(op));
    w.u16(flags);
    std::vector<std::uint8_t> out = w.take();
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

bool ParseHeader(const std::uint8_t* data, std::size_t size, Header& out)
{
    if (size < kHeaderSize) {
        return false;
    }
    Reader r(data, kHeaderSize);
    std::uint16_t op = 0;
    if (!r.u32(out.length) || !r.u32(out.id) || !r.u16(op) || !r.u16(out.flags)) {
        return false;
    }
    if (out.length < 8 || out.length > kMaxFrame || !IsKnownOp(op)) {
        return false;
    }
    out.op = static_cast<Op>(op);
    return true;
}

bool ParseReply(const Header& h, const std::uint8_t* payload, std::size_t size, Reply& out)
{
    if (!(h.flags & kReply)) {
        return false;
    }
    Reader r(payload, size);
    if (!r.i32(out.status)) {
        return false;
    }
    out.id = h.id;
    out.op = h.op;
    out.payload.assign(payload + 4, payload + size);
    return true;
}

std::vector<std::uint8_t> ReplyFrame(std::uint32_t id, Op op, std::int32_t status,
                                     const std::vector<std::uint8_t>& body)
{
    Writer w;
    w.i32(status);
    std::vector<std::uint8_t> payload = w.take();
    if (status >= 0) {
        payload.insert(payload.end(), body.begin(), body.end());
    }
    return Frame(id, op, kReply, payload);
}

// ---------------------------------------------------------------------------
// Payloads
// ---------------------------------------------------------------------------

void HelloReply::write(Writer& w) const
{
    w.u32(version);
    w.u32(pid);
}

bool HelloReply::read(Reader& r)
{
    return r.u32(version) && r.u32(pid) && r.atEnd();
}

void ImageRequest::write(Writer& w) const
{
    w.str(path);
    w.u32(size);
    w.u32(flags);
}

bool ImageRequest::read(Reader& r)
{
    return r.str(path) && r.u32(size) && r.u32(flags) && r.atEnd() && size > 0
        && size <= kMaxImageSide && !path.empty();
}

void Pixels::write(Writer& w) const
{
    w.u32(width);
    w.u32(height);
    w.bytes(bgra);
}

bool Pixels::read(Reader& r)
{
    if (!r.u32(width) || !r.u32(height)) {
        return false;
    }
    if (width > kMaxImageSide || height > kMaxImageSide) {
        return false;
    }
    if (!r.bytes(bgra, kMaxImageSide * kMaxImageSide * 4)) {
        return false;
    }
    // Empty is a legal "no image"; anything else must be exactly w*h*4.
    if (width == 0 || height == 0) {
        return bgra.empty();
    }
    return bgra.size() == std::size_t{width} * height * 4;
}

void PathsRequest::write(Writer& w) const
{
    w.u32(static_cast<std::uint32_t>(paths.size()));
    for (const auto& p : paths) {
        w.str(p);
    }
}

bool PathsRequest::read(Reader& r)
{
    std::uint32_t n = 0;
    if (!r.u32(n) || n == 0 || n > kMaxPaths) {
        return false;
    }
    paths.resize(n);
    for (auto& p : paths) {
        if (!r.str(p) || p.empty()) {
            return false;
        }
    }
    return r.atEnd();
}

void MenuRequest::write(Writer& w) const
{
    w.u32(flags);
    w.u32(static_cast<std::uint32_t>(paths.size()));
    for (const auto& p : paths) {
        w.str(p);
    }
}

bool MenuRequest::read(Reader& r)
{
    std::uint32_t n = 0;
    if (!r.u32(flags) || !r.u32(n) || n == 0 || n > kMaxPaths) {
        return false;
    }
    paths.resize(n);
    for (auto& p : paths) {
        if (!r.str(p) || p.empty()) {
            return false;
        }
    }
    return r.atEnd();
}

void MenuItem::write(Writer& w) const
{
    w.u32(id);
    w.u32(flags);
    w.str(text);
    w.str(verb);
    icon.write(w);
    w.u32(static_cast<std::uint32_t>(children.size()));
    for (const auto& c : children) {
        c.write(w);
    }
}

bool MenuItem::read(Reader& r, int depth)
{
    if (depth > kMaxMenuDepth) {
        return false;
    }
    std::uint32_t n = 0;
    if (!r.u32(id) || !r.u32(flags) || !r.str(text, 4096) || !r.str(verb, 1024) || !icon.read(r)
        || !r.u32(n) || n > kMaxMenuItems) {
        return false;
    }
    children.resize(n);
    for (auto& c : children) {
        if (!c.read(r, depth + 1)) {
            return false;
        }
    }
    return true;
}

void MenuReply::write(Writer& w) const
{
    w.u64(token);
    w.u32(static_cast<std::uint32_t>(items.size()));
    for (const auto& i : items) {
        i.write(w);
    }
}

bool MenuReply::read(Reader& r)
{
    std::uint32_t n = 0;
    if (!r.u64(token) || !r.u32(n) || n > kMaxMenuItems) {
        return false;
    }
    items.resize(n);
    for (auto& i : items) {
        if (!i.read(r, 1)) {
            return false;
        }
    }
    return r.atEnd();
}

void InvokeMenuRequest::write(Writer& w) const
{
    w.u64(token);
    w.u32(id);
    w.i32(x);
    w.i32(y);
}

bool InvokeMenuRequest::read(Reader& r)
{
    return r.u64(token) && r.u32(id) && r.i32(x) && r.i32(y) && r.atEnd();
}

void OpenWithReply::write(Writer& w) const
{
    w.u64(token);
    w.u32(static_cast<std::uint32_t>(handlers.size()));
    for (const auto& h : handlers) {
        w.u32(h.index);
        w.str(h.name);
        w.str(h.id);
        w.u8(h.recommended ? 1 : 0);
        h.icon.write(w);
    }
}

bool OpenWithReply::read(Reader& r)
{
    std::uint32_t n = 0;
    if (!r.u64(token) || !r.u32(n) || n > kMaxMenuItems) {
        return false;
    }
    handlers.resize(n);
    for (auto& h : handlers) {
        std::uint8_t rec = 0;
        if (!r.u32(h.index) || !r.str(h.name, 4096) || !r.str(h.id, 4096) || !r.u8(rec)
            || !h.icon.read(r)) {
            return false;
        }
        h.recommended = rec != 0;
    }
    return r.atEnd();
}

void OpenWithInvokeRequest::write(Writer& w) const
{
    w.u64(token);
    w.u32(index);
    w.u32(static_cast<std::uint32_t>(paths.size()));
    for (const auto& p : paths) {
        w.str(p);
    }
}

bool OpenWithInvokeRequest::read(Reader& r)
{
    std::uint32_t n = 0;
    if (!r.u64(token) || !r.u32(index) || !r.u32(n) || n == 0 || n > kMaxPaths) {
        return false;
    }
    paths.resize(n);
    for (auto& p : paths) {
        if (!r.str(p) || p.empty()) {
            return false;
        }
    }
    return r.atEnd();
}

void ExecuteRequest::write(Writer& w) const
{
    w.str(path);
    w.str(verb);
}

bool ExecuteRequest::read(Reader& r)
{
    return r.str(path) && r.str(verb, 256) && r.atEnd() && !path.empty();
}

void VerbRequest::write(Writer& w) const
{
    w.str(verb);
    w.u32(static_cast<std::uint32_t>(paths.size()));
    for (const auto& p : paths) {
        w.str(p);
    }
}

bool VerbRequest::read(Reader& r)
{
    std::uint32_t n = 0;
    if (!r.str(verb, 256) || verb.empty() || !r.u32(n) || n == 0 || n > kMaxPaths) {
        return false;
    }
    paths.resize(n);
    for (auto& p : paths) {
        if (!r.str(p) || p.empty()) {
            return false;
        }
    }
    return r.atEnd();
}

void DropRequest::write(Writer& w) const
{
    w.str(target);
    w.u32(effect);
    w.u32(static_cast<std::uint32_t>(paths.size()));
    for (const auto& p : paths) {
        w.str(p);
    }
    w.bytes(idList);
}

bool DropRequest::read(Reader& r)
{
    std::uint32_t n = 0;
    if (!r.str(target) || target.empty() || !r.u32(effect) || !r.u32(n) || n > kMaxPaths) {
        return false;
    }
    // Exactly one of copy, move and link.
    if (effect != 1 && effect != 2 && effect != 4) {
        return false;
    }
    paths.resize(n);
    for (auto& p : paths) {
        if (!r.str(p) || p.empty()) {
            return false;
        }
    }
    if (!r.bytes(idList, kMaxIdListBytes)) {
        return false;
    }
    return r.atEnd() && (!paths.empty() || !idList.empty());
}

bool IsValidPipeName(const std::wstring& name)
{
    const std::wstring prefix = kPipePrefix;
    if (name.size() != prefix.size() + 32 || name.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    for (std::size_t i = prefix.size(); i < name.size(); ++i) {
        const wchar_t c = name[i];
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) {
            return false;
        }
    }
    return true;
}

}  // namespace sexton::files::wire
