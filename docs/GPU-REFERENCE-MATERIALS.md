# 参考移植用到的三份材料

另一位开发者的移植要「Metal 重建 + HFS 重组 + GPU 载荷」三件事一次做完，卡在三份材料上。
这里按他要的东西放在 `vendor/` 和 `kernel-headers/`，都是**未修改的原始字节**，
不是重新打包的产物。

## 一、`vendor/metal2vulkan-720ef1ce.tar.gz`（17 MB）

`pearl-meta.py` 第 24 行的断言要 `HEAD == 720ef1ce9ae2a2068…`。**那个提交属于
`steelbrain/metal2vulkan`，不是 `Ken-u/MaliMetal`。**

```
仓库    https://github.com/steelbrain/metal2vulkan.git
提交    720ef1ce9  "Bless the authored compile census, the golden hashes and the fixture expectations"
```

**打包时排除的两个目录：**

| 排除 | 原因 |
| --- | --- |
| `.git/` | 360 MB，历史；需要的话按上面的 URL 自己 clone 到那个提交 |
| `crates/metal2vulkan-validation/corpus/` | **1.6 GB** 的 `*.jsonl` 观测与用例分片。是验证语料，不是编译输入 |

**完整内容 1.6 GB，排除这两项是 93 MB，gzip 后 17 MB。**
**如果重建需要 corpus（跑 validation 才会），按上面的 URL 拿：那个目录没有被修改过。**

**里面有什么：**

```
crates/metal2vulkan/                 33 MB   翻译核心
crates/metal2vulkan-validation/      45 MB   验证，含 20 MB fixtures
crates/metal2vulkan-runtime/         11 MB
crates/metal2vulkan-air/            3.3 MB
crates/metal2vulkan-devtools/       224 KB
scripts/                            948 KB
docs/                               756 KB
```

## 二、`vendor/MaliMetal-ed4d5496.tar.gz`（271 KB）

```
仓库    https://github.com/Ken-u/MaliMetal.git
提交    ed4d5496  "docs(notes): the black blocks of an app's first open were launch snapshots
                    drawn before the GPU had finished (Orange Pi 5, d20-d39)"
```

**这是本地 checkout 的 HEAD，不是 `720ef1ce`。** 两个是不同仓库，见上文。

**要 `720ef1ce` 的 `MaliMetal` 需要另一个来源——我们机器上没有那个快照。**

## 三、`kernel-headers/MiniIOSurface.h`（7,768 B）

**`.cpp` 编译缺的那个头。**

```
sha256  48f962c8ce00188d79f5dc2ef8cb67891d532e4c163d59f19877f09f09d0fe1af83
来自    xnu/files/iokit/Kernel/MiniIOSurface.h
```

**注意：这是**我们**的 `MiniIOSurface`，不是 Apple 的头。它和
`iokit/Kernel/hakios.mali610.cpp` 里用到的接口配套——`MiniIOSurfaceCopy`、
`MiniIOSurfaceUse`、`MiniIOSurfaceDrop`、`MiniIOSurfaceClearKept` 都是在这里声明的，
实现在 `MiniIOMobileFramebuffer.cpp`。**

**移植到别的 SoC 时这个头要一起搬，或者按自己内核里的 IOSurface 封装改。**

## 四、`.cpp` 缺的两个符号

**那位开发者说「链接仍缺 `.cpp` 提供的两个符号」。`hakios.mali610.cpp` 里
`MiniIOSurface` 相关的调用有四个，其中两个是 `.cpp` 自己实现的：**

```
MiniIOSurfaceCopy       引用计数 +1 并返回
MiniIOSurfaceDrop       引用计数 -1，到 0 时释放
MiniIOSurfaceUse        标记「显存正在被读」（fb_inuse=1 用）
MiniIOSurfaceClearKept  清掉「保留」标记
```

**若他只搬了 `hakios.mali610.c`（内核侧）而没有 `.cpp`（UserClient 侧），缺的正是
最后两个——它们是 `presenterMain` 的配套，只在 `.cpp` 被引用。**

**`MiniIOSurfaceUse` / `MiniIOSurfaceClearKept` 的实现在
`xnu/files/iokit/Kernel/MiniIOMobileFramebuffer.cpp`，不在 `MiniIOSurface.h` 里。**
**要一起搬。**

## 五、这一版 GPU 移植的完整清单

**仓库里的位置：**

```
tree/mtk/mt6895/drivers/gpu/
  hakios.mali610.c       398,640 B   内核驱动
  hakios.mali610.cpp      85,141 B   UserClient
  MiniIOMobileFramebuffer.cpp 105,223 B   显示（含 MiniIOSurface 实现）
  conf                       995 B   编译清单

tree/userland/gpu/
  darwin-drm/drm_darwin.c            25,462 B
  vulkan/vk_test.c                   17,882 B
  metal/*.m / *.mm / build-bundle.sh    9 个文件
  kernel-headers/MiniIOSurface.h      7,768 B   ← 新增
  vendor/metal2vulkan-720ef1ce.tar.gz   17 MB   ← 新增
  vendor/MaliMetal-ed4d5496.tar.gz     271 KB   ← 新增
```

**`docs/GPU-PORT-GUIDE.md` 有完整的移植说明：接口清单、六个必踩的坑、验证标准。**
