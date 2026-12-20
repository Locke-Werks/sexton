// SPDX-License-Identifier: GPL-3.0-or-later
//
// The writer: one instance per connection (systemd Accept=yes), running as
// archon inside a unit that can only write /srv/storage minus backups.
// Every mutation is a single rename(2) on one filesystem, so a kill at any
// instant leaves each file wholly at its old path or wholly at its new one.
// Nothing is ever copied and then deleted.

use crate::paths;
use crate::proto::{err, read_frame, write_frame};
use serde_json::{json, Value};
use std::ffi::CString;
use std::os::unix::ffi::OsStrExt;
use std::path::Path;

const PROGRESS_EVERY: usize = 50;

fn rename_noreplace(from: &Path, to: &Path) -> Result<(), String> {
    let a = CString::new(from.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    let b = CString::new(to.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
    let r = unsafe { libc::renameat2(libc::AT_FDCWD, a.as_ptr(), libc::AT_FDCWD, b.as_ptr(), libc::RENAME_NOREPLACE) };
    if r != 0 {
        return Err(std::io::Error::last_os_error().to_string());
    }
    Ok(())
}

fn ensure_parent(p: &Path) -> Result<(), String> {
    if let Some(d) = p.parent() {
        std::fs::create_dir_all(d).map_err(|e| format!("mkdir {}: {e}", d.display()))?;
    }
    Ok(())
}

fn exists(p: &Path) -> bool {
    std::fs::symlink_metadata(p).is_ok()
}

fn one(item: &Value, stamp: &str, used_trash: &mut bool) -> Result<(), String> {
    let op = item["op"].as_str().unwrap_or("");
    let s = |k: &str| item[k].as_str().ok_or_else(|| format!("{op}: missing {k}"));
    match op {
        "rename" | "move" => {
            let from = paths::resolve_writable(s("from")?)?;
            let to = paths::resolve_writable(s("to")?)?;
            if !exists(&from) {
                return Err("source does not exist".into());
            }
            if item["parents"].as_bool().unwrap_or(false) {
                ensure_parent(&to)?;
            }
            rename_noreplace(&from, &to)
        }
        "trash" => {
            let rel = s("path")?;
            let from = paths::resolve_writable(rel)?;
            if !exists(&from) {
                return Err("does not exist".into());
            }
            let to = paths::root().join(paths::TRASH).join(stamp).join(rel);
            ensure_parent(&to)?;
            *used_trash = true;
            rename_noreplace(&from, &to)
        }
        "restore" => {
            // "<stamp>/<original relative path>"
            let t = s("trash")?;
            let (st, rel) = t.split_once('/').ok_or("restore: expected <stamp>/<path>")?;
            paths::resolve(st)?;
            let from = paths::resolve(&format!("{}/{}", paths::TRASH, t))?;
            let to = paths::resolve_writable(rel)?;
            ensure_parent(&to)?;
            rename_noreplace(&from, &to)
        }
        "mkdir" => {
            let p = paths::resolve_writable(s("path")?)?;
            std::fs::create_dir_all(&p).map_err(|e| e.to_string())
        }
        "purge" => {
            // Permanent removal of one whole trash batch.
            let st = s("stamp")?;
            if st.contains('/') {
                return Err("purge: stamp must be a single component".into());
            }
            let p = paths::resolve(&format!("{}/{}", paths::TRASH, st))?;
            std::fs::remove_dir_all(&p).map_err(|e| e.to_string())
        }
        _ => Err(format!("unknown batch op {op}")),
    }
}

pub fn run() -> i32 {
    let mut inp = std::io::stdin().lock();
    let mut out = std::io::stdout().lock();
    let req = match read_frame(&mut inp) {
        Ok(Some(v)) => v,
        _ => return 1,
    };
    if req["op"].as_str() != Some("batch") {
        let _ = write_frame(&mut out, &err("writer only accepts batch"));
        return 1;
    }
    let items = req["items"].as_array().cloned().unwrap_or_default();
    let stop_on_error = req["stop_on_error"].as_bool().unwrap_or(false);
    let stamp = paths::stamp();
    let total = items.len();
    let mut ok = 0usize;
    let mut failed = 0usize;
    let mut used_trash = false;
    // Write errors to the client are ignored on purpose: if the ssh link drops
    // mid-batch, finishing the batch is safer than stopping at an arbitrary item.
    for (i, item) in items.iter().enumerate() {
        match one(item, &stamp, &mut used_trash) {
            Ok(()) => ok += 1,
            Err(e) => {
                failed += 1;
                let _ = write_frame(&mut out, &json!({"ev":"item","index":i,"error":e}));
                if stop_on_error {
                    break;
                }
            }
        }
        if (i + 1) % PROGRESS_EVERY == 0 {
            let _ = write_frame(&mut out, &json!({"ev":"progress","completed":i+1,"total":total,"pid":std::process::id()}));
        }
    }
    let mut fin = json!({"done":true,"ok":ok,"failed":failed,"total":total});
    if used_trash {
        fin["trash"] = json!(stamp);
    }
    let _ = write_frame(&mut out, &fin);
    0
}
