"""Tests the launcher's parts on a computer: the discs it knows, and an update put in place. SPDX-License-Identifier: GPL-3.0-or-later
usage: run.py BUILD_DIR [WORK_DIR]"""
import json, os, shutil, struct, subprocess, sys, zipfile
build, work = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else "/tmp/racrs")
here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
shutil.rmtree(work, ignore_errors=True)
app = f"{work}/places/PPSA94792"
def put(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "wb").write(data)
def iso(path, name, size):
    b = bytearray(2048 * 20)
    b[16 * 2048:16 * 2048 + 6] = b"\x01CD001"
    struct.pack_into("<I", b, 16 * 2048 + 158, 17); struct.pack_into("<I", b, 16 * 2048 + 166, 2048)
    r = bytearray(46); r[0] = 46; struct.pack_into("<I", r, 2, 18); struct.pack_into("<I", r, 10, 60); r[32] = 12; r[33:45] = b"SYSTEM.CNF;1"
    b[17 * 2048:17 * 2048 + 46] = r
    t = f"BOOT2 = cdrom0:\\{name};1\r\nVER = 1.00\r\n".encode(); b[18 * 2048:18 * 2048 + len(t)] = t
    put(path, b); os.truncate(path, size)
shutil.copytree(f"{here}/assets", f"{app}/launcher"); shutil.copy(f"{here}/games.json", f"{app}/launcher/")
param = json.dumps({"titleId": "PPSA94792"}).encode()
put(f"{app}/sce_sys/param.json", param); put(f"{app}/eboot.bin", b"old launcher" * 1000); put(f"{app}/rac1.bin", b"game" * 99999); put(f"{app}/gone.txt", b"x"); put(f"{app}/mine.txt", b"the player's")
put(f"{app}/launcher/build.json", json.dumps({"format": 1, "build": "16", "racrs": "0.7.1", "date": "2026-12-29", "notes": []}).encode())
put(f"{app}/launcher/files.json", json.dumps(["gone.txt", "eboot.bin"]).encode())
iso(f"{work}/other/Ratchet & Clank (USA).iso", "SCUS_971.99", 4214095872)
iso(f"{work}/data/iso/copying.iso", "SCUS_971.99", 1000000000)
iso(f"{work}/data/iso/uya.iso", "SCES_524.56", 4000000000)
put(f"{work}/data/iso/junk.iso", b"nothing" * 500)
env = dict(os.environ, RACRS_DATA=f"{work}/data", RACRS_APP=app, RACRS_PLACES=f"{work}/none\n{work}/places", RACRS_IMAGES=f"{work}/other")
def run(*a): r = subprocess.run([f"{build}/racrs-launcher-test", *a], env=env, capture_output=True, text=True); return r.returncode, r.stdout
code, said = run("images"); print(said)
assert "Ratchet & Clank (USA).iso|SCUS_971.99|rac1||1" in said and "copying.iso|SCUS_971.99|rac1|still being copied, or damaged|0" in said and "uya.iso|SCES_524.56|rac3||0" in said
def zipped(path, files, top="PPSA94792/"):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for n, d in files.items(): z.writestr(top + n, d)
def tree(): return {os.path.relpath(os.path.join(d, f), app): open(os.path.join(d, f), "rb").read() for d, _, fs in os.walk(app) for f in fs if "/.update" not in d}
new = {"eboot.bin": os.urandom(9_000_000), "rac1.bin": b"game" * 99999, "sce_sys/param.json": param, "launcher/build.json": b'{"build": "17"}', "more/deep/file": b"", "launcher/files.json": b"[]"}
before = tree()
# what must be refused, with nothing changed
zipped(f"{work}/bad.zip", dict(new, **{"../x": b"1"})); assert run("install", f"{work}/bad.zip")[0] == 1 and tree() == before
zipped(f"{work}/bad.zip", new, "PPSA94793/"); assert run("install", f"{work}/bad.zip")[0] == 1 and tree() == before
zipped(f"{work}/bad.zip", new); b = bytearray(open(f"{work}/bad.zip", "rb").read()); b[4_000_000] ^= 1; open(f"{work}/bad.zip", "wb").write(b)
code, said = run("install", f"{work}/bad.zip"); print(said); assert code == 1 and tree() == before
zipped(f"{work}/new.zip", new); code, said = run("install", f"{work}/new.zip"); print(said); after = tree()
assert code == 0 and not os.path.exists(f"{work}/new.zip") and all(after[n] == d for n, d in new.items()) and "gone.txt" not in after and after["mine.txt"] == b"the player's"
shutil.rmtree(f"{app}/.update"); print("all good")
