# USB hotplug / VBUS recovery test

Host-side checks for `tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c`.

## Run

From the worktree root:

```sh
cc -std=c11 -Wall -Wextra -Werror -O2 \
   tree/tools/tests/usb_hotplug_recovery_test.c \
   -o /tmp/usb_hotplug_recovery_test && \
   /tmp/usb_hotplug_recovery_test
```

Optional argument: path to the driver source (defaults to
`tree/mtk/mt6895/drivers/usb/hakios.mt6895_usb.c`).

## What it checks

Static assertions against the real driver source:

- legacy unbounded `usb_disconnected` / `usb_reconnect_at` / 2 us pulse are gone;
- `USB_HOTPLUG_PULLDOWN_US >= 10 ms` so the host observes a detach, backoff is
  bounded (250 ms doubling to 2 s max), and initial probe has a grace period;
- `usb_hotplug_recover_tick()` checks `usb_quiesced` before and after the
  pullup-low phase, re-asserts `MISC_VBUS_FRC_EN | MISC_VBUS_ON`, and never
  performs a device/PHY reset (that clears `OTG_STS.VBUS_VALID`, which software
  cannot restore on this board);
- `DISCONN_INTR` resets protocol state and arms recovery; `RESET_INTR` resets
  state and marks connected; `SOF_INTR` cannot override a simultaneous
  disconnect/reset; `CONN_INTR` grants a fresh host enumeration window;
- `usb_thread` parks while quiesced and never writes `SOFT_CONN` directly;
- `hakios_mt6895_usb_quiesce()` sets `USB_HOTPLUG_QUIESCED` and waits out the
  longest in-flight pulse before clearing the pullup;
- `/dev` sysctl telemetry exposes `hotplug(state=... retries=...)`.

Executable model of the recovery state machine:

- no pulse during initial grace, pulse after;
- pullup-low duration meets the configured minimum;
- backoff doubles and clamps;
- reconnect stops probing and resets retry count;
- disconnect probes immediately;
- quiesce landing mid-pulse skips restoring the pullup and sticks in QUIESCED.

## Hardware safety

The test is fully offline. It never touches adb/fastboot, never flashes, never
reboots, and never modifies the device or the `/home/lizi/IOS` tree.
