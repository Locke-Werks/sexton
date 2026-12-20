// SPDX-License-Identifier: GPL-3.0-or-later
#include "semantic.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <cstring>

namespace sexton::index {

namespace {

bool isAlnum(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80; }
bool isDigit(unsigned char c) { return c >= '0' && c <= '9'; }

}  // namespace

bool Model2Vec::load(const std::wstring& file, std::wstring* error) {
    auto fail = [&](const wchar_t* why) {
        if (error) *error = why;
        dim_ = 0;
        return false;
    };
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(L"model file not found");
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    if (sz.QuadPart < 20 || sz.QuadPart > (1ll << 30)) {
        CloseHandle(h);
        return fail(L"model file has a bad size");
    }
    std::vector<uint8_t> raw(size_t(sz.QuadPart));
    DWORD got = 0;
    size_t off = 0;
    while (off < raw.size()) {
        DWORD want = DWORD(std::min<size_t>(raw.size() - off, 1u << 26));
        if (!ReadFile(h, raw.data() + off, want, &got, nullptr) || got == 0) break;
        off += got;
    }
    CloseHandle(h);
    if (off != raw.size()) return fail(L"model file read failed");

    size_t p = 0;
    auto take = [&](void* dst, size_t n) {
        if (raw.size() - p < n) return false;
        std::memcpy(dst, raw.data() + p, n);
        p += n;
        return true;
    };
    char magic[4];
    uint32_t version = 0, count = 0, dim = 0, unk = 0;
    if (!take(magic, 4) || std::memcmp(magic, "SXM2", 4) != 0 || !take(&version, 4) || version != 1 ||
        !take(&count, 4) || !take(&dim, 4) || !take(&unk, 4))
        return fail(L"model file header is not SXM2 v1");
    if (count == 0 || count > 65535 || dim == 0 || dim > 4096 || unk >= count) return fail(L"model file shape");
    vocab_.clear();
    vocab_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t n = 0;
        if (!take(&n, 1) || raw.size() - p < n) return fail(L"model vocabulary truncated");
        std::string t(reinterpret_cast<const char*>(raw.data() + p), n);
        p += n;
        if (!t.empty()) vocab_.emplace(std::move(t), uint16_t(i));
    }
    scale_.resize(count);
    rows_.resize(size_t(count) * dim);
    if (!take(scale_.data(), count * 4ull) || !take(rows_.data(), rows_.size()) || p != raw.size())
        return fail(L"model matrix truncated");
    count_ = count;
    unk_ = uint16_t(unk);
    dim_ = dim;
    return true;
}

size_t Model2Vec::bytes() const {
    size_t v = 0;
    for (auto& [k, _] : vocab_) v += k.capacity() + 48;
    return rows_.size() + scale_.size() * 4 + v;
}

bool Model2Vec::tokenize(std::string_view word, std::vector<uint16_t>& ids) const {
    if (word.empty() || word.size() > 100) return false;
    size_t start = 0, before = ids.size();
    std::string key;
    while (start < word.size()) {
        size_t end = word.size();
        bool found = false;
        while (end > start) {
            key.assign(start == 0 ? "" : "##");
            key.append(word.substr(start, end - start));
            auto it = vocab_.find(key);
            if (it != vocab_.end()) {
                ids.push_back(it->second);
                found = true;
                break;
            }
            --end;
        }
        if (!found) {
            ids.resize(before);  // WordPiece: one unknown piece makes the whole word [UNK]
            return false;
        }
        start = end;
    }
    return ids.size() > before;
}

bool Model2Vec::embed(std::string_view text, std::vector<float>& out) const {
    out.assign(dim_, 0.0f);
    std::vector<uint16_t> ids;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && !isAlnum((unsigned char)text[i])) ++i;
        size_t b = i;
        while (i < text.size() && isAlnum((unsigned char)text[i])) ++i;
        if (i > b) tokenize(text.substr(b, i - b), ids);
    }
    if (ids.empty()) return false;
    for (uint16_t t : ids) {
        const int8_t* r = rows_.data() + size_t(t) * dim_;
        float s = scale_[t];
        for (uint32_t d = 0; d < dim_; ++d) out[d] += r[d] * s;
    }
    double n = 0;
    for (float v : out) n += double(v) * v;
    if (n <= 0) return false;
    float inv = float(1.0 / std::sqrt(n));
    for (float& v : out) v *= inv;
    return true;
}

