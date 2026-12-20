// SPDX-License-Identifier: GPL-3.0-or-later
// GGUF model files: header, metadata key/values, tensor table, tensor data.
#include <algorithm>
#include <format>

#include "parsers.hpp"

namespace strata {
namespace {

const char* ggmlType(uint32_t t) {
    static const char* names[] = {"f32", "f16", "q4_0", "q4_1", "q4_2", "q4_3", "q5_0", "q5_1", "q8_0", "q8_1",
                                  "q2_k", "q3_k", "q4_k", "q5_k", "q6_k", "q8_k", "iq2_xxs", "iq2_xs", "iq3_xxs",
                                  "iq1_s", "iq4_nl", "iq3_s", "iq2_s", "iq4_xs", "i8", "i16", "i32", "i64", "f64",
                                  "iq1_m", "bf16"};
    return t < std::size(names) ? names[t] : "other";
}

class GgufParser final : public ContainerParser {
public:
    std::string_view id() const override { return "gguf"; }
    int probe(const ByteSource& src) const override { return matchAt(src, 0, "GGUF") ? 98 : 0; }

    void parse(const ByteSource& src, Analysis& a, const Options&) const override {
        const uint64_t size = src.size();
        a.root = std::make_unique<Node>();
        Node& root = *a.root;
        root.kind = "file";
        root.name = "gguf";
        root.range = {0, size};

        Reader r(src, 4, size);
        uint32_t version = r.u32le();
        bool v1 = version == 1;
        auto count = [&]() -> uint64_t { return v1 ? r.u32le() : r.u64le(); };
        uint64_t tensors = count(), kvs = count();
        Node& h = root.addChild("header", "header", {0, r.pos()}, r.pos());
        h.field("version", uint64_t{version}, {}, ByteRange{4, 4});
        h.field("tensors", tensors);
        h.field("metadata entries", kvs);
        if (!r.ok() || tensors > 1'000'000 || kvs > 1'000'000) {
            a.formatDetail = "gguf (damaged header)";
            return;
        }

        auto str = [&]() -> std::string {
            uint64_t n = count();
            if (n > (1u << 20)) {
                r.skip(n);
                return "(long string)";
            }
            return r.str(n);
        };
        uint64_t alignment = 32;
        std::string arch, name;
        uint64_t kvStart = r.pos();
        Node& meta = root.addChild("group", "metadata", {kvStart, 0});
        // Scalar reader shared by plain values and array elements.
        auto scalar = [&](uint32_t type) -> std::string {
            switch (type) {
                case 0: return std::to_string(r.u8());
                case 1: return std::to_string(static_cast<int8_t>(r.u8()));
                case 2: return std::to_string(r.u16le());
                case 3: return std::to_string(static_cast<int16_t>(r.u16le()));
                case 4: return std::to_string(r.u32le());
                case 5: return std::to_string(static_cast<int32_t>(r.u32le()));
                case 6: return std::format("{:g}", r.f32le());
                case 7: return r.u8() ? "true" : "false";
                case 8: return str();
                case 10: return std::to_string(r.u64le());
                case 11: return std::to_string(static_cast<int64_t>(r.u64le()));
                case 12: return std::format("{:g}", r.f64le());
                default: return "?";
            }
        };
        for (uint64_t i = 0; i < kvs && r.ok(); ++i) {
            uint64_t at = r.pos();
            std::string key = str();
            uint32_t type = r.u32le();
            std::string disp;
            if (type == 9) {
                uint32_t et = r.u32le();
                uint64_t n = v1 ? r.u32le() : r.u64le();
                if (et == 9) {
                    r.seek(r.end());  // nested arrays are not used in practice
                    break;
                }
                unsigned fixed = et <= 1 || et == 7 ? 1 : et <= 3 ? 2 : et <= 6 ? 4 : et <= 12 ? 8 : 0;
                std::string first;
                if (et == 8) {
                    for (uint64_t k = 0; k < n && r.ok(); ++k) {
                        std::string s = str();
                        if (k < 3) first += (k ? ", " : "") + s;
                    }
                } else {
                    for (uint64_t k = 0; k < std::min<uint64_t>(n, 3); ++k) first += (k ? ", " : "") + scalar(et);
                    if (n > 3) r.skip((n - 3) * fixed);
                }
                disp = std::format("[{}] {}{}", n, first, n > 3 ? ", ..." : "");
            } else {
                disp = scalar(type);
            }
            if (key == "general.alignment") alignment = std::max<uint64_t>(1, std::strtoull(disp.c_str(), nullptr, 10));
            if (key == "general.architecture") arch = disp;
            if (key == "general.name") name = disp;
            if (i < 4096) meta.field(key, disp, disp, ByteRange{at, r.pos() - at});
        }
        meta.range.size = r.pos() - kvStart;

        struct Tensor { std::string name; uint64_t offset; std::string shape; uint32_t type; };
        std::vector<Tensor> ts;
        uint64_t tiStart = r.pos();
        for (uint64_t i = 0; i < tensors && r.ok(); ++i) {
            Tensor t;
            t.name = str();
            uint32_t nd = r.u32le();
            for (uint32_t d = 0; d < nd && d < 8; ++d) t.shape += (d ? " x " : "") + std::to_string(v1 ? r.u32le() : r.u64le());
            t.type = r.u32le();
            t.offset = r.u64le();
            ts.push_back(std::move(t));
        }
        uint64_t tiEnd = r.pos();
        Node& table = root.addChild("table", "tensor table", {tiStart, tiEnd - tiStart});
        table.field("tensors", uint64_t{ts.size()});
        uint64_t dataStart = (tiEnd + alignment - 1) / alignment * alignment;
        if (dataStart < size) {
            Node& data = root.addChild("data", "tensor data", {dataStart, size - dataStart});
            std::sort(ts.begin(), ts.end(), [](const Tensor& x, const Tensor& y) { return x.offset < y.offset; });
            for (size_t i = 0; i < ts.size() && i < 20000; ++i) {
                uint64_t from = dataStart + ts[i].offset;
                uint64_t to = i + 1 < ts.size() ? dataStart + ts[i + 1].offset : size;
                if (from >= size || to < from) continue;
                Node& n = data.addChild("tensor", ts[i].name, {from, std::min(to, size) - from});
                n.field("type", uint64_t{ts[i].type}, ggmlType(ts[i].type));
                n.field("shape", ts[i].shape);
            }
        }
        if (!r.ok())
            a.addDiagnostic({"gguf-truncated", Severity::Error, "header runs past the end of the file",
                             "the download is incomplete; loaders will refuse it", {}, {}, -1},
                            &root);
        a.formatDetail = std::format("gguf v{}{}{}", version, arch.empty() ? "" : ", " + arch, name.empty() ? "" : ", " + name);
    }
};

}  // namespace

std::unique_ptr<ContainerParser> makeGgufParser() { return std::make_unique<GgufParser>(); }

}  // namespace strata
