// SPDX-License-Identifier: GPL-3.0-or-later
//
// Archive jobs. Decoding untrusted archives is the riskiest thing the agent
// does, so it happens in its own socket-activated unit (sexton-archive@)
// with no network, no devices, a memory cap and a syscall filter, and the
// decoder is stock 7zz rather than anything linked into this binary. Output
// goes to a hidden partial directory and is renamed into place only when
// 7zz exits cleanly, so a failed or killed job never leaves a half tree
// under the requested name.

use crate::paths;
use crate::proto::{err, read_frame, write_frame};
use serde_json::{json, Value};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

fn sevenzip() -> String {
    // Debian's 7zip package ships upstream 7-Zip (the binary upstream calls
    // 7zz) as /usr/lib/7zip/7z behind a /usr/bin/7z shell wrapper.
    std::env::var("SEXTON_7ZZ").unwrap_or_else(|_| "/usr/lib/7zip/7z".into())
}

fn run_7zz<W: Write>(mut cmd: Command, out: &mut W) -> Result<(), String> {
    cmd.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    let mut child = cmd.spawn().map_err(|e| format!("spawn 7zz: {e}"))?;
    let mut so = child.stdout.take().unwrap();
    let mut se = child.stderr.take().unwrap();
    let errt = std::thread::spawn(move || {
        let mut s = String::new();
        let _ = se.read_to_string(&mut s);
        s
    });
    // -bsp1 writes "  NN% ..." updates separated by backspaces/CRs.
    let mut buf = [0u8; 4096];
    let mut last = -1i64;
    let mut acc = Vec::new();
    loop {
        let n = so.read(&mut buf).unwrap_or(0);
        if n == 0 {
            break;
        }
        acc.extend_from_slice(&buf[..n]);
        let text = String::from_utf8_lossy(&acc).to_string();
        if let Some(pos) = text.rfind('%') {
            let digits: String = text[..pos].chars().rev().take_while(|c| c.is_ascii_digit()).collect::<Vec<_>>().into_iter().rev().collect();
            if let Ok(p) = digits.parse::<i64>() {
                if p != last {
                    last = p;
                    let _ = write_frame(out, &json!({"ev":"progress","percent":p}));
                }
            }
        }
        if acc.len() > 8192 {
            acc.drain(..acc.len() - 256);
        }
    }
    let status = child.wait().map_err(|e| e.to_string())?;
    let stderr = errt.join().unwrap_or_default();
    match status.code() {
        Some(0) | Some(1) => Ok(()),
        c => Err(format!("7zz exited {:?}: {}", c, stderr.trim())),
    }
}

fn rename_noreplace(from: &Path, to: &Path) -> Result<(), String> {
    use std::os::unix::ffi::OsStrExt;
    let a = std::ffi::CString::new(from.as_os_str().as_bytes()).unwrap();
    let b = std::ffi::CString::new(to.as_os_str().as_bytes()).unwrap();
    let r = unsafe { libc::renameat2(libc::AT_FDCWD, a.as_ptr(), libc::AT_FDCWD, b.as_ptr(), libc::RENAME_NOREPLACE) };
    if r != 0 {
        return Err(std::io::Error::last_os_error().to_string());
    }
    Ok(())
}

fn extract<W: Write>(req: &Value, out: &mut W) -> Result<Value, String> {
    let arc = paths::resolve(req["archive"].as_str().ok_or("missing archive")?)?;
    let dest_rel = req["dest"].as_str().ok_or("missing dest")?;
    let dest = paths::resolve_writable(dest_rel)?;
    if std::fs::symlink_metadata(&dest).is_ok() {
        return Err("dest already exists".into());
    }
    let parent = dest.parent().ok_or("no parent")?.to_path_buf();
    std::fs::create_dir_all(&parent).map_err(|e| e.to_string())?;
    let tmp = parent.join(format!(".sexton-partial-{}", paths::stamp()));
    let mut cmd = Command::new(sevenzip());
    cmd.arg("x").arg("-y").arg("-bsp1").arg("-bso0").arg(format!("-o{}", tmp.display())).arg("--").arg(&arc);
    if let Err(e) = run_7zz(cmd, out) {
        let _ = std::fs::remove_dir_all(&tmp);
        return Err(e);
    }
    if let Err(e) = rename_noreplace(&tmp, &dest) {
        let _ = std::fs::remove_dir_all(&tmp);
        return Err(e);
    }
    Ok(json!({"done":true,"dest":dest_rel}))
}

fn compress<W: Write>(req: &Value, out: &mut W) -> Result<Value, String> {
    let list: Vec<String> = req["paths"].as_array().ok_or("missing paths")?.iter().filter_map(|v| v.as_str().map(String::from)).collect();
    if list.is_empty() {
        return Err("no paths".into());
    }
    let mut parent: Option<PathBuf> = None;
    let mut names = Vec::new();
    for rel in &list {
        let abs = paths::resolve(rel)?;
        let p = abs.parent().ok_or("no parent")?.to_path_buf();
        if parent.as_ref().map_or(false, |q| *q != p) {
            return Err("all paths must share one parent directory".into());
        }
        names.push(abs.file_name().ok_or("no name")?.to_os_string());
        parent = Some(p);
    }
    let dest_rel = req["dest"].as_str().ok_or("missing dest")?;
    let dest = paths::resolve_writable(dest_rel)?;
    if std::fs::symlink_metadata(&dest).is_ok() {
        return Err("dest already exists".into());
    }
    let ext = dest.extension().and_then(|e| e.to_str()).unwrap_or("7z").to_lowercase();
    let fmt = match ext.as_str() {
        "zip" => "zip",
        "tar" => "tar",
        "7z" => "7z",
        "gz" | "tgz" => "gzip",
        "xz" => "xz",
        "zst" => "zstd",
        _ => return Err(format!("unsupported archive type .{ext}")),
    };
    let level = req["level"].as_u64().unwrap_or(5).min(9);
    let dparent = dest.parent().ok_or("no parent")?;
    let tmp = dparent.join(format!(".sexton-partial-{}.{}", paths::stamp(), ext));
    let mut cmd = Command::new(sevenzip());
    cmd.current_dir(parent.unwrap())
        .arg("a")
        .arg(format!("-t{fmt}"))
        .arg(format!("-mx={level}"))
        .arg("-bsp1")
        .arg("-bso0")
        .arg(&tmp)
        .arg("--")
        .args(&names);
    if let Err(e) = run_7zz(cmd, out) {
        let _ = std::fs::remove_file(&tmp);
        return Err(e);
    }
    if let Err(e) = rename_noreplace(&tmp, &dest) {
        let _ = std::fs::remove_file(&tmp);
        return Err(e);
    }
    Ok(json!({"done":true,"dest":dest_rel}))
}

pub fn run() -> i32 {
    let mut inp = std::io::stdin().lock();
    let mut out = std::io::stdout().lock();
    let req = match read_frame(&mut inp) {
        Ok(Some(v)) => v,
        _ => return 1,
    };
    let r = match req["op"].as_str().unwrap_or("") {
        "extract" => extract(&req, &mut out),
        "compress" => compress(&req, &mut out),
        o => Err(format!("archive does not handle {o}")),
    };
    let v = r.unwrap_or_else(err);
    let _ = write_frame(&mut out, &v);
    0
}
