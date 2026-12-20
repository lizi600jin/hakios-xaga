# WiFi join trials on xaga (MT6895) — attn129 → attn135

Status: **partial**. A plain userland client can power the radio, scan, recognise a
target SSID by exact bytes, hand wifid a passphrase and get `AssociateAsync` to
accept the request. As of attn134 the client is then killed by SIGBUS ~40 ms
later, and the log ring stops carrying new records after ~3m47s. Nothing in this
document claims a working network connection.

Everything below was measured on real hardware (Redmi Note 11T Pro / xaga,
MT6895, iOS 16.5 userspace in a `redwood` ramdisk, single `boot_b` slot).

---

## 0. Test rig (so results are reproducible)

* Console: `text_console=1` + `fb_off=10723328 text_pitch=4320`, `-v` on. The
  console text goes out on USB-serial-ish console and, importantly, into an
  in-kernel ring buffer that survives a userland death.
* Log recovery: no shell in the image, so logs are recovered from the ring:
  reboot to Android with Magisk, then
  `dd if=/dev/block/by-name/xnusys of=/data/local/tmp/logbook.bin bs=4096 skip=653560 count=1025`
  (exactly 4,198,400 bytes), pull it and `strings` it. `skip`/`count` are
  device-specific; on xaga the ring sits at that fixed offset.
* Every trial is a full reflash of `boot_b` + a manual reset. Budget ~15 min per
  data point, which is why later trials deliberately instrument several
  hypotheses at once.

---

## 1. attn129 — a client request really does drive wifid's own scan path

