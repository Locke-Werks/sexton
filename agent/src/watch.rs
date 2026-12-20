// SPDX-License-Identifier: GPL-3.0-or-later
//
// The watcher: walks the volume once, then follows fanotify. It serves the
// index, search, the change stream and hashing over a unix socket that only
// group sexton can reach. It never opens anything for writing, and its unit
// mounts the volume read-only so that stays true even if this code is wrong.

use crate::fan::{self, Fan, Raw};
use crate::paths;
use crate::proto::{err, read_frame, write_frame};
use serde_json::{json, Value};
use std::collections::{HashMap, VecDeque};
use std::io::Read;
use std::os::unix::fs::{MetadataExt, PermissionsExt};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::Path;
use std::sync::{Arc, Condvar, Mutex};
use std::time::Instant;

const LOG_CAP: usize = 200_000;
const CHUNK: usize = 5000;

#[derive(Clone, Copy, PartialEq)]
struct Entry {
    dir: bool,
    size: u64,
    mtime: i64,
}

struct Index {
    entries: HashMap<String, Entry>,
    seq: u64,
    generation: u64,
    log: VecDeque<(u64, Value)>,
    walking: bool,
    walked_at_ms: u64,
}

struct Shared {
    idx: Mutex<Index>,
    cv: Condvar,
}

fn now_ms() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default().as_millis() as u64
}

impl Index {
    fn push(&mut self, mut ev: Value) {
        self.seq += 1;
        ev["seq"] = json!(self.seq);
        self.log.push_back((self.seq, ev));
        while self.log.len() > LOG_CAP {
            self.log.pop_front();
        }
    }

    fn upsert(&mut self, rel: String, e: Entry) {
        if self.entries.get(&rel) == Some(&e) {
            return;
        }
        let ev = json!({"ev":"change","kind":"upsert","path":rel,"dir":e.dir,"size":e.size,"mtime":e.mtime});
        self.entries.insert(rel, e);
        self.push(ev);
    }

    fn remove(&mut self, rel: &str) {
        let was = self.entries.remove(rel);
        if let Some(e) = was {
            if e.dir {
                let prefix = format!("{rel}/");
                self.entries.retain(|k, _| !k.starts_with(&prefix));
            }
            self.push(json!({"ev":"change","kind":"remove","path":rel,"dir":e.dir}));
        }
    }
}

fn entry_of(md: &std::fs::Metadata) -> Entry {
    Entry { dir: md.is_dir(), size: if md.is_dir() { 0 } else { md.len() }, mtime: md.mtime() }
}

/// Walks `start` (absolute) and upserts everything beneath it. Locks per
/// directory so the change stream and queries keep flowing during a long walk.
fn walk(sh: &Shared, start: &Path) {
    let mut stack = vec![start.to_path_buf()];
    while let Some(dir) = stack.pop() {
        let rd = match std::fs::read_dir(&dir) {
            Ok(r) => r,
            Err(_) => continue,
        };
        let mut batch = Vec::new();
        for de in rd.flatten() {
            let p = de.path();
            let md = match std::fs::symlink_metadata(&p) {
                Ok(m) => m,
                Err(_) => continue,
            };
            if md.is_dir() {
                stack.push(p.clone());
            }
            if let Some(rel) = paths::rel_of(&p) {
                batch.push((rel, entry_of(&md)));
            }
        }
        let mut idx = sh.idx.lock().unwrap();
        for (rel, e) in batch {
            idx.upsert(rel, e);
        }
        drop(idx);
        sh.cv.notify_all();
    }
}

