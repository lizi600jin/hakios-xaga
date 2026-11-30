# GPU：Mali-G610 在 XNU 上跑通了 Vulkan 和 Metal

这是 2026-11-30 夜里的结果：Mali-G610 MC6 在 xaga 上第一次完整跑通
**Vulkan 渲染闭环**，并且在它上面跑通了 **Metal 的 render pass**。

```text
vk_test: PASS clear=20,40,60,ff readback(0,0)=20,40,60,ff readback(last)=20,40,60 (64x64, 19 ms)
metal_render_smoke: PASS clear=32,64,96,255 readback(0,0)=32,64,96,255 readback(mid)=32,64,96,255 (64x64, Mali-G610 MC6)
```

两个都是 3/5 次连续复现通过，不是侥幸。

---

## 一、最终的链路

```text
Metal App（metal_render_smoke）
    ↓ MTLRenderPassDescriptor / MTLRenderCommandEncoder
HakiosMetal.bundle（metal2vulkan，Rust）
    ↓ vkCreateRenderPass / vkCmdBeginRenderPass / vkCmdEndRenderPass
libvulkan_panfrost.dylib（Mesa 26.1.0 PanVK）
    ↓ drmIoctl（用户态垫片 drm_darwin.c）
HakiosMali610 UserClient（内核）
    ↓ IOConnectCallStructMethod，selector 0x40..0x50 + 0xbf..0xcd
CSF 固件 / Mali-G610 硬件
    ↓
回读像素，与期望值比对
```

**内核侧一行代码没为 Vulkan 改过**——设备查询、VM、BO、VM_BIND、tiler heap、
group、submit、syncobj 全是既有实现，这次只修了一个数组上限。

---

## 二、走通这一趟需要修的五个 bug

### ① `mrs ctr_el0` 在 EL0 直接崩

**`util_has_cache_ops()` 执行 `mrs x0, ctr_el0`。Linux 在 EL1 捕获并模拟这条指令，
XNU 不模拟。**

**XNU 的 `SCTLR_EL1_DEFAULT`（`osfmk/arm64/proc_reg.h:647`）开了 `SCTLR_UCI_ENABLED`
（bit 14，允许 EL0 执行 `dc cvac` 这类缓存维护），但**没有开 `SCTLR_UCT_ENABLED`
（bit 15）**。所以 EL0 读 `ctr_el0` 直接 `EXC_BAD_INSTRUCTION`。**

**症状：`vkGetPhysicalDeviceProperties` 里静默崩溃，进程被内核回收（`EXC_CORPSE_NOTIFY`），
hakid 只看到 `EXIT 0`，**没有任何输出**。**

**修法：`#ifdef __APPLE__` 下改用 `sysctlbyname("hw.cachelinesize")`，回退 64。**

**同一个坑在 `HakiosMetal` 自己的 `sys_dcache_flush()` 里也有，一处修好另一处也要修。**

### ② `_MTLDevice` 的实例大小被硬编码成 536

**`NativeBridgeMetalFrontend.mm:4567` 要求 `class_getInstanceSize(_MTLDevice) == 536`，
那是 iPadOS 17.7.11 的值。**

**iOS 16.5（`20F66`）实测是 **528**，差 8 字节，直接拒绝建设备。**

**修法：改成范围校验（256..2048）。动态子类不加 ivar、也不读基类的 ivar，
精确值没有意义。**

**查这个值的探针在 `abiprobe.c`，真机跑一下就知道。**

### ③ `drmSyncobjWait` 把绝对超时当成相对超时

**Linux libdrm 的 `timeout_nsec` 是**绝对 `CLOCK_MONOTONIC` 时间戳**：
`INT64_MAX` = 无限等，`<= 0` = 立即轮询。内核 `hakios.mali610.cpp:1268` 也是按这个语义写的。**

**但垫片 `drm_darwin.c:405,427` 写成了：**

```c
a.timeout_nsec = timeout_nsec > 0 ? (int64_t)now_ns() + timeout_nsec : timeout_nsec;
```

**`now_ns() + INT64_MAX` **有符号溢出成负数**，内核看到 `<= 0` 就把预算当成 0 纳秒，
立刻返回 `kIOReturnTimeout`。**

**而且因为 `budget_ns < NSEC_PER_SEC`，连 `report_fault` 都被跳过——内核日志一片空白，
这是最难查的一点。**

**症状：`vkCreateDevice` 返回 `VK_ERROR_INITIALIZATION_FAILED`，表现为「设备建不出来」。**

**修法：`<= 0` 与 `INT64_MAX` 原样透传，有限值安全换算到 `CLOCK_UPTIME_RAW`。
超时错误码也要用 `ETIME` 而不是 `ETIMEDOUT`——Mesa 的 `vk_drm_syncobj.c:356` 只认 `ETIME`。**

### ④ `queue_submits.count` 上限 16 太小

**一次 `metal_render_smoke` 的提交，PanVK 打包了 **17** 个 `queue_submit`
（3 个 queue × 多个 job）。内核 `groupSubmit` 里 `count > 16u` 直接拒绝，
PanVK 拿到 `EINVAL` 后报成 `VK_ERROR_DEVICE_LOST`，Metal 再翻译成 `DeviceRemoved`。**

