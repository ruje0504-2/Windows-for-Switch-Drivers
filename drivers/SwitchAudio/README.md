# SwitchAudio

SwitchAudio is the ARM64 PortCls/WaveRT speaker driver for `ACPI\SWOA0C01`.

## Version 1.0.0.12

The ARM64 build enables `/GS`, links the WDK cookie initializer and publishes the load configuration. Stage 1 v2 boot `156489` loaded `oem25.inf` with Code 0 and reported `DriverVersion=12`. WaveStatus, TopoStatus, ConnectStatus and CodecReadStatus were all zero. The Stage 2 rollback boot loaded the same signed SYS. [Hardware identity](../../docs/hdh001/README.md#stage-1-v2-platform-drivers)

The merged source also includes the default branch's ADMA retirement fix. The playback and rebind results for that fix were obtained on 1.0.0.11. [DMA retirement acceptance](tests/dma-retirement.md)
