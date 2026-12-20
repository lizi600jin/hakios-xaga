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
- 垫片源码（attn127 版，主动扫描 + 事件监听，无拦截）：[`docs/wifid-trials/inject_wifid_attn127.c`](wifid-trials/inject_wifid_attn127.c)
- 救援日志：`rescue125-body.txt` / `rescue125-hk.txt`（本机 `hakios-xaga-work/logs/`，未入库）
## 6. attn126：拦截 socket/ioctl 直接把 wifid 打死（2026-12-20 16:31 运行）

attn126 在 attn123 的基础上加了三件事：自建 PF_SYSTEM 内核事件 socket（`HKEMON`）、用 dyld `__interpose` 拦 `socket/ioctl/recvfrom/recv` 观察 wifid 自己的通道（`HKSOCK/HKIOCTL/HKEV`）、以及在 beat 46/70 主动发 `set 10` 扫描（`HKSCAN`）。

结果：**wifid 一加载就 SIGSEGV，连续崩 40 次，垫片一行都没打出来**。

```text
(user/501/com.apple.wifid [10]) <Notice>: exited due to SIGSEGV | sent by exc handler[10]
(user/501/com.apple.wifid [10]) <Notice>: service has crashed 1 times in a row
(user/501/com.apple.wifid [67]) <Notice>: service has crashed 40 times in a row
```

- 崩溃发生在 dyld 绑定阶段（构造器第一条 `conlog` 都没输出），所以不是构造器里的代码；
- 唯一在加载期变化的只有新增的 4 项 `__interpose`（attn123 只有 MKB 的 2 项，attn125 全程零崩溃、跑了 40 分钟）；
- 同一次运行里内核侧完全正常：`K80 scan done=1 rx=53 bss=31`、`K84 early attach rc=1`、`K83 wlan started role=Infrastructure ifname=en0`、`K85 newUserClient type=0`；因为 wifid 早死，`HKHB` 一次都没出现。

结论：**别对 libSystem 的 `socket/ioctl/recv*` 做 `__interpose`**，在这套 userland 上会在加载期就把进程打死。

## 7. attn127：砍掉拦截后，扫描链路端到端验证通过（2026-12-20 16:45 运行，16:52 取回日志）

attn127 = attn126 删掉全部 `socket/ioctl/recvfrom/recv` 拦截（`__interpose` 回到只有 MKB 那 2 项）、删掉 `dlsym` 与 `getifaddrs`，只保留 `HKEMON` 与 `HKSCAN`；构造器每一步加 `HK127 s1..s7` 标记。

先说为什么拦截本来就多余：**内核自己就把 wifid 的每次 80211 请求带进程名记下来了**，attn125 的日志里就有 `K81 80211 wifid set type=383`（88 次）、`get type=19`（29 次）、`set type=19`（5 次），而 `set type=10` 一次都没有。

这一跑 wifid 全程不崩（`HK127 s1..s7` 全部走完，`crashed/SIGSEGV` 零命中），拿到 1,310,720 字节日志 / 9,503 行，其中 `HKHB` 87 条、`HKSHIM` 172 条、`HKSCAN` 203 条。

### 7.1 事件通道：可用（这是之前一直没验证的那一环）

```text
HKEMON up fd=3 filter rc=0 errno=0
HKEMON fd=3 n=40 code=1(POWER)     v=1 c=6 s=1 id=30 tot=40 name='en0'
HKEMON fd=3 n=40 code=10(SCAN_DONE) v=1 c=6 s=1 id=43 tot=40 name='en0'
```

- `socket(PF_SYSTEM=32, SOCK_RAW=3, SYSPROTO_EVENT=1)` 成功，`ioctl(SIOCSKEVFILT=0x800c6502)` 返回 0；
- 每帧 40 字节 = 24 字节事件头 + 16 字节接口名（`en0`），`code` 在偏移 20；
- 收到 POWER（code=1）多次、**SCAN_DONE（code=10）两次**，正好对应我们发的两次扫描。

也就是说：**内核 → 用户态的 class-6 事件投递是通的**，wifid 收不到事件这个假设可以排除。

### 7.2 主动 set10：端到端成功，扫出了真实 BSS

第一次（beat 46）：

```text
HKSCAN g1 pre get19 rc=0 errno=0 ver=1 radios=1 state0=1
HKSCAN g1 set19on rc=0 errno=0
HKSCAN g1 post-on get13 rc=0 errno=0 state=0
HKSCAN g1 set10 rc=0 errno=0 reqlen=5456 done_ev_before=0
HKSCAN g1 wait_ms=1400 done_ev=0->1
HKSCAN g1 bss[0] ch=36 rssi=-60 bssid=1c:e6:39:01:a3:ac ssid_len=10 ssid='CU_P9gD_5G' age=0
...
HKSCAN g1 result end idx=46 rc=-1 errno=5      (EIO = 结果取完)
HKSCAN g1 RESULTS=46
HKSCAN g1 get51 cc rc=0 errno=0 'CN?'
```

第二次（beat 70）：`set10 rc=0`、`wait_ms=1400 done_ev=1->2`、`RESULTS=32`、`get51 cc='CN?'`。两次共扫到五十多个真实热点（`CU_P9gD_5G`、`CMCC-Pz7V`、`MERCURY_DAD0`、`Xiaomi_7C005G`、`TP-LINK_44D3`、`ChinaNet-501` …），2.4G 与 5G（ch 36/48/161）都有。

内核侧对应的行，说明请求确实进了 sta 线程并真的扫了：

```text
K81 80211 wifid set type=10 val=0 len=5456 err=0
K88 ask_scan passive=0 on=1 ops=1
K88 sta scan start passive=0
K80 scan done=1 rx=46 bss=32 sw0=0x3 rx2=79/81
K88 sta scan rc=0
K88 sta scan heard=32
K88 evt=1 status=0
```

要点：

- `set 10` 只要求 `len==5456`，主动/被动看请求里 `0x34`（我们置 1=active）、信道数 `0x44=0` 表示全信道，固件默认就够用；
- 结果用 `get 11` 一条一条取（1164 字节/条），取完返回 `EIO`，这点和内核 `set_scan` 的实现一致；
- 取结果的格式已验证：`ch@0x08`、`rssi@0x16`、`bssid@0x1c`、`ssid_len@0x60`、`ssid@0x61`、`age@0x84`；
- `get 51`（国家码）返回 `CN`。

### 7.3 由此收敛出的结论

- **扫描路径本身没有任何问题**：射频、固件、sta 线程、结果回传、事件投递，全部验证可用；
- **卡点只在 wifid 自己的决策逻辑**：这一跑 `set10` 的总计数仍然是 1（只有我们垫片发的那一次），wifid 自己依旧一次都没发；
- 因此 attn124/125 里"上电成功但不扫描"不是驱动没准备好，而是 wifid 没有被触发（或它等的前置条件没满足）。下一次该查的是 wifid 的触发源——谁该让它扫（XPC 客户端 / `WiFiManager` 的扫描入口），而不是内核侧。

末条心跳（这一跑）：

```text
HKHB wifid: req=264 set19=6[on=4 off=2 err=0] set10=1[err=0] get19=34 get13=8 set383=13 | phase=1 powered=1
```