**这个错误链极具误导性：真正的错误是「驱动的数组上限比调用方的批次小」，
表现出来却是「GPU 挂了」。**

**Linux 原版 panthor 用 `drm_array_iterator` 遍历，**没有上限**。**

**修法：改成 64。**

**⚠️ 这个 bug 一度没修对，因为编译树里有**两份** `hakios.mali610.cpp`：**

```
bsd/dev/hakios.mali610.cpp         ← 改了但没编进内核
iokit/Kernel/hakios.mali610.cpp    ← 实际编译的（iokit/conf/files:91）
```

**两份只差那几行注释和 `16u`/`64u`，其余字节完全相同。改错一份的表现是「改了没效果」。**

**验证方法：反汇编目标文件，找 `groupSubmit` 里的比较指令。**

```sh
llvm-objdump-21 -t hakios.mali610.cpo | grep groupSubmit
# 000000000000379c g F __TEXT,__text __ZN23HakiosMali610UserClient11groupSubmitEP24drm_panthor_group_submit
llvm-objdump-21 -d hakios.mali610.cpo | sed -n '/^ *379c:/,/^ *38f0:/p'
```

**修好后是：**

```asm
3804:  ldr  w8, [x1, #0xc]     ; w8 = req->queue_submits.count
3814:  cmp  w8, #0x40          ; ★ 64
3818:  b.hi 0x37dc             ; count > 64 → 0xe00002c2
3820:  cmp  w8, #0x28          ; stride vs 40
```

**修好前是 `cmp w8, #0x10`（16）。**

### ⑤ hakid 没有 `MKDIR`

**这不是 GPU 的 bug，但挡住了部署：`PUT` 不会自动建目录，而 hakid 的命令表里
只有 `PING EXEC PUT GET CAT CHMOD LS LOG RETURN RM`。**

**临时解法是自己编一个 `mkdirp` 推上去。长期应该给 hakid 加 `MKDIR`。**

---

## 三、部署方式：bundle 放 userdata

**`boot_a` 只有 64 MB，payload 已用 24.6 MB。**
**`HakiosMetal` 21.4 MB + `libvulkan_panfrost.dylib` 16.0 MB = 37.4 MB，塞不下。**

**但 `/private/var` 就是 64 GB 的 userdata（HFS+），iOS 里已经挂载好了。**

```text
/private/var/hakios/
  libvulkan_panfrost.dylib   16,780,144 B
  HakiosMetal.bundle/
    HakiosMetal              22,695,168 B
    Info.plist                      812 B
    HakiosMetal.clients              42 B
  metal_smoke                    67,856 B
  metal_render_smoke             68,176 B
  vk_test                        50,688 B
```

**改 Metal 代码只要 `PUT` 覆盖，不占 payload、不重刷、不重建 `root.apfs`。**

### 系统级注册（尚未做）

**`MTLCreateSystemDefaultDevice()` 需要两件事：**

1. **boot-arg `metal=1`**（内核才会 `setProperty("MetalPluginName", "HakiosMetal")`）— **已加、已生效**
2. **`/System/Library/Extensions/HakiosMetal.bundle` 软链** — **未做**

**后者在 `system.apfs` 里，`apfs-tool` 改不了目录项（只有 `info/ls/stat/cat/census/write/writable/store/lookups`，
没有 `mkdir`/`symlink`/`rename`），要靠 `build.sh` 重建。**

**`build.sh:746` 已有骨架：**

```bash
745  mkdir -p sysroot/System/Library/Extensions
746  [ -d root/lib/HakiosMetal.bundle ] && \
         ln -sfn /redwood/lib/HakiosMetal.bundle \
         sysroot/System/Library/Extensions/HakiosMetal.bundle
```

**改成指向 `/private/var/hakios/HakiosMetal.bundle` 并去掉 `[ -d root/lib/... ]` 条件即可。**

**现在的热测用的是 `HAKIOS_METAL_BUNDLE` 环境变量，不需要软链。**

---

## 四、`metal_smoke` 报告的设备能力

```text
device            "Mali-G610 MC6"
registryID        0
maxBufferLength   4294967295          (4 GB)
dedicatedMemory   0
sharedMemory      4294967296          (4 GB)
unified memory    yes
bridge formats    tex x0 s0/0 p0 b0 f
```

### bridge 自报「没有答案」的五项

```text
maxVertexAmplificationCount
maxComputeThreadgroupMemory
isLargeMRTSupported
supportsComputeCompressedTextureWrite
supportsConditionalLoadStore
```

**这五项在 iOS 16 的 `_MTLDevice` 上没有对应 selector，bridge 按「没有答案」处理而不是猜。
不影响 clear-only 的渲染。要跑更复杂的管线才需要补。**

---

## 五、硬件参数（从 DEV_QUERY 读出）

