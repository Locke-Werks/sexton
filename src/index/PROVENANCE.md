# Third-party material in src/index

## RE2 (third_party/re2)

- Source: https://github.com/google/re2, tag `2022-06-01`, tarball unpacked unmodified.
- License: BSD-3-Clause (`third_party/re2/LICENSE`). Compatible with GPL-3.0-or-later.
- Used for regex search over names and paths in `src/index.cpp` (`searchRegex`).
- Why RE2 and not PCRE2 with JIT: RE2 matches in time linear in the subject
  with no backtracking, so a pattern anyone types into the search box (or
  sends down the pipe) cannot stall the service with catastrophic
  backtracking; PCRE2 would need match limits tuned per pattern. RE2's
  `FilteredRE2` also yields the literal atoms a pattern requires, which the
  scan checks with a substring search before running the matcher. This tag
  is the last one before RE2 took a dependency on Abseil, so it builds alone.
- No backreferences or lookaround, which RE2 rejects with a parse error that
  the search box shows.

## potion-retrieval-32M (model/sexton-names.sxm)

- Source: https://huggingface.co/minishlab/potion-retrieval-32M
  (`model.safetensors`, `tokenizer.json`), fetched 2026-12-19.
- License: MIT (model card `license: mit`). Tokenizer vocabulary from
  BAAI/bge-base-en-v1.5, MIT.
- Converted by `model/convert_model2vec.py` to int8 rows with a per-row scale
  (33 MB; the f32 original is 129 MB). Re-create with
  `python -I model/convert_model2vec.py <download dir> model/sexton-names.sxm`.
- Chosen over potion-base-8M after comparing both on file-name words: the
  retrieval model puts "w2"/"1099" near "tax" and "img"/"jpg" near "photo",
  which the 8M model does not.
- Ships beside `sexton-indexd.exe`; the installer payload must include it.
