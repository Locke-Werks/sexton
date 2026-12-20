// SPDX-License-Identifier: GPL-3.0-or-later
//
// Wire format, identical on the ssh pipe and on the unix sockets: a 4-byte
// big-endian length followed by that many bytes of UTF-8 JSON (one object).
// Length prefixing keeps framing trivial on the Windows side and lets a
// partial read never be mistaken for a message.

use serde_json::Value;
use std::io::{self, Read, Write};

pub const MAX_FRAME: usize = 64 << 20;

pub fn read_frame<R: Read>(r: &mut R) -> io::Result<Option<Value>> {
    let mut len = [0u8; 4];
    let mut got = 0;
    while got < 4 {
        let n = r.read(&mut len[got..])?;
        if n == 0 {
            if got == 0 {
                return Ok(None);
            }
            return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "short frame header"));
        }
        got += n;
    }
    let len = u32::from_be_bytes(len) as usize;
    if len > MAX_FRAME {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "frame too large"));
    }
    let mut buf = vec![0u8; len];
    r.read_exact(&mut buf)?;
    serde_json::from_slice(&buf)
        .map(Some)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))
}

pub fn write_frame<W: Write>(w: &mut W, v: &Value) -> io::Result<()> {
    let body = serde_json::to_vec(v).map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
    let mut out = Vec::with_capacity(body.len() + 4);
    out.extend_from_slice(&(body.len() as u32).to_be_bytes());
    out.extend_from_slice(&body);
    w.write_all(&out)?;
    w.flush()
}

pub fn err(msg: impl Into<String>) -> Value {
    serde_json::json!({ "done": true, "error": msg.into() })
}
