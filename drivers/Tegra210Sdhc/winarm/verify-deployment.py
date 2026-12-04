#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Verify the active Windows SDHOST package and dump preparation after a full boot."""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

PREP = r"SYSTEM\CurrentControlSet\Services\nvtsdhc\Parameters\DumpPreparation"
PREFIX = struct.Struct("<5Ii2I4Q")
V2 = struct.Struct("<24sQII")


def decode(data):
    if len(data) < PREFIX.size:
        raise ValueError("truncated dump receipt")
    fields = PREFIX.unpack_from(data)
    receipt = dict(zip(("Version", "DriverVer", "Action", "Seq", "Irql", "Status", "Refs", "Ready",
                        "SystemTime", "PerfCounter", "PerfFreq", "Routine"), fields))
    if fields[0] == 1 and len(data) == PREFIX.size:
        return receipt
    if fields[0] != 2 or len(data) != PREFIX.size + V2.size:
        raise ValueError("unknown receipt version or size")
    raw, utc, size, reserved = V2.unpack_from(data, PREFIX.size)
    name = raw.rstrip(b"\0")
    if not re.fullmatch(rb"[0-9a-f]{12}(?:_dirty)?", name) or not utc or not 0 < size <= 60 * 1024 or reserved:
        raise ValueError("invalid build identity or extension size in v2 receipt")
    receipt.update(BuildId=name.decode("ascii"), BuildTimeUtc=utc, ExtensionSize=size)
    return receipt


def verify(system, store, runtime, prepared, released, boot_time, hibernate, package):
    if hibernate != 0:
        raise ValueError("hibernation must be disabled: run powercfg /h off")
    if type(boot_time) is not int or not 0 < boot_time <= 0x7fffffffffffffff:
        raise ValueError("current boot time must be a positive Windows FILETIME")
    hashes = [hashlib.sha256(path.read_bytes()).hexdigest() for path in (system, store)]
    if hashes[0] != hashes[1] or hashes[0] != package["signed_package_sha256"]["nvtsdhc.sys"]:
        raise ValueError("System32, bound DriverStore or package manifest SHA-256 mismatch")
    for data, action in ((runtime, 0), (prepared, 1)):
        if data["Version"] != 2:
            raise ValueError("legacy v1 receipt has no build identity; full reboot required")
        if data["SystemTime"] < boot_time:
            raise ValueError(f"{'Runtime' if action == 0 else 'LastPrepare'} predates the current boot")
        if "receipt_driverver" in package and data["DriverVer"] != package["receipt_driverver"]:
            raise ValueError("receipt DriverVer differs from package manifest")
        if data["Action"] != action or data["Irql"] or data["Status"]:
            raise ValueError("receipt action, IRQL or preparation status invalid")
        if (data["BuildId"], data["BuildTimeUtc"]) != (package["build_id"], package["build_time_utc"]):
            raise ValueError("loaded build identity differs from package manifest")
    if runtime["ExtensionSize"] != prepared["ExtensionSize"] or prepared["Ready"] != 1 or not prepared["Refs"]:
        raise ValueError("extension size differs or dump stack is unprepared")
    if released is not None and released["SystemTime"] >= boot_time:
        if released["Action"] != 2:
            raise ValueError("current-boot LastRelease has the wrong action")
        # Seq restarts with each loaded dump image. Both clocks span image loads.
        if released["PerfCounter"] >= prepared["PerfCounter"]:
            raise ValueError("current-boot LastRelease QPC must precede LastPrepare QPC")
        if released["SystemTime"] > prepared["SystemTime"]:
            raise ValueError("current-boot LastRelease SystemTime is later than LastPrepare")
    return dict(system=str(system), driver_store=str(store), sha256=hashes[0], BootTimeUtc=boot_time,
                Runtime=runtime, LastPrepare=prepared, LastRelease=released)


def windows_boot_filetime():
    from ctypes import wintypes

    # SystemTimeOfDayInformation (3) begins with the kernel's BootTime LARGE_INTEGER.
    # Both this value and KeQuerySystemTime in the receipt use 100 ns UTC FILETIME.
    info = (ctypes.c_int64 * 6)()
    length = wintypes.ULONG()
    query = ctypes.WinDLL("ntdll").NtQuerySystemInformation
    query.argtypes = (wintypes.ULONG, ctypes.c_void_p, wintypes.ULONG, ctypes.POINTER(wintypes.ULONG))
    query.restype = wintypes.LONG
    status = query(3, ctypes.byref(info), ctypes.sizeof(info), ctypes.byref(length))
    if status < 0 or length.value < ctypes.sizeof(ctypes.c_int64):
        raise OSError(f"cannot query current boot FILETIME (NTSTATUS 0x{status & 0xffffffff:08x})")
    return info[0]


