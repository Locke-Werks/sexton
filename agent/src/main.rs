// SPDX-License-Identifier: GPL-3.0-or-later
//
// sexton-agent: one binary, four roles, each run under a different identity
// and sandbox so that no single process both faces the network and can write.
//
//   watch    root-owned unit, User=sexton + CAP_SYS_ADMIN/CAP_DAC_READ_SEARCH,
//            read-only view of the volume. fanotify index, search, hashing.
//   broker   ssh forced command for the sexton account. Holds no rights of
//            its own; routes each request to watch, writer or archive.
//   writer   socket-activated per connection, User=archon, writes confined to
//            the volume minus backups. rename, move, trash, restore, mkdir.
//   archive  socket-activated per connection, tighter sandbox, drives 7zz.

mod archive;
mod broker;
mod fan;
mod paths;
mod proto;
mod watch;
mod writer;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let role = args.get(1).map(String::as_str).unwrap_or("");
    let code = match role {
        "watch" => watch::run(),
        "broker" => broker::run(),
        "writer" => writer::run(),
        "archive" => archive::run(),
        "version" => {
            println!("sexton-agent {}", env!("CARGO_PKG_VERSION"));
            0
        }
        _ => {
            eprintln!("usage: sexton-agent watch|broker|writer|archive|version");
            2
        }
    };
    std::process::exit(code);
}
