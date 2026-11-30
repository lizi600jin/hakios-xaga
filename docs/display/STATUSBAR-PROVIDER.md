# 状态栏红条（rdar://45025538）：用偏好覆盖解决

设 `fbwidth=1080 fbheight=2460` 让面板原生 1:1（不缩放、不裁切、不变形）之后，
屏幕顶部会出现一条红条，写着 `Please see rdar://45025538`。

## 一、它是什么

**UIKit 要一个「状态栏视觉提供者」类**（`_UIStatusBarVisualProvider_*`），
**按屏幕尺寸自动选择。iOS 16.5 的 `UIKitCore`（20F66，UUID
`DF57BFBD-C5E1-38E0-9009-CA7394D39A34`）里：**

```
0x1891a16b0  主屏路径，先读 NSUserDefaults suite com.apple.UIKit 的
             UIStatusBarVisualProviderClassName（0x1891a1724）
             ↑ 有可用的类名就走 override 分支
0x1891a18e4  自动选择为空时才到这里：引用 rdar://45025538
             并返回 _UIStatusBarVisualProvider_Fallback
```

**`_UIStatusBarVisualProvider_Split1080` 就在同一个二进制里，**
**继承链 `Split1080 → Split1125 → FixedSplit → Split → Phone → iOS`。**

**所以不需要改任何代码，只要把那个偏好的值设成 `_UIStatusBarVisualProvider_Split1080`。**

## 二、怎么做

**设备上没有 `defaults`、没有 `plutil`、也没有 `kill`，所以带了两个小程序：**

```text
setukit     用 CFPreferences 写 com.apple.UIKit 这个 suite
sbrestart   按名字发 SIGTERM，launchd 会把 SpringBoard 拉起来
```

**两个都在 `/private/var/hakios/`。**

```sh
# 看当前值
EXEC /private/var/hakios/setukit

# 设置
EXEC /private/var/hakios/setukit _UIStatusBarVisualProvider_Split1080

# 让 UIKit 重新读
EXEC /private/var/hakios/sbrestart SpringBoard

# 回退
EXEC /private/var/hakios/setukit --clear
EXEC /private/var/hakios/sbrestart SpringBoard
```

### `setukit` 必须先降到 mobile

**hakid 以 root 运行命令，而 `CFPreferences` 按**有效用户**决定写哪个文件。**
**以 root 写会落到 `/private/var/root/Library/Preferences/com.apple.UIKit.plist`，
UIKit 永远不看那里。**

**`setukit` 会 `setuid(mobile)` 之后再写；`--stay-root` 用来查看 root 那份。**

## 三、为什么不是改 ADT

**K30 5G（`minhtritt1996/UniXNU-picasso`，面板 1080×2400）把 ADT 全改对了：**

```python
display-scale          = 3
artwork-device-subtype = 2400
artwork-scale-factor   = 3
artwork-device-idiom   = "phone"
```

**它的文档里仍记着红条未解决（`docs/ios16-migration-status.md:206-216`）：**

> **the user reports a red status bar ... The red status bar tint has not been triaged.**

**它的后续版本（20H392）也有同一个偏好覆盖，所以那条旧记录不能排除这条路。**

**Mi8 的 `fbwidth`/`fbheight` 只给 QEMU 用（`qemu/screendump.sh:16`），真机不适用。**

## 四、我们设备树的真实值

**从设备读的 `/product`：**

```text
model                       "iPhone10,3"
compatible                  "D22AP", "iPhone10,3", "AppleARM"
target-type                 "D22"
display-scale               3
artwork-scale-factor        3
artwork-device-subtype      2436          ← iPhone X 的高度
artwork-device-idiom        "phone"
compatible-device-fallback  "iPhone9,2"
oled-display                1
```

**设备树里没有 `display-height`，XNU 也从不读它。**
**iOS 的布局尺寸来自 `publishModes()` 的 `TimingElements`（`Active` = `fWidth`/`fHeight`）。**

**设 `fbwidth=1080 fbheight=2460` 后，`TimingElements` 报 1080×2460，
设备树仍说 iPhone10,3（1125×2436），两者不一致，自动选择就失败，于是红条。**

## 五、验收

```text
锁屏            时间、电池位置
主屏            状态栏、顶部间距
设置            状态栏
横屏            转 90 度
```

**`fb_disp` 应保持：**

```text
panel   1080x2460 pitch 4352 (OVL 4352, loader 4352)
picture 1080x2460 crop 0 fill 1080
```

**用户land 日志里应有 `Using overridden status bar visual provider class`。**
