// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <vector>

#include "sexton/index.h"

namespace sexton::index {

// Decodes one request message and returns the reply message. Never opens a
// file on the caller's behalf (threat model M8); malformed input gets
// stBadRequest (M6).
std::vector<uint8_t> handleRequest(Index& index, AccessContext* access, const uint8_t* msg, size_t len);

}  // namespace sexton::index
