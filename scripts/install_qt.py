"""Install Qt 6.11.3 msvc2022_64 from the new qtsdkrepository layout.

aqtinstall 3.3.0 does not understand the per-version/per-arch repo layout
(qt6_6113/qt6_6113_msvc2022_64/) that Qt moved to for 6.11.x, so this reads
Updates.xml directly, resolves dependencies, downloads, verifies and extracts
into a staging dir, then moves the finished tree into place with one rename.
"""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import time
import urllib.request
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor

VER = "6.11.3"
VER_NODOT = "6113"
ARCH = "win64_msvc2022_64"
ARCH_DIR = "msvc2022_64"
BASE = (
    "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/"
    f"qt6_{VER_NODOT}/qt6_{VER_NODOT}_{ARCH_DIR}"
)
WANTED_ADDONS = []


def fetch(url, retries=4):
    last = None
    for attempt in range(retries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "qt-installer-script"})
            with urllib.request.urlopen(req, timeout=120) as r:
                return r.read()
        except Exception as e:  # network hiccups on mirrors are common
            last = e
            time.sleep(2 * (attempt + 1))
    raise RuntimeError(f"fetch failed: {url}: {last}")


def download_to(url, dest, retries=4):
    last = None
    for attempt in range(retries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "qt-installer-script"})
            with urllib.request.urlopen(req, timeout=300) as r, open(dest + ".part", "wb") as f:
                shutil.copyfileobj(r, f, 1 << 20)
            os.replace(dest + ".part", dest)
            return
        except Exception as e:
            last = e
            time.sleep(2 * (attempt + 1))
    raise RuntimeError(f"download failed: {url}: {last}")


def parse_updates(xml_bytes):
    root = ET.fromstring(xml_bytes)
    pkgs = {}
    for p in root.findall("PackageUpdate"):
        name = p.findtext("Name")
        archives = [a.strip() for a in (p.findtext("DownloadableArchives") or "").split(",") if a.strip()]
        deps = [d.strip() for d in (p.findtext("Dependencies") or "").split(",") if d.strip()]
        # Map archive name -> target subdir, from the Extract operations.
        targets = {}
        for op in p.iter("Operation"):
            if op.get("name") != "Extract":
                continue
            args = [a.text or "" for a in op.findall("Argument")]
            if len(args) >= 2:
                targets[args[1].strip()] = args[0].strip()
        pkgs[name] = {
            "name": name,
            "version": p.findtext("Version"),
            "archives": archives,
            "deps": deps,
            "targets": targets,
        }
    return pkgs


def resolve(pkgs, roots):
    out, seen, skipped = [], set(), set()
    stack = list(roots)
    while stack:
        n = stack.pop()
        if n in seen:
            continue
        seen.add(n)
        if "debug_information" in n or n not in pkgs:
            skipped.add(n)
            continue
        out.append(n)
        stack.extend(pkgs[n]["deps"])
    return sorted(out), sorted(skipped)


def verify(path, url):
    """Check against .sha256 or .sha1 published next to the archive."""
    for ext, algo in ((".sha256", hashlib.sha256), (".sha1", hashlib.sha1)):
        try:
            expected = fetch(url + ext, retries=2).decode().split()[0].strip().lower()
        except Exception:
            continue
        h = algo()
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
        got = h.hexdigest()
        if got != expected:
            raise RuntimeError(f"{ext[1:]} mismatch for {path}: expected {expected}, got {got}")
        return ext[1:]
    return None


def find_7z():
    for c in (shutil.which("7z"), r"C:\Program Files\7-Zip\7z.exe"):
        if c and os.path.exists(c):
            return c
    return None


