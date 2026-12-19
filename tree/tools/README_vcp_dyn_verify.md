# boot-1398 VCP 动态 SPS/PPS 验证与回滚脚本

本目录新增的下一 boot 才执行的验证工具（当前设备处于 fastboot 期间**只允许离线 dry-run**，脚本默认不连接设备、不执行任何 adb/fastboot/reboot/flash）：

| 文件 | 说明 |
| :--- | :--- |
| `tree/tools/hive_verify_vcp_dyn.py` | boot-1398 真机验证工具（默认 `--dry-run`；`--execute --confirm-boot-1398` 才通过 HAKID `/tmp/hk2.py` 操作已启动的设备） |
| `tree/tools/gen_test720_alt.sh` | 可重复生成非 fixture 的 720p H.264 测试片 `test720_alt.mp4`（SPS/PPS 与 libvcpvt 内置 fixture 不同，触发动态分支） |
| `tree/tools/README_vcp_dyn_verify.md` | 本文档 |

## 验证目标（对应 boot-1398 待办）

`docs/BRINGUP-LOG.md` 的 boot-1398 待真机验证项：

1. `/dev/hakios-vcp` 权限为 `root:mobile(501) 0660`（`crw-rw----`）。
2. `/redwood/lib/libvcpvt.dylib` 已内置，`/etc/inject.conf` 含 `/redwood/lib/libvcpvt.dylib mediaserverd` 自动注入行；`/private/var/hakios/vcpvt.log` 最近 `VCPVT: ctor in mediaserverd pid=<N>` 与当前运行中的 `mediaserverd` pid 一致（避免把旧 boot 的持久化日志行误判为本次 boot 注入成功）。
3. 用 HAKID (`/tmp/hk2.py`) 在 `/private/var/hakios/` 缺失/大小不一致时上传 `test720_b2.mp4`、`test720_alt.mp4`。
4. 运行 `avplay_vt_probe` / `metal_test`：
   - **fixture 回归**：`test720_b2.mp4` 日志段出现 `VCPVT: create fixture 1280x720 ... rc=0`，**不得出现** `VCPVT: create dyn`，最终 `dec#90` 为 `rc=0 fin=0 frames=90 good=90 emit=90`。
   - **动态分支**：`test720_alt.mp4` 日志段出现 `VCPVT: create dyn 1280x720 ... ext>0 rc=0`，最终 `dec#90` 为 `rc=0 fin=0 frames=90 good=90 emit=90`。
5. 打印 boot-1398 / boot-1397（以及 kernel-1398 / root-1364.apfs）SHA-256 校验结果与回滚提示。

### 真实 HAKID 约束（tree/userland/src/hakid.c）

- `EXEC` **不经过 `/bin/sh`**：HAKID 按空格拆词后直接 `execve`，stdout/stderr 合并回传，返回前缀 `OK exec\n`，结尾为 `\nEXIT <n>\n`（被信号杀死时为 `\nSIGNAL <sig> (<NAME>)\n`）。因此所有远程命令都**不能**带 `2>&1`、管道、分号或重定向；脚本统一使用 `/bin/ls`、`/bin/cat`、`/bin/ps`、`/usr/bin/uname` 等完整路径和纯空格参数，并在 `exec_remote()` 中加了 shell 语法守卫（自测覆盖）。
- `killx`（tree/userland/src/killx.c）**只支持数字 pid**：`killx -9 <pid>`；`-n <name>` 分支直接返回 3“use a pid”，而传非数字名字在 by-pid 分支会被解析成 pid 0 并执行 `kill(0, SIGKILL)`，误杀自身整个进程组、可能连带 HAKID/EXEC 会话，**严禁使用 `killx -9 mediaserverd`**。镜像未打包 `killall`。
- 因此重启 `mediaserverd` 的正确流程是：`EXEC /bin/ps -A` 解析 `/usr/sbin/mediaserverd` 的数字 pid（拒绝 `pid <= 1`）→ 定位 `killx`（自动探测 `/redwood/bin/killx`、`/bin/killx`、`/private/var/hakios/killx`，也可 `--killx` 指定）→ `EXEC <killx> -9 <pid>`（校验输出含 `killx: <pid> <- signal 9` 且 rc=0）→ 轮询 `/bin/cat /private/var/hakios/vcpvt.log` 直到 ctor 行数增加且出现新 pid（launchd 拉起后自动注入生效）。

