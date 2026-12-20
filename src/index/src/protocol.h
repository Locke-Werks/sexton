// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Wire format over the message-mode pipe. Request and reply are one message each:
//   request: u32 op, u32 len, payload[len]
//   reply:   u32 status, u32 len, payload[len]
// Integers are little-endian; strings are UTF-16 with an explicit u16 length.

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace sexton::index::proto {

inline constexpr uint32_t kMaxPayload = 64 * 1024;          // request cap (M6)
inline constexpr uint32_t kMaxReply = 4 * 1024 * 1024;

enum Op : uint32_t { opSearch = 1, opRecordOpen = 2, opFolderSize = 3, opJustLanded = 4, opStatus = 5, opSearchEx = 6 };
enum Status : uint32_t { stOk = 0, stNotFound = 1, stBadRequest = 2 };

// search:      u32 limit, u16 n, wchar[n] query            -> results
// recordOpen:  u16 n, wchar[n] path                        -> empty (always ok)
// folderSize:  u16 n, wchar[n] path                        -> u64 size | stNotFound
// justLanded:  u32 n                                       -> results
// searchEx:    u32 limit, u8 mode, u16 n, wchar[n] query   -> u8 partial, u16 n, wchar[n] error, results
// status:      empty                                       -> u16 n, wchar[n] text
// results:     u32 count, then per result
//              u64 size, i64 modified, u32 attrs, u8 strong, u16 n, wchar[n] path

class Out {
public:
    std::vector<uint8_t> b;
    template <class T>
    void put(T v) {
        size_t o = b.size();
        b.resize(o + sizeof v);
        std::memcpy(b.data() + o, &v, sizeof v);
    }
    void str(std::wstring_view s) {
        if (s.size() > 0xFFFF) s = s.substr(0, 0xFFFF);
        put<uint16_t>(uint16_t(s.size()));
        size_t o = b.size();
        b.resize(o + s.size() * 2);
        std::memcpy(b.data() + o, s.data(), s.size() * 2);
    }
};

class In {
public:
    In(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    template <class T>
    bool get(T& v) {
        if (n_ - o_ < sizeof v) return false;
        std::memcpy(&v, p_ + o_, sizeof v);
        o_ += sizeof v;
        return true;
    }
    bool str(std::wstring& s) {
        uint16_t n;
        if (!get(n) || n_ - o_ < size_t(n) * 2) return false;
        s.resize(n);
        std::memcpy(s.data(), p_ + o_, size_t(n) * 2);
        o_ += size_t(n) * 2;
        return true;
    }
    bool done() const { return o_ == n_; }
private:
    const uint8_t* p_;
    size_t n_, o_ = 0;
};

}  // namespace sexton::index::proto
