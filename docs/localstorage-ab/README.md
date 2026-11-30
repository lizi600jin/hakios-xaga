# LocalStorage provider：A/B 实验记录

`com.apple.FileProvider.LocalStorage` 不登记，「文件」App 没有「On My iPhone」。
这份记录收着查到哪一步、试了什么、为什么停在这里。

## 问题

`fileproviderctl listproviders` 只有两个：

```
com.apple.mobileslideshow.PhotosFileProvider
com.apple.CloudDocs.MobileDocumentsFileProvider
```

`fp-discovery`（一个只读探针，问 LaunchServices 要这个 bundle ID 的扩展记录）：

```
uid=501 euid=501 id=com.apple.FileProvider.LocalStorage
lookup LS
LS miss error=NSOSStatusErrorDomain code=-10814     ← kLSApplicationNotFoundErr
```

`-10814` 是「没有这条记录」，不是「被禁用」。同一个 framework 目录下的
`FPSpotlightIndexer.appex` 是 `LS hit`，所以不是查询方式的问题。

## 这条链上已经确认的事

**① `system.apfs` 里那个 appex 缺可执行文件**

```
/System/Library/Frameworks/FileProvider.framework/PlugIns/LocalStorageFileProvider.appex
  Info.plist                 1,485 B
  InfoPlist.loctable         1,512 B
  _CodeSignature/CodeResources
  en.lproj/                  空目录
  en_GB.lproj/               空目录
  ← 没有 LocalStorageFileProvider（它 8,981,616 B，镜像装不下）
```

`system.apfs` 被 `mtk_ufs_vfs=11` 的挂载读限制在 608,448 块，而它正好用满。

**② bindfs 能把这个空缺补上**

`init.c` 在 `restore_var` 之后、`run_rc` 之前做一次 `bind_dir`：把
`/private/var/hakios/LocalStorageFileProvider.appex` 盖到系统路径上。

验过：

```
从系统路径 GET 可执行文件 → 8,981,616 B，sha256 45b0aa50…（原厂）
系统路径下 st_dev=0x2f000002、f_fstypename=bindfs
f_mntonname=/System/…/LocalStorageFileProvider.appex
/private/var: hfs, /dev/xnuvar, f_flags 0x4809000 & 0x4 (MNT_NOEXEC) = 0
```

**③ 但 bindfs 之后 provider 仍然 miss**

所以问题不在文件，在「`lsd` 是怎么遍历那个目录的」。

**④ `FTS_XDEV` 的跨设备裁剪能复现**

`fp-fts-walk` 从 `PlugIns/` 出发：

```
不加 --xdev：两个 appex 的子项全都看得到
加 --xdev：  FPSpotlightIndexer.appex 的子项在，LocalStorageFileProvider.appex 只剩 D/DP 两行
以 LocalStorage 为根加 --xdev：子项又全都看得到（根自身就是基准设备）
```

root 和 mobile 行为一致。`st_dev` 首次变化就在 `LocalStorageFileProvider.appex` 这一层
（`0x01000000` → `0x2f000002`），因为 bindfs 是一个独立挂载点。

**⑤ `lsd` 的日志里，它跳过了 9 个 appex，LocalStorage 不在其中**

3.2 GB unified log（367 万行，从 `/private/var/db/diagnostics` 拉回，
用 `mandiant/macos-UnifiedLogs` 的 `logrs` 解析）里：

```
lsd           9,160 条
pkd           1,765 条
fileproviderd     0 条

"Ignoring app extension at … due to validation issue(s)"   9 个：
  PDFKit/PlugIns/PDFImporter.appex
  AGXCompilerCore-S2A8/…/AGXCompilerCrashLogs-S2A8.appex
  AccessibilityUtilities/…/HearingAidsTapToRadar.appex
  DocumentManagerUICore/…/RecentsAppPopover.appex
  DocumentManagerUICore/…/RecentsAvocado.appex
  DocumentManagerUICore/…/SaveToFiles.appex
  DocumentManagerUICore/…/com.apple.DocumentManager.Service.appex
  FamilyCircleUI/…/FAFollowupExtension.appex
  OSAnalytics/…/IPSExtension.appex

LocalStorageFileProvider.appex：完全缺席
```

