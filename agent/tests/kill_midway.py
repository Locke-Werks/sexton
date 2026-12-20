# SPDX-License-Identifier: GPL-3.0-or-later
#
# Phase check: the writer killed mid-delete loses nothing.
#
# Run as root on the agent host:  python3 -I kill_midway.py [--files 2000] [--keep]
#
# Builds a throwaway tree under /srv/storage/files/.sexton-test, records a
# manifest of (path, inode), sends one batch that trashes every file through
# the real broker -> writer path, SIGKILLs the writer on its first progress
# report, then checks every manifest inode is either still at its original
# path or at the matching path under .sexton-trash. Prints one JSON summary
# line and exits 0 only if nothing was lost or duplicated.

import glob
import json
import os
import shutil
import signal
import struct
import subprocess
import sys
import time

ROOT = "/srv/storage"
AGENT = "/opt/sexton/bin/sexton-agent"


def send(p, obj):
    b = json.dumps(obj).encode()
    p.stdin.write(struct.pack(">I", len(b)) + b)
    p.stdin.flush()


def recv(p):
    h = p.stdout.read(4)
    if len(h) < 4:
        return None
    (n,) = struct.unpack(">I", h)
    return json.loads(p.stdout.read(n))


def main():
    nfiles = 2000
    keep = "--keep" in sys.argv
    if "--files" in sys.argv:
        nfiles = int(sys.argv[sys.argv.index("--files") + 1])
    tag = "kill-%d" % int(time.time() * 1000)
    rel_base = "files/.sexton-test/" + tag
    base = os.path.join(ROOT, rel_base)
    os.makedirs(base)
    manifest = []
    per_dir = 100
    for i in range(nfiles):
        d = os.path.join(base, "d%03d" % (i // per_dir))
        os.makedirs(d, exist_ok=True)
        f = os.path.join(d, "f%05d.bin" % i)
        with open(f, "wb") as fh:
            fh.write(os.urandom(64))
        manifest.append((os.path.relpath(f, ROOT), os.stat(f).st_ino))
    subprocess.run(["chown", "-R", "archon:storage", os.path.join(ROOT, "files/.sexton-test")], check=True)
    subprocess.run(["chmod", "-R", "u+rwX,g+rwX", os.path.join(ROOT, "files/.sexton-test")], check=True)

    broker = subprocess.Popen(["runuser", "-u", "sexton", "--", AGENT, "broker"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    items = [{"op": "trash", "path": r} for r, _ in manifest]
    send(broker, {"id": 1, "op": "batch", "items": items})
    killed_at = None
    final = None
    while True:
        fr = recv(broker)
        if fr is None:
            break
        if fr.get("ev") == "progress" and killed_at is None:
            os.kill(int(fr["pid"]), signal.SIGKILL)
            killed_at = fr["completed"]
        if fr.get("done") is True:
            final = fr
            break
    broker.stdin.close()
    broker.wait(timeout=10)

    in_place = in_trash = lost = both = 0
    trash_hits = {}
    for path in glob.glob(os.path.join(ROOT, ".sexton-trash", "*", rel_base)):
        stamp = path[len(os.path.join(ROOT, ".sexton-trash")) + 1:].split("/", 1)[0]
        trash_hits[stamp] = path
    for rel, ino in manifest:
        here = os.path.join(ROOT, rel)
        a = os.path.exists(here) and os.lstat(here).st_ino == ino
        b = False
        for stamp in trash_hits:
            t = os.path.join(ROOT, ".sexton-trash", stamp, rel)
            if os.path.exists(t) and os.lstat(t).st_ino == ino:
                b = True
        if a and b:
            both += 1
        elif a:
            in_place += 1
        elif b:
            in_trash += 1
        else:
            lost += 1

    summary = {
        "files": nfiles,
        "killed_after_progress": killed_at,
        "broker_final": final,
        "in_place": in_place,
        "in_trash": in_trash,
        "lost": lost,
        "duplicated": both,
        "midway": 0 < in_trash < nfiles,
    }
    print(json.dumps(summary))

    if not keep:
        shutil.rmtree(os.path.join(ROOT, "files/.sexton-test"), ignore_errors=True)
        for stamp in trash_hits:
            shutil.rmtree(os.path.join(ROOT, ".sexton-trash", stamp), ignore_errors=True)
        try:
            os.rmdir(os.path.join(ROOT, ".sexton-trash"))
        except OSError:
            pass
    ok = lost == 0 and both == 0 and in_place + in_trash == nfiles and killed_at is not None
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
