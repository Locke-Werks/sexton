# sexton-indexd threat model

Scope: `sexton-indexd.exe` (the index service), `sexton_index` (in-memory index
and query engine) and `sexton_index_client` (the library the Sexton app links).
Method: STRIDE per element of the data flow below. Written before the service
code; the code is expected to implement every mitigation marked **M**.

## What the service is

A Windows service running as LocalSystem. It reads the raw MFT and `$Secure:$SDS`
of every local fixed NTFS volume, keeps every file name, size, date, attribute
set, parent and SecurityId in memory, follows each volume's USN journal, and
answers name searches from the signed-in user over a local named pipe.

It runs as SYSTEM for one reason: opening `\\.\C:` for raw reads and
`FSCTL_READ_USN_JOURNAL` need it. That makes it a confused-deputy candidate by
construction: a SYSTEM process that holds the names of files the caller is not
allowed to see. Most of this document is about keeping that from leaking.

## Assets

| Asset | Why it matters |
| --- | --- |
| A1. Names, sizes, dates of every file on every local volume | Names alone disclose a lot (other users' documents, `C:\Users\<other>\...`, admin-only folders). |
| A2. Security descriptors from `$SDS` | Needed for access checks; harmless alone, but tampering with them would disable access checks. |
| A3. The snapshot file `%ProgramData%\Sexton\index\<serial>.snap` | A persisted copy of A1 and A2. |
| A4. Raw volume handles and the USN journal | SYSTEM-only capabilities. Anything that lets a caller steer a raw read is a privilege escalation. |
| A5. Frecency data (what the user opens) | Behavioural data about the user. |
| A6. Service availability | Sexton's search box depends on it. |

## Data flow and trust boundaries

```
 user session (medium IL)                 session 0, LocalSystem
 +----------------------+   TB1   +--------------------------------+   TB2   +-----------------+
 | Sexton app            |<======>| \\.\pipe\sexton-index           |<------->| \\.\C: raw MFT   |
 |  sexton_index_client  |  pipe  | sexton-indexd                   |  raw IO | $Secure:$SDS     |
 +----------------------+         |  index (A1,A2), frecency (A5)   |<------->| USN journal      |
                                  +--------------------------------+   TB3   +-----------------+
                                               | TB4
                                               v
                                  %ProgramData%\Sexton\index\*.snap (A3)
```

- TB1: user process to SYSTEM service. The only boundary an unprivileged
  attacker can reach directly.
- TB2/TB3: service to volume. Inputs are file system metadata, which any user
  can influence (by creating files with chosen names, sizes, deep trees).
- TB4: service to its own snapshot on disk.

## STRIDE

### Named pipe (TB1)

| Threat | Mitigation |
| --- | --- |
| S. Another local user (fast user switching, RDP session, a service account) connects and searches as if they were the desktop user. | **M1** Pipe DACL grants access only to the interactive console user's SID and SYSTEM (`D:P(A;;GRGW;;;<user>)(A;;GA;;;SY)`), no Everyone, no Administrators group, no AppContainer. **M2** After connect, the service impersonates the client, reads its token user SID and drops the connection if it is neither the console user nor SYSTEM. The DACL is the gate; M2 catches the window after a session switch where the pipe was created for the previous user. |
| S. Remote client over SMB (`\\host\pipe\sexton-index`). | **M3** `PIPE_REJECT_REMOTE_CLIENTS` on every instance. The DACL also has no NETWORK grant. |
| E. The user creates extra server instances of our own pipe (`FILE_CREATE_PIPE_INSTANCE` is inside `GENERIC_WRITE`). | The user ACE is the explicit mask `0x120183` (read/write data and attributes, synchronize, read control), never `GW`. |
| S. Pipe squatting: a user-mode process creates `\\.\pipe\sexton-index` before the service starts and harvests queries (and frecency, which tells it what the user opens). | **M4** The service creates the first instance with `FILE_FLAG_FIRST_PIPE_INSTANCE` and refuses to start if that fails. **M5** The client calls `GetNamedPipeServerProcessId` and `ProcessIdToSessionId`, and refuses a server outside session 0 (no user process can run there). A developer override exists for `--console` runs and is off by default. |
| T. Malformed or oversized frames to corrupt service memory. | **M6** Frames are `u32 op, u32 len, payload`; `len` is capped at 64 KiB before any allocation; every field is length-checked; unknown ops get an error frame and the connection closes. Strings are UTF-16 with explicit lengths, never NUL-terminated assumptions. |
| R. A client denies having searched. | Accepted. Searches are not logged: a log of every keystroke is a bigger privacy liability than the repudiation risk on a single-user desktop. |
| I. Confused deputy: the caller learns names of files it cannot see. | **M7** Every result is access-checked before its name is serialized (see "per-result access checks"). Folder sizes and "just landed" go through the same check. Results the caller cannot see are dropped silently, and counts are never reported, so a client cannot infer how many hidden matches exist. |
| I. Path-taking requests turned into a file oracle. | **M8** The protocol has no "open this path" operation. Paths a client sends (`recordOpen`, `folderSize`, the `in:` filter) are resolved against the in-memory index only, never opened, never stat'ed, and resolution of a path the caller cannot see behaves exactly like a path that does not exist. |
| I. Timing side channel: a query with hidden matches takes longer. | Accepted, low. The scan cost depends on the whole index, not on what the caller can see, and the access-check cache is per connection. |
| D. One client opens many connections or sends pathological queries (a single character, `size:>0`) to pin all cores. | **M9** At most 8 pipe instances. A query holds at most `limit` (capped at 1000) results; the scan is bounded by index size. Per-connection requests are processed serially. |
| E. Any request causes SYSTEM to act on a caller-chosen object. | **M8** again: no request names an object to open. The service never impersonates a client while touching the file system; impersonation exists only to obtain the token for `AccessCheck`, and the service reverts immediately after. |

### MFT raw access and `$Secure:$SDS` (TB2)

| Threat | Mitigation |
| --- | --- |
| T. Crafted file metadata (a user creates names, ADS, deep trees, many hard links) to trigger parser bugs in the raw MFT reader. | **M10** The record parser treats the MFT as untrusted: verifies the `FILE` signature and update sequence array, bounds-checks every attribute offset and length against the record size, rejects attribute lengths of 0, caps name length at 255 UTF-16 units, and decodes data runs with explicit buffer bounds. A bad record is skipped, not fatal. |
| T. Parent-chain cycles (corruption, or a race during a move) cause infinite loops in path building and folder-size aggregation. | **M11** Every parent walk is bounded at 1024 steps; a cycle yields a truncated path and no size propagation. |
| I. The raw read sees data that NTFS access checks would hide. | That is the design; mitigated by M7 at the output. The service reads metadata only, never file contents. |
| E. Volume handle leaks to a client. | **M12** Volume and journal handles are opened without inheritance, never duplicated, and the service starts no child processes. |
| D. Huge MFT (tens of millions of records) exhausts memory. | Compact layout (target 12 M files under 1 GB). Scan fails cleanly on allocation failure for that volume and the other volumes still serve. |

### USN journal (TB3)

| Threat | Mitigation |
| --- | --- |
| T. Journal wrap or deletion makes the index silently stale (a deleted secret file still appears, or a new one never does). | **M13** On start the saved journal id and USN are compared with `FSCTL_QUERY_USN_JOURNAL`; a different id or a saved USN below `LowestValidUsn` forces a full rescan of that volume and the status reports `rescanned`. Read errors while following (`ERROR_JOURNAL_ENTRY_DELETED`, `ERROR_JOURNAL_DELETE_IN_PROGRESS`) do the same. |
| I. Stale access decisions: a file's ACL changes and the old decision stands. | **M14** A `SECURITY_CHANGE` reason re-reads the file record, so the file's SecurityId changes in the index; decisions are cached per (SecurityId, connection), so a new SecurityId is a new decision. The cache dies with the connection, so token changes (group membership) take effect on the next connection. |
| D. A flood of journal records (build, unzip) starves queries. | **M15** Updates are applied in batches under a short exclusive lock per volume; queries take a shared lock. |

### Snapshot file on disk (TB4)

| Threat | Mitigation |
| --- | --- |
| I. The snapshot is a full listing of every file name on the machine, readable by anyone who can read `%ProgramData%`. | **M16** The directory is created with a protected DACL `D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)`: SYSTEM and Administrators only, inheritance from `%ProgramData%` (which grants Users read) cut. If the directory already exists with a different DACL, the service resets it. |
| T. A user plants or edits a snapshot so the service parses attacker bytes as SYSTEM, or swaps SDs to make access checks pass. | M16 keeps non-admins out. **M17** The loader still treats the file as untrusted: magic, version, volume serial and a 64-bit checksum over the body are verified, every offset, length and parent index is bounds-checked before use, and any failure discards the snapshot and rescans. An administrator who edits it can already read every file, so that is out of scope. |
| T. Torn write on power loss. | **M18** Written to `<serial>.snap.tmp`, flushed, then `MoveFileEx(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`. The checksum catches anything else. |
| D. Constant snapshot writes wear the disk. | Writes are batched: at most one per 30 s and only when the index changed. |

### Per-result access checks

The rule: a caller may see a name only if it could list the directory that
holds it. That is NTFS's own rule (names are data of the parent directory), so
the check is `AccessCheck(parent SD, client impersonation token,
FILE_LIST_DIRECTORY)`. With bypass traverse checking on (the Windows default),
ancestors above the parent do not matter, matching what Explorer shows.

| Threat | Mitigation |
| --- | --- |
| I. Check performed against the wrong object or token. | **M19** The token is the one obtained by `ImpersonateNamedPipeClient` + `OpenThreadToken` for this connection, never the service's own. SDs come from the index (the SecurityId recorded in the parent's `$STANDARD_INFORMATION`, resolved through `$SDS`), so no disk read happens at query time. |
| I. Unknown SecurityId (new SD created after the scan). | **M20** Fail closed: an entry whose parent SD is not in the index is not returned. The journal follower fetches unknown SDs by file id when it sees them. |
| I. Cache confusion between clients. | **M21** The decision cache is keyed by (volume, SecurityId) and lives inside the connection object, so two clients never share it. |
| E. Elevated admin clients get no more than they could see. | `AccessCheck` does not apply backup privilege, so an elevated client sees what the ACLs grant, which is conservative. |

### Frecency (A5)

| Threat | Mitigation |
| --- | --- |
| I. One user's open history shapes ranking for another. | Accepted for v1: frecency is per service, and the pipe admits one interactive user. If multi-user support is added it must be keyed by client SID. |
| T. Client records opens of paths it cannot see to probe existence. | M8: `recordOpen` returns the same result whether or not the path resolves. |

### Journal size control (`--set-journal-size`)

Admin-only CLI (needs a volume handle). Not reachable over the pipe.

## Residual risks

- Hard links: the index keeps one name per MFT record, so a second link under a
  directory the caller can list but the first cannot is not shown (fails
  closed, not open).
- Name visibility follows the parent ACL; a file whose own ACL denies the
  caller still has its name shown when the parent is listable. That matches
  `dir` and Explorer.
- A crash in the record parser (M10 notwithstanding) is a SYSTEM process
  parsing user-influenced data. The parser is the place to fuzz first.
