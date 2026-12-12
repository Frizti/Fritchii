# Fritchii-65 HDR10 + FSR4 共存：复现与发布说明

记录时间：2026-12-11 20:17（GMT+8）
适用源码：`D:\Administrator\Fritchii-65`（已初始化 git，分支 `main`，首次提交 `e74fb75`）
适用构建：`D:\Ns\Release\fritchii.exe` / `fritchii.pdb`（19:53 部署，与 `D:\Administrator\bin\Release\fritchii.exe` MD5 一致：`ca48eabe4db1c288e5b2aa871a51d893`）

---

## 1. 已验证的运行状态

最后一轮（19:57 结束）日志 `D:\Ns\Release\user\log\eden_log.txt`：

- `BootGame: Test switches ... EDEN_NX2_EXP124=1`，**0 次 `Host crash`**
- `Run summary: 4888 frames / 52 s / 94.8 fps, 1% low 48.2`
- `Renderer.hdr_mode: On`、`hdr_swapchain: Hdr10`、`oot_anti_aliasing: Fsr4`、`fullscreen_mode: Exclusive`
- `CreateSwapchain: Swapchain format 0x40 colour space 0x3b9c6048 (HDR on)`
- `HDR10 metadata: peak 1430 nits (reference white 480 nits)`
- `Guest layer layout: format=4 ... told_hdr=true color_space=2` → `Guest PQ passthrough on`
- `FSR 4: AMD FSR 4.1.2 context 2560x1440 -> 3840x2160 (linear colour, no camera jitter)`

注意：94.8 fps 与之前 59.0 fps 的 EXP124=0 基线**不等价**（前者解锁帧率，后者 60 fps 限速），不能据此算 EXP124 收益。源码注释里作者实测收益约 2 fps，非本次会话实测。

---

## 2. 复现所需配置（**全部在源码树之外**）

### `D:\Ns\Release\nx2_switches.txt` 当前生效行

```ini
EDEN_NX2_GUEST_HDR=1          # 让 guest 协商 10-bit PQ 原生层；源码默认 0，注释标为 "experiment"
EDEN_NX2_SPLIT=2              # GPU split 到 back 线程（性能核心项）
EDEN_NX2_EXP124=1             # v6 自带的 macro 上传词批处理优化；需配合本次 dynamic_cast 修复
EDEN_NX2_PRECOMPILED_FAST=1   # 预编译快速路径
FRITCHII_PREP_THROTTLE=2      # 预编译节流
EDEN_NX2_FENCE_BATCH=1        # fence 批处理
FRITCHII_FSR4_LINEAR=1        # 去掉 FFX 的 NON_LINEAR_COLORSPACE 标志，改告之门线性色
FRITCHII_DLSS_SANITIZE=0      # 颜色输入改为精确拷贝，不再 clamp 到 [0,1]
```

后两个是 HDR 与 Ocarina FSR4 共存的关键。开关由 `main.cpp:396 LoadNx2Switches` 在 **GUI 进程启动时**读取并注入环境，`BootGame: Test switches` 只是打印已注入的值 —— 改完文件必须**整个 GUI 重启**，仅关掉游戏再开不算。

### `D:\Ns\Release\user\config\qt-config.ini` 的 `[Renderer]` 段

```ini
hdr_mode=1                 # On
hdr_swapchain=0            # Hdr10
hdr_reference_white=0
hdr_peak_luminance=0
fullscreen_mode=1          # Exclusive（独占全屏）
oot_anti_aliasing=3        # Fsr4
anti_aliasing=2            # Smaa
use_vsync=0
fsr_sharpening_slider=25
resolution_setup=3
scaling_filter=5
```

GUI 退出时会把设置写回 `qt-config.ini`，直接改 ini 必须在程序关闭时做，否则会被覆盖。

**重要**：别人 clone 源码后编译出来的 exe 不会自动复现上述效果 —— 这些开关和设置都不在源码树里；`dist/nx2_switches.txt` 只有 `EDEN_NX2_SPLIT=2` 与 `EDEN_NX2_FENCE_BATCH=1`。若要做 release，请把本节内容放进发布说明，而不是把 `FRITCHII_FSR4_LINEAR=1` 写进 `dist` 默认（该开关默认 0 是作者有意为之，会影响 SDR 场景）。

---

## 3. 冲突成因与本次修复

**FSR4 与 HDR 冲突不是 FSR4 本身坏，而是 Ocarina 集成管线按 SDR 契约写的**，共三处硬假设：

1. `ocarina_dlss_color.comp` 把场景颜色 clamp 到 `[0,1]` → `FRITCHII_DLSS_SANITIZE=0` 换成精确拷贝；
2. `vk_fsr4_upscaler.cpp` 默认设 `FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE`（perceptual/gamma）→ `FRITCHII_FSR4_LINEAR=1` 去掉；
3. `ocarina_dlss_output.comp` 回写时 `decode(color) = color*color`，这一处没有现成开关，实测在共存状态下未构成可见问题。

之前在 `present/layer.cpp` / `window_adapt` 做的「HDR 时禁用 AA / 后处理 / 升频」只覆盖呈现层，够不到 rasterizer 层的游戏内 upscale 替换。官方 lichii 的做法是 HDR 输出时直接关掉升频（`Anti-aliasing, post-processing and upscaling filters are off`）。

