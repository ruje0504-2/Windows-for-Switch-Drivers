#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Cross-build the SDPORT miniport with locally staged Windows ARM64 WDK libraries."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parent
PROFILES = {
    "generic": (),
    "read-only": ("NV_T210_LITE_READ_ONLY=1",),
    "bounded-pio": ("NV_T210_LITE_WINARM_WRITE=1",),
    "sdr104": ("NV_T210_LITE_WINARM_WRITE=1", "NV_T214_SDR104=1"),
    "ddr200": ("NV_T210_LITE_WINARM_WRITE=1", "NV_T214_SDR104=1", "NV_T214_DDR200=1"),
}


def git(*args):
    return subprocess.check_output(["git", "-C", str(ROOT), *args], text=True).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=PROFILES)
    parser.add_argument("out", type=Path)
    parser.add_argument("--target", type=Path, help="generated per-card winarm-target.h")
    parser.add_argument("--scratch-number", type=int, help="explicit owner-reserved regular PMC scratch number")
    args = parser.parse_args()
    defines = list(PROFILES[args.profile])
    if ("NV_T210_LITE_WINARM_WRITE=1" in defines) != bool(args.target):
        parser.error("bounded profiles require --target, other profiles take no card header")
    if args.target and (args.target.name != "winarm-target.h" or not args.target.is_file()):
        parser.error("expected an existing winarm-target.h")
    commit = git("rev-parse", "HEAD")
    build_id = commit[:12] + ("_dirty" if git("status", "--porcelain", "--untracked-files=normal") else "")
    utc = time.time_ns() // 100 + 116444736000000000
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    cache = Path.home() / ".local/share/mesa-switch-woa-build"
    inc = Path(os.environ.get("WDK_INCLUDE", cache / "wdk/c/Include/10.0.26100.0"))
    lib = Path(os.environ.get("WDK_LIB", cache / "wdk/c/Lib/10.0.26100.0/km/ARM64"))
    sdk = Path(os.environ.get("SDK_INCLUDE", cache / "sdk/c/Include/10.0.26100.0"))
    cc = os.environ.get("CLANG_CL") or shutil.which("clang-cl") or "/opt/homebrew/opt/llvm/bin/clang-cl"
    ld = os.environ.get("LLD_LINK") or shutil.which("lld-link") or "/opt/homebrew/bin/lld-link"
    obj, image = out / "nvtsdhc.obj", out / "nvtsdhc.sys"
    if args.scratch_number is not None:
        if "NV_T214_SDR104=1" not in defines or not 0 <= args.scratch_number <= 299:
            parser.error("scratch-number requires a dump profile and a regular scratch number in 0..299")
        defines += [f"NV_T214_DUMP_STAGE_SCRATCH={args.scratch_number}"]
    lite_dump = "NV_T214_SDR104=1" in defines
    if lite_dump:
        defines += [f"NV_T214_BUILD_ID={build_id}", f"NV_T214_BUILD_TIME_UTC={utc}ULL"]
    flags = [cc, "--target=aarch64-pc-windows-msvc", "/nologo", "/c", "/kernel", "/GS-", "/Gy",
             "/Zl", "/O2", "/W4", "/WX", "-Werror=date-time", "-Wno-unused-parameter",
             "-Wno-unused-function", "-Wno-microsoft-anon-tag", "-Wno-ignored-pragma-intrinsic",
             "-Wno-pragma-pack", "-Wno-invalid-token-paste", "-Wno-unknown-pragmas",
             "-Wno-ignored-attributes", "-Wno-nonportable-include-path"]
    defines += ["_ARM64_", "ARM64", "_WIN64", "NTDDI_VERSION=0x0A000008", "_WIN32_WINNT=0x0A00",
                "WINVER=0x0A00", "POOL_NX_OPTIN=1"]
    flags += ["/D" + value for value in defines]
    flags += ["/imsvc" + str(p) for p in (inc / "km/crt", inc / "km", inc / "shared", sdk / "shared")]
    if args.target:
        flags += ["/I" + str(args.target.resolve().parent)]
    compile_cmd = flags + ["/Fo" + str(obj), "--", str(ROOT / "src/nvtsdhc.c")]
    link_cmd = [ld, "/nologo", "/driver", "/subsystem:native,10.0", "/machine:arm64", "/entry:DriverEntry",
                "/nodefaultlib", "/release", "/opt:ref", "/opt:icf", "/tsaware:no", "/section:.text,ERP",
                "/section:.rdata,RP", "/section:.data,RWP", "/section:.pdata,RP", "/section:INIT,ERD",
                "/timestamp:0", "/map:" + str(out / "nvtsdhc.map"), "/out:" + str(image), str(obj)]
    link_cmd += [str(lib / name) for name in ("ntoskrnl.lib", "hal.lib", "sdport.lib")]
    commands = [compile_cmd]
    if lite_dump:
        rc = os.environ.get("LLVM_RC") or shutil.which("llvm-rc") or str(Path(cc).with_name("llvm-rc"))
        resource = out / "nvtsdhc-version.res"
        commands.append([rc, "/no-preprocess", "/FO", str(resource), "--", str(ROOT / "winarm/nvtsdhc.rc")])
        link_cmd.append(str(resource))
    commands.append(link_cmd)
    for cmd in commands:
        subprocess.run(cmd, check=True)
    receipt = dict(profile=args.profile, commit=commit, build_id=build_id, build_time_utc=utc,
                   target_header_sha256=hashlib.sha256(args.target.read_bytes()).hexdigest() if args.target else None,
                   unsigned_sys_sha256=hashlib.sha256(image.read_bytes()).hexdigest(),
                   commands=commands)
    (out / "build.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(f"{args.profile} ARM64 /W4 /WX {build_id} {receipt['unsigned_sys_sha256']}")


if __name__ == "__main__":
    main()
