# Provenance: src/core

| File | Source | Notes |
| --- | --- | --- |
| third_party/blake3/blake3.h, blake3_impl.h, blake3.c, blake3_portable.c | BLAKE3 reference C implementation, https://github.com/BLAKE3-team/BLAKE3, tag 1.8.2, directory `c/` | Unmodified. Dual licensed CC0 / Apache-2.0 (LICENSE_CC0 copied beside them). Compiled as C++ (/TP). |
| third_party/blake3/LICENSE_CC0 | same repository, tag 1.8.2 | |
| src/blake3_dispatch_portable.cpp | written here | Replaces upstream `blake3_dispatch.c` (C-only, SIMD dispatch not built). |
| src/fs.cpp, `FileSystem::recycleSupport` | Sexton `src/app/files/file_operations.cpp` (`WouldRecycle`, `BitBucketValue`) | Split so the reason (no bin, too big) is known; uses the path's volume rather than its drive letter. |
