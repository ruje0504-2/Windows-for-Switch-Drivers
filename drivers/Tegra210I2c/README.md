# Tegra210 I²C

**1.0.0.11** serializes SpbCx requests at PASSIVE_LEVEL and uses a high-resolution timer for FIFO waits. Requests arriving above PASSIVE_LEVEL are handed to a WDF worker.

On Stage 1 v2 boot `156489`, all three `ACPI\SWOA0201` controller instances (1, 3 and 5) started with Code 0 on `oem16.inf`. C000, C500 and D000 each reported `D0EntryDone=1`. D000 reported zero errors, NACKs and timeouts. The Stage 2 rollback confirmed the same signed SYS on all three instances. [Hardware identity](../../docs/hdh001/README.md#stage-1-v2-platform-drivers)

Use `python3 drivers/Tegra210I2c/build-arm64.py <output-directory>` from the repository root to build the ARM64 SYS with its version resource. [Build script](build-arm64.py)
