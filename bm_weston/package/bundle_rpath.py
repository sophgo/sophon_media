#!/usr/bin/env python3
# Bundle weston's private runtime .so from the prebuilt/lib1131/weston sysroot
# into the install tree and set $ORIGIN rpaths -> self-contained package, never
# touches system / opencv / gst libs. glibc+loader+libgcc stay system; bmcv/
# bmlib via libsophon.
import os, sys, subprocess, shutil

DEST = sys.argv[1]
LIBSRC = sys.argv[2]
PATCHELF = sys.argv[3]
STRIP = sys.argv[4]

SKIP = set("libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0 librt.so.1 libresolv.so.2 ld-linux-aarch64.so.1 libgcc_s.so.1 libbmcv.so libbmlib.so.0 libbmlib.so".split())

def is_elf(p): return os.path.isfile(p) and not os.path.islink(p) and open(p, "rb").read(4) == b"\x7fELF"
def needed(p): return [x.strip() for x in subprocess.run([PATCHELF, "--print-needed", p], capture_output=True, text=True).stdout.split(chr(10)) if x.strip()]
def soname(p): return (subprocess.run([PATCHELF, "--print-soname", p], capture_output=True, text=True).stdout.strip() or os.path.basename(p))
def elf_under(d): return [os.path.join(r, n) for r, _, fs in os.walk(d) for n in fs if is_elf(os.path.join(r, n))]

libdir = os.path.join(DEST, "lib")
srcfiles = [os.path.join(r, n) for r, _, fs in os.walk(LIBSRC) for n in fs if is_elf(os.path.join(r, n))]
idx = {}
for p in srcfiles: idx[soname(p)] = p; idx.setdefault(os.path.basename(p), p)

roots = elf_under(os.path.join(DEST, "bin")) + elf_under(os.path.join(DEST, "libexec")) + elf_under(libdir)
bundled = set()
missing = set()
seen = set()
work = [so for r in roots for so in needed(r)]
while work:
    so = work.pop()
    if so in seen or so in SKIP or os.path.lexists(os.path.join(libdir, so)): continue
    seen.add(so)
    src = idx.get(so)
    if not src: missing.add(so); continue
    real = os.path.realpath(src)
    dstreal = os.path.join(libdir, os.path.basename(real))
    if not os.path.exists(dstreal): shutil.copy2(real, dstreal)
    if not os.path.lexists(os.path.join(libdir, so)): os.symlink(os.path.basename(real), os.path.join(libdir, so))
    bundled.add(so)
    work.extend(needed(dstreal))

allelf = elf_under(os.path.join(DEST, "bin")) + elf_under(os.path.join(DEST, "libexec")) + elf_under(libdir)
for p in allelf: subprocess.run([STRIP, "--strip-unneeded", p], check=False)
RPDIRS = [libdir, os.path.join(libdir, "weston"), os.path.join(libdir, "libweston-12")]
def rpath_for(p): return ":".join(("$ORIGIN" if os.path.relpath(t, os.path.dirname(p)) == "." else "$ORIGIN/" + os.path.relpath(t, os.path.dirname(p))) for t in RPDIRS)
for p in allelf: subprocess.run([PATCHELF, "--set-rpath", rpath_for(p), p], check=False)

print("bundled %d: %s" % (len(bundled), " ".join(sorted(bundled))))
if missing: print("WARNING not found (will fall to system): %s" % " ".join(sorted(missing)))