**HDR 链路**：`GUEST_HDR=1` → guest 协商 `format=4`（10-bit）→ `A2B10G10R10_UNORM` 帧缓冲视图 → 逐层 scRGB 解码 → 最终 Scrgb→PQ 编码 + HDR10 metadata（1430/480 nits）。

**EXP124 崩溃修复**：`GpuSplit::MacroWords` 开头 `dynamic_cast<const Maxwell3D*>(engine)` 的冗余检查（唯一调用者 `KeplerCompute::FrontSendUploadWords` 恒传 `this`，检查恒假）在 `SPLIT=2 + EXP124=1` 下由 MSVC `__RTDynamicCast` 抛未捕获异常，GPU 线程 abort。本次直接删掉该分支与 `ASSERT_MSG`，保留语义说明注释，**没有用 try/catch 吞异常**。

---

## 4. 回退路径

| 内容 | 备份 |
|---|---|
| 源码（EXP124 修复前） | `D:\Administrator\_gpu_split.before-exp124-fix.cpp` |
| exe / PDB（修复前） | `D:\Administrator\_fritchii.before-exp124-fix.exe` / `.pdb` |
| 开关（共存实验前） | `D:\Administrator\_switches.before-fsr4-hdr.txt` |
| 开关（EXP124 失败态） | `D:\Administrator\_switches.exp124-failed.txt` |
| 开关（开启 EXP124 前） | `D:\Administrator\_switches.before-exp124.txt` |
| qt-config（对齐官方前） | `D:\Administrator\_qt-config.before-align.ini` |
| 各轮源码快照 | `D:\Administrator\_hdr_round*_backup` 等 |

一键回退到「无 EXP124 的稳定态」：把 `EDEN_NX2_EXP124` 改回 `0`，并恢复上述 exe/PDB/源码。

---

## 5. 上传 GitHub 的注意事项

- **仓库已就绪**：`git init -b main` + 首次提交 `e74fb75`，4640 个文件、约 56.5 MB 内容；`.cache/`（970 MB CPM 依赖缓存）已被 `.gitignore` 排除；仓库级 `core.autocrlf=false`，保持工作树 LF。未配置 remote、未 push。
- **许可证**：GPL-3.0-or-later；`.reuse/dep5` 覆盖第三方资源，改动文件 SPDX 头齐全。`LICENSES/Fritchii-Additional-Terms.txt` 有 GPLv3 §7 附加条款：保留 "Shader precompile system by Frizti (Fritchii)" 署名、修改版必须标明改动、不得用 "Fritchii" 名义做另一个 fork。README 另声明 `*.nx2recipe` 非 GPL、fork/package 需 Frizti 直接许可；**当前源码树内没有任何 `.nx2recipe` 文件**，分发源码不触犯该条。
- **CI**：`.github/workflows/build-check.yml` 只在 push/PR 到 `nx2` 分支触发（Linux GCC 13、Ninja、`ENABLE_WERROR=ON`、`BUILD_TESTING=ON`、全量 build + ctest + `test_debug_mcp.py` + `test_thread_worker_wake.py`）。推到 `main` 等分支不会触发。Linux 的 WERROR/GCC 编译未在本地验证。
- **本次本地 CI 预检**（`D:\Administrator` 构建目录，VS 生成器、`BUILD_TESTING=ON`、`YUZU_TESTS=ON`、`ENABLE_WERROR=ON`）：
  - 全量 Release 增量构建**成功**，`tests` target 成功，仅既有 LNK4099 / LNK4098 链接警告；
  - `python3 tools/nx2/test_debug_mcp.py`：**15 项全过**；
  - `ctest -C Release`：17 项中 11 项失败，其中 10 项是 zlib CPM 子项目测试（Windows/VS 生成器路径问题），1 项是 `tests` 的 SEGFAULT；
  - 直接跑 `tests.exe`：134 项 / 132 通过 / 2 失败 —— (a) `frizti_settings.cpp:35` 断言 `scaling_filter == Fsr`，实际 `settings.h` 默认是 `ScaleForce`（`5 == 6`，属 12/10 既有改动与测试不同步）；(b) `maxwell_fast_method.cpp:698` 的 GpuSplit CB batching 用例 SIGSEGV（Windows 地址空间模拟，未调用 `MacroWords`，与本次动态 cast 修复无关）。
  - 结论：**编译层面已具备上传条件，ctest 层面仍有既有失败项**，且 Linux/GCC/WERROR 组合未验证；推到 `nx2` 分支大概率会 CI 红。
- 未改动 `dist` 默认开关、未改 `qt-config.ini`、未改 HDR/FSR4 相关源码；发布说明本身放在源码树之外，不进仓库。

---

## 6. 尚需人工确认

1. 是否把 `scaling_filter` 默认值与测试断言统一（改源码默认值会影响运行行为，改测试断言可能与 `Frizti::TunedSettings` 的其他用例冲突），需要确认哪边是预期。
2. `maxwell_fast_method.cpp:698` 的 Windows SIGSEGV 是否需要在 Linux CI 实测后再决定处理。
3. push 需要目标仓库地址与凭据；本说明不含任何凭据、密钥或游戏文件。
