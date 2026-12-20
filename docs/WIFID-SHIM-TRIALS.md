# iOS `wifid` 注入垫片试验记录（attn112 ～ attn125）

> 时间：2026-12-19 ～ 2026-12-20。设备：MT6895 xaga（6 GB）。本文只记录已经做过的尝试和真机日志里能看到的事实，不代表最终结论。

内核侧 Wi-Fi（MT6637 CONNSYS / `HakiosWLAN` / `wifi=2`）已经可用，`en1` 能连公网。这里的试验换了一个方向：给 iOS 自己的 `wifid`（WiFiManager）注入垫片 `libhakios.wifid.dylib`，看能否让它给 Wi-Fi 上电，而不是只靠内核侧直接上电。

**状态：未完成。** 垫片能加载、能捕获 `WiFiManager`，`SetPowerExt` 的前后状态也能从 0→1→0 翻转；attn124/125 拿到了救援日志（853,239 字节 / 8,723 行）：wifid 的 `set19` 上电请求成功（on=3 / off=2，err=0），客户端 CFSet 里有 1 个客户端（`cset=1`），但 wifid 始终没有发起扫描（`set10=0`），Wi-Fi 仍未关联。

## 1. 加载方式

- 通过 `inject.conf` / launchd 把 `/redwood/lib/libhakios.wifid.dylib` 注入 `wifid`（启动日志：`library insertion: ... /redwood/lib/libhakios.wifid.dylib wifid`）；
- `wifid` 为 pid 10；`HKIMG` 共 474–477 个镜像。**镜像 0 是垫片本身**（`/redwood/lib/libhakios.wifid.dylib`，`0xfeedfacf`），**镜像 1 才是 `/usr/sbin/wifid`**，主程序基址 `0x1000a8000`（attn124 里是 `0x1008a4000`）。

## 2. 逐轮记录

| 轮次 | 做法 | 真机结果 |
| :--- | :--- | :--- |
| attn112 | interpose `MKBGetDeviceLockState` → 0、`MKBUserUnlockedSinceBoot` → 1 | 生效：`unlocked_calls=3 lockstate_calls=2` |
| attn113 | `HKPREF` 探针读偏好里的 `AllowEnable` | 读到 `size=943 keys=24 allow=1 atype=1` |
| attn114 | 在 `lr_off 0x69b94` 处从 `x20` 捕获 `WiFiManager`，调用 `WiFiManagerSetPowerExt(mgr,1,NULL)` | 垫片跑了，但 `mgr` 仍为 0（未命中调用点） |
| attn115–118 | 记录每次 MKB 调用的 `(which, lr_offset, x19..x23)` 环形缓冲；每条记录带 owner 镜像名；心跳轮转打印 `HKREC` | 确认了调用点归属（见下） |
| attn119 | 用 dyld 镜像名找 `wifid` 主镜像基址；修正捕获偏移：`0x69b94→x20`、`0x67d90`/`0x67d9c→x21`（备份 `0x64878→x19`、`0x5f364→x21`） | **捕获成功**（`HKCAP via=0x5f364 x21`，`mgr=1`） |
| attn120–122 | 切换 `SetPowerExt` 0→1 两次，再直调 per-client power fn `0x1000e9ccc(client, on)`；内核侧加 `HKHB/set19/sta` klog | 垫片加载成功（`HKSHIM ... mgr=1 pwr=0 unl=1 ... imgs=477`）；`HKST pwr` 1↔0；`HKTOG off1 on=0 pre=1 post=0`、`on1 on=1 pre=0 post=1`；`HKCLI b2 n=0`（客户端 CFSet 为空）；Wi-Fi 仍未关联。attn122 用带 `loader_return_after=150` 的 loader，约 9 分钟后自动回 Android，抓到 194 KB 完整内核日志（1794 行 / 397 条 interest） |
| attn123 | 放宽节奏：`off1/on1` 放 beat 2/4，`clients_dump` 在 beat 10/20/30，beat 40/42 再 off/on | 回到 Android（403 s），但 logbook 只拿到 646 字节 boot note，没有新的内核日志 |
| attn124 / attn125 | 换回旧 loader，并**关掉**自动返回定时器（`loader_return_after=0`） | 卡在 HakiOS 启动：USB 只出现 `HAKIOS:A124`。复位进 fastboot 后 `fastboot continue`，旧 loader 见 `MARK_RUNNING` → `rescue_log()` 把 DRAM 中的 XNU 日志以 reason `0x52534355` 写进 logbook（853,239 字节 / 8,723 行，覆盖 00:01:18–00:41:22），随后链回 Android；刷 Magisk root boot 后取回 logbook |

