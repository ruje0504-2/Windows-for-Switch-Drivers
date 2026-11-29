# SwitchBattery controls

`test-suspend-queries.py` extracts the real class callbacks, suspend handling and charge policy. It covers a query queued before suspend but acquiring the lock afterward, stopped status/temperature queries, static metadata, normal D0, tags/buffer boundaries and I2C errors. Run from the repository root:

```sh
python3 drivers/SwitchBattery/tests/test-suspend-queries.py
```

It uses Clang, pthreads, ASan and UBSan. The same control rejects the previous source at the stopped-query assertion. Existing charge policy, IRP ownership, PD-current selection, charge-limit and telemetry controls are retained.

`battery-protocol-probe.c` is the exact source of the native ARM64 client used for the November 29 hardware acceptance (source SHA-256 `a790ace1da55ae41a76d656cfb031e8283b34edd6eab93846f6df8a2355d32a9`). It issues standard battery-class and private query IOCTLs, with bounded cancellation; it has no setter or driver-install operation. Normal driver query behavior may still reevaluate its existing charge-limit policy. An LLVM-MinGW ARM64 build from the repository root is:

```sh
aarch64-w64-mingw32-clang -std=c11 -O2 -Wall -Wextra -Werror \
  -Wl,--no-insert-timestamp -Idrivers/SwitchBattery/src \
  drivers/SwitchBattery/tests/battery-protocol-probe.c \
  -o battery-protocol-probe.exe
```

On Windows, `contract` checks the compiled ABI, `exit7` deliberately returns 7 to validate a runner, `check` checks valid queries plus invalid tags/short outputs, and `observe 30` reopens the device for each sample during a 30-second observation. The observer retains failed samples; do not treat its final exit code alone as a complete acceptance gate.

The accepted run observed 112 samples: 111 successful, one `ERROR_FILE_NOT_FOUND` at open during the battery devnode restart, then 103 consecutive successful samples. It separately checked query boundaries after restart and restored 1.0.0.14 before selecting the identical 1.0.0.15 package. See [full acceptance](suspend-query-acceptance-20261129.json) for exact runtime hashes, limitations and raw-receipt digests. No Windows reboot, long standby, complete charge cycle, optional three-connection BM92T path or performance gain is claimed by this run.
