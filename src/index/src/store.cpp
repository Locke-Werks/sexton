// SPDX-License-Identifier: GPL-3.0-or-later
#include "internal.h"

#include <algorithm>
#include <condition_variable>
#include <thread>

namespace sexton::index {

// ---------------------------------------------------------------- names

std::string toUtf8(std::wstring_view s) {
    std::string out;
    if (s.empty()) return out;
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    out.resize(n);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring fromUtf8(std::string_view s) {
    std::wstring out;
    if (s.empty()) return out;
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    out.resize(n);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

bool foldName(std::wstring_view name, std::string& utf8, std::string& folded) {
    bool ascii = true;
    for (wchar_t c : name)
        if (c >= 0x80) { ascii = false; break; }
    if (ascii) {
        // The scan folds ~10M names; skipping the locale API for ASCII is most of the cost.
        utf8.resize(name.size());
        folded.resize(name.size());
        for (size_t i = 0; i < name.size(); ++i) {
            char c = (char)name[i];
            utf8[i] = c;
            folded[i] = (c >= 'A' && c <= 'Z') ? char(c + 32) : c;
        }
        return true;
    }
    utf8 = toUtf8(name);
    std::wstring low(name);
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, name.data(), (int)name.size(), low.data(),
                  (int)low.size(), nullptr, nullptr, 0);
    folded = toUtf8(low);
    return false;
}

std::string foldQuery(std::wstring_view s) {
    std::string a, f;
    foldName(s, a, f);
    return f;
}

// ---------------------------------------------------------------- entries

static uint32_t poolAppend(std::string& pool, const std::string& s) {
    uint32_t off = (uint32_t)pool.size();
    pool.append(s);
    return off;
}

static void storeName(VolumeData& d, uint32_t idx, std::wstring_view name) {
    std::string utf8, folded;
    bool same = foldName(name, utf8, folded);
    if (utf8.size() > 0xFFFF) utf8.resize(0xFFFF);
    if (folded.size() > 0xFFFF) folded.resize(0xFFFF);
    uint32_t off = poolAppend(d.pool, utf8);
    d.nameOff[idx] = off;
    d.nameLen[idx] = (uint16_t)utf8.size();
    if (folded == utf8) {
        d.foldOff[idx] = off;  // already lowercase: share the bytes
    } else {
        d.foldOff[idx] = poolAppend(d.pool, folded);
    }
    d.foldLen[idx] = (uint16_t)folded.size();
    if (same) d.flags[idx] |= fSameLen; else d.flags[idx] &= ~fSameLen;
}

uint32_t appendEntry(VolumeData& d, uint32_t record, uint16_t seq, uint32_t parentIdx,
                     std::wstring_view name, uint64_t size, uint32_t mtime, uint32_t ctime,
                     uint32_t attrs, uint32_t secId, bool isDir) {
    uint32_t idx = (uint32_t)d.rec.size();
    d.rec.push_back(record);
    d.seq.push_back(seq);
    d.nameOff.push_back(0);
    d.foldOff.push_back(0);
    d.nameLen.push_back(0);
    d.foldLen.push_back(0);
    d.parent.push_back(parentIdx);
    d.size.push_back(isDir ? 0 : size);
    d.mtime.push_back(mtime);
    d.ctime.push_back(ctime);
    d.attrs.push_back(attrs);
    d.secId.push_back(secId);
    d.flags.push_back(uint8_t(fUsed | (isDir ? fDir : 0)));
    storeName(d, idx, name);
    if (record >= d.recToIdx.size()) d.recToIdx.resize(size_t(record) + 1, kNone);
    d.recToIdx[record] = idx;
    return idx;
}

void setName(VolumeData& d, uint32_t idx, std::wstring_view name) { storeName(d, idx, name); }

static std::string_view folded(const VolumeData& d, uint32_t i) {
    return {d.pool.data() + d.foldOff[i], d.foldLen[i]};
}

bool isSinkName(std::string_view n, std::string_view parentN) {
    static const std::string_view names[] = {
        "bin", "obj", "target", "build", "dist", "out", "node_modules", ".cargo", ".npm",
        ".nuget", "winsxs", "temp", "tmp", "pip-cache", "$recycle.bin"};
    for (auto s : names)
        if (n == s) return true;
    if (n == "cache" && parentN == "pip") return true;  // %LocalAppData%\pip\cache
    return false;
}

void computeSinkOne(VolumeData& d, uint32_t i) {
    bool self = false;
    if (d.flags[i] & fDir) {
        uint32_t p = d.parent[i];
        self = isSinkName(folded(d, i), p == kNone ? std::string_view{} : folded(d, p));
    }
    if (self) d.flags[i] |= fSinkSelf; else d.flags[i] &= ~fSinkSelf;
    uint32_t p = d.parent[i];
    bool sink = self || (p != kNone && (d.flags[p] & fSink));
    if (sink) d.flags[i] |= fSink; else d.flags[i] &= ~fSink;
}

void computeSinkAll(VolumeData& d) {
    const size_t n = d.count();
    std::vector<uint8_t> state(n, 0);  // 0 unknown, 1 done
    std::vector<uint32_t> chain;
    for (uint32_t i = 0; i < n; ++i) {
        if (state[i]) continue;
        chain.clear();
        uint32_t c = i;
        while (c != kNone && !state[c] && chain.size() < kMaxDepth) {
            chain.push_back(c);
            c = d.parent[c];
        }
        for (size_t k = chain.size(); k-- > 0;) {
            computeSinkOne(d, chain[k]);
            state[chain[k]] = 1;
        }
    }
}

void addUpChain(VolumeData& d, uint32_t p, int64_t delta) {
    if (delta == 0) return;
    for (int depth = 0; p != kNone && depth < kMaxDepth; ++depth) {
        d.size[p] = uint64_t(int64_t(d.size[p]) + delta);
        p = d.parent[p];
    }
}

void computeFolderSizes(VolumeData& d) {
    const size_t n = d.count();
    for (uint32_t i = 0; i < n; ++i)
        if ((d.flags[i] & fDir)) d.size[i] = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if ((d.flags[i] & (fUsed | fDir)) != fUsed || d.size[i] == 0) continue;
        addUpChain(d, d.parent[i], (int64_t)d.size[i]);
    }
}

void removeEntry(VolumeData& d, uint32_t idx) {
    if (!(d.flags[idx] & fUsed)) return;
    addUpChain(d, d.parent[idx], -(int64_t)d.size[idx]);
    d.flags[idx] &= ~fUsed;
    if (d.rec[idx] < d.recToIdx.size() && d.recToIdx[d.rec[idx]] == idx) d.recToIdx[d.rec[idx]] = kNone;
    d.frecency.erase(idx);
}

std::wstring buildPath(const Volume& v, uint32_t idx) {
    const VolumeData& d = v.d;
    uint32_t chain[kMaxDepth];
    int n = 0;
    for (uint32_t c = idx; c != kNone && c != d.root && n < kMaxDepth; c = d.parent[c]) chain[n++] = c;
    std::string s;
    s.push_back(char(v.letter));
    s += ":";
    for (int k = n - 1; k >= 0; --k) {
        s.push_back('\\');
        s.append(d.pool.data() + d.nameOff[chain[k]], d.nameLen[chain[k]]);
    }
    if (n == 0) s.push_back('\\');
    return fromUtf8(s);
}

// ---------------------------------------------------------------- pool

namespace {
class Pool {
public:
    Pool() {
        unsigned n = std::max(1u, std::thread::hardware_concurrency());
        for (unsigned i = 1; i < n; ++i) workers_.emplace_back([this] { loop(); });
        threads_ = n;
    }
    ~Pool() {
        {
            std::lock_guard g(m_);
            quit_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) t.join();
    }
    void run(size_t tasks, const std::function<void(size_t)>& fn) {
        std::lock_guard serial(runMu_);
        {
            std::lock_guard g(m_);
            fn_ = &fn;
            tasks_ = tasks;
            next_ = 0;
            done_ = 0;
            ++gen_;
        }
        cv_.notify_all();
        work();
        std::unique_lock g(m_);
        doneCv_.wait(g, [&] { return done_ == tasks_; });
        fn_ = nullptr;
    }
    unsigned threads() const { return threads_; }

private:
    void work() {
        for (;;) {
            size_t t = next_.fetch_add(1);
            if (t >= tasks_) return;
            (*fn_)(t);
            std::lock_guard g(m_);
            if (++done_ == tasks_) doneCv_.notify_all();
        }
    }
    void loop() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock g(m_);
                cv_.wait(g, [&] { return quit_ || gen_ != seen; });
                if (quit_) return;
                seen = gen_;
            }
            work();
        }
    }
    std::vector<std::thread> workers_;
    std::mutex m_, runMu_;
    std::condition_variable cv_, doneCv_;
    const std::function<void(size_t)>* fn_ = nullptr;
    size_t tasks_ = 0;
    std::atomic<size_t> next_{0};
    size_t done_ = 0;
    uint64_t gen_ = 0;
    bool quit_ = false;
    unsigned threads_ = 1;
};
Pool& pool() {
    static Pool p;
    return p;
}
}  // namespace

