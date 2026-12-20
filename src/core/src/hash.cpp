// SPDX-License-Identifier: GPL-3.0-or-later
#include "hash.h"
#include "win.h"

#include <bcrypt.h>

namespace sexton::core {

Hasher::Hasher(bool blake, bool sha) : blake_(blake)
{
    if (blake_) {
        blake3_hasher_init(&b3_);
    }
    if (sha && BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg_, &sha_, nullptr, 0, nullptr, 0, 0) != 0) {
            sha_ = nullptr;
        }
    }
}

Hasher::~Hasher()
{
    if (sha_) {
        BCryptDestroyHash(sha_);
    }
    if (alg_) {
        BCryptCloseAlgorithmProvider(alg_, 0);
    }
}

void Hasher::update(const void* data, size_t n)
{
    if (blake_) {
        blake3_hasher_update(&b3_, data, n);
    }
    if (sha_) {
        BCryptHashData(sha_, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(n), 0);
    }
}

QByteArray Hasher::blake3() const
{
    if (!blake_) {
        return {};
    }
    QByteArray out(BLAKE3_OUT_LEN, Qt::Uninitialized);
    blake3_hasher_finalize(&b3_, reinterpret_cast<uint8_t*>(out.data()), BLAKE3_OUT_LEN);
    return out;
}

QByteArray Hasher::sha256()
{
    if (!sha_) {
        return {};
    }
    QByteArray out(32, Qt::Uninitialized);
    BCryptFinishHash(sha_, reinterpret_cast<PUCHAR>(out.data()), 32, 0);
    BCryptDestroyHash(sha_);
    sha_ = nullptr;
    return out;
}

QByteArray hashBytes(const QByteArray& data, HashKind kind)
{
    Hasher h(kind == HashKind::Blake3, kind == HashKind::Sha256);
    h.update(data.constData(), static_cast<size_t>(data.size()));
    return kind == HashKind::Blake3 ? h.blake3() : h.sha256();
}

QByteArray hashFile(const QString& path, HashKind kind, bool unbuffered)
{
    constexpr DWORD kChunk = 1 << 20;  // a multiple of every sector size
    DWORD flags = FILE_FLAG_SEQUENTIAL_SCAN;
    HANDLE f = INVALID_HANDLE_VALUE;
    if (unbuffered) {
        f = CreateFileW(Wide(path), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    }
    if (f == INVALID_HANDLE_VALUE) {
        f = CreateFileW(Wide(path), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, flags, nullptr);
    }
    if (f == INVALID_HANDLE_VALUE) {
        return {};
    }
    // NO_BUFFERING wants a sector-aligned buffer; VirtualAlloc is page aligned.
    void* buf = VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    Hasher h(kind == HashKind::Blake3, kind == HashKind::Sha256);
    DWORD got = 0;
    bool ok = true;
    while ((ok = ReadFile(f, buf, kChunk, &got, nullptr)) && got) {
        h.update(buf, got);
    }
    VirtualFree(buf, 0, MEM_RELEASE);
    CloseHandle(f);
    if (!ok) {
        return {};
    }
    return kind == HashKind::Blake3 ? h.blake3() : h.sha256();
}

}  // namespace sexton::core
