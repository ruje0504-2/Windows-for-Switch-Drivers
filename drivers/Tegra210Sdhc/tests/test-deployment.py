#!/usr/bin/env python3
"""Run the deployment verifier as a CLI against saved registry and file fixtures."""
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


def receipt(action, version=2, build=BUILD, utc=UTC, size=512, ready=1):
    prefix = struct.pack("<5Ii2I4Q", version, 0x5010B, action, 4, 0, 0, 1, ready, 1, 2, 3, 4)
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
                       HibernateEnabled=0)
        snapshot = root / "snapshot.json"
        snapshot.write_text(json.dumps(capture))
        pkg = dict(build_id=BUILD, build_time_utc=UTC, signed_package_sha256={
            "nvtsdhc.sys": hashlib.sha256(blob).hexdigest()})
        manifest = root / "packages.json"
        manifest.write_text(json.dumps(dict(packages=dict(lite=pkg))))
        cmd = [sys.executable, str(VERIFY), "--snapshot", str(snapshot), "--manifest", str(manifest)]

        def check(accepted):
            result = subprocess.run(cmd, capture_output=True, text=True)
            assert result.returncode == (0 if accepted else 1), (result.stdout, result.stderr)
            return result

        check(True)
        for path, data in [(store, b"other"), (runtime, receipt(0, build="badc01234567")),
                           (prepare, receipt(1, utc=UTC - 1)), (prepare, receipt(1, size=128)),
                           (prepare, receipt(1, ready=0)), (prepare, receipt(0)), (prepare, b"short")]:
            old = path.read_bytes()
            path.write_bytes(data)
            check(False)
            path.write_bytes(old)
        active.write_bytes(b"other")
        store.write_bytes(b"other")
        check(False)
        active.write_bytes(blob)
        store.write_bytes(blob)
        prepare.write_bytes(receipt(1, version=1))
        legacy = subprocess.check_output([sys.executable, str(VERIFY), "--read-receipt", str(prepare)])
        assert json.loads(legacy)["Version"] == 1
        check(False)
        prepare.write_bytes(receipt(1))
        snapshot.write_text(json.dumps(dict(capture, HibernateEnabled=1)))
        assert "powercfg /h off" in check(False).stderr
    print("PASS deployment CLI: v1 read, v2 identity, bound hashes, stale receipts, preparation, S4")


if __name__ == "__main__":
    main()
