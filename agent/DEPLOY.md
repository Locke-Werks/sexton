# sexton-agent on agent-server

Host: agent-server (Debian 13, kernel 6.12, private network <agent-host>). Volume: XFS
`/dev/sda5` at `/srv/storage`, exported by Samba as share `storage`, mapped as
`S:` on the client. There is no change-control repo on agent-server; this file and
`/root/sexton-deploy.log` on the box are the record.

## Language

Rust. Single static-ish binary (glibc only), built in WSL Debian 12 (glibc
2.36, runs on the box's 2.41), no toolchain installed on the box. fanotify,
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

Files on the box:

- `/opt/sexton/bin/sexton-agent` root:root 0755 (dir root:sexton 0755)
- `/etc/systemd/system/sexton-{watch.service,writer.socket,writer@.service,archive.socket,archive@.service}`
- user `sexton` (system, `/bin/sh`, password locked, home `/var/lib/sexton`)
- `/var/lib/sexton` root:root 0755, `.ssh` root:sexton 0750, `authorized_keys` root:sexton 0640
- `/etc/samba/smb.conf` `[storage]`: `vfs objects = acl_xattr streams_xattr`
  (backup `/etc/samba/smb.conf.bak-sexton-<UTC stamp>`)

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

From Windows (build in WSL, stage, copy, run):

```
wsl -d Debian -- bash -lc 'cd ~/sexton-build/agent && cargo build --release'
scp sexton-agent deploy/* client.pub agent-server:/root/sexton-stage/
ssh agent-server 'cd /root/sexton-stage && SEXTON_FROM="<client-subnet>,<client-subnet>" ./install.sh'
```

`client.pub` is `%USERPROFILE%\.ssh\sexton_ed25519.pub`. The `from=` list
includes `<client-subnet>` because the client's connections arrive from
`<client-address>`, not a private network address.

## Change log (2026-12-19 / 20 UTC)

1. Created system user `sexton`; home and `authorized_keys` root-owned.
2. Installed binary and five units; enabled `sexton-watch.service`,
   `sexton-writer.socket`, `sexton-archive.socket`.
3. Widened `from=` to include `<client-subnet>` after the first login was refused.
4. Regenerated the client key (the first had a literal `""` passphrase from a
   PowerShell quoting slip).
5. Samba: added `streams_xattr`, `testparm -s` clean, `smbcontrol smbd
   reload-config`. smbd was not restarted.
6. `smbcontrol 16354 close-share storage` so the client's existing tree connect
   (from 2026-12-17) reconnected and picked up the new module. Only directory
   handles were open at the time.
7. Upgrades: progress field rename, 7-Zip path, generation seeded from clock.

Not touched: sshd, firewall, private network, existing users.

## Rollback

```
systemctl disable --now sexton-watch.service sexton-writer.socket sexton-archive.socket
rm /etc/systemd/system/sexton-* && systemctl daemon-reload
rm -rf /opt/sexton /var/lib/sexton && userdel sexton
cp /etc/samba/smb.conf.bak-sexton-* /etc/samba/smb.conf && smbcontrol smbd reload-config
```

## Phase check: kill mid-delete

`tests/kill_midway.py`, run as root on the box (`python3 -I kill_midway.py`).
Prints one JSON line; exit 0 only when nothing is lost or duplicated.
Results 2026-12-20, three runs:

```
{"files": 2000, "killed_after_progress": 50, "broker_final": {"done": true, "error": "backend closed the connection", "id": 1}, "in_place": 1944, "in_trash": 56, "lost": 0, "duplicated": 0, "midway": true}
{"files": 2000, "killed_after_progress": 50, "broker_final": {"done": true, "error": "backend closed the connection", "id": 1}, "in_place": 1943, "in_trash": 57, "lost": 0, "duplicated": 0, "midway": true}
{"files": 2000, "killed_after_progress": 50, "broker_final": {"done": true, "error": "backend closed the connection", "id": 1}, "in_place": 1942, "in_trash": 58, "lost": 0, "duplicated": 0, "midway": true}
```
