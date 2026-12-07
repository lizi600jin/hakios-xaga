# GPU：把这套移植搬到另一台机器上

这份文档写给想复用 xaga 的 Mali-G610 移植的人。它说的是**要做哪几件事、每件事的
接口是什么、哪些坑会让人卡住**，不是逐行讲解代码。

代码按层分开放在 `tree/`：

```text
tree/mtk/mt6895/drivers/gpu/
  hakios.mali610.c                内核驱动：GPUEB 上电、CSF 固件、MMU、CSG/CS、submit、syncobj
  hakios.mali610.cpp              UserClient：Panthor UAPI 的 ioctl 分发
tree/xnu/files/iokit/Kernel/
  MiniIOMobileFramebuffer.cpp     显示：swap 队列、图层合成、scanout
  MiniIOSurface.h / .cpp          IOSurface 内存管理与跨进程 Mali fence 时间线
tree/userland/gpu/darwin-drm/
  drm_darwin.c                    libdrm 的 Darwin 垫片：把 drmIoctl 变成 IOConnectCallStructMethod
tree/userland/gpu/vulkan/
  vk_test.c                       不用 loader 的最小 Vulkan 测试（dlopen ICD）
tree/userland/gpu/metal/
  HakiosMetalPlugin.mm            Metal 插件：用 objc_allocateClassPair(_MTLDevice) 现造设备类
  HakiosMetalBridge.h/.m          Metal → 桥的接口
  build-bundle.sh                 打包 HakiosMetal.bundle
  metal_smoke.m                   建设备、报能力
  metal_render_smoke.m            render pass clear + 回读，验像素
  metal_screen.m                  Metal 画 → kHakiosShow 上屏（供拍照）
```

---

## 一、内核侧：靠不靠得住

`hakios.mali610.c` 和 `.cpp` 是原生的 Panthor UAPI 实现，不是模仿：

```text
DEV_QUERY      0x40        GPU_INFO / CSIF_INFO / TIMESTAMP_INFO / GROUP_PRIORITIES / MMU_INFO
VM_CREATE      0x41
VM_DESTROY     0x42
VM_BIND        0x43
VM_GET_STATE   0x44
BO_CREATE      0x45
BO_MMAP_OFFSET 0x46
GROUP_CREATE   0x47
GROUP_DESTROY  0x48
GROUP_SUBMIT   0x49
GROUP_GET_STATE 0x4a
TILER_HEAP_CREATE  0x4b
TILER_HEAP_DESTROY 0x4c
BO_SET_LABEL   0x4d
SET_USER_MMIO_OFFSET 0x4e
BO_SYNC        0x4f
BO_QUERY_INFO  0x50

SYNCOBJ_CREATE 0xbf  DESTROY 0xc0  HANDLE_TO_FD 0xc1  FD_TO_HANDLE 0xc2
SYNCOBJ_WAIT   0xc3  RESET   0xc4  SIGNAL       0xc5
TIMELINE_WAIT  0xca  QUERY   0xcb  TRANSFER     0xcc  TIMELINE_SIGNAL 0xcd
```

**换芯片时这一层要动的地方**：GPUEB 的上电顺序、CSF 固件的加载地址、MMU 的地址空间
布局、CSG/CS 的寄存器偏移。xaga（MT6895）的这几个值在 `hakios.mali610.c` 里有注释说明
来源（`mtkloader/mtkdbg.h`、`mali_gpu_csf_registers.h`）。

### 一个必须知道的教训

**编译树里有**两份** `hakios.mali610.cpp`：**

```text
bsd/dev/hakios.mali610.cpp          ← 不编译（iokit/conf/files 没引用）
iokit/Kernel/hakios.mali610.cpp     ← 真正编译的
```

**改错一份的表现是「改了没效果」，而两份都能编过、时间戳都会更新。**
**验证方法是反汇编目标文件看常量，不是看时间戳：**

```sh
llvm-objdump-21 -t hakios.mali610.cpo | grep groupSubmit
llvm-objdump-21 -d hakios.mali610.cpo | sed -n '/^ *379c:/,/^ *38f0:/p'
```

---

## 二、用户态：三步

### 第一步：`drm_darwin.c` 垫片

**PanVK 用 `drmIoctl` 说话，Darwin 没有这个。垫片把每个 Panthor 请求映射到一个 selector：**

```c
#define PASS(selector, type)                                            \
   {                                                                    \
      ret = kcall((unsigned)(selector), arg, sizeof(type), arg, sizeof(type)); \
      break;                                                            \
   }

int drmIoctl(int fd, unsigned long request, void *arg)
{
   switch ((uint32_t)request) {
   case (uint32_t)DRM_IOCTL_PANTHOR_DEV_QUERY: PASS(0x40, struct drm_panthor_dev_query);
   ...
```

**`kcall` 就是 `IOConnectCallStructMethod(g_conn, selector, in, in_size, out, &out_len)`。**

