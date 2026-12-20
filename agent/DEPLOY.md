# sexton-agent

The Linux indexing agent. It runs on the file server behind a share Sexton
works with, and Sexton reaches it over SSH. Paths below assume the share is
exported from `/srv/storage`.

## Language

Rust. Single binary (glibc only), built on Debian 12 (glibc 2.36) so it runs on
newer distributions without a toolchain on the server. fanotify,
`open_by_handle_at` and `renameat2(RENAME_NOREPLACE)` are plain libc calls,
and BLAKE3/SHA-256 come from maintained crates (`blake3`, `sha2`).

## Layout

| Piece | Runs as | How | Can write |
| --- | --- | --- | --- |
| `sexton-watch.service` | `sexton` + `CAP_SYS_ADMIN CAP_DAC_READ_SEARCH` (ambient, nothing else) | long-running, socket `/run/sexton-watch/watch.sock` (sexton:sexton 0660, dir 0750) | nothing: `ReadOnlyPaths=/srv/storage`, `ProtectSystem=strict` |
| broker | `sexton` | ssh forced command, `restrict,from=...,command="/opt/sexton/bin/sexton-agent broker"` | nothing |
| `sexton-writer.socket` / `sexton-writer@.service` | the share's owning user | `Accept=yes`, one instance per request, `/run/sexton/writer.sock` root:sexton 0660 | `/srv/storage` minus `backups` (`ReadOnlyPaths`) |
| `sexton-archive.socket` / `sexton-archive@.service` | the share's owning user | `Accept=yes`, one sandboxed instance per job, runs stock 7-Zip | same, plus no net/devices/IPC, `MemoryMax=4G`, `CPUQuota=400%`, `TasksMax=64`, `RuntimeMaxSec=12h`, `~@privileged` |

All units: `NoNewPrivileges`, `PrivateNetwork`, `RestrictAddressFamilies=AF_UNIX`,
`SystemCallFilter=@system-service`, `MemoryDenyWriteExecute`, kernel/cgroup
protections. Backups and `.sexton-trash` are also refused in code
(`paths.rs`), so the read-only mount is the second layer, not the only one.

Files installed:

- `/opt/sexton/bin/sexton-agent` root:root 0755 (dir root:sexton 0755)
- `/etc/systemd/system/sexton-{watch.service,writer.socket,writer@.service,archive.socket,archive@.service}`
- user `sexton` (system, `/bin/sh`, password locked, home `/var/lib/sexton`)
- `/var/lib/sexton` root:root 0755, `.ssh` root:sexton 0750, `authorized_keys` root:sexton 0640

For alternate data streams to survive over SMB, the Samba share needs
`vfs objects = acl_xattr streams_xattr`.

## Protocol

4-byte big-endian length + one JSON object, both directions. Requests carry
`id` and `op`; every reply frame echoes `id`; the last has `"done": true`
(and `"error"` on failure). Paths are relative to `/srv/storage`, `/`-separated.

| op | request | replies |
| --- | --- | --- |
| `hello` | | `{agent, proto, ops}` |
| `stat` | | `{entries, seq, generation, walking}` |
| `subscribe` | `since?, generation?` | `hello{seq,generation}`, then `resync` or replay, then `change{seq,kind:upsert/remove,path,dir,size,mtime}` forever, `keepalive` every 20 s |
| `snapshot` | | `entries{items:[[path,dir,size,mtime],...]}` x N, `done{seq,generation,count}` |
| `search` | `q, limit?, under?, dirs?, trash?` | `entries`, `done{count,truncated}` |
| `hash` | `paths, algos?` (`blake3`, `sha256`) | `hash{path,size,blake3,sha256}` or `hash{path,error}` per file, `done{ok,failed}` |
| `batch` | `items:[{op:rename/move,from,to,parents?} / {op:trash,path} / {op:restore,trash:"<stamp>/<path>"} / {op:mkdir,path} / {op:purge,stamp}]`, `stop_on_error?` | `progress{completed,total}` every 50, `item{index,error}`, `done{ok,failed,total,trash?}` |
| `extract` | `archive, dest` (dest must not exist) | `progress{percent}`, `done{dest}` |
| `compress` | `paths` (one parent), `dest` (.7z .zip .tar .gz .xz .zst), `level?` | `progress{percent}`, `done{dest}` |
| `cancel` | `target` | closes that request's backend connection |

Trash: `/srv/storage/.sexton-trash/<UTC stamp>-<pid>/<original relative path>`,
moved with one `renameat2(RENAME_NOREPLACE)` per item. Archive output goes to
`.sexton-partial-*` beside the destination and is renamed into place only on
success.

## Install / upgrade

```
cd agent && cargo build --release
scp target/release/sexton-agent deploy/* client.pub <server>:/root/sexton-stage/
ssh <server> 'cd /root/sexton-stage && SEXTON_FROM="<allowed client subnets>" ./install.sh'
```

`client.pub` is the public half of the key Sexton connects with
(`%USERPROFILE%\.ssh\sexton_ed25519.pub`). `SEXTON_FROM` becomes the key's
`from=` restriction; list every subnet the client's connections can arrive from.

## Rollback

```
systemctl disable --now sexton-watch.service sexton-writer.socket sexton-archive.socket
rm /etc/systemd/system/sexton-* && systemctl daemon-reload
rm -rf /opt/sexton /var/lib/sexton && userdel sexton
```

## Kill mid-delete check

`tests/kill_midway.py`, run as root on the server (`python3 -I kill_midway.py`).
Prints one JSON line; exit 0 only when nothing is lost or duplicated.