attn122 一次完整运行里的关键状态行（对比用）：

```text
HKSHIM pid=10 unlocked=2 lockstate=2 interpose=1 mgr=1 pwr=0 unl=1 base=0x1000a8000 magic=0xfeedfacf n=4 imgs=477
HKST pwr=1 unl=1 blk=0 f208=0 f348=0 f368=0 f8be=0 cset=0 f720=0x10040ce10 f5c0=0x100717180
HKCLI b2 n=0
HKTOG off1 on=0 pre=1 post=0
HKTOG on1 on=1 pre=0 post=1
```

## 3. attn124/125 救援日志里的状态（2026-12-20 16:02 取回）

- `HKSHIM` 稳定在 `pid=10 unlocked=3 lockstate=2 interpose=1 mgr=1 pwr=1 unl=1 base=0x1008a4000 magic=0xfeedfacf n=5 imgs=477`（1581 次）；
- `HKST pwr=1 unl=1 blk=0 f208=1 f348=0 f368=0 f8be=0 cset=1 f720=0x100e268f0 f5c0=0x100c37e00`（1585 次）——`f208=1`、`cset=1` 是相对 attn122 的新变化；
- `HKCLI b10 n=1`：客户端 CFSet 不再是空的，读到 1 个客户端 `c=0x102823600 isa=0x21a22a1effa1 cpwr=1 comm=0x101017200 compwr=1`；`HKTOG off1→on1→off3→on3` 四次翻转都成功（`pre`/`post` 各自正确）；
- 内核 `K82/K88`：wifid 的 5 次 set19 全部到 sta 线程并成功——`state=0`（off）2 次、`state=1`（on）3 次，`K88 sta power rc=0`；
- 80211 请求：`set 19`（电源，on=3/off=2，err=0）、`set 383`（Apple 私有，88 次，err=0）；`get 19/51/106/254/207/423/12…` 大量成功；`get 103`（扫描结果）56 次全部 `err=6`（ENXIO，因为 phase 不是 JOINED），`get 96/97` 返回 `err=102`（EOPNOTSUPP）；
- **wifid 从未发扫描请求**：`set10=0`，日志里没有任何 `K88 ask_scan` / `scan start`；wifid 一直打印 `0 country code(s) currently advertised by 0 networks`；
- 末条心跳：`HKHB wifid: req=321 set19=5[on=3 off=2 err=0] set10=0[err=0] get19=29 get13=5 set383=89 | phase=1 powered=1`（`phase=1` 是 `HAKIOS_STA_IDLE`，`powered=1`）。

## 4. 试错里得到的事实

- `wifid` 的 dyld 镜像表第 0 项不是主程序；按镜像名 `wifid` 找主镜像基址才对；
- 垫片截获的 MKB 调用里，`lr_off` 的真实返回点为 `0x67d90`（解锁）与 `0x67d9c`（锁态），对应的 `x21` 是 `WiFiManager`；
- attn122：`SetPowerExt` 能被调用且状态确实翻转（`HKST pwr` 1→0→1），但 `HKCLI b2 n=0`（客户端 CFSet 为空）；
- attn124/125：客户端出现了（`cset=1`、`b10 n=1`，`cpwr=1 compwr=1`），wifid 的 set19 也成功上电，但仍停在 IDLE，不发起扫描（`set10=0`）；
- 自动返回定时器（`loader_return_after`）开着的 loader 能自动回 Android，但 attn123 那次 logbook 只有 646 字节；关掉定时器（attn124/125）则要手动复位进 fastboot，`fastboot continue` 后旧 loader 才走 `rescue_log()`（reason `0x52534355`）把 DRAM 里的 XNU 日志写进 logbook 并链回 Android——要拿完整内核日志，走这条救援路径更可靠。

## 5. 相关文件

- 垫片源码（attn123 版）：[`docs/wifid-trials/inject_wifid_attn123.c`](wifid-trials/inject_wifid_attn123.c)
- 救援日志：`rescue125-body.txt` / `rescue125-hk.txt`（本机 `hakios-xaga-work/logs/`，未入库）