A pure XPC client (no MobileWiFi.framework) that speaks the `wifid` Mach
service can make wifid run its *own* scan. Evidence: the shim counter
`set10` (an 80211 ioctl issued only inside wifid's scan path) increments exactly
once per client scan request, and `K80 scan done=1` / `K88 sta scan heard=N`
appear on *wifid's* thread, not on the client's.

Consequence: scanning does not need any hooking at all — a plain client is
enough. All shim-side scan interception from attn126 was therefore deleted.

## 2. attn130 / attn131 — shim hook hygiene

* Hook arity matters: the 80211 get/set path must be hooked with the **three
  argument** form. A two-argument trampoline corrupts the result pointer and
  produces plausible-looking but wrong values (`err=0` with `len=0`).
* Counters `set10` (scan trigger) and `set19`(power) are the cheapest way to
  attribute an effect to the client that caused it. Keep them.
* A shim that `__interpose`s `socket`/`ioctl`/`recvfrom` inside wifid is a
  **dead end**: dyld binding dies with `SIGSEGV` ×40 before `main`
  (`HKCRASH sig=10 pc=0x1b9eb2c24` in attn132). Do not reintroduce it.

## 3. attn132 — MobileWiFi client basics, and one real API fact

From `MobileWiFi.framework` (private, no headers; symbol list only in the
`.tbd`), the following is verified working:

| call | result |
| --- | --- |
| `WiFiManagerClientCreate(NULL, 0)` | non-NULL |
| `WiFiManagerClientScheduleWithRunLoop(mgr, rl, kCFRunLoopDefaultMode)` | ok |
| `WiFiManagerClientCopyDevices` / `GetDevice` | count = 1 |
| `WiFiManagerClientSetPower(mgr, 1)` | ok, `WiFiDeviceClientGetPower` → 1 |
| `WiFiDeviceClientScanAsync(dev, **NULL**, cb, ctx)` | **-3900** (errno 34) |
| `WiFiDeviceClientScanAsync(dev, **{}**, cb, ctx)` | **0**, callback fires |
| `WiFiNetworkCreateWithSsid(NULL, CFStringRef)` | **NULL** |

So: an empty `CFDictionary` is not optional sugar — `NULL` options is rejected.
Callback signature that works:
`void cb(WiFiDeviceClientRef, CFArrayRef results, long error, void *ctx)`.

## 4. attn133 — the missing UI is a display/backlight problem, not a boot problem

With `text_console=0` (i.e. asking for the real graphics stack) the system
**does** boot: SpringBoard `checkedIn` at 53 s, `wifid` heartbeats continue to
3m47s, no panic. What fails is presentation, in three independent layers:

1. `backboardd` logs `Set Blanked: YES` at t=53.16 s and drives the
   CoreBrightness backlight coefficient permanently to 0. From then on every
   touch is dropped with `ignoring touch event ((backlight dim/off))` — this,
   not a hang, is why the screen feels dead.
2. CoreAnimation reports `Software renderer! Simulating crash!` and
   `Failed to initialize Metal or OpenGLES contexts`, so no frames are produced.
3. The iOS-side framebuffer is 1125×2436 while the panel is 1080×2460 and
   `text_pitch` is 4320; the mismatch produces the single wavy line of garbage
   seen on the panel.

Therefore "click WiFi in Settings" is not reachable until backlight + Metal are
fixed, and `text_console=0` buys nothing on its own. All later trials run
`text_console=1` and do the join **headlessly**, from a LaunchDaemon.

## 5. attn134 — the one API fact that unblocked SSID matching

`WiFiNetworkGetSSID()` does **not** return a `CFString` on this platform. It
returns a **`CFData`** (`CFGetTypeID` = 20) holding the raw SSID bytes.
Interpreting it as a string yields plausible garbage fragments (`'h55e'`,
`'Ab'`, `'e\n'` …) and matching against them silently never succeeds.

Correct decode, in order:

1. `WiFiNetworkGetSSIDData()` if the symbol exists (preferred), else
   `WiFiNetworkGetSSID()`;
2. branch on `CFGetTypeID`: `CFData` → bytes, `CFString` → UTF-8 bytes;
3. match with `memcmp` on the raw bytes; use `strcasecmp` / description
   substring only as fallback.

With this, the target AP (`Apple`, 5 bytes, `4170706c65`) was matched on the
**first** scan round of a boot, index 18 of 31 results. Firmware-side scan was
never the problem: `bss[8] ch=6 rssi=-33 bssid=12:f3:9a:63:2c:7d ssid_len=5
ssid='Apple'` is present in the `HKSCAN` dump.

Association sequence as observed:

```
WiFiNetworkSetPassword(net, CFStringRef)              -> rc=0
WiFiDeviceClientAssociateAsync(dev, net, {}, cb, ctx) -> rc=0
HKEMON code=2(SSID) v=1 c=6   <- SSID + channel 6 pushed to the 802.11 layer
HKEMON code=3(BSSID) ...
HKEMON code=4(LINK) ...
K88 sta leave / evt=3 status=0
```

then, ~40 ms after `rc=0`:

```
com.hakios.wificonnect[10]: exited due to SIGBUS | sent by exc handler[10]
wifid: __WiFiServerClientTerminationCallback: Client wificonnect terminated
AssertMacros: ![WiFiUsageMonitor sharedInstance], WiFiPerfPerAssoc.m:79
```

Two things to note. **wifid never printed `Attempting Apple80211AssociateAsync
to %@`** — that string exists in the binary, and its absence means the request
died before wifid's real associate entry point. And `com.apple.securityd` is
**not running** in this image (`failed lookup: name = com.apple.securityd,
requestor = wificonnect`), while wifid's join path is heavily keychain-bound
(`SecItemCopyMatching`, `isKeychainUnlocked`, `Cannot get keychain attributes
for %@. Device wasn't unlocked yet`). `securityd` *is* present in the full
rootfs (`usr/libexec/securityd`, 3,175,376 bytes) but was not shipped in the
ramdisk.

So the leading hypothesis for attn135+ is: association is gated on a keychain
the image cannot provide. The client-side crash is a separate, second problem.

## 6. attn135 — instrumentation instead of another guess

Changes, all cheap and additive:

* async-signal-safe `SIGBUS/SIGSEGV/SIGILL/SIGABRT` handler dumping
  `sig/code/addr/pc/lr/sp` straight to `/dev/console` (no `fprintf`, no CF), so
  the next crash is a data point rather than a silent death;
* the associate callback is reduced to two plain stores — no logging, no
  `CFRunLoopStop` — because it may arrive on wifid's XPC reply thread;
* `KeepAlive` + `ThrottleInterval` on the client's LaunchDaemon, so a crash
  restarts the attempt instead of burning the rest of the 12-minute window;
* a **second, independent** LaunchDaemon (`com.hakios.ipwatch`) running the same
  binary in `ipwatch` mode: it only polls `en0` every 5 s and prints
  `IPWATCH en0 IPv4 …`. It exists so the link/IP question is still answerable
  when the association client is dead.

## 7. What upstream can take from this immediately

* `WiFiNetworkGetSSID` is `CFData` here — check every caller.
* `ScanAsync` needs a non-NULL options dictionary.
* The gating counter pair (`set10` scan, `set19` power) is a reliable way to
  attribute wifid behaviour to a client request.
* `securityd` must be in the ramdisk for anything keychain-backed, and the WiFi
  join path is keychain-backed.
* `text_console=0` is not a shortcut to a usable UI: backlight is blanked by
  `backboardd`, Metal/GLES contexts fail, and the framebuffer geometry does not
  match the panel.
* Full client source: `docs/wifid-trials/wificonnect.c`; scan-only probe:
  `docs/wifid-trials/wifiscan.c`.

## 8. Open questions

1. Does the 802.11 link actually come up after `HKEMON code=4(LINK)`? attn135's
   `ipwatch` answers it independently of the client's fate.
2. Is the SIGBUS in our own callback path (ABI mismatch) or triggered by the
   peer? attn135's fault dump gives `pc`/`lr`, which decides it.
3. Will `securityd` start at all in this image, and can it serve
   `com.apple.securityd` before any user unlock? Cheap to test once the client
   path is stable.
4. Why does the log ring stop accepting records ~3m47s after boot while the
   system keeps running? Suspect ring wraparound rather than a freeze.
