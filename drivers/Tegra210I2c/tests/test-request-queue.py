"""Compile the driver's FIFO, cancel handshake and PnP callbacks with pthread-backed KMDF substitutes."""
import os
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
src = (here.parent / "src/tegra210i2c.c").read_text()


def body(signature):
    start = src.index(signature)
    return src[start:src.index("\n}", src.index("{", start)) + 2]


with tempfile.TemporaryDirectory() as temp:
    out = Path(temp)
    types = src[src.index("typedef struct _TEGRA_I2C_DEVICE"):src.index("DRIVER_INITIALIZE DriverEntry;")]
    (out / "driver-types.inc").write_text(types)
    funcs = [body("static NTSTATUS TegraI2cAcquireRequestGate("), body("static VOID TegraI2cDeleteTimer("), body("static NTSTATUS TegraI2cRequestStatus("),
             src[src.index("static VOID TegraI2cCompleteActive("):src.index("/* -------------------------------------------------------------------- SPB")]]
    for name in ["VOID TegraI2cEvtRead(", "VOID TegraI2cEvtWrite(", "VOID TegraI2cEvtSequence(",
                 "NTSTATUS TegraI2cEvtD0Exit(", "VOID TegraI2cEvtIoCleanup(",
                 "NTSTATUS TegraI2cEvtReleaseHardware("]:
        funcs.append(body(name))
    (out / "driver-queue.inc").write_text("\n".join(funcs))
    exe = out / "queue"
    checks = os.environ.get("SANITIZERS", "address,undefined")
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O1", "-g", "-pthread",
                    "-Wall", "-Wextra", "-Werror", "-fno-omit-frame-pointer",
                    "-fsanitize=" + checks, "-fno-sanitize-recover=all", "-I", str(out),
                    "-I", str(here.parent / "src"), str(here / "request-queue.c"), "-o", str(exe)], check=True)
    subprocess.run([exe], check=True, timeout=60)
