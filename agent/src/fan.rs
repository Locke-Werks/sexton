// SPDX-License-Identifier: GPL-3.0-or-later
//
// Minimal fanotify reader in directory-fid + name mode. A filesystem mark
// sees every change on the XFS volume, whoever made it (Samba, shell, the
// writer), with no per-directory watch limit as inotify would impose on a
// 20 TB tree. Each event names the parent directory by file handle plus the
// child name; the handle is turned back into a path with open_by_handle_at,
// which is why the watcher holds CAP_DAC_READ_SEARCH.

use std::ffi::CString;
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};

const FAN_CLOEXEC: u32 = 0x1;
const FAN_CLASS_NOTIF: u32 = 0x0;
const FAN_REPORT_DFID_NAME: u32 = 0x400 | 0x800;
const FAN_MARK_ADD: u32 = 0x1;
const FAN_MARK_FILESYSTEM: u32 = 0x100;

pub const FAN_ATTRIB: u64 = 0x4;
pub const FAN_CLOSE_WRITE: u64 = 0x8;
pub const FAN_MOVED_FROM: u64 = 0x40;
pub const FAN_MOVED_TO: u64 = 0x80;
pub const FAN_CREATE: u64 = 0x100;
pub const FAN_DELETE: u64 = 0x200;
pub const FAN_Q_OVERFLOW: u64 = 0x4000;
pub const FAN_ONDIR: u64 = 0x4000_0000;

const INFO_DFID_NAME: u8 = 2;

pub enum Raw {
    Overflow,
    Event { mask: u64, path: PathBuf },
}

pub struct Fan {
    fd: i32,
    mount_fd: i32,
    buf: Vec<u8>,
}

impl Fan {
    pub fn open(root: &Path) -> Result<Fan, String> {
        let fd = unsafe {
            libc::fanotify_init(
                FAN_CLASS_NOTIF | FAN_CLOEXEC | FAN_REPORT_DFID_NAME,
                (libc::O_RDONLY | libc::O_LARGEFILE) as u32,
            )
        };
        if fd < 0 {
            return Err(format!("fanotify_init: {}", std::io::Error::last_os_error()));
        }
        let c = CString::new(root.as_os_str().as_bytes()).unwrap();
        let mask = FAN_ATTRIB | FAN_CLOSE_WRITE | FAN_MOVED_FROM | FAN_MOVED_TO | FAN_CREATE | FAN_DELETE | FAN_ONDIR;
        let r = unsafe {
            libc::fanotify_mark(fd, FAN_MARK_ADD | FAN_MARK_FILESYSTEM, mask, libc::AT_FDCWD, c.as_ptr())
        };
        if r < 0 {
            let e = std::io::Error::last_os_error();
            unsafe { libc::close(fd) };
            return Err(format!("fanotify_mark: {e}"));
        }
        let mount_fd = unsafe { libc::open(c.as_ptr(), libc::O_RDONLY | libc::O_DIRECTORY | libc::O_CLOEXEC) };
        if mount_fd < 0 {
            return Err(format!("open root: {}", std::io::Error::last_os_error()));
        }
        Ok(Fan { fd, mount_fd, buf: vec![0u8; 256 * 1024] })
    }

    /// Blocks until at least one event is available.
    pub fn read(&mut self) -> Result<Vec<Raw>, String> {
        let n = unsafe { libc::read(self.fd, self.buf.as_mut_ptr() as *mut _, self.buf.len()) };
        if n < 0 {
            let e = std::io::Error::last_os_error();
            if e.kind() == std::io::ErrorKind::Interrupted {
                return Ok(vec![]);
            }
            return Err(format!("fanotify read: {e}"));
        }
        let n = n as usize;
        let mut out = Vec::new();
        let mut off = 0;
        while off + 24 <= n {
            let b = &self.buf[off..n];
            let event_len = u32::from_ne_bytes(b[0..4].try_into().unwrap()) as usize;
            let metadata_len = u16::from_ne_bytes(b[6..8].try_into().unwrap()) as usize;
            let mask = u64::from_ne_bytes(b[8..16].try_into().unwrap());
            let efd = i32::from_ne_bytes(b[16..20].try_into().unwrap());
            if event_len < metadata_len || event_len > b.len() {
                break;
            }
            if efd >= 0 {
                unsafe { libc::close(efd) };
            }
            if mask & FAN_Q_OVERFLOW != 0 {
                out.push(Raw::Overflow);
            } else {
                let mut io = metadata_len;
                while io + 4 <= event_len {
                    let info_type = b[io];
                    let info_len = u16::from_ne_bytes(b[io + 2..io + 4].try_into().unwrap()) as usize;
                    if info_len < 4 || io + info_len > event_len {
                        break;
                    }
                    if info_type == INFO_DFID_NAME {
                        // header(4) fsid(8) file_handle{bytes u32, type i32, f_handle[]} name\0
                        let h = &b[io + 12..io + info_len];
                        if h.len() >= 8 {
                            let hb = u32::from_ne_bytes(h[0..4].try_into().unwrap()) as usize;
                            if 8 + hb <= h.len() {
                                let handle = &h[..8 + hb];
                                let name_bytes = &h[8 + hb..];
                                let end = name_bytes.iter().position(|&c| c == 0).unwrap_or(name_bytes.len());
                                let name = &name_bytes[..end];
                                if let Some(dir) = self.resolve(handle) {
                                    let path = if name.is_empty() || name == b"." {
                                        dir
                                    } else {
                                        dir.join(std::ffi::OsStr::from_bytes(name))
                                    };
                                    out.push(Raw::Event { mask, path });
                                }
                            }
                        }
                    }
                    io += info_len;
                }
            }
            off += event_len;
        }
        Ok(out)
    }

    fn resolve(&self, handle: &[u8]) -> Option<PathBuf> {
        // struct file_handle needs 4-byte alignment; copy into an aligned buffer.
        let mut aligned = vec![0u32; (handle.len() + 3) / 4];
        unsafe {
            std::ptr::copy_nonoverlapping(handle.as_ptr(), aligned.as_mut_ptr() as *mut u8, handle.len());
        }
        let fd = unsafe {
            libc::syscall(
                libc::SYS_open_by_handle_at,
                self.mount_fd,
                aligned.as_ptr(),
                libc::O_PATH | libc::O_CLOEXEC,
            )
        } as i32;
        if fd < 0 {
            // ESTALE: the directory is already gone; its own delete event follows.
            return None;
        }
        let link = format!("/proc/self/fd/{fd}");
        let p = std::fs::read_link(&link).ok();
        unsafe { libc::close(fd) };
        let p = p?;
        // A directory removed after the event was queued reads back with this suffix.
        if p.as_os_str().as_bytes().ends_with(b" (deleted)") {
            return None;
        }
        Some(p)
    }
}

impl Drop for Fan {
    fn drop(&mut self) {
        unsafe {
            libc::close(self.fd);
            libc::close(self.mount_fd);
        }
    }
}