### 为什么两次播放之间必须重启 `mediaserverd`

`tree/userland/src/libvcpvt.m` 中 `g_vcp_ready`、`g_vcp_failed`、`g_vcp_frames`、`g_vcp_good`、`g_emit_ok`、`g_dec_calls` 都是注入 dylib 的**进程级静态变量**：一旦首次播放把 `g_vcp_ready` 置 1，后续 `avplay_vt_probe` 不会再次 `build_ext` / `vcp_init_once`，既不会打印新的 `VCPVT: create ...`，帧计数也会从 90 继续累加到 180。因此脚本在 fixture 与 dyn 两次播放前分别按数字 pid 终止 `mediaserverd` 并等待新 ctor，再运行播放。

## 安全边界

- 脚本**不包含** `adb` / `fastboot` / `reboot` / `flash` 调用；回滚命令只作为文本提示打印，需人工在 fastboot 下手动执行。
- 默认模式是 `--dry-run`：只打印计划和本地只读检查，不导入 `/tmp/hk2.py`，不建立任何网络连接。
- `--execute` 必须同时提供 `--confirm-boot-1398`，用于确认设备已启动 boot-1398 且不在 fastboot；`--execute` 内部唯一网络通道是用户传入的 HAKID 辅助脚本 `/tmp/hk2.py`（`hk2.exs` 执行远程命令、`hk2.hk.put` 上传文件，默认连 `10.0.0.2:2222`）。
- `--execute` 全程受时间硬保护：每条命令受 `--timeout`（默认 120s）与 SIGALRM 硬超时（+2s）限制，整个流程受 `--max-runtime`（默认 150s）总预算限制，任何网络不可达、HAKID 无响应或 `hk2.py` 忽略 socket timeout 的情况都会在预算内退出，不会挂死；离线审查请优先运行 `--selftest` / `--dry-run`（均 <1s）或使用 `/tmp/fake_hk2_verify.py` 做假 HAKID 回归，**不要**在 fastboot/无设备时直接运行默认 `--execute`。
- 设备处于 fastboot 或禁止操作设备期间，请只运行 `--dry-run` / `--selftest` / `--analyze-log`。

## 使用方式

### 1. 离线生成非 fixture 测试片（不接触设备）

```bash
tree/tools/gen_test720_alt.sh /tmp/test720_alt.mp4
```

- 输出固定 1280x720、8-bit H.264、yuv420p、30fps、90 帧（3 秒）、`avc1` MP4。
- 编码参数：`-profile:v baseline -level:v 4.0`（Constrained Baseline，level_idc 0x28），保持与已验证 fixture 相同的 baseline 路径。
- 内置 fixture 头（`libvcpvt.m` `g_fix_hdr`）实际布局为 **4B start code + SPS 23B（`67 42 c0 1f ... 0c a8`）+ 4B start code + PPS 5B（`68 ce 09 2c 80`）= 36B**；生成流为 SPS 23B（`67 42 c0 28 ...`）+ PPS 4B（`68 ce 3c 80`），首个 VCL NAL 为 IDR(5)（可选 SEI(6) 会被 libvcpvt 的 AU 提取循环忽略），`memcmp(ext_prefix, g_fix_hdr, 36)` 必不相等，从而走 `STREAM_OPEN_EXT` 动态分支。
- 脚本内嵌校验：ffprobe 元数据（h264/1280x720/yuv420p/90 帧/avc1/baseline/level=40）、完整解码一次、首个 VCL NAL 必须是 IDR(5)、模拟 `g_extbuf` 前 36 字节（`00000001+SPS+00000001+PPS+00000001+首个IDR`）必须不等于 fixture 头；任一不满足则不落盘（临时文件 + 原子 mv）。

### 2. 离线 dry-run（当前阶段）

```bash
python3 tree/tools/hive_verify_vcp_dyn.py --dry-run
python3 tree/tools/hive_verify_vcp_dyn.py --selftest
```

