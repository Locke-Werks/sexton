// SPDX-License-Identifier: GPL-3.0-or-later
//
// The ssh forced command. It runs as the unprivileged sexton account and can
// do nothing to the volume itself: it reads framed requests from stdin, opens
// one connection per request to the right backend socket, and copies the
// backend's frames to stdout tagged with the request id. Requests run
// concurrently, so a long hash or extract never blocks the change stream.

use crate::proto::{read_frame, write_frame};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::io::Write;
use std::net::Shutdown;
use std::os::unix::net::UnixStream;
use std::sync::{Arc, Mutex};

fn sock(var: &str, def: &str) -> String {
    std::env::var(var).unwrap_or_else(|_| def.to_string())
}

fn backend_for(op: &str) -> Option<String> {
    match op {
        "ping" | "stat" | "snapshot" | "search" | "subscribe" | "hash" => {
            Some(sock("SEXTON_WATCH_SOCK", "/run/sexton-watch/watch.sock"))
        }
        "batch" => Some(sock("SEXTON_WRITER_SOCK", "/run/sexton/writer.sock")),
        "extract" | "compress" => Some(sock("SEXTON_ARCHIVE_SOCK", "/run/sexton/archive.sock")),
        _ => None,
    }
}

type Out = Arc<Mutex<std::io::Stdout>>;

fn emit(out: &Out, id: &Value, mut v: Value) {
    v["id"] = id.clone();
    let mut o = out.lock().unwrap();
    if write_frame(&mut *o, &v).is_err() {
        // The ssh channel is gone; nothing left to serve.
        std::process::exit(0);
    }
}

pub fn run() -> i32 {
    let out: Out = Arc::new(Mutex::new(std::io::stdout()));
    let live: Arc<Mutex<HashMap<String, UnixStream>>> = Arc::new(Mutex::new(HashMap::new()));
    let mut stdin = std::io::stdin().lock();
    loop {
        let req = match read_frame(&mut stdin) {
            Ok(Some(v)) => v,
            Ok(None) => break,
            Err(e) => {
                let _ = writeln!(std::io::stderr(), "broker: {e}");
                break;
            }
        };
        let id = req.get("id").cloned().unwrap_or(Value::Null);
        let op = req["op"].as_str().unwrap_or("").to_string();
        if op == "hello" {
            emit(&out, &id, json!({"done":true,"agent":env!("CARGO_PKG_VERSION"),"proto":1,
                "ops":["ping","stat","snapshot","search","subscribe","hash","batch","extract","compress","cancel"]}));
            continue;
        }
        if op == "cancel" {
            let target = req["target"].to_string();
            if let Some(s) = live.lock().unwrap().remove(&target) {
                let _ = s.shutdown(Shutdown::Both);
            }
            emit(&out, &id, json!({"done":true}));
            continue;
        }
        let path = match backend_for(&op) {
            Some(p) => p,
            None => {
                emit(&out, &id, json!({"done":true,"error":format!("unknown op {op}")}));
                continue;
            }
        };
        let out = out.clone();
        let live = live.clone();
        std::thread::spawn(move || {
            let mut s = match UnixStream::connect(&path) {
                Ok(s) => s,
                Err(e) => {
                    emit(&out, &id, json!({"done":true,"error":format!("backend {path}: {e}")}));
                    return;
                }
            };
            let key = id.to_string();
            if let Ok(c) = s.try_clone() {
                live.lock().unwrap().insert(key.clone(), c);
            }
            let mut fwd = req.clone();
            if let Some(o) = fwd.as_object_mut() {
                o.remove("id");
            }
            if write_frame(&mut s, &fwd).is_err() {
                emit(&out, &id, json!({"done":true,"error":"backend write failed"}));
                live.lock().unwrap().remove(&key);
                return;
            }
            let mut finished = false;
            loop {
                match read_frame(&mut s) {
                    Ok(Some(v)) => {
                        let done = v["done"].as_bool().unwrap_or(false);
                        emit(&out, &id, v);
                        if done {
                            finished = true;
                            break;
                        }
                    }
                    _ => break,
                }
            }
            if !finished {
                emit(&out, &id, json!({"done":true,"error":"backend closed the connection"}));
            }
            live.lock().unwrap().remove(&key);
        });
    }
    0
}