```text
gpu_id        0xa8670004          Mali-G610 / MT6895
model         Mali-G610 MC6
arch          10                   Valhall, CSF
shader_feat   0x130013
thread_feat   0x4010000
max_threads   2048
max_wg        1024
core_feat     0
csg           4                   Command Stream Groups
cs            8                   Command Streams
sync features 0x1ff               drmGetCap(DRM_CAP_SYNCOBJ_TIMELINE) = 1
```

---

## 六、调试手法（这一趟真正管用的）

**`hakid` 的 `EXEC` 用 `execve(program, argv, NULL)`，环境变量传不进去。
所以需要一个包装器先 `setenv` 再 `execv`：**

```c
// runner2
setenv("DRM_DARWIN_TRACE", "1", 1);
setenv("PANVK_DEBUG", "startup", 1);
setenv("MESA_LOG", "stderr", 1);
execv(argv[1], &argv[1]);
```

**`/usr/bin/env` 在 iOS 上不存在（`EXIT 127`），必须自己编。**

### 有用的环境变量

```text
DRM_DARWIN_TRACE=1     每个 ioctl 的 selector、kr、out_len
PANVK_DEBUG=startup    设备探测的每一步
PANVK_DEBUG=all        全部（含 nir/trace/sync/noafbc/linear…）
MESA_LOG=stderr        日志到 stderr 而不是文件
```

### 逐层探针（都在 `/private/var/hakios/`）

```text
dlprobe       只做 dlopen + dlsym
p4b           逐步调 vkCreateInstance / EnumeratePhysicalDevices
p5            同上，加上 properties / memory / queue families
abiprobe      查 _MTLDevice 的 class_getInstanceSize
iokitprobe2   查 HakiosMali610 服务和 IOServiceOpen
mkdirp        hakid 没有 MKDIR 的补丁
runner2       环境变量包装器
```

**每一层都单独可测，是这个 bug 能被逐个打掉的原因。**

### 内核日志的两个坑

**① `hlog` 环会被刷满。`keylog=1 key_scan=1` 每 10 秒打一条键鼠状态，
把 GPU 日志全淹了。调试 GPU 时要关掉。**

**② `budget_ns < NSEC_PER_SEC` 时 `report_fault` 被跳过。
所以「超时了但日志什么都没有」是一种可能出现的组合，不能当成「没超时」。**

---

## 七、还没做的

**① 系统级 Metal（`MTLCreateSystemDefaultDevice`）**
需要 `system.apfs` 里的软链。现在靠环境变量。

**② `--present`（上屏）**
`metal_render_smoke --present` 会走内核私有的 `kHakiosSurface`（`0x7e`/`0x7f`），
`present_texture()` 现在直接报「还没接」。

**③ 更复杂的管线**
顶点/片元着色器、深度、多重采样、compute。当前只验证了 clear-only 的 render pass。

**④ `metal=2`**
放行除 `backboardd` 外的进程。**等 iOSurface 路径接好再升。**

**⑤ 五项「没有答案」的能力**
`maxVertexAmplificationCount` 等，要跑对应特性才需要补。

---

## 八、编译

```sh
cd /home/lizi/IOS/hakios-mtk
src=logs/ufs-apfs-fstree-root-736/kernel-src

# 注意：真正编译的是 iokit/Kernel/，不是 bsd/dev/
cmp -s "$src/iokit/Kernel/hakios.mali610.cpp" \
       mtk/mt6895/drivers/gpu/hakios.mali610.cpp &&
cmp -s "$src/bsd/dev/hakios.mali610.cpp" \
       mtk/mt6895/drivers/gpu/hakios.mali610.cpp &&
XNU_SRC="$src" bash tools/make-kernel.sh -j6
```

**`exit 2` 是已知的 kext symbol-set 检查，不是失败。**

### 打包

```sh
python3 mtk/tools/pack_xaga.py pack --tag NNN \
  --from-manifest <prev>.manifest.json \
  --android-boot backup/boot_a_stock_real.img \
  --loader "$src/../build/loader-power/loader.bin" \
  --kernel "$src/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837" \
  --ramdisk userland/root.apfs --out-dir "$src/../trial736" \
  --require-arg "connsys=3" --require-arg "mali_trial=740" \
  --require-arg "power_probe=1" --require-arg "metal=1"
```

### boot-args 的两个坑

**① `extract_boot_args()` 用 `max(bare, key=len)` 取**最长**的那个 `\x00…\x00` 串。
loader 里有多个副本，改的时候要确认哪个更长。**

**② `copy0` 的串以 `\nframebuffer` 结尾。往它后面追加参数等于白写。
`copy1`（`@0x989b`）才是干净的那份。**

---

## 九、boot 历史

```text
boot-1072   VBUS 监测打开，5125 mV 读到了
boot-1073   AICR 限时升档（未测，操作者叫停快充）
boot-1074   loader_return_after 1 小时 → 10 小时
boot-1075   加 metal=1、去 keylog（cnt 上限改错了文件）
boot-1076   ★ cnt 16 → 64 真正生效，metal_render_smoke PASS
```

**从 boot-1075 → 1076 之间绕了一圈，因为改错了 `bsd/dev/` 而非 `iokit/Kernel/` 那份。
教训：改内核代码后，反汇编目标文件确认常量变了，不要只看时间戳。**