`--dry-run` 会列出每一步将执行的 HAKID 命令与断言（无 `2>&1`、`killx` 仅数字 pid）、检查本地测试片/探针目录、打印 SHA-256 期望值与回滚提示；`--selftest` 用内置样本验证 HAKID `OK exec`/`EXIT`/`SIGNAL` 解析、`/bin/ps -A` 的 mediaserverd pid 解析、fixture/dyn 日志断言（含 fixture 出现 create dyn、dyn 缺 create dyn、帧数不足、emit 错误、未重启帧数累加）、ctor 切分、0660 `root:501` 权限行解析、`inject.conf` 解析与 shell 语法守卫。

### 3. boot-1398 真机启动后执行（下一 boot）

前提：设备已启动 boot-1398，HAKID 在 `10.0.0.2:2222` 可达，`/tmp/hk2.py` 存在，本地 `/tmp/test720_b2.mp4` 与 `/tmp/test720_alt.mp4` 已就绪（`avplay_vt_probe`、`metal_test` 在设备 `/private/var/hakios/` 或 `/redwood/bin/`；若远端缺失且 `/tmp/` 下有同名本地二进制会自动上传）。

```bash
python3 tree/tools/hive_verify_vcp_dyn.py --execute --confirm-boot-1398 \
    [--boot-dir /path/to/boot-images]
```

执行流程：预检（pid/权限/库/注入配置/当前 pid 的 ctor）→ 按需上传测试片 → 定位探针并跑 `metal_test` → `/bin/ps -A` 查 pid + `killx -9 <pid>` 重启 + 跑 `test720_b2.mp4`（fixture 回归）→ 再次按 pid 重启 + 跑 `test720_alt.mp4`（动态分支）→ 打印 SHA-256 与回滚提示 → 汇总 PASS/FAIL（任一失败退出码非 0）。

### 4. 离线分析已抓回的日志

```bash
python3 tree/tools/hive_verify_vcp_dyn.py --analyze-log /tmp/vcpvt.log
```

按 `VCPVT: ctor in mediaserverd pid=` 切分生命周期，逐段判定 fixture/dyn 分支并核对 `create` 与 `dec#90 frames=90 good=90 emit=90`；同一生命周期内同时出现 fixture 与 dyn、或缺少带分支名的 create 行均判 FAIL。

## 常用参数（`hive_verify_vcp_dyn.py`）

| 参数 | 默认 | 说明 |
| :--- | :--- | :--- |
| `--dry-run` | 默认 | 只打印计划与本地检查 |
| `--execute` | 关 | 通过 HAKID 真机执行，必须配 `--confirm-boot-1398` |
| `--confirm-boot-1398` | 关 | 确认设备已启动 boot-1398 且不在 fastboot |
| `--hk2 PATH` | `/tmp/hk2.py` | HAKID 辅助脚本（导入后使用 `exs` 与 `hk.put`） |
| `--fixture-local PATH` | `/tmp/test720_b2.mp4` | 本地 fixture 测试片 |
| `--alt-local PATH` | `/tmp/test720_alt.mp4` | 本地非 fixture 测试片（`gen_test720_alt.sh` 生成） |
| `--remote-dir DIR` | `/private/var/hakios` | 设备端测试片目录 |
| `--probe-dir DIR` | `/tmp` | 本地探针二进制目录（远端缺失时尝试上传） |
| `--killx PATH` | 自动探测 | `killx` 可执行文件路径；只以 `-9 <数字 pid>` 调用，自动探测顺序 `/redwood/bin/killx`、`/bin/killx`、`/private/var/hakios/killx` |
| `--skip-upload` | 关 | 不上传测试片，仅校验远端 |
| `--skip-probes` | 关 | 跳过探针定位与 `metal_test` |
| `--no-mediaserverd-restart` | 关 | 不重启 mediaserverd（仅调试；dyn 分支通常无法观察到） |
| `--boot-dir DIR` | 无（另查 `$HAKIOS_BOOT_DIR`、`release/`、`/tmp`、cwd） | 镜像所在目录，可多次指定 |
| `--timeout SEC` | `120` | 单次 HAKID 命令超时；同时受 `--max-runtime` 剩余预算截断 |
| `--max-runtime SEC` | `150` | `--execute` 全程硬预算（SIGALRM 逐调用保护），超时即失败退出，不挂死 |
| `--selftest` / `--analyze-log FILE` | — | 离线自测 / 离线日志分析 |

