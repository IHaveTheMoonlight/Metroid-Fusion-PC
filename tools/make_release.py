#!/usr/bin/env python3
"""Build the website release from a clean dist/windows tree.

Produces dist/release/<version>/:
  files/...            every shipped file, served for the launcher's updater
  latest.json          update manifest (version, notes, per-file SHA-256)
  MetroidFusionPC-windows-x64-v<version>.zip  + SHA256SUMS.txt

The version comes from kVersion in src/mf_netplay.cpp and the notes from that
version's section of CHANGELOG.md, so the exe, zip and manifest cannot drift.
"""
import hashlib, json, os, re, shutil, sys, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist", "windows")
SITE = "https://www.uwucammie.com/metroid-fusion"
NEVER = (".gba", ".sav", ".ini", ".cfg", ".json", ".old")

def version():
    src = open(os.path.join(ROOT, "src", "mf_netplay.cpp"), encoding="utf-8").read()
    return re.search(r'kVersion = "([0-9.]+)"', src).group(1)

def notes(ver):
    text = open(os.path.join(ROOT, "CHANGELOG.md"), encoding="utf-8").read()
    m = re.search(r"^## " + re.escape(ver) + r"\b.*?$(.*?)(?=^## |\Z)", text, re.S | re.M)
    if not m:
        sys.exit(f"CHANGELOG.md has no section for {ver}")
    return [l[2:].strip() for l in m.group(1).splitlines() if l.startswith("- ")]

def main():
    ver = version()
    out = os.path.join(ROOT, "dist", "release", ver)
    files_dir = os.path.join(out, "files")
    if os.path.exists(out) and "--force" not in sys.argv:
        sys.exit(f"refusing to overwrite existing release {ver}; bump kVersion or pass --force")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(files_dir)
    entries = []
    for dirpath, _, names in os.walk(DIST):
        for n in sorted(names):
            full = os.path.join(dirpath, n)
            rel = os.path.relpath(full, DIST).replace(os.sep, "/")
            if rel.lower().startswith(("saves/", "logs/", "update/")) or rel.lower().endswith(NEVER):
                sys.exit(f"refusing to release player/test file: {rel}")
            data = open(full, "rb").read()
            entries.append({"path": rel, "size": len(data),
                            "sha256": hashlib.sha256(data).hexdigest()})
            dst = os.path.join(files_dir, rel)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(full, dst)
    entries.sort(key=lambda e: e["path"])
    zip_name = f"MetroidFusionPC-windows-x64-v{ver}.zip"
    zpath = os.path.join(out, zip_name)
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        # A fixed directory timestamp keeps repeated identical builds byte-stable.
        zi = zipfile.ZipInfo("MetroidFusionPC/saves/", (1980, 1, 1, 0, 0, 0))
        zi.external_attr = 0o40775 << 16
        z.writestr(zi, "")
        for e in entries:
            z.write(os.path.join(files_dir, e["path"]), "MetroidFusionPC/" + e["path"])
    zsha = hashlib.sha256(open(zpath, "rb").read()).hexdigest()
    open(os.path.join(out, "SHA256SUMS.txt"), "w").write(f"{zsha}  {zip_name}\n")
    manifest = {
        "version": ver,
        "released": re.search(r"^## " + re.escape(ver) + r" — (\S+)",
                              open(os.path.join(ROOT, "CHANGELOG.md"), encoding="utf-8").read(),
                              re.M).group(1),
        "page": SITE + "/",
        "zip": f"{SITE}/downloads/{zip_name}",
        "zip_sha256": zsha,
        "base": f"{SITE}/releases/{ver}/files/",
        "notes": notes(ver),
        "files": entries,
    }
    json.dump(manifest, open(os.path.join(out, "latest.json"), "w"), indent=1)
    print(f"version {ver}: {len(entries)} files, zip {zip_name} sha256 {zsha}")
    print(out)

if __name__ == "__main__":
    main()