void parallelFor(size_t tasks, const std::function<void(size_t)>& fn) {
    if (tasks == 0) return;
    if (tasks == 1) { fn(0); return; }
    pool().run(tasks, fn);
}
unsigned poolThreads() { return pool().threads(); }

// ---------------------------------------------------------------- access

struct AccessContext::Impl {
    HANDLE token = nullptr;
    std::mutex mu;
    std::unordered_map<uint64_t, bool> cache;  // (volume letter, secId, desired) -> allowed
};

AccessContext::AccessContext(void* token) : impl_(std::make_unique<Impl>()) { impl_->token = (HANDLE)token; }
AccessContext::~AccessContext() {
    if (impl_->token) CloseHandle(impl_->token);
}

bool accessAllowed(AccessContext* ctx, const Volume& v, uint32_t idx, uint32_t desired) {
    if (!ctx || !ctx->impl()->token) return true;
    auto* im = ctx->impl();
    uint32_t sid = v.d.secId[idx];
    uint64_t key = (uint64_t(v.letter) << 48) | (uint64_t(desired & 0xFFFF) << 32) | sid;
    {
        std::lock_guard g(im->mu);
        auto it = im->cache.find(key);
        if (it != im->cache.end()) return it->second;
    }
    bool ok = false;
    auto sd = v.d.sdMap.find(sid);
    if (sd != v.d.sdMap.end()) {  // unknown SD: fail closed
        GENERIC_MAPPING map{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
        alignas(8) uint8_t privBuf[256];
        DWORD privLen = sizeof privBuf;
        DWORD granted = 0;
        BOOL status = FALSE;
        auto* psd = (PSECURITY_DESCRIPTOR)(v.d.sdBlob.data() + sd->second.first);
        if (AccessCheck(psd, im->token, desired, &map, (PPRIVILEGE_SET)privBuf, &privLen, &granted, &status))
            ok = status != FALSE;
    }
    std::lock_guard g(im->mu);
    im->cache[key] = ok;
    return ok;
}

}  // namespace sexton::index

namespace sexton::index {

bool validRelativeSd(const uint8_t* sd, uint32_t len) {
    using Fn = BOOLEAN(NTAPI*)(PSECURITY_DESCRIPTOR, ULONG, SECURITY_INFORMATION);
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlValidRelativeSecurityDescriptor");
    if (!fn || len < 20) return false;
    return fn((PSECURITY_DESCRIPTOR)sd, len, 0) != FALSE;
}

}  // namespace sexton::index