## 日志通过标准

fixture 段（`test720_b2.mp4`，独立 mediaserverd 生命周期）：

```text
VCPVT: create fixture 1280x720 ext=<N> rc=0
VCPVT: dec#90 idr=0 blen=... au=... pts=... rc=0 fin=0 frames=90 good=90 emit=90
```

- 不得出现 `VCPVT: create dyn`；不得出现 `cb ERR` / `emit st=` / `overflow` / 非零 `rc`；段内仅 1 次 ctor。

动态段（`test720_alt.mp4`，再次按 pid 重启 mediaserverd 后）：

```text
VCPVT: create dyn 1280x720 ext=<N> rc=0
VCPVT: dec#90 idr=0 blen=... au=... pts=... rc=0 fin=0 frames=90 good=90 emit=90
```

`metal_test` 通过标准：退出码 0，`METAL: device=` 非 `(null)`，`METAL: pipeline=0x...` 非 0，`METAL: enc r=0`，`METAL: cb status=4`。  
`avplay_vt_probe` 输出辅助断言：退出码 0，含 `PLAY: end` 且 `err=-`，输出含 `1280x720`，`out_got>=1`；分支与帧数以 `vcpvt.log` 为准。

## SHA-256 与回滚

脚本只读计算本地镜像哈希并与 `docs/BRINGUP-LOG.md` 记录比对，同时打印以下回滚提示（**不会执行**）：

| 产物 | 期望 SHA-256 |
| :--- | :--- |
| `boot-1398.img` | `7a1d47ace998914c5d9e4171ffd821433915d3860ea8c93fa0629f10da78724d` |
| `boot-1397.img` | `20dcc4a2ab083f214b55e996ffeb957a1423ff48f5ad67263f39112a6c4d28e9` |
| `kernel-1398` | `011e8d48a6745cc6300d983bda0d90ad6be589327acdd2d0095461c99ff90011` |
| `root-1364.apfs` | `9342b33d60848d25e3a27f280a82715f15b8ce33b85e9ba8f758dddeaa1235f0` |
| 原厂 `boot_a` 备份（最终恢复） | `a02030232fe1080d6345f1ff5f1552ca2b773f747fa2d2c86133b9f3adad99a8` |

回滚操作（人工在 fastboot 下执行）：

```bash
# boot-1398 验证失败时回退 boot-1397
sha256sum boot-1397.img
fastboot -s "$S" getvar current-slot     # 期望 a
fastboot -s "$S" flash boot_a boot-1397.img
fastboot -s "$S" reboot

# 结束全部测试后恢复原厂 boot_a 备份（先核对备份 SHA-256）
fastboot -s "$S" flash boot_a <原厂 boot_a 备份镜像>
fastboot -s "$S" reboot
```

## 离线自检记录（2026-12-19，未连接任何设备）

