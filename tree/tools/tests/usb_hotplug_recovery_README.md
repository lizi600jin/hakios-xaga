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
- `usb_hotplug_init()` runs before `usb_watch_events()` in `usb_thread`, and is
  idempotent: a state already moved by a reset/SOF in the watch window is
  preserved instead of reset to WAITING;
- CONNECTED silent-disconnect detector in `usb_hotplug_recover_tick()`: reads
  `U3D_USB20_OPSTATE` and `U3D_COMMON_USB_INTR` (read-only; no `mac_wr`), and
  arms recovery only after both opstate == 0 and no SOF for
  `USB_HOTPLUG_SILENT_MS` (250 ms). On trigger it clears `usb_configured`
  before arming `DISCONNECTED`, so the configured override at the top of the
  next tick cannot immediately revive CONNECTED (which previously caused a
  250 ms CONNECTED/DISCONNECTED oscillation that never reached the SOFT_CONN
  pulse path). Rollback boundary: set that define to 0 and remove the
  CONNECTED branch; the rest of the state machine does not depend on it;
- `usb_service_once()` is declared `bool` and returns a defined value
  (`worked`) on every path; callers ignore it (`(void)`), and the stale
  Trial804e "returns void" comment is gone;
- quiesce/worker race: `usb_service_once()`, `usb_hotplug_recover_tick()` and
  the initial writes in `usb_watch_events()` bracket port access with
  `usb_port_enter()`/`usb_port_leave()` (store `usb_thread_busy`, `dsb sy`,
  re-check `usb_quiesced`); `usb_hotplug_enter_disconnected()` refuses to
  overwrite `QUIESCED` once quiesce has started; the pullup restore re-checks
  `usb_quiesced` with a barrier right before `mac_set(SOFT_CONN)`;
  `hakios_mt6895_usb_quiesce()` waits without a deadline for
  `usb_thread_busy` to clear, then publishes `USB_HOTPLUG_QUIESCED` and
  clears the pullup. `usb_watch_events()` breaks its loop once
  `usb_quiesced` is observed (remaining direct accesses in the loop are
  reads only);
- `usb_thread` parks while quiesced and never writes `SOFT_CONN` directly;
- `hakios_mt6895_usb_quiesce()` sets `USB_HOTPLUG_QUIESCED` and waits out the
  longest in-flight pulse before clearing the pullup;
- `/dev` sysctl telemetry exposes `hotplug(state=... retries=...)`.

Executable model of the recovery state machine:

- no pulse during initial grace, pulse after;
- pullup-low duration meets the configured minimum;
- backoff doubles and clamps;
- reconnect stops probing and resets retry count;
- init after connect preserves CONNECTED;
- model mirrors the `usb_configured` override at the top of `recover_tick()`;
- CONNECTED silent disconnect requires opstate 0 *and* no SOF for the timeout,
  clears `configured` (otherwise the override revives CONNECTED), does not
  pulse on the detecting tick, then probes immediately and keeps pulsing
  with backoff instead of oscillating;
- disconnect probes immediately;
- quiesce landing mid-pulse skips restoring the pullup and sticks in QUIESCED.

## Verification status

- Host test: `cc -std=c11 -Wall -Wextra -Werror -O2` compiles cleanly and the
  binary passes (90 checks).
- Target driver: no full kernel build was run (forbidden here and the worktree
  does not carry the XNU SDK headers), so the kernel object was not compiled;
  changes are confined to the state machine above and verified by the static
  assertions, a read-only lexical balance check of the whole driver source and
  a `clang -std=gnu11 -Wall -Wextra -Werror -fsyntax-only` check of the
  modified functions extracted against minimal stubs (all pass).

## Hardware safety

The test is fully offline. It never touches adb/fastboot, never flashes, never
reboots, and never modifies the device or the `/home/lizi/IOS` tree.
