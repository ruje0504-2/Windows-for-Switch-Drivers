# Switch Lite built-in controls

`switchsio` reads the built-in HDH-001 controls over UART-C. Windows VHF exposes a HID gamepad, mouse and keyboard. The controls below follow Switchroot L4T Ubuntu. [Ubuntu mapping](https://wiki.switchroot.org/wiki/linux/linux-features#joycon-mousekeyboard-mapping) · [Switchroot mapping notes](https://wiki.switchroot.org/wiki/linux/linux-changelog)

**0.2.9.0** adds A, B, X and Y to desktop mode. The HID gamepad layout is unchanged.

The owner selected **0.2.8.1** as the runtime baseline after boot `159040` loaded the signed driver with Code 0. SYS SHA-256: `fd25bfedf313492e7613401ff47dbdc53b9f4d2fa4f6d2db6d23036c4deb4e76`. The owner waived the remaining steady-idle and War3 IRQ/lost-batch measurements. This selection does not establish an interrupt-rate improvement or close the unexplained War3 restart on boot `158598`.

Stage 1 v2 boot `156489` loaded **0.2.6.0** from `oem20.inf` with Code 0. In the matched five-second A/B windows, ETW recorded a drop in SIO ISRs from 3,261.0 to 1,574.6/s (−51.7%). PDH total Core 0 interrupts fell from 3,650.7 to 2,019.7/s (−44.7%). All 7,873 SIO ISRs in the B window were claimed. Every diagnostic read reported `RxLostBatches=0`. Core 1–3 interrupt rates rose, and four-core idle-thread residency fell from 82.87% to 77.65% in those windows. [Hardware identity](../../docs/hdh001/README.md#stage-1-v2-platform-drivers)

| Desktop input | Windows action |
| --- | --- |
| A / B / X | Enter / Backspace / Escape. Hold to repeat at the Windows keyboard rate. |
| Y | Switch tasks with one Alt+Tab tap per press. |
| Left stick | Move the pointer. |
| Right stick | Scroll up/down or left/right. Small deflections scroll slowly, a full tilt scrolls faster and centering stops scrolling. Horizontal scrolling depends on the application. |
| Press right stick (R3) | Hold or release the middle mouse button. |
| Left D-pad | Send the four keyboard arrow keys. Hold to repeat at the Windows keyboard rate. Diagonals send both keys. |
| ZR / ZL | Hold or release the left / right mouse button. |
| + (Plus) | Open the Windows On-Screen Keyboard. |
| Capture (square button) | Toggle desktop mappings and gamepad-only mode. |

The gamepad reports both sticks, the D-pad hat and the buttons in either mode. In gamepad-only mode, games receive Plus as Start and R3 as the right thumb button. Games supporting generic HID or DirectInput can read these controls. XInput-only games require an Xbox-compatible input device. [Microsoft controller API comparison](https://learn.microsoft.com/en-us/windows/win32/xinput/xinput-and-directinput)

The right stick sends relative HID Wheel and AC Pan detents. Its dead zone is 5000 of 32767 per axis. Fractional detents accumulate while tilted and clear on centering or a direction change. Scroll speed follows the X.Org joystick driver's default relative-scroll curve, sampled in fixed point. [X.Org scroll calculation](https://gitlab.freedesktop.org/xorg/driver/xf86-input-joystick/-/blob/master/src/jstk_axis.c) · [Switchroot Lite stick orientation](https://github.com/CTCaer/switch-l4t-kernel-4.9/blob/2d0059fd3167a8df756de2aa0489d4aa70a9fc15/drivers/input/joystick/joycon-serdev.c#L1444-L1503)

The square Capture button at the bottom left turns desktop mapping off and on. Capture releases held desktop keys and mouse buttons. Press them again after restoring desktop mode or reconnecting the controller. Each new Plus press sends one Ctrl + Windows + O tap. Plus takes priority if pressed together with Y. A shortcut releases ordinary keys first and suppresses them until a fresh press. The mode survives suspend and UART reconnection. A fresh driver starts in desktop mode. [Windows accessibility shortcuts](https://support.microsoft.com/en-us/accessibility/windows/windows-keyboard-shortcuts-for-accessibility)

Use the ARM64 package with the existing Lite SIO firmware (`SWITCH_LITE_SIO=1`, `ACPI\SWOA0902`). To update the controller alone, use `Install-LiteSystem.cmd online input` in an elevated command prompt or `Install-LiteSystem.cmd offline W:\ input` from Windows PE. [Shared installer and signing](../TegraXusb/README.md#package-and-install)

Windows enumerated the gamepad and mouse and received SIO input on this Lite. Version 0.2.2.0 with the Plus shortcut was installed on the test card. The 0.2.3.0 wheel, middle button and D-pad keyboard mappings passed host report tests and were built for ARM64. Physical desktop navigation and in-game input await confirmation.

## UART-C receive timing

An input request is eight bytes at 1 Mbaud, 8N1. A report with fifteen IMU samples has an eight-byte header and a 193-byte payload. The receiver follows the length in the CRC-checked header. On each D0 entry, the PASSIVE parser learns whether header byte 6 covers all 193 payload bytes. Eight consecutive matches within the first 32 full reports enable enforcement. A matching full report clears the rejection streak. On the sixteenth consecutive mismatch the driver accepts that report and switches to header-only acceptance for the rest of this D0. All learning reports are delivered. Eight learning mismatches or expiry of the 32-report window select header-only acceptance for this D0. Link renegotiation preserves the decision. Home comes from an active-low GPIO. [Wire protocol](src/sio_protocol.h)

The 8 ms active and 20 ms idle periods use four rest anchors in decoded axis units. Each anchor must lie within ±8192 of center. With buttons, D-pad and Home released, 500 ms within ±2048 of those anchors selects idle if the desktop mouse also stays quiet. Any relative motion, vertical or horizontal scroll, or held mouse button in the generated report selects the active deadline on that frame. Moving beyond an anchor band restarts the interval. A stick held at half travel stays active in both modes. A steady raw offset of 1850 or 2250 can settle in gamepad-only mode. If the same offset produces mouse motion in desktop mode, it keeps the active cadence. The anchors affect timing only. Gamepad axes and pointer processing use the original decoded samples.

A priority-8 PASSIVE thread owns the parser and transmitter. Active sends use a high-resolution cadence event. Idle sends use an ordinary timer with a 20 ms phase so rounding individual waits need not accumulate. After a missed slot the thread starts a fresh schedule. It keeps at least 8 ms between input requests.

With the default device hardware-key DWORD `PassiveRx=1`, the first UART RX interrupt masks reception interrupts and wakes the thread. It drains available bytes until LSR.DR clears, the frame ends, a line error occurs or the 216-byte budget expires. It sleeps on a one-shot 500 µs slice only inside the owned RX burst, only at the active cadence; idle sampling uses the IRQ/PIO receiver without high-resolution receive slices. A slow but progressing, header-checked frame can extend the nominal 15 ms active or 18 ms idle deadline up to 24 ms from transmission. An absent or stalled reply can retire at the request deadline after 2 ms of quiescence. The 300 ms link watchdog releases held controls on sustained loss. These waits run without spinning. Both high-resolution timers signal events and Stop joins the worker before deleting them.

`PassiveRx=0` selects interrupt reception. Both modes use the proven `FCR=0x87` and `MCR=0x62`. A line error or expired PASSIVE window hands the FIFO back to PIO. After 64 consecutive clean solicited PIO inputs while PASSIVE is disabled, the driver can probe PASSIVE again. Ordinary idle PIO frames do not prequalify that recovery. The 32-byte v1 timing IOCTL retains its CoarseFills field and returns zero in this version. [Statistics ABI](src/sensor_status.h)

On boot 158053, version 0.2.7.0 accepted 44,384 full CRC-matching inputs with zero lost batches. All 683 PASSIVE windows expired and the idle request count was zero. For the historical 0.2.8.0 candidate, the host matrix runs 500 active and 500 settled-idle frames at each of six combinations of RTS watermark and timer floor. At 1.5 ms MCU turnaround all cells deliver one UART interrupt per accepted frame with zero window timeouts. Active throughput spans 47.26–115.47 Hz. At 16 bytes and 1.5 ms per sleep even idle is limited to 47.26 Hz. Run `python3 drivers/SwitchSensor/tests/test-poll-owner.py rates` for the separate 100–125 Hz active and 50 Hz idle performance gate. [Host transport model](tests/test_transport.c)

The read-only CRC diagnostic `0x22608C` returns seven 32-bit words. Their order is Version (1), State (0 learning, 1 enforced, 2 disabled), FullFrames, Mismatches, Rejected, LearningFrames and MatchRun. Counters reset at D0 entry. Mismatches counts every mismatch, including the report that disables enforcement. Rejected counts only discarded reports. MatchRun records the learning streak. The existing 32-byte timing IOCTL remains at `0x226088`.

In 0.2.8.1, the six idle host-model rate cases pass at approximately 50 Hz. Five of six active-rate model cases still fail their rate target. Final ASan/UBSan and TSAN transport suites passed; these are host checks, not replacement hardware measurements. [Owner decision](../../docs/hdh001/owner-baseline-20261204.json)
