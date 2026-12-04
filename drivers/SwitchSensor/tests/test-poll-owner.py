"""Compile the production receive, scheduling and D0 paths against a host UART model."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

here = Path(__file__).resolve().parent
src = (here.parent / "src/switchsio.c").read_text()

def definition(name):
    pattern = r"^static (?:VOID|BOOLEAN|ULONG|ULONGLONG|NTSTATUS) " + name + r"\([^;]*?\)\n\{"
    match = re.search(pattern, src, re.M)
    if not match:
        raise ValueError(name)
    return src[match.start():src.index("\n}", match.end()) + 2]

def run(suite):
    functions = """DrainHid ReadReady AppendHidLocked QueueHid SubmitPad SendMouseReport
        SubmitKeyboard SubmitDesktop Neutral FinishPioInput AcceptPayloadCrc Frame MarkRxLost SetRxIrq DrainFifoLocked Receive NotifyRx
        Enable Disable Now100ns WaitUntil TimerExpired WaitSlice ParseRing WaitForBurst LinkDeadline ReceiveWindow ResetLink Transmit RequestDue NeedsRxGather WaitFastSend WaitForWork Poll
        EnterD0 DeleteTimers Start Stop ExitD0 ReadSensor""".split()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        device = src[src.index("#pragma pack(push"):src.index("WDF_DECLARE_CONTEXT_TYPE")]
        constants = src[src.index("enum { Data"):src.index("static UCHAR InputDescriptor")]
        (root / "device.inc").write_text(constants + device)
        (root / "driver.inc").write_text("\n".join(definition(n) for n in functions))
        exe = root / "sio-model"
        subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-g", "-Wall", "-Wextra",
                        "-Werror", "-pthread", "-fno-omit-frame-pointer",
                        "-fsanitize=" + os.environ.get("SIO_SANITIZER", "address,undefined"),
                        "-I" + str(root), "-I" + str(here.parent / "src"),
                        str(here / "test_transport.c"), "-o", str(exe)], check=True)
        result = subprocess.run([str(exe), suite], timeout=45)
        if result.returncode:
            raise SystemExit(result.returncode if result.returncode > 0 else 128 - result.returncode)

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("suite", nargs="?", default="transport", choices=("transport", "hid", "rates"))
    run(parser.parse_args().suite)
