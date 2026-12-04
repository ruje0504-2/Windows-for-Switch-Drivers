# Switch Lite touch driver

**1.0.2.0** restores FTM4 scanning after a controller reset, discards the stale FIFO count and drains touch events in batches. A confirmed level interrupt drives normal service, with a watchdog and a polling fallback. Stage 1 v2 boot `156489` loaded `oem21.inf` with Code 0. ProbeStatus, VhfStartStatus and Errors were zero. The internal `DriverVersion` counter is 7. The persistent `LastI2cError` value was `0xC0000184` before and after installation. [Hardware identity](../../docs/hdh001/README.md#stage-1-v2-platform-drivers)