/// Full rescan: used at start and after a queue overflow. Entries the walk
/// did not see are removed, and subscribers are told to resync because the
/// gap may hide changes the log never recorded.
fn full_walk(sh: &Shared) {
    let root = paths::root();
    {
        let mut idx = sh.idx.lock().unwrap();
        idx.walking = true;
    }
    let t = Instant::now();
    let mut seen: HashMap<String, Entry> = HashMap::new();
    let mut stack = vec![root.clone()];
    while let Some(dir) = stack.pop() {
        let rd = match std::fs::read_dir(&dir) {
            Ok(r) => r,
            Err(_) => continue,
        };
        for de in rd.flatten() {
            let p = de.path();
            if let Ok(md) = std::fs::symlink_metadata(&p) {
                if md.is_dir() {
                    stack.push(p.clone());
                }
                if let Some(rel) = paths::rel_of(&p) {
                    seen.insert(rel, entry_of(&md));
                }
            }
        }
    }
    let mut idx = sh.idx.lock().unwrap();
    idx.entries = seen;
    idx.generation += 1;
    idx.log.clear();
    let g = idx.generation;
    let n = idx.entries.len();
    idx.push(json!({"ev":"resync","generation":g}));
    idx.walking = false;
    idx.walked_at_ms = now_ms();
    drop(idx);
    sh.cv.notify_all();
    eprintln!("walk: {} entries in {} ms (generation {})", n, t.elapsed().as_millis(), g);
}

fn apply(sh: &Shared, mask: u64, path: &Path) {
    let rel = match paths::rel_of(path) {
        Some(r) if !r.is_empty() => r,
        _ => return,
    };
    if mask & (fan::FAN_DELETE | fan::FAN_MOVED_FROM) != 0 {
        sh.idx.lock().unwrap().remove(&rel);
        sh.cv.notify_all();
        return;
    }
    match std::fs::symlink_metadata(path) {
        Ok(md) => {
            let e = entry_of(&md);
            sh.idx.lock().unwrap().upsert(rel, e);
            sh.cv.notify_all();
            // Contents moved in from elsewhere generate no events of their own.
            if e.dir && mask & (fan::FAN_MOVED_TO | fan::FAN_CREATE) != 0 {
                walk(sh, path);
            }
        }
        Err(_) => {
            sh.idx.lock().unwrap().remove(&rel);
            sh.cv.notify_all();
        }
    }
}

fn follow(sh: Arc<Shared>, mut f: Fan) {
    loop {
        match f.read() {
            Ok(evs) => {
                for ev in evs {
                    match ev {
                        Raw::Overflow => {
                            eprintln!("fanotify queue overflow, rewalking");
                            full_walk(&sh);
                        }
                        Raw::Event { mask, path } => apply(&sh, mask, &path),
                    }
                }
            }
            Err(e) => {
                eprintln!("{e}");
                std::process::exit(1);
            }
        }
    }
}

pub fn run() -> i32 {
    let root = paths::root();
    let sock = std::env::var("SEXTON_WATCH_SOCK").unwrap_or_else(|_| "/run/sexton-watch/watch.sock".into());
    let sh = Arc::new(Shared {
        idx: Mutex::new(Index {
            entries: HashMap::new(),
            seq: 0,
            // Seeded from the clock so a restarted watcher never reuses a
            // generation a client has cached with a different seq history.
            generation: now_ms(),
            log: VecDeque::new(),
            walking: true,
            walked_at_ms: 0,
        }),
        cv: Condvar::new(),
    });
    // Mark before walking so nothing that changes during the walk is missed.
    let f = match Fan::open(&root) {
        Ok(f) => f,
        Err(e) => {
            eprintln!("{e}");
            return 1;
        }
    };
    {
        let sh = sh.clone();
        std::thread::spawn(move || {
            full_walk(&sh);
            follow(sh, f);
        });
    }
    let _ = std::fs::remove_file(&sock);
    let l = match UnixListener::bind(&sock) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("bind {sock}: {e}");
            return 1;
        }
    };
    let _ = std::fs::set_permissions(&sock, std::fs::Permissions::from_mode(0o660));
    eprintln!("watching {} on {}", root.display(), sock);
    for c in l.incoming() {
        if let Ok(s) = c {
            let sh = sh.clone();
            std::thread::spawn(move || serve(sh, s));
        }
    }
    0
}

