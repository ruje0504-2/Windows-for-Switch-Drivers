#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the deployment verifier as a CLI against saved registry and file fixtures."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

VERIFY = Path(__file__).resolve().parents[1] / "winarm/verify-deployment.py"
BUILD = "abcd01234567"
UTC = 134412345670000000
BOOT = UTC + 10000000


def receipt(action, version=2, build=BUILD, utc=UTC, size=512, ready=1, seq=4,
            system_time=BOOT, qpc=2, driverver=0x0005010c):
    prefix = struct.pack("<5Ii2I4Q", version, driverver, action, seq, 0, 0, 1, ready, system_time, qpc, 3, 4)
    return prefix if version == 1 else prefix + struct.pack("<24sQII", build.encode(), utc, size, 0)


def main():
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        active, store, runtime, prepare = [root / key for key in ("system", "store", "runtime", "prepare")]
        blob = b"signed-sys-fixture"
        active.write_bytes(blob)
        store.write_bytes(blob)
        runtime.write_bytes(receipt(0))
        prepare.write_bytes(receipt(1))
        capture = dict(system="system", driver_store="store", Runtime="runtime", LastPrepare="prepare",
                       LastRelease=None, BootTimeUtc=BOOT, HibernateEnabled=0)
        snapshot = root / "snapshot.json"
        snapshot.write_text(json.dumps(capture))
        pkg = dict(build_id=BUILD, build_time_utc=UTC, receipt_driverver=0x0005010c, signed_package_sha256={
            "nvtsdhc.sys": hashlib.sha256(blob).hexdigest()})
        manifest = root / "packages.json"
        manifest.write_text(json.dumps(dict(packages=dict(lite=pkg))))
        cmd = [sys.executable, str(VERIFY), "--snapshot", str(snapshot), "--manifest", str(manifest)]

        def check(accepted):
            result = subprocess.run(cmd, capture_output=True, text=True)
            assert result.returncode == (0 if accepted else 1), (result.stdout, result.stderr)
            return result

        check(True)  # Receipt exactly at boot is fresh.
        for path, data in [(store, b"other"), (runtime, receipt(0, build="badc01234567")),
                           (prepare, receipt(1, utc=UTC - 1)), (prepare, receipt(1, size=128)),
                           (runtime, receipt(0, driverver=0x0005010b)), (prepare, receipt(1, driverver=0x0005010b)),
                           (prepare, receipt(1, ready=0)), (prepare, receipt(0)), (prepare, b"short"),
                           (runtime, receipt(0, system_time=BOOT-1)), (prepare, receipt(1, system_time=BOOT-1))]:
            old = path.read_bytes()
            path.write_bytes(data)
            check(False)
            path.write_bytes(old)
        release = root / "release"
        snapshot.write_text(json.dumps(dict(capture, LastRelease=release.name)))
        # Prepare has QPC 2. Equal wall time is allowed, equal QPC is not.
        for qpc, wall_time, accepted in ((1, BOOT, True), (2, BOOT, False),
                                         (3, BOOT, False), (1, BOOT+1, False)):
            release.write_bytes(receipt(2, seq=3, system_time=wall_time, qpc=qpc))
            check(accepted)
        # A full boot restarts preparation sequencing after hibernation was disabled.
        prepare.write_bytes(receipt(1, seq=1))
        release.write_bytes(receipt(2, seq=17, system_time=BOOT-1))
        check(True)
        release.write_bytes(receipt(2, seq=17, system_time=BOOT))
        check(False)
        prepare.write_bytes(receipt(1))
        release.write_bytes(receipt(1, seq=3, qpc=1))
        check(False)
        release.write_bytes(b"bad")
        check(False)
        for key in ("BootTimeUtc", "LastRelease"):
            snapshot.write_text(json.dumps({k: v for k, v in capture.items() if k != key}))
            check(False)
        snapshot.write_text(json.dumps(dict(capture, BootTimeUtc=0)))
        check(False)
        snapshot.write_text(json.dumps(capture))
        active.write_bytes(b"other")
        store.write_bytes(b"other")
        check(False)
        active.write_bytes(blob)
        store.write_bytes(blob)
        prepare.write_bytes(receipt(1, version=1, driverver=0x0005010b))
        legacy = subprocess.check_output([sys.executable, str(VERIFY), "--read-receipt", str(prepare)])
        assert json.loads(legacy)["Version"] == 1
        check(False)
        prepare.write_bytes(receipt(1))
        snapshot.write_text(json.dumps(dict(capture, HibernateEnabled=1)))
        assert "powercfg /h off" in check(False).stderr
    print("PASS deployment CLI: v1 read, v2 identity, bound hashes, boot FILETIME boundaries, previous-boot high Seq ignored, current-boot release ordering, preparation, S4")


def check_stage3(snapshot, manifest):
    """Replay boot 156938 directly, then change only its release QPC."""
    capture = json.loads(snapshot.read_text(encoding="utf-8-sig"))
    assert capture["BootTimeUtc"] == 134408693401567609
    cmd = [sys.executable, str(VERIFY), "--manifest", str(manifest), "--snapshot"]
    good = subprocess.run([*cmd, str(snapshot)], capture_output=True, text=True)
    assert good.returncode == 0, good.stderr
    result = json.loads(good.stdout)
    released, prepared = result["LastRelease"], result["LastPrepare"]
    assert (released["Seq"], released["PerfCounter"]) == (2, 590327971)
    assert (prepared["Seq"], prepared["PerfCounter"]) == (1, 592750047)

    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        data = bytearray((snapshot.parent / capture["LastRelease"]).read_bytes())
        struct.pack_into("<Q", data, 40, prepared["PerfCounter"] + 1)  # v2 PerfCounter offset
        (root / "late-release.bin").write_bytes(data)
        for key in ("system", "driver_store", "Runtime", "LastPrepare"):
            capture[key] = str((snapshot.parent / capture[key]).resolve())
        capture["LastRelease"] = "late-release.bin"
        late = root / "snapshot.json"
        late.write_text(json.dumps(capture))
        bad = subprocess.run([*cmd, str(late)], capture_output=True, text=True)
        assert bad.returncode == 1 and "QPC" in bad.stderr, (bad.stdout, bad.stderr)
    print("PASS boot 156938 archived snapshot accepted; release QPC one tick after prepare rejected")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage3", nargs=2, type=Path, metavar=("SNAPSHOT", "MANIFEST"),
                        help="also replay the original boot 156938 capture and a late-release control")
    args = parser.parse_args()
    main()
    if args.stage3:
        check_stage3(*args.stage3)