**设备不是文件：`drm_darwin_open_render()` 返回 `open("/dev/null")` 的 fd，**
**`is_drm_fd()` 用 `st_dev`/`st_ino` 认它。这样 Mesa 里所有 `fd < 0` 的判断都能用。**

**服务名是 `HakiosMali610`（`IOServiceMatching` 认的是 IOClass，不是 `setName` 设的显示名）。**

#### 三个必踩的坑

**① `timeout_nsec` 是**绝对** `CLOCK_MONOTONIC` 时间戳**

**Linux libdrm 的约定：`INT64_MAX` = 无限等，`<= 0` = 立即轮询。写成「相对」就完了：**

```c
/* 错：now_ns() + INT64_MAX 有符号溢出成负数 */
a.timeout_nsec = timeout_nsec > 0 ? (int64_t)now_ns() + timeout_nsec : timeout_nsec;
```

**内核看到负数就把预算当成 0 纳秒，立刻返回 `kIOReturnTimeout`。而且因为预算小于
一秒，连 `report_fault` 都被跳过——**内核日志一片空白**，这是最难查的一点。**

**② 超时错误码必须是 `ETIME`，不是 `ETIMEDOUT`**

**Mesa 的 `vk_drm_syncobj.c:356` 只认 `ETIME`。**

**③ `drmGetCap(DRM_CAP_SYNCOBJ_TIMELINE)` 必须返回 1**

**否则 PanVK 的 timeline syncobj 指针是 NULL。**

### 第二步：`vk_test.c` 验证 Vulkan

**不用 Vulkan loader，直接 `dlopen` ICD：**

```c
void *dl = dlopen(icd_path, RTLD_NOW | RTLD_LOCAL);
PFN_vkGetInstanceProcAddr gipa = dlsym(dl, "vk_icdGetInstanceProcAddr");
```

**ICD 要导出**两个**符号：`vk_icdGetInstanceProcAddr`（loader 用）和
`vkGetInstanceProcAddr`（`ash::Entry::load_from` 用）。只导出一个的话，`vk_test` 能过
但 metal2vulkan 起不来。**

**期望输出：**

```text
vk_test: device: Mali-G610 MC6 (api 1.4.348, driver 0x06801000)
vk_test: PASS clear=20,40,60,ff readback(0,0)=20,40,60,ff readback(last)=20,40,60 (64x64, 19 ms)
```

### 第三步：`HakiosMetal.bundle`

**`HakiosMetalPlugin.mm` 在 bundle 加载时用 `objc_allocateClassPair(_MTLDevice)` 现造
一个设备类。SDK 的 `Metal.tbd` 里没有 `_MTLDevice`，所以只能运行时造。**

#### 两个必踩的坑

**① `mrs ctr_el0` 在 EL0 直接崩**

**`util_has_cache_ops()` 和 `sys_dcache_flush()` 都执行 `mrs x0, ctr_el0`。**

**XNU 的 `SCTLR_EL1_DEFAULT`（`osfmk/arm64/proc_reg.h:647`）开了 `SCTLR_UCI_ENABLED`
（bit 14，EL0 可做 `dc cvac`），但**没开 `SCTLR_UCT_ENABLED`（bit 15）**。
EL0 读 `ctr_el0` 就 `EXC_BAD_INSTRUCTION`。**

**Linux 在 EL1 捕获并模拟这条指令，XNU 不模拟。**

**症状特别恶劣：`vkGetPhysicalDeviceProperties` 里静默崩溃，`EXC_CORPSE_NOTIFY`，
调用者只看到 `EXIT 0`，**一个字都没有**。**

**修法：`#ifdef __APPLE__` 改用 `sysctlbyname("hw.cachelinesize")`，回退 64。**

**② `_MTLDevice` 的实例大小不能硬编码**

**`NativeBridgeMetalFrontend.mm` 里原本要求 `class_getInstanceSize(_MTLDevice) == 536`
（iPadOS 17.7.11 的值）。iOS 16.5 是 **528**，差 8 字节就拒绝建设备。**

**动态子类不加 ivar、也不读基类的 ivar，所以精确值没有意义——改成范围
（256..2048）即可。**

**查这个值的探针：**

```c
Class base = objc_getClass("_MTLDevice");
size_t sz = class_getInstanceSize(base);   /* iOS 16.5: 528, iPadOS 17: 536 */
```

---

## 三、部署

**`boot_a` 只有 64 MB，payload 已用 24.6 MB。`HakiosMetal` 21.4 MB +
`libvulkan_panfrost.dylib` 16.0 MB = 37.4 MB，塞不下。**

**但 `/private/var` 就是 userdata（64 GB HFS+），iOS 里已经挂载好了：**

```text
/private/var/hakios/
  libvulkan_panfrost.dylib   16,780,144 B
  HakiosMetal.bundle/
    HakiosMetal              22,695,168 B
    Info.plist                      812 B
    HakiosMetal.clients              42 B
  metal_smoke                    67,856 B
  metal_render_smoke             68,176 B
  metal_screen                   69,696 B
  vk_test                        50,688 B
```

