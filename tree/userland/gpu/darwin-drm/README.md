# darwin-drm for xaga

The libdrm stand-in PanVK needs on a system without libdrm. It turns `drmIoctl`/`drmSyncobj*`/`mmap`
into calls on the `HakiosMali610` IOKit user client, which speaks the native Panthor uAPI
(`tree/mtk/mt6895/drivers/gpu/hakios.mali610.cpp`).

- `drm_darwin.c` — ours; the ABI it targets is in `docs/GPU-M2-PORT-PLAN.md` §2.
- `include/xf86drm.h` — from `Ken-u/MaliMetal` @ ed4d5496 (`darwin-drm/include/xf86drm.h`),
  BSD-2-Clause-Patent, unchanged. Only its declared surface is used; the implementations in that
  repository are *not* copied.
- `pkgconfig/libdrm.pc.in` — same origin, unchanged.

Build: `tools/mk-panvk.sh` (step 1 compiles this against the iPhoneOS SDK and Mesa's headers).
Not compiled on this host; see the plan for what to check first.