fn serve(sh: Arc<Shared>, mut s: UnixStream) {
    let req = match read_frame(&mut s) {
        Ok(Some(v)) => v,
        _ => return,
    };
    let op = req["op"].as_str().unwrap_or("").to_string();
    let r = match op.as_str() {
        "ping" | "stat" => stat(&sh, &mut s),
        "snapshot" => snapshot(&sh, &mut s),
        "search" => search(&sh, &req, &mut s),
        "subscribe" => subscribe(&sh, &req, &mut s),
        "hash" => hash(&req, &mut s),
        _ => write_frame(&mut s, &err(format!("unknown op {op}"))),
    };
    let _ = r;
}

fn stat(sh: &Shared, s: &mut UnixStream) -> std::io::Result<()> {
    let idx = sh.idx.lock().unwrap();
    let v = json!({"done":true,"entries":idx.entries.len(),"seq":idx.seq,"generation":idx.generation,
        "walking":idx.walking,"walked_at_ms":idx.walked_at_ms,"root":paths::root(),"version":env!("CARGO_PKG_VERSION")});
    drop(idx);
    write_frame(s, &v)
}

fn snapshot(sh: &Shared, s: &mut UnixStream) -> std::io::Result<()> {
    // Wait for the initial walk so a snapshot is never half a volume.
    let mut idx = sh.idx.lock().unwrap();
    while idx.walking {
        idx = sh.cv.wait(idx).unwrap();
    }
    let seq = idx.seq;
    let generation = idx.generation;
    let items: Vec<Value> = idx.entries.iter().map(|(k, e)| json!([k, e.dir, e.size, e.mtime])).collect();
    drop(idx);
    for chunk in items.chunks(CHUNK) {
        write_frame(s, &json!({"ev":"entries","items":chunk}))?;
    }
    write_frame(s, &json!({"done":true,"seq":seq,"generation":generation,"count":items.len()}))
}

fn search(sh: &Shared, req: &Value, s: &mut UnixStream) -> std::io::Result<()> {
    let q = req["q"].as_str().unwrap_or("").to_lowercase();
    let under = req["under"].as_str().unwrap_or("").trim_end_matches('/').to_string();
    let limit = req["limit"].as_u64().unwrap_or(500) as usize;
    let want_dirs = req["dirs"].as_bool().unwrap_or(true);
    let trash = req["trash"].as_bool().unwrap_or(false);
    let prefix = if under.is_empty() { String::new() } else { format!("{under}/") };
    let idx = sh.idx.lock().unwrap();
    let mut out = Vec::new();
    for (k, e) in idx.entries.iter() {
        if !prefix.is_empty() && !k.starts_with(&prefix) {
            continue;
        }
        if !trash && k.starts_with(paths::TRASH) {
            continue;
        }
        if e.dir && !want_dirs {
            continue;
        }
        let name = k.rsplit('/').next().unwrap_or(k);
        if name.to_lowercase().contains(&q) {
            out.push(json!([k, e.dir, e.size, e.mtime]));
            if out.len() >= limit {
                break;
            }
        }
    }
    drop(idx);
    let n = out.len();
    write_frame(s, &json!({"ev":"entries","items":out}))?;
    write_frame(s, &json!({"done":true,"count":n,"truncated":n>=limit}))
}