`grep -c '"process":"/usr/libexec/lsd"' | grep FileProvider` = **0**。

**这一条要小心解读**：通过的 appex 本来就不打日志（`FPSpotlightIndexer` 也没出现），
所以「没日志」对通过的 appex 是正常的。从这份日志**分不出**「没扫」和「扫了通过」。

**⑥ 私有 entitlement 不需要 Apple 证书**

我们的 AMFI（`xnu/files/libkern/amfi/miniamfi_entitlements.cpp`）从进程自己的
`LC_CODE_SIGNATURE` 里直接解析 XML plist，注释写明 `nothing vouches for it`。

所以用 `ldid -S<plist>` 嵌进去就够：

```xml
<key>com.apple.lsapplicationworkspace.rebuildappdatabases</key><true/>
```

`lsrebuild` 探针对 `FileProvider.framework` 调
`-[LSApplicationWorkspace rebuildDatabaseContentForFrameworkAtURL:completionHandler:]`：

```
之前：completion success=0  code=-54  NSDebugDescription="com.apple.lsapplicationworkspace.rebuildappdatabases"
之后：completion success=1
```

**这个发现对所有需要私有权限的探针都通用。**

**⑦ 但 rebuild 之后 LocalStorage 还是 miss**

所以不是缓存。

## A/B 的设计（Sol 出的，未跑完）

要区分「挂载视图」这一个变量，需要：

```
A: 系统镜像里的 appex 是真实目录，内容完整（含那 8.98 MB 可执行文件）
B: 同路径被 bindfs 覆盖，内容完全相同
两轮用同一个 system image、同一个 ramfs、同一个内核，只有 boot-arg 不同：
  A: localstorage_bindfs=0
  B: localstorage_bindfs=1
```

`localstorage-bindfs-ab.patch` 就是加这个开关（`boot_arg("localstorage_bindfs")`）。

### 容量

`system.apfs` 固定 608,448 块，已用满。加 8.98 MB 需要腾地方：

```
LocalStorageFileProvider 可执行文件  8,981,616 B
  zlib 资源叉 3,708,967 B = 906 块，加元数据约 986 块

现有空闲            256 块
删一个壁纸变体    1,024 块
            合计 1,280 块  ✅ 够（余 294 块）
```

选 `7420.Clownfish-430w-932h@3x~iphone.wallpaper`（1,036 块）。三个变体各占 1,036 块，
`DefaultWallpapers~iphone.plist` 里 `wallpaperIdentifier` 是 7400/7600 系列，不引 7420。

**注意 `mkapfs.py` 的行为**：`--help` 说「a directory or symbolic link that is only in the
manifest is made」——所以从 `sysroot` 删掉目录还不够，必须同时裁 `system.manifest`
（`grep -v "7420.Clownfish-430w-932h"`，59,738 → 59,710 行）。

### 产物

```
userland/system-ab.apfs   2,492,203,008 B = 608,448 块
                          sha256 ad33d23cb7ff5060d0256b1d0e1e4456f01270849df33c40cf692bd4407c1165
                          CRC32 0xc31b7c8c（1089 是 0x787ea9ea，内容变了必然变）
/var/localstorage-ab-ramfs-gpbb5nap/  （Sol 交付）
  boot-localstorage-A.img  32,759,808 B  4145dac4…
  boot-localstorage-B.img  32,759,808 B  68875ec8…
  root-ab-ramfs.apfs       10,203,136 B  0ae792d6…
```

两份 boot 的 boot-args 只有 1 个字节不同（位置 521，'0' → '1'）。