- `python3 -m py_compile tree/tools/hive_verify_vcp_dyn.py` 与 `bash -n tree/tools/gen_test720_alt.sh` 通过。
- 耗时实测（`/usr/bin/time`）：`--selftest` 约 0.27s、`--dry-run` 约 0.06s、假 HAKID `--execute` 约 1.1s；用故意 `sleep(60)` 的假 hk2 且 `--max-runtime 2` 验证硬超时后 2s 退出（rc=1），不会出现 300s 挂死。
- `--selftest` 17/17 PASS（HAKID `OK exec`/`EXIT`/`SIGNAL` 解析、`/bin/ps -A` mediaserverd pid 解析含反例、7 组日志断言、ctor 切分、0660 `root:501` 权限行解析、`inject.conf` 解析、shell 语法守卫、SIGALRM 硬超时中断）。
- `gen_test720_alt.sh /tmp/test720_alt.mp4`：生成 977,500 B，两次运行 sha256 一致（`6bd4bd24...`），ffprobe `h264 / Constrained Baseline / level=40 / 1280x720 / yuv420p / 90 帧 / avc1`，首 NAL 为 IDR；SPS 23B（`67 42 c0 28 ...`）+ PPS 4B（`68 ce 3c 80`），与 fixture（4+23B SPS `67 42 c0 1f ...` + 4+5B PPS `68 ce 09 2c 80`）前 36 字节不等，判定 `fixture_diff=YES`。
- `--dry-run`：完整打印 6 步计划（所有命令无 `2>&1`、重启仅 `killx -9 <数字 pid>`）、SHA-256 期望值与回滚提示，退出码 0；未建立网络连接。
- 更新 `/tmp/fake_hk2_verify.py` 为**真实无 shell 仿真**（回传 `OK exec` 前缀；`/bin/cat` 等多传 `2>&1` 会按真实行为报 `No such file` 且 rc=1；killx 仅接受 `-9 <数字 pid>`，传进程名会报错留痕而不会伪造成功；`/bin/ps -A` 提供真实 pid；按当前 pid 模拟 libvcpvt 静态状态与重启后新 ctor），走通 `--execute --confirm-boot-1398` 全流程 **27/27 PASS**（rc=0）；留痕日志确认 29 条远程命令中无任何 `2>&1`/管道/分号，也无 `killx -9 mediaserverd`。
- 负向验证：`STALE_LOG=1` 时预检因日志最近 ctor pid=40 与运行中 pid=41 不匹配而 FAIL 并退出 1；fake HAKID 下 `cat /etc/inject.conf 2>&1` 返回 rc=1、`killx -9 mediaserverd` 被拒绝，说明旧实现的问题已无法被仿真掩盖。
- `--analyze-log /tmp/vcpvt.log`（boot-1396 旧日志样本）：正确识别为旧版 libvcpvt（缺少带分支名的 create 行）并判 FAIL，符合预期。

## 故障排查

| 现象 | 可能原因 / 处理 |
| :--- | :--- |
| 动态段无 `create dyn`，且最后帧数是 180/179 | 两次播放之间未重启 mediaserverd（静态 `g_vcp_ready` 未复位）；确认 `/bin/ps -A` 找到的 pid 已被 `killx -9 <pid>` 成功终止且日志出现新 ctor |
| `killx: 0 <- signal ...` 或 HAKID 失联 | 曾把进程名传给 killx（会被解析为 pid 0 并 kill(0, SIGKILL)）；本脚本已禁止，仅传 `ps -A` 解析出的数字 pid 且拒绝 `pid <= 1` |
| 预检 `自动注入生效` FAIL | 日志最近 ctor pid 与当前运行 mediaserverd pid 不匹配：可能只是旧 boot 持久化日志残留（`killx -9 <pid>` 重启后的新 ctor 可进一步确认），或 `/etc/inject.conf` 未生效/rootfs 不是 root-1364.apfs |
| `create fixture ... rc=-95` 或 `create dyn ... rc=-95/-25` | 可能仍运行旧内核（boot-1397/1396 无 `STREAM_OPEN_EXT`）或 `avplay_vt_probe` 仍走旧 fixture 回退；确认已启动 boot-1398（`uname` 与 kernel-1398 哈希） |
| `create dyn 1280x720 ... rc=0` 但无 `dec#90` / 帧数不足 | 播放时间不足、文件冷读慢或 `frame`/`emit` 出错；查看日志段中的 `cb ERR` / `emit st=` / `pool=` 行 |
| 预检 `/dev/hakios-vcp` FAIL | 内核权限未生效（不是 boot-1397+）或节点未创建；停止播放测试并检查 boot 镜像 SHA-256 |
| `test720_alt.mp4` 缺失 | 本地运行 `tree/tools/gen_test720_alt.sh /tmp/test720_alt.mp4`（纯离线） |
| 探针缺失 | 将 `avplay_vt_probe` / `metal_test` 放到本地 `/tmp`（或 `--probe-dir` 指定目录）后重跑 `--execute`，脚本会按需上传到 `/private/var/hakios/` |