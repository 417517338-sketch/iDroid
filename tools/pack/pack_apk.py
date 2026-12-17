#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""pack_apk.py — put a new kernel into an iDroid package, under a new version.

The package's AndroidManifest.xml is a binary XML: the version name is a string in it
and the version code is a number beside it.  Both are replaced in place, so that nothing
else in the manifest moves and the resources keep the compression they had (the manifest
and the resources table must be stored uncompressed, or the package does not install).

Usage:
  tools/pack/pack_apk.py --base BASE.apk --kernel libikernel.so --name 0.9-33-gDUO \
      --code 213 --ks debug.keystore --out IDuo-v0.8-b64.apk [--build-tools DIR]
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile


def find_version_name(manifest, name):
    """Where the version name stands in the manifest: it is a string, in UTF-16."""
    return manifest.find(name.encode("utf-16-le"))


def find_current_version(manifest):
    """Where the version name of the package stands: it is a string in UTF-16."""
    text = manifest.decode("utf-16-le", "ignore")
    for m in re.finditer(r"0\.9-[0-9]+-gDUO", text):
        return m.start() * 2, m.group(0)
    return -1, ""


def find_version_code(manifest, code=-1):
    """Where the version code stands: a typed value (a number) in the manifest.

    The value is a four byte number behind the four bytes that say what it is, so the
    number itself is four bytes further on. The version code is the first such number in
    the manifest (the ones after it are the SDK versions), so it is found without knowing
    what it is now.
    """
    at = manifest.find(b"\x08\x00\x00\x10")
    if at < 0:
        return -1
    if code >= 0 and struct.unpack_from("<i", manifest, at + 4)[0] != code:
        return -1
    return at + 4


def build(base, kernel, name, code, out, extra_libs=None):
    zin = zipfile.ZipFile(base)
    manifest = zin.read("AndroidManifest.xml")
    at, old_name = find_current_version(manifest)
    if at < 0:
        raise SystemExit("the package has no version name this script can find")
    old = old_name.encode("utf-16-le")
    new = name.encode("utf-16-le")
    if len(new) != len(old):
        raise SystemExit("the version name must be as long as the one it replaces")
    manifest = manifest[:at] + new + manifest[at + len(old):]
    cat = find_version_code(manifest)
    if cat < 0:
        raise SystemExit("the version code in the package is not the one this script knows")
    manifest = manifest[:cat] + struct.pack("<i", code) + manifest[cat + 4:]
    kernel_data = open(kernel, "rb").read()
    # Other libraries the build changed (the firmware preparation, for one): the name in
    # the package and the file that replaces it.
    replace = {"lib/arm64-v8a/libikernel.so": kernel_data}
    for spec in extra_libs or []:
        if "=" not in spec:
            raise SystemExit("--lib wants NAME=PATH")
        lib_name, path = spec.split("=", 1)
        replace["lib/arm64-v8a/" + lib_name] = open(path, "rb").read()

    tmp = out + ".unsigned"
    with zipfile.ZipFile(tmp, "w") as zout:
        for info in zin.infolist():
            if info.filename == "AndroidManifest.xml":
                data = manifest
            elif info.filename in replace:
                data = replace[info.filename]
            else:
                data = zin.read(info.filename)
            out_info = zipfile.ZipInfo(info.filename, date_time=info.date_time)
            out_info.compress_type = info.compress_type
            out_info.external_attr = info.external_attr
            out_info.internal_attr = info.internal_attr
            out_info.create_system = info.create_system
            zout.writestr(out_info, data)
    zin.close()
    # what the package says afterwards has to be what was asked for
    with zipfile.ZipFile(tmp) as z:
        check = z.read("AndroidManifest.xml")
    at, name_now = find_current_version(check)
    if at < 0 or name_now != name:
        raise SystemExit("the version name in the new package is %r, not %r" % (name_now, name))
    if find_version_code(check, code) < 0:
        raise SystemExit("the version code in the new package is not %d" % code)
    return tmp


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=True)
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--code", type=int, required=True)
    ap.add_argument("--ks", default="debug.keystore")
    ap.add_argument("--ks-pass", default="android")
    ap.add_argument("--out", required=True)
    ap.add_argument("--build-tools", default=os.environ.get("BUILD_TOOLS", ""))
    ap.add_argument("--lib", action="append",
                    help="another library to put in: NAME=PATH (NAME is the file name in lib/arm64-v8a)")
    args = ap.parse_args()

    bt = args.build_tools
    if not bt:
        raise SystemExit("--build-tools is needed")
    zipalign = os.path.join(bt, "zipalign")
    apksigner = os.path.join(bt, "apksigner")
    tmp = build(args.base, args.kernel, args.name, args.code, args.out, args.lib)
    aligned = args.out + ".aligned"
    subprocess.run([zipalign, "-f", "4", tmp, aligned], check=True)
    subprocess.run([apksigner, "sign", "--ks", args.ks, "--ks-pass", "pass:" + args.ks_pass,
                    "--key-pass", "pass:" + args.ks_pass, "--out", args.out, aligned], check=True)
    os.unlink(tmp)
    os.unlink(aligned)
    print("wrote %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