def extract(archive, dest, sevenzip):
    os.makedirs(dest, exist_ok=True)
    if sevenzip:
        r = subprocess.run([sevenzip, "x", "-y", "-bso0", "-bsp0", f"-o{dest}", archive],
                           capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(f"7z failed on {archive}: {r.stdout}{r.stderr}")
    else:
        import py7zr
        with py7zr.SevenZipFile(archive, "r") as z:
            z.extractall(dest)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--staging", default=r"C:\Qt\_staging_6113")
    ap.add_argument("--downloads", default=None)
    ap.add_argument("--final-root", default=r"C:\Qt")
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--stage-only", action="store_true", help="stop before moving into place")
    ap.add_argument("--finalize", action="store_true", help="only move an existing staged tree into place")
    args = ap.parse_args()

    final = os.path.join(args.final_root, VER, ARCH_DIR)
    if os.path.exists(final):
        sys.exit(f"{final} already exists; refusing to overwrite")
    if args.finalize:
        finalize(os.path.join(args.staging, VER, ARCH_DIR), final)
        return

    dl_dir = args.downloads or os.path.join(args.staging, "_downloads")
    xml = fetch(BASE + "/Updates.xml")
    pkgs = parse_updates(xml)

    roots = [f"qt.qt6.{VER_NODOT}.{ARCH}"] + [f"qt.qt6.{VER_NODOT}.addons.{m}.{ARCH}" for m in WANTED_ADDONS]
    missing = [r for r in roots if r not in pkgs]
    if missing:
        sys.exit(f"packages not in repo: {missing}")
    selected, skipped = resolve(pkgs, roots)

    print("Packages selected:")
    for n in selected:
        print(f"  {n}  {pkgs[n]['version']}  ({len(pkgs[n]['archives'])} archives)")
    print("Dependencies skipped (not in this repo or debug info):")
    for n in skipped:
        print(f"  {n}")

    jobs = []  # (pkg, archive, url, local, target)
    for n in selected:
        p = pkgs[n]
        for a in p["archives"]:
            url = f"{BASE}/{n}/{p['version']}{a}"
            local = os.path.join(dl_dir, f"{n}__{a}")
            target = p["targets"].get(a, "@TargetDir@")
            jobs.append((n, a, url, local, target))
    if args.dry_run:
        for j in jobs:
            print(j[2], "->", j[4])
        return

    os.makedirs(dl_dir, exist_ok=True)

    def do_download(j):
        n, a, url, local, _ = j
        if not os.path.exists(local):
            download_to(url, local)
        algo = verify(local, url)
        return a, os.path.getsize(local), algo

    total = 0
    with ThreadPoolExecutor(args.jobs) as ex:
        for a, size, algo in ex.map(do_download, jobs):
            total += size
            print(f"  downloaded {a}  {size / 1e6:.1f} MB  verified={algo or 'NO CHECKSUM'}")
    print(f"Total download: {total} bytes ({total / 1e6:.1f} MB)")

    sevenzip = find_7z()
    print("Extractor:", sevenzip or "py7zr")
    for n, a, url, local, target in jobs:
        dest = target.replace("@TargetDir@", args.staging).replace("/", os.sep)
        print(f"  extract {a} -> {dest}")
        extract(local, dest, sevenzip)

    staged = os.path.join(args.staging, VER, ARCH_DIR)
    if not os.path.isdir(os.path.join(staged, "bin")):
        sys.exit(f"unexpected layout: {staged} has no bin/")

    # Post-install fixups the official installer/aqtinstall perform.
    with open(os.path.join(staged, "bin", "qt.conf"), "w", newline="\n") as f:
        f.write("[Paths]\nPrefix=..\n")

    print("TOTAL_BYTES", total)
    if args.stage_only:
        print("Staged (not moved):", staged)
        return
    finalize(staged, final)


def finalize(staged, final):
    # One rename on the same volume, so a glob over C:/Qt/6.*/msvc2022_64
    # never sees a partially populated tree.
    os.makedirs(os.path.dirname(final), exist_ok=True)
    try:
        os.rename(staged, final)
    except OSError:
        # Staging on another volume (a CI runner's D:) cannot be renamed
        # across; copy beside the target on its own volume, then rename, so
        # the finished tree still appears in one step.
        beside = final + ".partial"
        shutil.rmtree(beside, ignore_errors=True)
        shutil.copytree(staged, beside)
        os.rename(beside, final)
        shutil.rmtree(staged, ignore_errors=True)
    print("Installed:", final)


if __name__ == "__main__":
    main()
