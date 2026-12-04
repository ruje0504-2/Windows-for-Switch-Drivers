# Switch battery driver

**1.0.0.16** rate-limits HUD telemetry retries after each gauge attempt and keeps the USB-C host VBUS watchdog active. Stage 1 v2 boot `156489` loaded `oem23.inf` with Code 0 and reported `DriverVersion=16`, 89% battery and external power online. Gauge, charger, class initialization and charge-policy status were all zero. The persistent `LastGaugeError` value was `0xC0000184` before and after installation. [Hardware identity](../../docs/hdh001/README.md#stage-1-v2-platform-drivers)

The merged source also retains the default branch's suspend guard for battery-class hardware queries. Its query and rebind acceptance was recorded on 1.0.0.15. [Suspend-query controls and results](tests/README.md)