**改 Metal 代码只要 `PUT` 覆盖，不占 payload、不重刷、不重建 `root.apfs`。**

### 系统级注册（可选）

**`MTLCreateSystemDefaultDevice()` 需要两件事：**

1. **boot-arg `metal=1`**（内核才会 `setProperty("MetalPluginName", "HakiosMetal")`）
2. **`/System/Library/Extensions/HakiosMetal.bundle` 软链**

**后者在 `system.apfs` 里，`apfs-tool` 改不了目录项（只有
`info/ls/stat/cat/census/write/writable/store/lookups`，没有 mkdir/symlink/rename）。**

**要靠 `build.sh` 重建：**

```bash
mkdir -p sysroot/System/Library/Extensions
ln -sfn /private/var/hakios/HakiosMetal.bundle \
       sysroot/System/Library/Extensions/HakiosMetal.bundle
```

**热测时不用这个——`metal_smoke` 支持 `HAKIOS_METAL_BUNDLE` 环境变量直接 `dlopen`。**

### 白名单

**`metal=1` 只放行 `HakiosMetal.clients` 里列的名字：**

```text
metal_smoke
metal_render_smoke
metal_test
metal_screen
```

**不在白名单里的进程会看到：**

```text
HakiosMetal: foo is not shown the device (metal=1; 1 is smoke/test only, 2 all but backboardd, 3 all)
```

---

## 四、调试

### 环境变量

```text
DRM_DARWIN_TRACE=1     每个 ioctl 的 selector / kr / out_len
PANVK_DEBUG=startup    设备探测每一步
PANVK_DEBUG=all        全部（含 nir/trace/sync/noafbc/linear…）
MESA_LOG=stderr        日志到 stderr
```

**⚠️ 传环境变量需要一个包装器。iOS 上没有 `/usr/bin/env`（`EXIT 127`），而如果用
hakid 的 `EXEC`，它 `execve(program, argv, NULL)` 传的 envp 是 NULL：**

```c
setenv("DRM_DARWIN_TRACE", "1", 1);
setenv("PANVK_DEBUG", "startup", 1);
execv(argv[1], &argv[1]);
```

### 逐层探针

**每一层都单独可测，是这个移植能被逐个打掉的原因：**

```text
iokitprobe      IOServiceMatching("HakiosMali610") + IOServiceOpen
dlprobe         只做 dlopen + dlsym
p4b             逐步调 vkCreateInstance / vkEnumeratePhysicalDevices
p5              同上，加上 properties / memory / queue families
abiprobe        查 _MTLDevice 的 class_getInstanceSize
mkdirp          hakid 没有 MKDIR（命令表只有 PING EXEC PUT GET CAT CHMOD LS LOG RETURN RM）
```

---

## 五、验证标准

```text
vk_test: PASS clear=20,40,60,ff readback(0,0)=20,40,60,ff readback(last)=20,40,60 (64x64, 19 ms)
metal_smoke: device "Mali-G610 MC6" ... command queue made
metal_render_smoke: PASS clear=32,64,96,255 readback(0,0)=32,64,96,255 readback(mid)=32,64,96,255
```

**三项都 `PASS`、连跑多次稳定，才算通了。**

**`metal_render_smoke` 用的是完整 render pass（`MTLRenderPassDescriptor` →
`vkCreateRenderPass` → `vkCmdBeginRenderPass`），不是 `vkCmdClearColorImage`。
前者能过才说明 render pass 路径可用。**

---

## 六、硬件参数（DEV_QUERY 读出来的）

```text
gpu_id        0xa8670004          Mali-G610 / MT6895
model         Mali-G610 MC6
arch          10                   Valhall, CSF
shader_feat   0x130013
thread_feat   0x4010000
max_threads   2048
max_wg        1024
csg           4                   Command Stream Groups
cs            8                   Command Streams
sync features 0x1ff
```

**换芯片时这些值会变，但结构和流程不变。**

---

## 七、还没做的

- **系统级 Metal**（`MTLCreateSystemDefaultDevice`）——需要 `system.apfs` 里的软链
- **`--present` 上屏**——`kHakiosSurface`（`0x7e`/`0x7f`）路径
- **更复杂的管线**——顶点/片元着色器、深度、多重采样、compute
- **`metal=2`**——放行除 `backboardd` 外的进程
- **五项 bridge「没有答案」的能力**——`maxVertexAmplificationCount` 等，iOS 16 的
  `_MTLDevice` 上没有对应 selector

---

## 八、参考

- `docs/GPU.md` —— xaga 上跑通这一趟的完整记录（五个 bug 的详细分析）
- `docs/GPU-ROUND-*.md` —— 逐轮调试历史
- `docs/gpu-forensics/` —— CSF 固件启动的取证
