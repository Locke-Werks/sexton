// SPDX-License-Identifier: GPL-3.0-or-later
// Non-media parsers written for Sexton in Strata's parser shape, one file
// each, so they can be upstreamed into Strata's parsers/ unchanged.
#pragma once

#include <memory>
#include <string>

#include "strata/pipeline.hpp"

namespace strata {

std::unique_ptr<ContainerParser> makePeParser();      // pe.cpp
std::unique_ptr<ContainerParser> makeZipParser();     // zip.cpp
std::unique_ptr<ContainerParser> makePdfParser();     // pdf.cpp
std::unique_ptr<ContainerParser> makeJpegParser();    // image.cpp
std::unique_ptr<ContainerParser> makePngParser();     // image.cpp
std::unique_ptr<ContainerParser> makeTiffParser();    // tiff.cpp (TIFF, CR2, NEF, ARW, DNG)
std::unique_ptr<ContainerParser> makeSqliteParser();  // sqlite.cpp
std::unique_ptr<ContainerParser> makeGgufParser();    // gguf.cpp

ParserList makeDocumentParsers();

// Shared by the JPEG (EXIF) and TIFF parsers: walks a TIFF structure that
// starts at `base` and adds IFD nodes under `parent`. Records the largest
// embedded JPEG it finds as the preview.
void parseTiffStructure(const ByteSource& src, Analysis& a, Node& parent, uint64_t base, uint64_t end);

// Bytes at `off` equal `lit`.
bool matchAt(const ByteSource& src, uint64_t off, std::string_view lit);
std::string hexU64(uint64_t v);

}  // namespace strata
