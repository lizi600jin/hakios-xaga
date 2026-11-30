# userland/metal —— Metal 插件骨架（未编译，未上真机）

状态：**结构骨架**，不是可交付实现。云 VM 没有 clang / 没有 iOS SDK，这里一行都没编译过，也从未在真机加载。

契约来源是本仓库老树 `hackios-mtk`（Adreno 642L）的 `userland/src/HakiosMetal.m`（1602 行）与
`docs/metal-plan.md`：类在 bundle 加载时用 `objc_allocateClassPair(_MTLDevice)` 现造（SDK 的 Metal.tbd 里没有
`_MTLDevice`）、声明 `MTLDevice` 与私有 `MTLDeviceSPI`、缺方法走 `forwardInvocation` 记一行再回零、
`metal=N` 三级 + bundle 旁 `HakiosMetal.clients` 名单放行。设备本体按已定路线换成 metal2vulkan + PanVK。

| 文件 | 作用 |
|---|---|
| `HakiosMetalPlugin.mm` | 现造 `HakiosMetalDevice`、门控、设备属性、`initWithAcceleratorPort:` 返回桥设备 |
| `HakiosMetalBridge.h` | `native_bridge_metal_open/status/formats/first_problem` 等真实符号声明（取自 Ken-u/MaliMetal `frontend/`，MIT，@ `ed4d5496`） |
| `HakiosMetalBridge_stub.m` | 无桥时用：导出同一组符号、返回 nil 并写原因（`first_problem` 可见），保证 bundle 能加载、失败不伪装 |
| `metal_smoke.m` | 探针：设备名/registryID/内存上限/命令队列，QEMU 就能看（不需要 GPU） |
| `Info.plist.in` | 与老树一致：`CFBundlePackageType=BNDL`、`CFBundleSupportedPlatforms=iPhoneOS`、`NSPrincipalClass=HakiosMetalDevice` |
| `HakiosMetal.clients.example` | 名单样例，Phase 1 只放 `metal_smoke` |
| `build-bundle.sh` | 打包模板：有 `HK_BRIDGE`+`HK_FRONTEND` 时链接真实前端与桥，否则只带桩；打完用 `nm` 自检 `native_bridge_metal_open` 存在且 `hk_metal_open` 不存在 |

上游：`Ken-u/MaliMetal`（BSD-2-Clause-Patent，@ `ed4d5496`）是设备本体与桥的唯一来源——`metal-plugin/frontend/`
（MIT，`native_bridge_metal_open` 在那里实现）由 `build-bundle.sh` 编译进 bundle，`metal-plugin/bridge/NativeMetalBridge.rs`
由 `tools/mk-m2v.sh` 编成 `libnative_metal_bridge.a`。`Rubanoxd/macos-pixel8a` 是 GPL-3.0，只看发现链，不拷代码。

`hk_metal_open(...)` 已删除：没有任何库导出它，插件调用它会加载期失败。云 VM 无法编译 ObjC，这一层只能靠本地
clang-20 + iPhoneOS16.5.sdk 验证；离线能验证的是 shim（`tools/test-darwin-drm-shim.sh`，全过）与脚本语法。
