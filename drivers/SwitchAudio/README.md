# SwitchAudio

SwitchAudio is the ARM64 PortCls/WaveRT speaker driver for `ACPI\SWOA0C01`.

## Version 1.0.0.12

The INF lists `DriverVer = 12/04/2026,1.0.0.12`, superseding the 1.0.0.11 package recorded on the Switch. At device start, the driver writes the DWORD `12` to `HKLM\SYSTEM\CurrentControlSet\Services\switchaudio\Parameters\DriverVersion`. This version carries the audio implementation and `/GS` build settings reviewed for 1.0.0.11.