def live_inputs(disable):
    if os.name != "nt":
        raise ValueError("live verification requires Windows on the target")
    import winreg
    windows = Path(os.environ["SystemRoot"])
    sys32 = windows / "System32"

    def reg(path, name, kind):
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, path, 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as key:
            value, actual = winreg.QueryValueEx(key, name)
        if actual != kind:
            raise ValueError(f"unexpected registry type for {name}")
        return value

    if disable:
        subprocess.run([str(sys32 / "powercfg.exe"), "/h", "off"], check=True)
    hibernate = reg(r"SYSTEM\CurrentControlSet\Control\Power", "HibernateEnabled", winreg.REG_DWORD)
    if hibernate:
        raise ValueError("run powercfg /h off before dump validation")
    enum = r"SYSTEM\CurrentControlSet\Services\nvtsdhc\Enum"
    names = set()
    for index in range(reg(enum, "Count", winreg.REG_DWORD)):
        device = reg(enum, str(index), winreg.REG_SZ)
        key = reg("SYSTEM\\CurrentControlSet\\Enum\\" + device, "Driver", winreg.REG_SZ)
        names.add(reg("SYSTEM\\CurrentControlSet\\Control\\Class\\" + key, "InfPath", winreg.REG_SZ))
    if len(names) != 1:
        raise ValueError("expected one bound nvtsdhc INF")
    published = names.pop()
    if Path(published).name != published:
        raise ValueError("expected a published INF filename")
    from ctypes import wintypes
    locate = ctypes.WinDLL("setupapi", use_last_error=True).SetupGetInfDriverStoreLocationW
    locate.argtypes = (wintypes.LPCWSTR, ctypes.c_void_p, wintypes.LPCWSTR, wintypes.LPWSTR,
                       wintypes.DWORD, ctypes.POINTER(wintypes.DWORD))
    locate.restype = wintypes.BOOL
    buf = ctypes.create_unicode_buffer(32768)
    if not locate(str(windows / "INF" / published), None, None, buf, len(buf), None):
        raise ctypes.WinError(ctypes.get_last_error())
    bound = Path(buf.value).resolve(strict=True)
    if (sys32 / "DriverStore/FileRepository").resolve() not in bound.parents:
        raise ValueError("SetupAPI did not return a DriverStore INF")
    boot_time = windows_boot_filetime()
    runtime = decode(reg(PREP, "Runtime", winreg.REG_BINARY))
    prepared = decode(reg(PREP, "LastPrepare", winreg.REG_BINARY))
    try:
        released = decode(reg(PREP, "LastRelease", winreg.REG_BINARY))
    except FileNotFoundError:
        released = None
    return sys32 / "drivers/nvtsdhc.sys", bound.with_name("nvtsdhc.sys"), runtime, prepared, released, boot_time, hibernate


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--read-receipt", type=Path, help="decode a saved v1 or v2 REG_BINARY value")
    p.add_argument("--manifest", type=Path, help="release packages.json for the expected Lite build")
    group = p.add_mutually_exclusive_group()
    group.add_argument("--snapshot", type=Path, help="offline JSON capture with paths to SYS files and binary receipts")
    group.add_argument("--disable-hibernation", action="store_true", help="run powercfg /h off on this Windows host")
    args = p.parse_args()
    try:
        if args.read_receipt:
            result = decode(args.read_receipt.read_bytes())
        else:
            if not args.manifest:
                p.error("--manifest is required for verification")
            pkg = json.loads(args.manifest.read_text())["packages"]["lite"]
            if args.snapshot:
                capture = json.loads(args.snapshot.read_text())
                paths = [args.snapshot.parent / capture[key] for key in ("system", "driver_store", "Runtime", "LastPrepare")]
                release = capture["LastRelease"]  # null records an explicitly absent registry value
                if release is not None and not isinstance(release, str):
                    raise ValueError("LastRelease must be a receipt path or null")
                released = None if release is None else decode((args.snapshot.parent / release).read_bytes())
                inputs = (*paths[:2], *(decode(path.read_bytes()) for path in paths[2:]), released,
                          capture["BootTimeUtc"], capture["HibernateEnabled"])
            else:
                inputs = live_inputs(args.disable_hibernation)
            result = verify(*inputs, pkg)
        print(json.dumps(result, indent=2))
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as exc:
        print(f"nvtsdhc verification failed: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
