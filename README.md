<div align="center">

<img src="assets/sexton.ico" width="96" alt="Sexton">

# Sexton

**A file manager and Win-key launcher for Windows 11 that keeps the graveyard tidy and never buries anything for good.**

[![release](https://img.shields.io/github/v/release/Locke-Werks/sexton?style=flat-square&color=d6262a)](https://github.com/Locke-Werks/sexton/releases)
[![license](https://img.shields.io/badge/license-GPLv3-d6262a?style=flat-square)](LICENSE)
[![platform](https://img.shields.io/badge/platform-Windows%2011-d6262a?style=flat-square)](#requirements)

</div>

---

A sexton looks after the churchyard: digs the plots, keeps the register, knows
where everyone is. This one does the same for your disks. It is a file manager
with an NTFS-journal index behind its search box, and a launcher that answers
the Win key before the Start menu gets a word in.

Removal is never permanent. Deletes go to the Recycle Bin, and where the bin is
off or the file is too big for it, to a `.sexton-trash` folder you can restore
from. Nothing gets six feet under without a way back up.

## Requirements

- Windows 11, x64.
- Administrator rights to install: the index service runs as LocalSystem.
- NTFS for indexed search. Other volumes still browse, just without the index.

## Install

Run `Sexton-Setup.exe` from the [releases](https://github.com/Locke-Werks/sexton/releases).
It installs to `Program Files\Sexton`, registers and starts the index service,
and adds a Start menu entry. Two options, both off by default: start the
launcher at sign-in, and grow the USN journal to 512 MB so the index survives a
long weekend without rescanning.

Unattended:

```
Sexton-Setup.exe /S
Sexton-Setup.exe /S /O:launcher=on /O:journal=on
"C:\Program Files\Sexton\.lw\uninstall.exe" /uninstall /S
```

## Build

MSVC 2022, CMake 3.28 or newer, Ninja, Qt 6.11.3 (`msvc2022_64`). From a
Developer prompt:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_PREFIX_PATH=C:/Qt/6.11.3/msvc2022_64
cmake --build build
ctest --test-dir build -LE "interactive|live|gui"
```

The excluded labels need a desktop, a running service or the storage server.

## How it is laid out

| Process | Job |
| --- | --- |
| `sexton.exe` | The UI and the launcher host. Single instance: a second launch hands over to the first. |
| `sexton-shellhost.exe` | Shell helper. Context menus, shell verbs and other COM that is better crashing somewhere else. |
| `sexton-elevate.exe` | One-shot elevated helper for the operation that needs admin, then it exits. |
| `sexton-indexd.exe` | Windows service. Reads the MFT, follows the NTFS USN journal, answers searches on `\\.\pipe\sexton-index` with access checks against the caller. Also hosts history tracing to `%ProgramData%\Sexton\history`. |
| `sexton-7z.dll` | Archive engine, built from vendored NanaZip / 7-Zip sources. |

`docs/threat-model.md` covers why a SYSTEM service holding every file name on
the box does not hand them to whoever asks.

## The storage server

Sexton can also work a remote share it knows about. A small Rust agent
(`agent/`) runs on the storage server behind the `S:` share and is reached over
private network through SSH. It does search, hashing (BLAKE3, SHA-256), batched
rename/move/trash/restore, and archive extract and compress on the server, so a
few hundred gigabytes do not have to cross the wire to be renamed. Trash there
lands in `.sexton-trash` with the original path kept. When the agent is not
reachable, Sexton falls back to plain SMB and does the work itself, slower.

`agent/DEPLOY.md` is the deployment record.

## Status

Written so far: the file manager (ported from Ossuary), the Win-key launcher,
the index service, history tracing, the archive engine, collections, the file
inspector (Strata parsers: PE, ZIP, PDF, images, TIFF, SQLite, GGUF, registry
hives) and the storage agent and its client. 0.1.0 is the first build that
installs as one product.

Not done yet: the archive engine ships without NanaZip's extra codecs (Brotli,
Lizard, LZ5, Kanzi) and without the x64 assembly paths, so some formats are
missing and the rest run on C fallbacks. The "made of" column stays empty for
folders: the index service does not keep per-kind totals yet. Thumbnails for
the inspector are drawn in process rather than in the shell helper, so a bad
shell thumbnail handler can still take the window down with it. The duplicate
finder hashes S: over SMB instead of asking the agent. Each
`src/*/PROVENANCE.md` lists what came from where.

## License

GPLv3. See [LICENSE](LICENSE). The 7-Zip and NanaZip licences ship beside
`sexton-7z.dll`.
