# SPDX-License-Identifier: GPL-3.0-or-later
# Converts a Model2Vec static model (model.safetensors + tokenizer.json from
# Hugging Face) into the compact file sexton-indexd loads.
#
#   python -I convert_model2vec.py <model dir> <out file>
#
# Layout (little-endian):
#   "SXM2", u32 version=1, u32 tokens, u32 dim, u32 unk id
#   per token: u8 len, utf-8 bytes
#   f32 scale[tokens]
#   i8  rows[tokens * dim]    (row value = i8 * scale)
# Rows are int8 with one scale per row: a quarter of the f32 size, and the
# cosine ranking it feeds is insensitive to that rounding.
import json
import struct
import sys

import numpy as np


def main(src, out):
    raw = open(src + "/model.safetensors", "rb").read()
    n = struct.unpack("<Q", raw[:8])[0]
    hdr = json.loads(raw[8:8 + n])
    name = [k for k in hdr if k != "__metadata__"][0]
    info = hdr[name]
    a, b = info["data_offsets"]
    dt = {"F32": np.float32, "F16": np.float16}[info["dtype"]]
    emb = np.frombuffer(raw[8 + n + a:8 + n + b], dtype=dt).reshape(info["shape"]).astype(np.float32)
    tok = json.load(open(src + "/tokenizer.json", encoding="utf-8"))
    vocab = tok["model"]["vocab"]
    assert tok["model"]["type"] == "WordPiece" and tok["model"]["continuing_subword_prefix"] == "##"
    count, dim = emb.shape
    names = [None] * count
    for t, i in vocab.items():
        if i < count:
            names[i] = t
    scale = np.abs(emb).max(axis=1) / 127.0
    scale[scale == 0] = 1.0
    q = np.clip(np.round(emb / scale[:, None]), -127, 127).astype(np.int8)
    with open(out, "wb") as f:
        f.write(b"SXM2")
        f.write(struct.pack("<IIII", 1, count, dim, vocab["[UNK]"]))
        for t in names:
            bt = (t or "").encode("utf-8")[:255]
            f.write(struct.pack("<B", len(bt)))
            f.write(bt)
        f.write(scale.astype("<f4").tobytes())
        f.write(q.tobytes())


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
