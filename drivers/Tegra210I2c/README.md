# Tegra210 I²C

**1.0.0.12** serializes SpbCx requests at PASSIVE_LEVEL and uses a high-resolution timer for FIFO waits. Requests arriving above PASSIVE_LEVEL are handed to a WDF worker.

The owner accepted 1.0.0.12 on December 4, 2026 and waived further qualification. Boot `159040` loaded SYS `02371800aa33e22420b9c2250e0c260ee8e30da0217e2ca4768d506bbecf3714` with diagnostic version 12 and all three controller instances at Code 0. Register/packet waits are now bounded at 25/50 ms. I²C5 still recorded one timeout at `0x3C` and I²C1 one at `0x4C`, both with zero errors/NACKs. The cold-start timeout is **not established as eliminated**. [Owner decision](../../docs/hdh001/owner-baseline-20261204.json)

Previously, on Stage 1 v2 boot `156489`, all three `ACPI\SWOA0201` controller instances (1, 3 and 5) started with Code 0 on `oem16.inf`. C000, C500 and D000 each reported `D0EntryDone=1`. D000 reported zero errors, NACKs and timeouts. The Stage 2 rollback confirmed the same signed SYS on all three instances. [Hardware identity](../../docs/hdh001/README.md#stage-1-v2-platform-drivers)

Use `python3 drivers/Tegra210I2c/build-arm64.py <output-directory>` from the repository root to build the ARM64 SYS with its version resource. [Build script](build-arm64.py)