void Model2Vec::tokenScores(const float* q, float* out, uint32_t b, uint32_t e) const {
    for (uint32_t t = b; t < e && t < count_; ++t) {
        const int8_t* r = rows_.data() + size_t(t) * dim_;
        float acc = 0;
        for (uint32_t d = 0; d < dim_; ++d) acc += q[d] * float(r[d]);
        out[t] = acc * scale_[t];
    }
}

float Model2Vec::sumNorm(const uint16_t* ids, size_t n) const {
    std::vector<float> s(dim_, 0.0f);
    for (size_t k = 0; k < n; ++k) {
        const int8_t* r = rows_.data() + size_t(ids[k]) * dim_;
        float sc = scale_[ids[k]];
        for (uint32_t d = 0; d < dim_; ++d) s[d] += r[d] * sc;
    }
    double a = 0;
    for (float v : s) a += double(v) * v;
    return float(std::sqrt(a));
}

void splitNameWords(std::string_view orig, std::string_view fold, bool sameLen,
                    const std::function<void(std::string_view)>& fn) {
    size_t i = 0, n = fold.size();
    while (i < n) {
        while (i < n && !isAlnum((unsigned char)fold[i])) ++i;
        size_t b = i;
        while (i < n && isAlnum((unsigned char)fold[i])) ++i;
        if (i == b) continue;
        // Inside one alphanumeric run: camelCase and long letter/digit changes.
        size_t s = b;
        for (size_t k = b + 1; k < i; ++k) {
            bool cut = false;
            if (sameLen) {
                char c = orig[k], p = orig[k - 1];
                if (c >= 'A' && c <= 'Z' && p >= 'a' && p <= 'z') cut = true;
            }
            bool cd = isDigit((unsigned char)fold[k]), pd = isDigit((unsigned char)fold[k - 1]);
            if (!cut && cd != pd) {
                size_t r = k;
                while (r < i && isDigit((unsigned char)fold[r]) == cd) ++r;
                if (k - s >= 3 && r - k >= 3) cut = true;
            }
            if (cut) {
                fn(fold.substr(s, k - s));
                s = k;
            }
        }
        fn(fold.substr(s, i - s));
    }
}

bool keepWord(std::string_view w) {
    if (w.size() < 2 || w.size() > 24) return false;
    size_t digits = 0;
    for (char c : w) digits += isDigit((unsigned char)c);
    if (digits == w.size()) return w.size() <= 4;
    // hex-like ids ("3fa9c2e1b0"): many digits mixed through letters
    return !(w.size() >= 8 && digits * 3 >= w.size());
}

namespace {

struct KindTable {
    std::unordered_map<std::string_view, std::vector<std::string_view>> byExt;
    std::vector<std::string_view> exts;
    KindTable() {
        auto add = [&](std::initializer_list<std::string_view> es, std::initializer_list<std::string_view> words) {
            for (auto e : es) {
                byExt[e] = words;
                exts.push_back(e);
            }
        };
        add({"jpg", "jpeg", "png", "gif", "bmp", "webp", "heic", "heif", "tif", "tiff", "raw", "cr2", "nef", "arw", "dng"},
            {"image", "photo", "picture"});
        add({"mp4", "mov", "mkv", "avi", "wmv", "webm", "m4v", "mts"}, {"video", "movie", "clip"});
        add({"mp3", "wav", "flac", "aac", "ogg", "m4a", "wma", "opus"}, {"audio", "music", "song"});
        add({"pdf", "doc", "docx", "odt", "rtf", "txt", "md", "pages"}, {"document"});
        add({"xls", "xlsx", "csv", "ods", "numbers"}, {"spreadsheet", "table"});
        add({"ppt", "pptx", "odp", "key"}, {"presentation", "slides"});
        add({"zip", "7z", "rar", "tar", "gz", "xz", "zst"}, {"archive", "compressed"});
        add({"eml", "msg"}, {"email", "mail"});
    }
};
const KindTable& kinds() {
    static const KindTable t;
    return t;
}

}  // namespace

const std::vector<std::string_view>& kindWordsFor(std::string_view ext) {
    static const std::vector<std::string_view> none;
    auto it = kinds().byExt.find(ext);
    return it == kinds().byExt.end() ? none : it->second;
}

const std::vector<std::string_view>& allKindExtensions() { return kinds().exts; }

}  // namespace sexton::index
