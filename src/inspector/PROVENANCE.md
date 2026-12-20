# Provenance

Strata: ``, remote `Locke-Werks/strata`, commit `f0268c9`. GPLv3.

| File here | Source | Changes |
| --- | --- | --- |
| strata/include/strata/model.hpp | core/include/strata/model.hpp | SPDX line added |
| strata/src/model.cpp | core/src/model.cpp | SPDX line added |
| strata/include/strata/bytesource.hpp | core/include/strata/bytesource.hpp | SPDX line; `ByteSource::openFile` removed (memory mapping not used in Sexton) |
| strata/src/bytesource.cpp | core/src/bytesource.cpp | SPDX line; `MappedFile` and `openFile` removed |
| strata/include/strata/pipeline.hpp | core/include/strata/pipeline.hpp | cut to `Options`, `ContainerParser`, `ParserList`; adds `setPreview` |

Written for Sexton in Strata's parser shape, to be upstreamed into Strata's `parsers/`:
`strata/parsers/{pe,zip,pdf,image,tiff,sqlite,gguf,registry}.cpp`, `parsers.hpp`.
Embedded previews are reported through `Analysis::tags` (`preview.offset`, `preview.size`, `preview.format`), so Strata's model does not change shape.
