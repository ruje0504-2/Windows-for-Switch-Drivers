# Switch Lite built-in controls

`switchsio` reads the built-in HDH-001 controls over UART-C. Windows VHF exposes a HID gamepad, mouse and keyboard. The controls below follow Switchroot L4T Ubuntu. [Ubuntu mapping](https://wiki.switchroot.org/wiki/linux/linux-features#joycon-mousekeyboard-mapping) · [Switchroot mapping notes](https://wiki.switchroot.org/wiki/linux/linux-changelog)

The December 4, 2026 ARM64 candidate is **0.2.7.0** in the INF and PE version resource. The accepted 0.2.6.0 recorded 1,574.6 UART interrupts/s and zero lost batches in the Stage 1 v2 capture.

| Desktop input | Windows action |
| --- | --- |
| Left stick | Move the pointer. |
| Right stick | Scroll up/down or left/right. Small deflections scroll slowly, a full tilt scrolls faster and centering stops scrolling. Horizontal scrolling depends on the application. |
| Press right stick (R3) | Hold or release the middle mouse button. |
| Left D-pad | Send the four keyboard arrow keys. Hold to repeat at the Windows keyboard rate. Diagonals send both keys. |
| ZR / ZL | Hold or release the left / right mouse button. |
| + (Plus) | Open the Windows On-Screen Keyboard. |
| Capture (square button) | Toggle desktop mappings and gamepad-only mode. |

The gamepad reports both sticks, the D-pad hat and the buttons in either mode. In gamepad-only mode, games receive Plus as Start and R3 as the right thumb button. Games supporting generic HID or DirectInput can read these controls. XInput-only games require an Xbox-compatible input device. [Microsoft controller API comparison](https://learn.microsoft.com/en-us/windows/win32/xinput/xinput-and-directinput)

The right stick sends relative HID Wheel and AC Pan detents. Its dead zone is 5000 of 32767 per axis. Fractional detents accumulate while tilted and clear on centering or a direction change. Scroll speed follows the X.Org joystick driver's default relative-scroll curve, sampled in fixed point. [X.Org scroll calculation](https://gitlab.freedesktop.org/xorg/driver/xf86-input-joystick/-/blob/master/src/jstk_axis.c) · [Switchroot Lite stick orientation](https://github.com/CTCaer/switch-l4t-kernel-4.9/blob/2d0059fd3167a8df756de2aa0489d4aa70a9fc15/drivers/input/joystick/joycon-serdev.c#L1444-L1503)

Capture releases held desktop keys and mouse buttons. Press them again after restoring desktop mode or reconnecting the controller. Each new Plus press sends one Ctrl + Windows + O tap. Held arrows are released before the shortcut so its modifiers cannot turn them into Windows desktop-switching commands. The mode survives suspend and UART reconnection. A fresh driver starts in desktop mode. [Windows accessibility shortcuts](https://support.microsoft.com/en-us/accessibility/windows/windows-keyboard-shortcuts-for-accessibility)

Use the ARM64 package with the existing Lite SIO firmware (`SWITCH_LITE_SIO=1`, `ACPI\SWOA0902`). To update the controller alone, use `Install-LiteSystem.cmd online input` in an elevated command prompt or `Install-LiteSystem.cmd offline W:\ input` from Windows PE. [Shared installer and signing](../TegraXusb/README.md#package-and-install)

Windows enumerated the gamepad and mouse and received SIO input on this Lite. Version 0.2.2.0 with the Plus shortcut was installed on the test card. The 0.2.3.0 wheel, middle button and D-pad keyboard mappings passed host report tests and were built for ARM64. Physical desktop navigation and in-game input await confirmation.

## UART-C receive timing

An input request is eight bytes at 1 Mbaud, 8N1. A report with fifteen IMU samples has an eight-byte header and a 193-byte payload. The receiver follows the length in the CRC-checked header. On each D0 entry, the PASSIVE parser learns whether header byte 6 covers all 193 payload bytes. Eight consecutive matches within the first 32 full reports enable rejection of subsequent mismatches. All learning reports are delivered. Eight learning mismatches or expiry of the 32-report window select header-only acceptance for this D0. Link renegotiation preserves the decision. Home comes from an active-low GPIO. [Wire protocol](src/sio_protocol.h)

The driver schedules input requests eight milliseconds apart while a button, D-pad direction or Home is held, or a stick is outside its dead zone (left ±3500, right ±5000). After 500 ms of neutral reports it uses 20 ms. A new active sample selects the eight-millisecond deadline measured from the last transmission. Each valid report still reaches the usual HID and motion paths. A dedicated PASSIVE system thread owns the parser and transmitter. An ordinary KTIMER covers cadence, first-IRQ waits, coalescing and link deadlines. Windows timer resolution and scheduling determine the delivered rate. [Transport and power callbacks](src/switchsio.c)

The default device hardware-key DWORD `PassiveRx=1` arms one interrupt for the next input reply. The first burst masks RX. The thread drains up to 32 bytes at a time and normally sleeps between reads. Only masked receive slices arm a high-resolution one-shot, for at most 200 µs. Its callback signals a KEVENT. The thread waits on events and the ordinary KTIMER. If a requested sleep actually takes at least 600 µs during active sampling, the thread can let the FIFO refill for up to 200 µs at PASSIVE, at most four times per frame. Idle windows use sleeping waits throughout. Active and idle windows have 7.5 ms and 12 ms deadlines. The driver re-enables RX before GPIO or VHF work. Handshake, unsolicited and late data use the interrupt ring. During an ordinary cadence wait or an RX gather, a HID credit wakes the worker to drain queued HID reports immediately. Only the start of an incomplete input frame requests a gather delay. A line error, exhausted receive budget or window timeout selects interrupt reception. After 64 consecutive solicited PIO input replies accepted by the current policy the next request probes PASSIVE reception again. A lost or rejected reply restarts qualification. The worker uses priority 12. A partial reply can finish in the ring. At the next command deadline the driver retires a missed request once receive progress has been quiet for 2 ms. Held HID state persists across a single miss. A separate 300 ms watchdog measures time since the last valid reply before releasing controls and restarting the handshake.

For an A/B comparison, set `PassiveRx=0` on the device hardware key and enter D0 again. The driver uses `FCR=0x87`, `MCR=0x62` and the same 8/20 ms schedule. INF installation preserves an existing setting. A missing or invalid value selects this interrupt mode. Both modes use the same device handle and 12-byte RX statistics IOCTL. The additional timing IOCTL returns the current mode, fast and idle send counts, accepted input reports, attempted receive windows, expired/exhausted windows and coarse-timer refill counts. Counters accumulate across D0 cycles during one driver load. [Statistics ABI](src/sensor_status.h)

The 201-byte host model produces one UART interrupt per solicited frame with working flow control, or 50/s idle and 125/s active. The eight-byte interrupt model produces 26 per frame. Physical FIFO headroom, peer flow control and Windows scheduling determine the live result. Compare signed-module identity, both IOCTL deltas, per-core ISR/DPC and thread CPU, timer activity, War3 controls and D0 releases on the device. [Host transport model](tests/test_transport.c)

The read-only CRC diagnostic `0x22608C` returns seven 32-bit words in order: Version (1), State (0 learning, 1 enforced, 2 disabled), FullFrames, Mismatches, Rejected, LearningFrames and MatchRun. Counters reset at D0 entry. Mismatches includes mismatches accepted during learning and in disabled mode. The existing 32-byte timing IOCTL remains at `0x226088`.
