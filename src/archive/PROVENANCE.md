# Provenance

No code in `src/archive` was copied from Ossuary, Strata or Ring0.

## third_party/nanazip

Vendored from https://github.com/M2Team/NanaZip, commit
`4dde0560f9926016248a9c7fdc23709f0a99b15e` (2026-12-19).

| Sexton path | Upstream path |
| --- | --- |
| `core/SevenZip/C`, `core/SevenZip/CPP` | `NanaZip.Core/SevenZip/C`, `NanaZip.Core/SevenZip/CPP` (only the files `NanaZip.Core.vcxproj` compiles, plus every header) |
| `core/Extensions/ZSCodecs` | `NanaZip.Core/Extensions/ZSCodecs` |
| `core/SevenZip/CPP/7zip/Archive/Archive2.def` | same |
| `codecs/Zstandard`, `codecs/LZ4`, `codecs/xxHash` | `NanaZip.Codecs/Zstandard`, `NanaZip.Codecs/LZ4`, `NanaZip.Codecs/xxHash` |
| `NanaZip-License.md` | `License.md` |
| `7-Zip-License.txt` | `License.txt` from an installed 7-Zip (NanaZip does not ship the 7-Zip licence text) |

Written for Sexton: `third_party/nanazip/CMakeLists.txt`, `sources.cmake`
(generated from the vcxproj source list), and `shim/K7Base.h`, which replaces
NanaZip's K7Base DLL (codec group policy) with "every codec allowed".

Not vendored: the x64 assembly (C fallbacks are compiled instead), K7Base,
Mile.Mobility, and NanaZip.ZS.Codecs (Brotli, Lizard, LZ5, Kanzi), which
upstream builds as a separate DLL.
