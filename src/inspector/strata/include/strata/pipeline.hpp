// SPDX-License-Identifier: GPL-3.0-or-later
// Parser interface from Strata's pipeline, vendored without the codec, role
// and diagnostic stages (Sexton has no use for them and they pull in libav).
// ContainerParser and Options are unchanged so parsers written here drop into
// Strata's parsers/ directory as they are.
#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "strata/bytesource.hpp"
#include "strata/model.hpp"

namespace strata {

struct Options {
    bool frameIndex = true;
    bool decodeCodec = true;
    uint64_t lazyThreshold = 64 * 1024 * 1024;
};

class ContainerParser {
public:
    virtual ~ContainerParser() = default;
    [[nodiscard]] virtual std::string_view id() const = 0;
    // 0 = not this format, 100 = certain. Look only at the first few KB.
    [[nodiscard]] virtual int probe(const ByteSource& src) const = 0;
    // Builds analysis.root. Must not throw on malformed input.
    virtual void parse(const ByteSource& src, Analysis& out, const Options& opt) const = 0;
};

using ParserList = std::vector<std::unique_ptr<ContainerParser>>;

// Embedded previews are reported through Analysis::tags so the model does not
// change shape: "preview.offset", "preview.size" (decimal) and
// "preview.format" ("jpeg", "png", "ico-dib"). Strata's GUI can ignore them.
void setPreview(Analysis& a, ByteRange r, std::string_view format);

}  // namespace strata
