# 猫猫光标 · CatCursor Native（极低占用 Windows 桌面宠物 / 原生光标版）

> Ultra-lightweight (~4 MB RAM, 0 MiB VRAM) native C++20 Win32 Windows desktop pet & animated cat cursor — zero .NET, zero WebView2, single portable executable.

一款极低占用的 **Windows 桌宠 / 猫猫光标（桌面宠物）**原生软件。参考开源项目 [SpaceX-Vision/CatCursor](https://github.com/SpaceX-Vision/CatCursor)（MIT License），使用 **纯原生 C++20 + Win32 API + 自研解析抗锯齿 2D 矢量光栅化引擎** 完全重写，**彻底移除了原版的 .NET 8 运行时、WPF 和 WebView2 (Chromium)  浏览器内核**。 

📦 **下载绿色版**：前往仓库右侧 **Releases** 页面下载最新 `Source code (zip)`，解压后双击 `CatCursor.exe` 即可运行（免安装、零外部依赖）。

---

## 核心优化效果

| 指标 | 原版 (C# WPF + WebView2) | 本原生重构版 (C++20 Win32) |
| --- | --- | --- |
| **内存占用 (Working Set)** | ~200–350 MB（含多进程 Chromium + .NET） | **~3.5–4.5 MB**（主进程）+ **~0.15 MB**（守护进程） |
| **独立显卡显存 (VRAM)** | ~80–180 MB（全屏透明合成 + Chromium GPU 进程） | **0 MiB**（纯 CPU 软件光栅化，不创建任何 D3D/Vulkan/OpenGL 上下文，`nvidia-smi` 无进程占用） |
| **窗口合成开销** | 4K 全屏透明大窗口（3840×2160） | 跟随移动的微型局部透明分层窗口（默认 240×240 DIP） |
| **C 盘文件写入** | ~100+ MB（`%LOCALAPPDATA%\CatCursor\WebView2`） | **0 字节**（所有配置、构建和运行均绿色便携保存在本目录） |
| **渲染帧耗时 (4K 150% DPI)** | 依赖 WebView2 合成 | **~1.8 ms/帧**，自动适配高刷显示器（静止打盹时自动降至 30 Hz 省电） |
| **安装包体积** | ~65 MB+（需安装 WebView2 运行时） | **~910 KB** 单文件绿色版（零外部依赖，双击即用） |

---

## 快速使用

1. 直接双击运行本目录下的 `CatCursor.exe`。
2. 任务栏右下角系统托盘会出现小猫图标：
   - **Windows 11 托盘可见性**：系统默认把新托盘图标收进右下角 `^` 溢出菜单，本程序启动约 3 秒后会自动把自身图标设为显示在任务栏上（仅当 `IsPromoted` 尚未设置时才写入，之后你可在 `设置 → 个性化 → 任务栏 → 其他系统托盘图标` 里手动开关）。如果弹出「无法添加托盘图标（错误 5）」，说明程序是从受限终端、沙盒或低权限环境启动的，请关闭后直接在资源管理器中双击 `CatCursor.exe` 运行。
   - **双击托盘图标**：暂停并恢复系统指针 / 恢复猫猫光标。
   - **右键托盘图标**：
     - 切换 **黑猫 / 橘猫 / 三花猫**（默认三花猫，3D 不对称橘黑花纹 + 白开脸 + 白袜子 + 三色尾巴；橘猫完整还原虎斑花纹）
     - 切换尺寸：**小 / 中 / 大**
     - 切换 **指针样式**：`绿色逗猫棒`（默认，贴纸画风弹性弯曲绿色钢丝逗猫棒，随鼠标移动方向动态弯曲回弹，长宽与系统原指针一致）/ `红点`（更小的纯红色圆点，热点位于正中心；圆点绘制在独立的鼠标穿透透明窗口里，位于小猫窗口下方，所以小猫会自然遮挡红点；同一菜单里的 `红点泛光` / `红点描边` 可分别开关泛光与白色描边，默认泛光开、描边关）/ `保留系统指针`
     - 切换 **跟随延迟**：`关闭` / `短 (120 ms)` / `中 (260 ms)` / `长 (450 ms)`（给猫的跟随目标增加额外平滑，猫会滞后于红点/指针；点击、滚轮等交互仍以当前指针位置为准；默认关闭）
     - 切换 **帧率上限**：`自动高刷 (推荐)` / `60 FPS (低占用)` / `30 FPS (极省电)`
     - 开关 **全屏/游戏自动静默**（默认开启）：检测到独占全屏或无边框全屏游戏/视频时自动隐藏小猫、恢复系统原指针并临时卸载鼠标钩子（0% CPU），切回桌面或退出后自动恢复
     - 开关 **开机自启动**（默认关闭）：勾选后写入当前用户启动项 `HKCU\...\CurrentVersion\Run\CatCursor`（仅一条注册表值，不生成任何文件），取消勾选即删除；移动程序目录后需重新勾选一次
     - **暂停并恢复系统指针** / **退出**
3. 配置保存在同目录的 `preferences.txt` 中，**不向 C 盘写入任何文件**。

### 和小猫互动

| 操作 | 效果 |
| --- | --- |
| 移动鼠标 | 小猫追着绿色逗猫棒走，距离远时加速奔跑；停下后坐下、趴下并睡着（冒 Zzz） |
| 单击左键 / 右键 / 中键 | 小猫挥左爪 / 右爪 / 双爪拍击逗猫棒顶端（带打击特效） |
| 按住左键拖动 | 逗猫棒暂时隐藏，小猫伸爪推起 3D 旋转毛线球；松手后逗猫棒立刻恢复，毛线球惯性滚出并淡出 |
| 滚动鼠标滚轮 | 小猫蜷成团向前/向后翻滚 |
| 快速来回晃动鼠标 | 小猫转晕摔倒，头顶冒星星并转圈眼 |
| 轻柔来回抚摸鼠标 | 小猫开心呼噜转圈，冒小爱心 |
| 悬停托盘图标 | 实时显示近期帧率与最长帧耗时（`fps ... worstMs ...`） |

---

## 指针安全与恢复

- 程序仅临时替换当前会话的系统指针，**不写入任何与系统指针相关的注册表**。唯一的注册表写入是：首次启动时为自身托盘图标在 `HKCU\Control Panel\NotifyIconSettings` 对应子键写入 `IsPromoted=1`（该值已存在时不覆盖），以及你主动勾选「开机自启动」时写入当前用户启动项。
- 正常退出或暂停时会自动恢复系统指针；若主进程意外崩溃，极轻量的守护进程（`CatCursor.exe --guard`，仅 ~0.15 MB 内存、0% CPU）会立即自动恢复指针并退出。
- 如两个进程同时被强制结束，双击同目录的 `恢复系统指针.bat`，或运行：
  ```powershell
  .\CatCursor.exe --restore
  ```

---

## 本地重新构建与验证

全部构建与临时文件均限制在项目目录下的 `build\` 内，不写入系统临时目录（C 盘）：

```powershell
# 编译单文件原生版 CatCursor.exe（需要 Visual Studio MSVC 工具链）
powershell -ExecutionPolicy Bypass -File .\build.ps1

# 运行自测（验证透明层像素、鼠标穿透、各动作状态与红点指针光栅化，输出到本目录 test.log）
.\CatCursor.exe --self-test

# 渲染红点指针预览图（8 倍放大、深浅棋盘背景，便于确认外观与居中热点）
.\CatCursor.exe --render-reddot build\reddot-preview.png

# 运行性能与内存基准测试（默认 4 秒，输出到本目录 bench.log）
.\CatCursor.exe --bench 4
```

---

## 本次更新说明（红点指针 + 托盘修复）

- **红点指针样式**：托盘菜单 `指针样式 → 红点`，保存在 `preferences.txt`（`0` = 绿色逗猫棒，`1` = 保留系统指针，`2` = 红点）。
- **猫与指针的距离**：猫的跟随站距在原有 `REACH_Z + 1.8` 基础上加大（`+16` 设计单位，按猫的尺寸缩放），红点/指针与猫之间留出更明显的空隙。
- **跟随延迟可调**：托盘菜单新增 `跟随延迟` 子菜单（`关闭` / `短 120 ms` / `中 260 ms` / `长 450 ms`），只平滑猫的追击目标，不改变红点/指针本身的位置；点击等交互即时对齐当前指针；设置保存在 `preferences.txt` 第 8 行，默认关闭（与原版行为一致）。
- **最高层置顶**：猫、红点指针、毛线球强制保持在 topmost 最高层；通过前台窗口事件（`EVENT_SYSTEM_FOREGROUND`）在其它窗口切到前台时立即重新置顶，并每 300 ms 复核一次；相对顺序仍为 `红点 < 猫 < 毛线球`，所以被猫遮挡效果保持不变，毛线球仍在小猫之上。
- **更小的圆点 + 泛光 + 可选描边**：内部高光/光泽固定关闭，仅保留纯红色圆点（半径 2.7 DIP）；泛光（逐像素径向衰减，32×32 DIP 纹理按 DPI 缓存）与白色描边（半径 3.5 DIP）可在 `指针样式` 子菜单里用 `红点泛光` / `红点描边` 分别开关，默认泛光开、描边关；开关状态保存在 `preferences.txt` 第 6、7 行（`0`/`1`），旧版 5 行配置文件自动使用默认值。
- **被小猫遮挡**：红点改画在独立的鼠标穿透分层窗口里，系统指针换成透明模板；该窗口始终排在猫窗口下方（红点 < 猫 < 毛线球），猫身的不透明像素会自然挡住红点，透明处仍能看到。
- **即时跟随**：鼠标移动通过 `WH_MOUSE_LL` 唤醒 `WM_APP_DOT_MOVE` 更新红点位置，猫打盹时也不会被 30Hz 帧率拖慢；静止时不重复提交纹理。
- **Windows 11 托盘图标修复**：新托盘图标默认被收进 `^` 溢出区；程序启动约 2.5–10 秒后查找自己的 `HKCU\Control Panel\NotifyIconSettings` 子键，仅在 `IsPromoted` 尚未设置时写入 `1`（已有值不覆盖，用户选择优先）。
- **启动失败提示**：从受限终端、沙盒或低权限环境启动时 `Shell_NotifyIcon` 会返回错误 5（拒绝访问）；现在会弹出明确提示并退出，而不是静默地没有托盘图标。
- **构建兼容**：`fstream` 宽路径改用 `.c_str()`、`LagCfg` 改为显式构造函数，源码同时兼容 MSVC 与 MinGW-w64；本次提交的 `CatCursor.exe` 使用 MinGW-w64 GCC 16.2 静态编译，仅依赖系统 DLL。
- **新的验证手段**：`--self-test` 增加 `reddot_ok` 与 `reddot_outline_ok` 像素校验；`--render-reddot <png>` 渲染 8 倍放大预览图，按「泛光开/关 × 描边关/开」排列 4 种组合。
- **`preferences.txt` 字段顺序**：猫色 / 尺寸 / 帧率上限 / 指针样式（0/1/2）/ 全屏自动静默 / 红点泛光（0/1）/ 红点描边（0/1）/ 跟随延迟（0、120、260、450 毫秒）。
- **可切换 GPU 渲染（`gpu_cpu` 分支）**：新增 `--renderer=cpu|gpu|auto` 命令行选项，详见下一节；默认仍为 CPU，保持 0 VRAM。

---

## GPU 渲染后端（`gpu_cpu` 分支，实验性）

本分支增加了可在运行时切换的 GPU 渲染后端；**默认仍是原来的 CPU 软件光栅化**，因此“极低占用 / 0 VRAM”的默认路径不变。

> **⚠️ 重要：GPU 模式没有做任何性能优化。在 AMD Radeon RX 6750 GRE 上实测只能跑到约 50 FPS。** 当前 GPU 后端只用于验证 Direct2D 1.1 + DirectComposition 渲染链路，CPU 侧几何处理仍是瓶颈；不要期待它比默认 CPU 路径更快。如果在意帧率、内存或功耗，请使用默认的 CPU 渲染（或 `--renderer=cpu`）。

**启用方式**

```powershell
# 默认：CPU 软件光栅化（0 VRAM）
.\CatCursor.exe

# 强制尝试 GPU：D3D11 硬件设备 + Direct2D 1.1 + DirectComposition
.\CatCursor.exe --renderer=gpu

# 优先 GPU，初始化失败时静默回退 CPU
.\CatCursor.exe --renderer=auto

# 显式 CPU
.\CatCursor.exe --renderer=cpu
```

- `--renderer=gpu` 初始化失败时会弹窗提示并自动回退到 CPU；`--renderer=auto` 静默回退。
- 也可以写成 `--renderer gpu`。
- 子命令（`--self-test`、`--render-*`）不支持 GPU 参数，仍使用 CPU 路径；GPU 路径验证可用：
  `.\CatCursor.exe --bench 2 --renderer=gpu`，`bench.log` 第一项为 `renderer=gpu` 时表示 GPU 后端生效。

**实现结构**

- `src/canvas2d.h`：路径构建、变换、样式与曲线扁平化仍在 CPU；`fill / stroke / clip / clear / save-restore` 可通过 `GpuCanvasApi` 委托给 GPU 后端（CPU 分支完全保留）。
- `src/gpu_renderer.h`：
  - `GpuRuntime`：D3D11 硬件设备、DXGI Factory2、Direct2D 1.1 设备、DirectComposition 设备。
  - `GpuSprite`：每个窗口一个 D2D 设备上下文 + 合成交换链（`CreateSwapChainForComposition`，`DXGI_ALPHA_MODE_PREMULTIPLIED`），保留每像素透明、不抢焦点、置顶。
  - **跨进程点击穿透**：合成窗口使用 `WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST`，并调用 `SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)`。仅靠 `WM_NCHITTEST` 返回 `HTTRANSPARENT` 只对同一线程的窗口生效，会让 GPU 窗口吞掉发往其他进程的点击；`WS_EX_LAYERED + WS_EX_TRANSPARENT` 才是跨进程穿透的关键。
  - 填充：非零环绕的 D2D `FillGeometry`；描边：圆角端点/连接、线宽按 Canvas2D 的缩放因子换算；裁剪：`PushLayer` 几何遮罩。
  - 红点叠加层仍是 CPU 一次性生成纹理，再上传为 D2D 位图；不会每帧重新生成。
- `src/main.cpp`：`SpriteWindow` 在 CPU `LayeredSprite` 与 GPU `GpuSprite` 之间切换；`--renderer` 解析与自动回退；`--bench` 可指定渲染后端并在 `bench.log` 中标记。

**性能与注意事项**

- **GPU 模式未做性能优化**：在 RX 6750 GRE 上实际使用只能跑到约 **50 FPS**。`--bench 2` 实测：CPU 后端约 2.25 ms/帧、私有内存约 4.3 MB / 工作集约 3.4 MB；GPU 后端约 9.6–10 ms/帧的 **CPU 侧**耗时、私有内存约 33 MB / 工作集约 14 MB。GPU 承担了填充/描边/合成，但 Direct2D 仍需在 CPU 侧为每帧变化的矢量路径做几何处理，因此小窗口场景下 CPU 开销反而高于高度优化的软件光栅化路径（实现前的分析中已说明这一点）。
- 显存占用从默认的 0 增加到数 MB（3 个合成交换链的背缓冲 + D2D 资源）。
- 仅使用 Win10/11 系统自带的 `d3d11.dll / d2d1.dll / dxgi.dll / dcomp.dll`，无第三方运行时依赖；MSVC `build.ps1` 通过 `#pragma comment(lib, ...)` 自动链接；MinGW 需额外链接 `-ld3d11 -ld2d1 -ldxgi -ldcomp -ldxguid -luuid`。
- 远程桌面、虚拟机或无硬件 GPU 时会初始化失败并回退 CPU。GPU 后端目前是实验性实现，如遇画面异常、置顶/穿透问题请使用 `--renderer=cpu`。
- GPU 路径的 Canvas2D 光栅化细节（抗锯齿、裁剪层、描边）与 CPU 解析式 AA 不会逐像素相同，但绘制结果在验证中一致。

---

## 开源协议与致谢

- 架构与交互灵感源自 [SpaceX-Vision/CatCursor](https://github.com/SpaceX-Vision/CatCursor)（MIT License，详见 `LICENSE-upstream.txt`）。
- 本项目基于 [MIT License](LICENSE) 开源。
