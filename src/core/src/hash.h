// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sexton/core.h"

#include "blake3.h"

#include <windows.h>

#include <bcrypt.h>

namespace sexton::core {

// BLAKE3 always (fast enough to run on every copy), SHA-256 when asked for:
// some people check copies against a published SHA-256.
class Hasher {
public:
    Hasher(bool blake, bool sha);
    ~Hasher();
    Hasher(const Hasher&) = delete;
    Hasher& operator=(const Hasher&) = delete;

    void update(const void* data, size_t n);
    QByteArray blake3() const;
    QByteArray sha256();

private:
    bool blake_;
    blake3_hasher b3_{};
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE sha_ = nullptr;
};

}  // namespace sexton::core