fn subscribe(sh: &Shared, req: &Value, s: &mut UnixStream) -> std::io::Result<()> {
    let since = req["since"].as_u64();
    let want_gen = req["generation"].as_u64();
    let idx = sh.idx.lock().unwrap();
    let mut cursor = idx.seq;
    let hello = json!({"ev":"hello","seq":idx.seq,"generation":idx.generation});
    let mut replay = Vec::new();
    let mut resync = false;
    match since {
        Some(since) if want_gen == Some(idx.generation) => {
            let oldest = idx.log.front().map(|(q, _)| *q).unwrap_or(idx.seq + 1);
            if since <= idx.seq && (since + 1 >= oldest || since == idx.seq) {
                replay = idx.log.iter().filter(|(q, _)| *q > since).map(|(_, v)| v.clone()).collect();
            } else {
                resync = true;
            }
        }
        _ => resync = true,
    }
    drop(idx);
    write_frame(s, &hello)?;
    if resync {
        write_frame(s, &json!({"ev":"resync"}))?;
    }
    for v in replay {
        write_frame(s, &v)?;
    }
    // Peer hangup is detected by a zero-byte read on a dup of the socket.
    let alive = Arc::new(std::sync::atomic::AtomicBool::new(true));
    {
        let mut r = s.try_clone()?;
        let alive = alive.clone();
        std::thread::spawn(move || {
            let mut b = [0u8; 64];
            while matches!(r.read(&mut b), Ok(n) if n > 0) {}
            alive.store(false, std::sync::atomic::Ordering::SeqCst);
        });
    }
    loop {
        let mut idx = sh.idx.lock().unwrap();
        while idx.seq == cursor {
            let (g, _) = sh.cv.wait_timeout(idx, std::time::Duration::from_secs(20)).unwrap();
            idx = g;
            if !alive.load(std::sync::atomic::Ordering::SeqCst) {
                return Ok(());
            }
            if idx.seq == cursor {
                drop(idx);
                write_frame(s, &json!({"ev":"keepalive"}))?;
                idx = sh.idx.lock().unwrap();
            }
        }
        let oldest = idx.log.front().map(|(q, _)| *q).unwrap_or(cursor + 1);
        let batch: Vec<Value> = if cursor + 1 < oldest {
            vec![json!({"ev":"resync"})]
        } else {
            idx.log.iter().filter(|(q, _)| *q > cursor).map(|(_, v)| v.clone()).collect()
        };
        cursor = idx.seq;
        drop(idx);
        for v in batch {
            write_frame(s, &v)?;
        }
    }
}

fn hash(req: &Value, s: &mut UnixStream) -> std::io::Result<()> {
    use sha2::Digest;
    let algos: Vec<String> = req["algos"]
        .as_array()
        .map(|a| a.iter().filter_map(|x| x.as_str().map(String::from)).collect())
        .unwrap_or_else(|| vec!["blake3".into(), "sha256".into()]);
    let want_b3 = algos.iter().any(|a| a == "blake3");
    let want_sha = algos.iter().any(|a| a == "sha256");
    let list = req["paths"].as_array().cloned().unwrap_or_default();
    let mut ok = 0;
    let mut failed = 0;
    let mut buf = vec![0u8; 1 << 20];
    for p in list {
        let rel = p.as_str().unwrap_or("").to_string();
        let res: Result<Value, String> = (|| {
            let abs = paths::resolve(&rel)?;
            let mut f = std::fs::File::open(&abs).map_err(|e| e.to_string())?;
            let md = f.metadata().map_err(|e| e.to_string())?;
            if !md.is_file() {
                return Err("not a regular file".into());
            }
            let mut b3 = blake3::Hasher::new();
            let mut sh = sha2::Sha256::new();
            let mut total = 0u64;
            loop {
                let n = f.read(&mut buf).map_err(|e| e.to_string())?;
                if n == 0 {
                    break;
                }
                if want_b3 {
                    b3.update(&buf[..n]);
                }
                if want_sha {
                    sh.update(&buf[..n]);
                }
                total += n as u64;
            }
            let mut v = json!({"ev":"hash","path":rel,"size":total});
            if want_b3 {
                v["blake3"] = json!(b3.finalize().to_hex().to_string());
            }
            if want_sha {
                v["sha256"] = json!(hex(&sh.finalize()));
            }
            Ok(v)
        })();
        match res {
            Ok(v) => {
                ok += 1;
                write_frame(s, &v)?;
            }
            Err(e) => {
                failed += 1;
                write_frame(s, &json!({"ev":"hash","path":rel,"error":e}))?;
            }
        }
    }
    write_frame(s, &json!({"done":true,"ok":ok,"failed":failed}))
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}
