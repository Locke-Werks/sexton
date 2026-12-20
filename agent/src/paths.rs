// SPDX-License-Identifier: GPL-3.0-or-later
//
// Every path on the wire is relative to the volume root with '/' separators.
// Confinement is checked here in code and again by the units' ReadOnlyPaths /
// ReadWritePaths, so a bug in one layer is not a write into backups.

use std::path::{Path, PathBuf};

pub const TRASH: &str = ".sexton-trash";
pub const BACKUPS: &str = "backups";

pub fn root() -> PathBuf {
    std::env::var_os("SEXTON_ROOT")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/srv/storage"))
}

/// Lexical check only: rejects absolute paths, '..', '.', empty components
/// and NUL. Symlink escape is handled by `check_real`.
pub fn resolve(rel: &str) -> Result<PathBuf, String> {
    if rel.is_empty() {
        return Err("empty path".into());
    }
    if rel.contains('\0') || rel.starts_with('/') || rel.contains('\\') {
        return Err(format!("invalid path: {rel}"));
    }
    for c in rel.split('/') {
        if c.is_empty() || c == "." || c == ".." {
            return Err(format!("invalid path component in {rel}"));
        }
    }
    Ok(root().join(rel))
}

fn first_component(rel: &str) -> &str {
    rel.split('/').next().unwrap_or("")
}

pub fn is_backups(rel: &str) -> bool {
    first_component(rel) == BACKUPS
}

/// For writes: the path must not be under backups or trash (trash is only
/// reached through the dedicated trash/restore ops).
pub fn resolve_writable(rel: &str) -> Result<PathBuf, String> {
    let p = resolve(rel)?;
    let first = first_component(rel);
    if is_backups(rel) {
        return Err(format!("backups is read-only: {rel}"));
    }
    if first == TRASH {
        return Err(format!("trash is managed by the agent: {rel}"));
    }
    check_real(&p)?;
    Ok(p)
}

/// The parent directory, with symlinks resolved, must still sit inside the
/// root and outside backups. The leaf itself is not followed, so renaming a
/// symlink moves the link and not its target.
pub fn check_real(p: &Path) -> Result<(), String> {
    let root = root();
    let parent = p.parent().ok_or("no parent")?;
    let real_root = std::fs::canonicalize(&root).map_err(|e| format!("root: {e}"))?;
    let real = match std::fs::canonicalize(parent) {
        Ok(r) => r,
        // A parent that does not exist yet (mkdir -p) is judged by its
        // nearest existing ancestor.
        Err(_) => {
            let mut a = parent.to_path_buf();
            loop {
                if !a.pop() {
                    return Err("no existing ancestor".into());
                }
                if let Ok(r) = std::fs::canonicalize(&a) {
                    break r;
                }
            }
        }
    };
    if !real.starts_with(&real_root) {
        return Err(format!("escapes root: {}", p.display()));
    }
    if real.starts_with(real_root.join(BACKUPS)) {
        return Err(format!("backups is read-only: {}", p.display()));
    }
    Ok(())
}

pub fn rel_of(abs: &Path) -> Option<String> {
    let root = root();
    let r = abs.strip_prefix(&root).ok()?;
    let s = r.to_str()?;
    Some(s.to_string())
}

pub fn stamp() -> String {
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default();
    let secs = now.as_secs() as i64;
    let mut tm: libc::tm = unsafe { std::mem::zeroed() };
    unsafe { libc::gmtime_r(&secs, &mut tm) };
    format!(
        "{:04}{:02}{:02}T{:02}{:02}{:02}.{:03}Z-{}",
        tm.tm_year + 1900,
        tm.tm_mon + 1,
        tm.tm_mday,
        tm.tm_hour,
        tm.tm_min,
        tm.tm_sec,
        now.subsec_millis(),
        std::process::id()
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn lexical() {
        assert!(resolve("a/b").is_ok());
        assert!(resolve("../x").is_err());
        assert!(resolve("a/../b").is_err());
        assert!(resolve("/etc").is_err());
        assert!(resolve("a//b").is_err());
        assert!(resolve("").is_err());
        assert!(is_backups("backups/x"));
        assert!(!is_backups("backupsx/y"));
    }
}