## 卡在哪

**A 轮刷进去之后，系统完整启动，但屏幕停在苹果 logo。**

能证明「系统是活的」的证据：

```
PONG (uptime 200+ s)
进程：launchd.darwin(1) SpringBoard(7) backboardd(14) lsd(30) pkd(74) fileproviderd(154)
/private/var: hfs, /dev/xnuvar
appex: st_dev=0x2f000002, bindfs, mntonname 指向它
fileproviderctl listproviders: 还是两个
```

**但内核日志里 `MiniIOMobileFramebuffer` 一行都没有**——与 1089 正常时每 5 秒一条
`fb_disp: panel 1080x2460 pitch 4352 …` 形成对比。

`fb_disp` 是 `TUNABLE(uint32_t, gDispDump, "fb_disp", 0)`，只在 `IOMobileFramebuffer::start()`
里 dump 一次。它没输出说明**整个 framebuffer 服务没 start**。

### 已排除的

```
✅ system-ab.apfs 结构：608448 块、checksums verified 11 bad 0、
   files 45118 dirs 16540 symlinks 673
✅ 可执行文件哈希 45b0aa50…（从镜像 cat 出来核过）
✅ en.lproj / en_GB.lproj 两个空目录
✅ 内核 = f0272051480b5ddd，和 1089 完全相同（1089 用它显示正常）
✅ ramfs 的 /lib 与 1087 逐字节相同
✅ 新旧 init 的段落结构完全一致
```

### 剩下的差异

```
Sol 的 ramfs (0ae792d6)  /sbin/init = 738f37a76abb34a6  68,944 B
1089 的 ramfs (9cd6e247) /sbin/init = fe2db82cbad9948d  52,560 B

两者的 /sbin/launchd 相同（6f98b00024b81b39，52,560 B）
```

Sol 的 ramfs 还把 `var.skel` 从 120 行扩到 129 行（多 9 项 seeding
`/private/var/hakios/LocalStorageFileProvider.appex`）。

## 下一轮的计划（Sol 定的，只做显示对照）

1. **原 `boot-1089.img` + 原 `userland/system.apfs`**，保留已知的 HFS 参数
   （`mtk_ufs_twoblock=1 var_hfs=xnuvar`），验恢复 UI、hakid、`disp0` 和第一帧。
   **如果原组合也不显示，先查共同状态和早期开机日志，暂停镜像对照。**
2. **原 1089 boot 原样，只把 xnusys 换成 `userland/system-ab.apfs`**，同样采证。
   旧 1089 的 init 已有默认 bind 分支，HFS 源还在时会照常挂。
   **这轮只判断 system-ab 在已知 boot 下能否显示。**
3. 若第 2 步通过，再把同一个新 system 配「不含 seed、只换了 init」的
   `/tmp/root-ab.apfs`，当作后续引导 ramdisk 对照。

保持已知 kernel、loader、HFS 参数，不把 seed 或 metal 切换混进来。

## 采证手段（下次备用）

```sh
# framebuffer 服务节点与 MetalPluginName
/usr/sbin/ioreg -p IOService -r -n disp0 -d 1 -l
/usr/sbin/ioreg -p IOService -r -n sgx -d 1 -l

# 早期开机日志（晚期环可能已被覆盖）
hakid LOG <offset>
```

`metal=1` 的 `MetalPluginName` 是 `fb->start()` 成功后由 `publishAccelerator()` 设的，
所以它可以当作「start 是否成功」的判据。

## 不要做的事

- 不要用 `mmio` 读 display 寄存器——在 GPU 驱动的 context 里调用会让整机挂死（试过两次）
- 不要为了让「文件」App 好看而去改 `system.apfs` 的 608,448 块边界或 NXSB 首块
- 不要把 C（seed）和 metal 切换混进显示对照
- `RETURN` 在 `ufs-read guard: state=0x3` 时会拒绝，只能手动 fastboot
